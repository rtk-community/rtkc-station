//! Parité de la détection et de la moyenne de position de l'assistant : `setup::sniff` (comptes,
//! types RTCM, position annoncée par 1005/1006, NAV-PVT, PVTGeodetic ou GGA), `Sniff::protocol`
//! et `advice` (`scl_sniff`) ; boucle de `survey_start` sur un flux découpé en morceaux tirés
//! (`scl_survey` : origine, nombre d'échantillons, moyenne et écarts types ENU au bit près).
//! `advice` et le corps de la boucle de `survey_start` sont privés : recopiés tels quels.

use std::io::Write;

use gnss_codec::geo::{llh_to_ecef, Llh};
use station_core::setup::{sniff, Accum, Sniff};

use crate::tok::{Corpus, Rng, W};

/// Recopie de `setup::advice` (privée).
fn advice(s: &Sniff) -> &'static str {
    match s.protocol() {
        "rtcm" if s.has_observations => "Flux RTCM 3 avec observations : prêt pour une base.",
        "rtcm" => "Flux RTCM 3 sans observations (MSM) : configurez le récepteur pour émettre des MSM4 ou MSM7.",
        "mixte" => "RTCM 3 mêlé de NMEA ou UBX : la station ne garde que le RTCM ; mieux vaut un port réservé au RTCM.",
        "nmea" => "NMEA seulement : le récepteur doit être configuré en base RTCM 3 (MSM, 1005, éphémérides).",
        "ubx_brut" => "Données brutes u-blox (UBX RAWX, comme avec RTKBase) : la station les convertit elle-même en RTCM 3 (MSM7 et éphémérides si le récepteur sort aussi SFRBX) ; prêt pour une base.",
        "ubx" => "UBX sans mesures brutes : activez la sortie RXM-RAWX et RXM-SFRBX (données brutes, comme RTKBase) ou la sortie RTCM 3 du récepteur sur ce port.",
        "sbf_brut" => "Données brutes Septentrio (SBF MeasEpoch, comme avec RTKBase) : la station les convertit elle-même en RTCM 3 (MSM7, et éphémérides si le récepteur sort aussi les trames de navigation brutes GPSRawCA, GALRawINAV, GLORawCA, BDSRaw) ; prêt pour une base.",
        "sbf" => "SBF sans mesures : activez le bloc MeasEpoch et les trames de navigation brutes (réglage SBF de RTKBase) ou la sortie RTCM 3 du récepteur sur ce port.",
        _ => "",
    }
}

/// Recopie de `setup::gga_llh` (privée).
fn gga_llh(line: &str) -> Option<Llh> {
    let g = gnss_codec::nmea::parse_gga(line)?;
    if g.quality == 0 {
        return None;
    }
    let sep: f64 = line.split(',').nth(11).and_then(|v| v.parse().ok())?;
    Some(Llh {
        lat: g.lat,
        lon: g.lon,
        h: g.alt_m? + sep,
    })
}

fn rtcm_1005(g: &mut Rng) -> Vec<u8> {
    let six = g.chance(1, 3);
    let t: u16 = if six { 1006 } else { 1005 };
    let mut p = g.bytes(if six { 21 } else { 19 });
    p[0] = (t >> 4) as u8;
    p[1] = ((t & 0xF) << 4) as u8 | (p[1] & 0x0F);
    if g.chance(1, 8) {
        let n = g.below(p.len() as u64) as usize;
        p.truncate(n.max(2));
    }
    gnss_codec::frame::encode_frame(&p)
}

fn rtcm_other(g: &mut Rng) -> Vec<u8> {
    const T: [u16; 12] = [1077, 1087, 1097, 1127, 1074, 1004, 1012, 1019, 1230, 1033, 4094, 1002];
    let t = if g.chance(1, 6) {
        g.below(4096) as u16
    } else {
        *g.pick(&T)
    };
    let n = g.below(40) as usize;
    let mut p = vec![(t >> 4) as u8, ((t & 0xF) << 4) as u8];
    p.extend(g.bytes(n));
    gnss_codec::frame::encode_frame(&p)
}

fn nav_pvt(g: &mut Rng) -> Vec<u8> {
    let n = if g.chance(1, 10) { 80 } else { 92 };
    let mut p = g.bytes(n);
    if p.len() >= 92 {
        p[20] = *g.pick(&[3u8, 4, 5, 3, 2, 0]);
        if g.chance(4, 5) {
            p[21] |= 1;
        }
        let lon = g.range_i(-1_900_000_000, 1_900_000_000) as i32;
        let lat = g.range_i(-950_000_000, 950_000_000) as i32;
        let h = g.range_i(-500_000, 5_000_000) as i32;
        p[24..28].copy_from_slice(&lon.to_le_bytes());
        p[28..32].copy_from_slice(&lat.to_le_bytes());
        p[32..36].copy_from_slice(&h.to_le_bytes());
    }
    gnss_engine::ubx::frame(gnss_engine::ubx::NAV, gnss_engine::ubx::PVT, &p)
}

fn ubx_other(g: &mut Rng) -> Vec<u8> {
    let (c, i) = *g.pick(&[(0x02u8, 0x15u8), (0x02, 0x13), (0x01, 0x03), (0x0A, 0x38), (0x05, 0x01), (0x77, 0x01)]);
    let n = g.below(60) as usize;
    gnss_engine::ubx::frame(c, i, &g.bytes(n))
}

fn pvt_geodetic(g: &mut Rng) -> Vec<u8> {
    let n = if g.chance(1, 10) { 20 } else { 80 };
    let mut body = g.bytes(n);
    if body.len() >= 32 {
        body[6] = if g.chance(4, 5) { 4 } else { 0 };
        let lat = g.f64_in(1.6);
        let lon = g.f64_in(3.2);
        let h = if g.chance(1, 10) { g.f64_any() } else { g.f64_in(3000.0) };
        body[8..16].copy_from_slice(&lat.to_le_bytes());
        body[16..24].copy_from_slice(&lon.to_le_bytes());
        body[24..32].copy_from_slice(&h.to_le_bytes());
        if g.chance(1, 20) {
            body[8..16].copy_from_slice(&(-2e10f64).to_le_bytes());
        }
    }
    gnss_engine::sbf::block(gnss_engine::sbf::PVT_GEODETIC, 2, &body)
}

fn sbf_other(g: &mut Rng) -> Vec<u8> {
    let id = *g.pick(&[gnss_engine::sbf::MEAS_EPOCH, gnss_engine::sbf::GPS_RAW_CA, 4012u16, 5914]);
    let n = 8 + g.below(40) as usize;
    gnss_engine::sbf::block(id, 0, &g.bytes(n))
}

fn nmea_cs(body: &str) -> String {
    let c = body.bytes().fold(0u8, |a, b| a ^ b);
    format!("{c:02X}")
}

fn gga(g: &mut Rng) -> Vec<u8> {
    let lat = format!("{:02}{:07.4}", g.below(91), g.below(600_000) as f64 / 10_000.0);
    let lon = format!("{:03}{:07.4}", g.below(181), g.below(600_000) as f64 / 10_000.0);
    let q = *g.pick(&["1", "4", "5", "0", "2", ""]);
    let alt = *g.pick(&["312.45", "-12.5", "0", "", "1e3", "abc"]);
    let sep = *g.pick(&["46.9", "-48.123", "", "inf", "+5", "NaN", "1e2", " 4"]);
    let talker = *g.pick(&["GP", "GN", "GL", "G"]);
    let body = format!(
        "{talker}GGA,123519.00,{lat},{},{lon},{},{q},12,0.9,{alt},M,{sep},M,,",
        g.pick(&["N", "S"]),
        g.pick(&["E", "W"])
    );
    let cs = match g.below(8) {
        0 => String::new(),
        1 => "*00".into(),
        _ => format!("*{}", nmea_cs(&body)),
    };
    let lead = *g.pick(&["", " ", "\t", "\u{a0}"]);
    let end = *g.pick(&["\r\n", "\n", "\r", "  \r\n"]);
    format!("{lead}${body}{cs}{end}").into_bytes()
}

fn nmea_other(g: &mut Rng) -> Vec<u8> {
    let s = *g.pick(&[
        "$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W*6A\r\n",
        "$GNGSA,A,3,,,*2E\r\n",
        "$X*\r\n",
        "$GPGGA*\n",
        "$GPGGA,,,,,,0,*00\r\n",
        "$Σ GGA,é*1\r\n",
    ]);
    s.as_bytes().to_vec()
}

fn piece(g: &mut Rng) -> Vec<u8> {
    match g.below(12) {
        0 => rtcm_1005(g),
        1 => rtcm_other(g),
        2 => nav_pvt(g),
        3 => ubx_other(g),
        4 => pvt_geodetic(g),
        5 => sbf_other(g),
        6 | 7 => gga(g),
        8 => nmea_other(g),
        9 => {
            let n = g.below(30) as usize;
            g.bytes(n)
        }
        10 => b"\xd3\x00\x13\x3e\xd0\xb5\x62\x24\x40".to_vec(),
        _ => {
            // morceau coupé
            let mut v = match g.below(3) {
                0 => rtcm_1005(g),
                1 => nav_pvt(g),
                _ => gga(g),
            };
            let n = g.below(v.len() as u64) as usize;
            v.truncate(n);
            v
        }
    }
}

fn stream(g: &mut Rng) -> Vec<u8> {
    // Flux d'une seule sorte, le plus souvent : les priorités entre origines s'y voient.
    let mut v = Vec::new();
    let kind = g.below(6);
    let n = g.below(14);
    for _ in 0..n {
        let p = match kind {
            0 => rtcm_1005(g),
            1 => nav_pvt(g),
            2 => pvt_geodetic(g),
            3 => gga(g),
            _ => piece(g),
        };
        v.extend(p);
        if g.chance(1, 3) {
            v.extend(piece(g));
        }
    }
    v
}

fn out_llh(o: &mut W, p: Option<Llh>) {
    match p {
        Some(l) => {
            o.b(true).fc(l.lat).fc(l.lon).fc(l.h);
        }
        None => {
            o.b(false);
        }
    }
}

pub fn sniffs<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x5c1_5e7f);
    for _ in 0..8000 {
        let b = stream(&mut g);
        let mut i = W::new();
        i.x(&b);
        let s = sniff(&b);
        let mut o = W::new();
        o.t(s.bytes).t(s.rtcm_frames).t(s.rtcm_types.len());
        for t in &s.rtcm_types {
            o.t(t);
        }
        o.t(s.nmea_sentences)
            .t(s.ubx_frames)
            .t(s.ubx_rawx)
            .t(s.sbf_blocks)
            .t(s.sbf_meas)
            .b(s.has_observations);
        out_llh(&mut o, s.position);
        o.x(s.position_from.unwrap_or("~").as_bytes());
        o.x(s.protocol().as_bytes()).x(advice(&s).as_bytes());
        c.case("scl_sniff", &i, &o);
    }
}

/// Recopie du corps de la boucle de `survey_start` (privée), un morceau lu par appel.
struct Feed {
    pts: Accum,
    from: Option<&'static str>,
    fr: gnss_codec::Framer,
    sbf: gnss_engine::sbf::Deframer,
    ubx: gnss_engine::ubx::Deframer,
    text: String,
}

impl Feed {
    fn push(&mut self, buf: &[u8]) {
        let n = buf.len();
        let (pts, from) = (&mut self.pts, &mut self.from);
        self.fr.push(&buf[..n]);
        for f in self.fr.drain_frames() {
            if matches!(f.msg_type(), 1005 | 1006) {
                if let Some(p) = gnss_codec::station::decode_1005(f.payload()) {
                    if *from != Some("1005") {
                        *pts = Accum::default();
                        *from = Some("1005");
                    }
                    pts.push([p.x, p.y, p.z]);
                }
            }
        }
        if *from != Some("1005") {
            self.sbf.push(&buf[..n]);
            while let Some(b) = self.sbf.next_block() {
                if let Some((lat, lon, h)) = gnss_engine::sbf::parse_pvt_geodetic(&b) {
                    if *from != Some("sbf") {
                        *pts = Accum::default();
                        *from = Some("sbf");
                    }
                    let e = llh_to_ecef(Llh { lat, lon, h });
                    pts.push([e.x, e.y, e.z]);
                }
            }
        }
        if !matches!(*from, Some("1005" | "sbf")) {
            self.ubx.push(&buf[..n]);
            while let Some((class, id, p)) = self.ubx.next_frame() {
                if (class, id) != (gnss_engine::ubx::NAV, gnss_engine::ubx::PVT) {
                    continue;
                }
                if let Some((lat, lon, h)) = gnss_engine::ubx::parse_nav_pvt(&p) {
                    if *from != Some("ubx") {
                        *pts = Accum::default();
                        *from = Some("ubx");
                    }
                    let e = llh_to_ecef(Llh { lat, lon, h });
                    pts.push([e.x, e.y, e.z]);
                }
            }
        }
        if !matches!(*from, Some("1005" | "sbf" | "ubx")) {
            self.text.push_str(&String::from_utf8_lossy(&buf[..n]));
            while let Some(i) = self.text.find('\n') {
                let line: String = self.text.drain(..=i).collect();
                if let Some(l) = gga_llh(line.trim()) {
                    let e = llh_to_ecef(l);
                    pts.push([e.x, e.y, e.z]);
                    *from = Some("gga");
                }
            }
            if self.text.len() > 8192 {
                self.text.clear();
            }
        }
    }
}

pub fn surveys<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x5c1_5a7e);
    for _ in 0..4000 {
        let mut b = stream(&mut g);
        if g.chance(1, 4) {
            b.extend(stream(&mut g));
        }
        if g.chance(1, 10) {
            // texte long sans fin de ligne : le tampon de 8 192 octets est vidé
            b.extend(std::iter::repeat(b'x').take(9000));
            b.extend(gga(&mut g));
        }
        let mut cuts = Vec::new();
        let mut at = 0usize;
        while at < b.len() {
            let m = if g.chance(1, 2) { 4096 } else { 37 };
            let k = 1 + g.below(m) as usize;
            let k = k.min(b.len() - at);
            cuts.push(k);
            at += k;
        }
        let mut i = W::new();
        i.x(&b).t(cuts.len());
        for k in &cuts {
            i.t(k);
        }
        let mut f = Feed {
            pts: Accum::default(),
            from: None,
            fr: gnss_codec::Framer::new(),
            sbf: Default::default(),
            ubx: Default::default(),
            text: String::new(),
        };
        let mut o = W::new();
        let mut at = 0;
        for k in &cuts {
            f.push(&b[at..at + k]);
            at += k;
        }
        o.x(f.from.unwrap_or("~").as_bytes()).t(f.pts.len());
        match f.pts.result() {
            Some((m, sd)) => {
                o.b(true).fc(m.lat).fc(m.lon).fc(m.h).fc(sd[0]).fc(sd[1]).fc(sd[2]);
            }
            None => {
                o.b(false);
            }
        }
        c.case("scl_survey", &i, &o);
    }
}
