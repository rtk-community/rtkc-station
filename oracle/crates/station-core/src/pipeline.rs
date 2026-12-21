//! Traitement des trames d'une chaîne : filtre, réécriture de la position et du matériel déclarés,
//! identifiant de station, injection périodique quand le récepteur ne les émet pas.

use bytes::Bytes;
use gnss_codec::msm::decode_msm_header;
use gnss_codec::station::{
    decode_1005, decode_1033, encode_1005, encode_1033, ReceiverInfo, StationPosition,
};
use gnss_codec::{encode_frame, Frame};

use crate::config::{Filter, StationRewrite};
use crate::state::{ObsSummary, PipelineStatus};

/// Types dont les 12 bits qui suivent le numéro de message sont l'identifiant de station.
pub fn carries_station_id(t: u16) -> bool {
    matches!(t, 1001..=1012 | 1033 | 1071..=1137 | 1230)
}

/// Remplace l'identifiant de station (bits 12 à 23 de la charge utile).
pub fn set_station_id(payload: &mut [u8], id: u16) {
    if payload.len() < 3 {
        return;
    }
    let id = id & 0x0fff;
    payload[1] = (payload[1] & 0xf0) | ((id >> 8) as u8 & 0x0f);
    payload[2] = (id & 0xff) as u8;
}

pub fn station_id_of(payload: &[u8]) -> Option<u16> {
    (payload.len() >= 3).then(|| (((payload[1] & 0x0f) as u16) << 8) | payload[2] as u16)
}

pub struct Processor {
    rewrite: Option<StationRewrite>,
    ecef: Option<[f64; 3]>,
    filter: Filter,
    /// Rang de l'entrée active : une entrée de secours émet sous un identifiant de station décalé
    /// d'autant, pour que le rover voie le changement de récepteur (ses ambiguïtés ne valent pas
    /// pour l'autre récepteur).
    input: u16,
    last_receiver_pos_ms: i64,
    last_receiver_1033_ms: i64,
    last_receiver_1230_ms: i64,
    last_obs_ms: i64,
    last_inject_pos_ms: i64,
    last_inject_1033_ms: i64,
    last_inject_1230_ms: i64,
    seen_station_id: Option<u16>,
}

/// Ce que l'on sait d'une trame sortante, pour les statistiques.
pub struct Out {
    pub frame: Bytes,
    pub msg_type: u16,
}

impl Processor {
    pub fn new(rewrite: Option<StationRewrite>, filter: Filter) -> Self {
        let ecef = rewrite.as_ref().and_then(|r| r.position_ecef());
        Self {
            rewrite,
            ecef,
            filter,
            input: 0,
            last_receiver_pos_ms: i64::MIN / 2,
            last_receiver_1033_ms: i64::MIN / 2,
            last_receiver_1230_ms: i64::MIN / 2,
            last_obs_ms: i64::MIN / 2,
            last_inject_pos_ms: i64::MIN / 2,
            last_inject_1033_ms: i64::MIN / 2,
            last_inject_1230_ms: i64::MIN / 2,
            seen_station_id: None,
        }
    }

    /// Des observations du récepteur sont passées il y a moins de 3 s.
    pub fn observations_recent(&self, now: i64) -> bool {
        now - self.last_obs_ms <= 3_000
    }

    /// Change l'entrée active (rang dans la chaîne).
    pub fn set_input(&mut self, k: usize) {
        self.input = (k & 0x0fff) as u16;
    }

    /// Identifiant de station à émettre : celui déclaré, ou celui du récepteur ; décalé du rang
    /// de l'entrée de secours active.
    fn target_station_id_for(&self, received: Option<u16>) -> Option<u16> {
        match &self.rewrite {
            Some(r) => Some((r.station_id + self.input) & 0x0fff),
            None if self.input > 0 => received.map(|id| (id + self.input) & 0x0fff),
            None => None,
        }
    }

    fn target_station_id(&self) -> Option<u16> {
        self.target_station_id_for(self.seen_station_id)
    }

    fn inject_period_ms(&self) -> i64 {
        self.rewrite
            .as_ref()
            .map(|r| r.inject_every_s.max(1) as i64 * 1000)
            .unwrap_or(10_000)
    }

    /// Traite une trame reçue ; rend la trame à émettre (ou rien si elle est filtrée).
    pub fn process(&mut self, f: &Frame, now: i64, st: &mut PipelineStatus) -> Option<Out> {
        let t = f.msg_type();
        if let Some(h) = decode_msm_header(f.payload()) {
            self.last_obs_ms = now;
            self.seen_station_id = Some(h.station_id);
            update_obs(&mut st.obs, &h, now);
            if let Some(id) = self.target_station_id() {
                st.obs.station_id = Some(id);
            }
        }
        if !self.filter.passes(t) {
            st.filtered += 1;
            return None;
        }
        let mut payload = f.payload().to_vec();
        let mut changed = false;
        if matches!(t, 1005 | 1006) {
            self.last_receiver_pos_ms = now;
            if let (Some([x, y, z]), Some(mut p)) = (self.ecef, decode_1005(&payload)) {
                // Contrôle de position (audit concurrence) : la position fixe du récepteur, s'il
                // en a une, doit être celle de la station ; sinon la configuration du récepteur
                // ou la coordonnée déclarée est fausse.
                let has_fix = (p.x * p.x + p.y * p.y + p.z * p.z).sqrt() > 1_000_000.0;
                st.obs.receiver_offset_m = has_fix.then(|| {
                    let d = ((p.x - x).powi(2) + (p.y - y).powi(2) + (p.z - z).powi(2)).sqrt();
                    (d * 1000.0).round() / 1000.0
                });
                p.x = x;
                p.y = y;
                p.z = z;
                if let Some(h) = self.rewrite.as_ref().and_then(|r| r.antenna_height_m) {
                    p.antenna_height = Some(h);
                }
                payload = encode_1005(&p);
                changed = true;
                st.obs.position_source = Some("declared");
            } else if st.obs.position_source != Some("declared") {
                st.obs.position_source = Some("receiver");
            }
        }
        if t == 1230 {
            self.last_receiver_1230_ms = now;
        }
        if t == 1033 {
            self.last_receiver_1033_ms = now;
            if let Some(r) = self.rewrite.as_ref().filter(|r| r.declares_hardware()) {
                // Seuls les champs déclarés remplacent ceux du récepteur : récepteur, micrologiciel
                // et numéro de série annoncés par le récepteur restent (biais GLONASS côté rover).
                let info = match decode_1033(&payload) {
                    Some(got) => merge_receiver_info(got, r),
                    None => receiver_info(r, station_id_of(&payload).unwrap_or(0)),
                };
                payload = encode_1033(&info);
                changed = true;
            }
        }
        if carries_station_id(t) {
            if let Some(id) = self.target_station_id_for(station_id_of(&payload)) {
                if station_id_of(&payload) != Some(id) {
                    set_station_id(&mut payload, id);
                    changed = true;
                }
            }
        }
        if changed {
            st.rewritten += 1;
        }
        let raw = match changed.then(|| gnss_codec::try_encode_frame(&payload)) {
            Some(Ok(raw)) => raw,
            Some(Err(e)) => {
                // Réécriture trop longue pour une trame : la trame d'origine passe telle quelle.
                tracing::warn!("message {t} réécrit : {e} ; trame d'origine transmise");
                f.raw.clone()
            }
            None => f.raw.clone(),
        };
        Some(Out {
            frame: Bytes::from(raw),
            msg_type: t,
        })
    }

    /// Trames à injecter maintenant : 1005/1006 et 1033 déclarées, si le récepteur ne les émet pas
    /// et seulement pendant que les observations arrivent (une base sans observations ne doit pas
    /// paraître vivante).
    pub fn tick(&mut self, now: i64, st: &mut PipelineStatus) -> Vec<Out> {
        let mut v = Vec::new();
        let Some(r) = self.rewrite.clone() else {
            return v;
        };
        if now - self.last_obs_ms > 3_000 {
            return v;
        }
        let period = self.inject_period_ms();
        let quiet = period * 3 / 2;
        let id = self.target_station_id().unwrap_or(r.station_id);
        let pos_type = if r.antenna_height_m.is_some() {
            1006
        } else {
            1005
        };
        // Le filtre de la chaîne s'applique aussi aux trames injectées (`drop_types = [1033]`).
        if let (Some([x, y, z]), true) = (self.ecef, self.filter.passes(pos_type)) {
            if now - self.last_receiver_pos_ms > quiet && now - self.last_inject_pos_ms >= period {
                let p = StationPosition {
                    msg_type: pos_type,
                    station_id: id,
                    itrf_year: 0,
                    gps: true,
                    glonass: true,
                    galileo: true,
                    x,
                    y,
                    z,
                    antenna_height: r.antenna_height_m,
                    ..Default::default()
                };
                let payload = encode_1005(&p);
                self.last_inject_pos_ms = now;
                st.obs.position_source = Some("injected");
                v.push(Out {
                    frame: Bytes::from(encode_frame(&payload)),
                    msg_type: p.msg_type,
                });
            }
        }
        if r.declares_hardware()
            && self.filter.passes(1033)
            && now - self.last_receiver_1033_ms > quiet
            && now - self.last_inject_1033_ms >= period
        {
            self.last_inject_1033_ms = now;
            v.push(Out {
                frame: Bytes::from(encode_frame(&encode_1033(&receiver_info(&r, id)))),
                msg_type: 1033,
            });
        }
        // 1230 déclarée « alignée » : seulement si le récepteur n'en émet pas lui-même.
        if r.glonass_biases == Some(crate::config::GlonassBiases::Aligned)
            && self.filter.passes(1230)
            && now - self.last_receiver_1230_ms > quiet
            && now - self.last_inject_1230_ms >= period
        {
            self.last_inject_1230_ms = now;
            let b = gnss_codec::station::GlonassBias {
                station_id: id,
                aligned: true,
                ..Default::default()
            };
            v.push(Out {
                frame: Bytes::from(encode_frame(&gnss_codec::station::encode_1230(&b))),
                msg_type: 1230,
            });
        }
        st.injected += v.len() as u64;
        v
    }
}

/// 1033 du récepteur complétée des seuls champs déclarés. Une antenne déclarée remet l'identifiant
/// de montage à 0 (modèle IGS standard) : celui du récepteur ne vaut que pour son antenne.
fn merge_receiver_info(mut got: ReceiverInfo, r: &StationRewrite) -> ReceiverInfo {
    if let Some(a) = &r.antenna {
        got.antenna = a.clone();
        got.antenna_setup_id = 0;
        got.antenna_serial = r.antenna_serial.clone().unwrap_or_default();
    } else if let Some(s) = &r.antenna_serial {
        got.antenna_serial = s.clone();
    }
    if let Some(v) = &r.receiver {
        got.receiver = v.clone();
    }
    if let Some(v) = &r.firmware {
        got.firmware = v.clone();
    }
    if let Some(v) = &r.receiver_serial {
        got.receiver_serial = v.clone();
    }
    got
}

fn receiver_info(r: &StationRewrite, station_id: u16) -> ReceiverInfo {
    ReceiverInfo {
        station_id,
        antenna: r.antenna.clone().unwrap_or_default(),
        antenna_setup_id: 0,
        antenna_serial: r.antenna_serial.clone().unwrap_or_default(),
        receiver: r.receiver.clone().unwrap_or_default(),
        firmware: r.firmware.clone().unwrap_or_default(),
        receiver_serial: r.receiver_serial.clone().unwrap_or_default(),
    }
}

fn update_obs(o: &mut ObsSummary, h: &gnss_codec::msm::MsmHeader, now: i64) {
    let c = h.constellation.code().to_string();
    // Même époque : les morceaux d'un MSM découpé s'ajoutent ; nouvelle époque : on repart.
    let p = o.pending.entry(c.clone()).or_default();
    if p.epoch != Some(h.epoch) {
        p.epoch = Some(h.epoch);
        p.sats.clear();
        p.bands.clear();
    }
    p.sats.extend(h.satellites.iter().copied());
    p.bands.extend(h.bands());
    o.satellites.insert(c.clone(), p.sats.len());
    o.bands
        .insert(c, p.bands.iter().map(|b| b.to_string()).collect());
    o.latency_ms = gnss_codec::time::latency_ms(&h.epoch, now);
    o.station_id = Some(h.station_id);
}

#[cfg(test)]
mod tests {
    use super::*;
    use gnss_codec::Framer;

    /// BeiDou découpé en deux MSM de la même époque (indicateur « message multiple ») : les
    /// satellites des deux morceaux sont comptés (l'en-tête Master n'en montrait que le dernier).
    #[test]
    fn msm_decoupe_compte_tous_les_satellites() {
        use gnss_codec::msm::{MsmEpoch, MsmHeader};
        let mut o = ObsSummary::default();
        let part = |sats: Vec<u8>, multiple: bool, tow: u32| MsmHeader {
            msg_type: 1127,
            constellation: gnss_codec::msm::Constellation::Beidou,
            level: 7,
            station_id: 1,
            epoch: MsmEpoch::BdsTow(tow),
            multiple_message: multiple,
            satellites: sats,
            signals: vec![2, 14],
            cells: 0,
        };
        update_obs(&mut o, &part((1..=14).collect(), true, 1000), 0);
        update_obs(&mut o, &part((19..=30).collect(), false, 1000), 0);
        assert_eq!(o.satellites["C"], 26);
        // Époque suivante, un seul message : le compte repart.
        update_obs(&mut o, &part((1..=10).collect(), false, 2000), 0);
        assert_eq!(o.satellites["C"], 10);
    }

    fn status() -> PipelineStatus {
        PipelineStatus {
            id: "t".into(),
            position_declared: false,
            active_input: Some(0),
            inputs: vec![],
            outputs: vec![],
            frames_out: 0,
            filtered: 0,
            rewritten: 0,
            injected: 0,
            standby_frames: 0,
            switches: 0,
            switch_times_ms: Vec::new(),
            types: Default::default(),
            obs: Default::default(),
            sky: vec![],
            sky_position: None,
            autonomous_position: None,
            antenna_group: None,
            complete: None,
        }
    }

    fn frame(payload: &[u8]) -> Frame {
        let mut f = Framer::new();
        f.push(&encode_frame(payload));
        f.next_frame().unwrap()
    }

    fn pos(id: u16) -> StationPosition {
        StationPosition {
            msg_type: 1005,
            station_id: id,
            itrf_year: 0,
            gps: true,
            glonass: false,
            galileo: true,
            x: 4_000_000.0,
            y: 300_000.0,
            z: 4_900_000.0,
            antenna_height: None,
            ..Default::default()
        }
    }

    fn rewrite() -> StationRewrite {
        StationRewrite {
            station_id: 42,
            ecef: Some([4_100_000.0, 310_000.0, 4_800_000.0]),
            antenna: Some("ANN-MB-00".into()),
            inject_every_s: 10,
            ..Default::default()
        }
    }

    #[test]
    fn identifiant_de_station() {
        let mut p = encode_1005(&pos(7));
        assert_eq!(station_id_of(&p), Some(7));
        set_station_id(&mut p, 4095);
        assert_eq!(station_id_of(&p), Some(4095));
        assert_eq!(decode_1005(&p).unwrap().station_id, 4095);
        assert_eq!(decode_1005(&p).unwrap().x, 4_000_000.0);
    }

    #[test]
    fn position_declaree_remplace_celle_du_recepteur() {
        let mut pr = Processor::new(Some(rewrite()), Filter::default());
        let mut st = status();
        let out = pr
            .process(&frame(&encode_1005(&pos(7))), 0, &mut st)
            .unwrap();
        let mut f = Framer::new();
        f.push(&out.frame);
        let back = decode_1005(f.next_frame().unwrap().payload()).unwrap();
        assert_eq!(
            (back.x, back.y, back.z),
            (4_100_000.0, 310_000.0, 4_800_000.0)
        );
        assert_eq!(back.station_id, 42);
        assert!(
            back.galileo && !back.glonass,
            "drapeaux du récepteur conservés"
        );
        assert_eq!(st.rewritten, 1);
        assert_eq!(st.obs.position_source, Some("declared"));
        // Contrôle de position : le récepteur est à ~141 km de la position déclarée.
        let d = st.obs.receiver_offset_m.unwrap();
        assert!((141_000.0..142_000.0).contains(&d), "{d}");
    }

    #[test]
    fn ecart_de_position_du_recepteur() {
        // Récepteur sur la position déclarée, à 10 cm près : écart mesuré, pas d'alerte (< 0,30 m).
        let mut pr = Processor::new(Some(rewrite()), Filter::default());
        let mut st = status();
        let mut p = pos(7);
        p.x = 4_100_000.06;
        p.y = 310_000.08;
        p.z = 4_800_000.0;
        pr.process(&frame(&encode_1005(&p)), 0, &mut st).unwrap();
        let d = st.obs.receiver_offset_m.unwrap();
        assert!((0.09..0.11).contains(&d), "{d}");
        assert!(d <= crate::monitor::POSITION_OFFSET_M);
        // Récepteur sans position fixe (zéro) : pas d'écart, la station injecte la sienne.
        p.x = 0.0;
        p.y = 0.0;
        p.z = 0.0;
        pr.process(&frame(&encode_1005(&p)), 1000, &mut st).unwrap();
        assert_eq!(st.obs.receiver_offset_m, None);
    }

    #[test]
    fn sans_reecriture_la_trame_passe_telle_quelle() {
        let mut pr = Processor::new(None, Filter::default());
        let mut st = status();
        let f = frame(&encode_1005(&pos(7)));
        let out = pr.process(&f, 0, &mut st).unwrap();
        assert_eq!(&out.frame[..], &f.raw[..]);
        assert_eq!(st.obs.position_source, Some("receiver"));
    }

    #[test]
    fn filtre_applique() {
        let mut pr = Processor::new(
            None,
            Filter {
                drop_types: vec![1005],
                keep_types: vec![],
            },
        );
        let mut st = status();
        assert!(pr
            .process(&frame(&encode_1005(&pos(7))), 0, &mut st)
            .is_none());
        assert_eq!(st.filtered, 1);
    }

    #[test]
    fn injection_seulement_pendant_les_observations() {
        let mut pr = Processor::new(Some(rewrite()), Filter::default());
        let mut st = status();
        // Pas d'observation : rien n'est injecté.
        assert!(pr.tick(100_000, &mut st).is_empty());
        // Observations présentes : 1005 et 1033 injectées, puis plus avant la période.
        pr.last_obs_ms = 100_000;
        let v = pr.tick(100_500, &mut st);
        let types: Vec<u16> = v.iter().map(|o| o.msg_type).collect();
        assert_eq!(types, vec![1005, 1033]);
        pr.last_obs_ms = 105_000;
        assert!(pr.tick(105_500, &mut st).is_empty());
        pr.last_obs_ms = 110_400;
        assert_eq!(pr.tick(110_500, &mut st).len(), 2);
        // Le récepteur émet sa 1005 : on ne double pas.
        pr.process(&frame(&encode_1005(&pos(7))), 111_000, &mut st);
        pr.last_obs_ms = 120_400;
        let v = pr.tick(120_500, &mut st);
        assert_eq!(v.iter().map(|o| o.msg_type).collect::<Vec<_>>(), vec![1033]);
        assert_eq!(st.obs.position_source, Some("declared"));
    }

    #[test]
    fn biais_glonass_declares_alignes() {
        use crate::config::GlonassBiases;
        // Sans déclaration : jamais de 1230 fabriquée.
        let mut pr = Processor::new(Some(rewrite()), Filter::default());
        let mut st = status();
        pr.last_obs_ms = 100_000;
        let types: Vec<u16> = pr
            .tick(100_500, &mut st)
            .iter()
            .map(|o| o.msg_type)
            .collect();
        assert_eq!(types, vec![1005, 1033]);
        // Déclarée « alignée » : 1230 injectée avec le reste, identifiant de la chaîne, alignée,
        // sans champ de biais ; pas doublée tant que le récepteur en émet une lui-même.
        let mut r = rewrite();
        r.glonass_biases = Some(GlonassBiases::Aligned);
        let mut pr = Processor::new(Some(r), Filter::default());
        pr.last_obs_ms = 100_000;
        let v = pr.tick(100_500, &mut st);
        let types: Vec<u16> = v.iter().map(|o| o.msg_type).collect();
        assert_eq!(types, vec![1005, 1033, 1230]);
        let mut fr = Framer::new();
        fr.push(&v[2].frame);
        let f = fr.next_frame().expect("trame 1230");
        let b = gnss_codec::station::decode_1230(f.payload()).unwrap();
        assert_eq!((b.station_id, b.aligned, b.l1ca), (42, true, None));
        let own = gnss_codec::station::GlonassBias {
            station_id: 7,
            aligned: false,
            l1ca: Some(0.3),
            ..Default::default()
        };
        pr.process(
            &frame(&gnss_codec::station::encode_1230(&own)),
            111_000,
            &mut st,
        );
        pr.last_obs_ms = 120_400;
        let types: Vec<u16> = pr
            .tick(120_500, &mut st)
            .iter()
            .map(|o| o.msg_type)
            .collect();
        assert_eq!(types, vec![1005, 1033]);
        // Le filtre de la chaîne s'applique aussi à la 1230 injectée.
        let mut r = rewrite();
        r.glonass_biases = Some(GlonassBiases::Aligned);
        let filter = Filter {
            drop_types: vec![1230],
            ..Default::default()
        };
        let mut pr = Processor::new(Some(r), filter);
        pr.last_obs_ms = 100_000;
        let types: Vec<u16> = pr
            .tick(100_500, &mut st)
            .iter()
            .map(|o| o.msg_type)
            .collect();
        assert_eq!(types, vec![1005, 1033]);
    }

    /// Une antenne déclarée ne fait pas perdre le récepteur, le micrologiciel ni le numéro de
    /// série annoncés par le récepteur.
    #[test]
    fn la_1033_ne_perd_pas_le_recepteur() {
        let mut pr = Processor::new(Some(rewrite()), Filter::default());
        let mut st = status();
        let got = ReceiverInfo {
            station_id: 7,
            antenna: "HXCCGX601A      NONE".into(),
            antenna_setup_id: 3,
            antenna_serial: "A-123".into(),
            receiver: "UNICORE UM980".into(),
            firmware: "11833".into(),
            receiver_serial: "SN-9".into(),
        };
        let out = pr.process(&frame(&encode_1033(&got)), 0, &mut st).unwrap();
        let mut f = Framer::new();
        f.push(&out.frame);
        let back = gnss_codec::station::decode_1033(f.next_frame().unwrap().payload()).unwrap();
        assert_eq!(back.antenna, "ANN-MB-00");
        assert_eq!(back.antenna_setup_id, 0);
        assert_eq!(back.antenna_serial, "");
        assert_eq!(
            (
                back.receiver.as_str(),
                back.firmware.as_str(),
                back.receiver_serial.as_str()
            ),
            ("UNICORE UM980", "11833", "SN-9")
        );
        assert_eq!(back.station_id, 42);
    }

    /// Entrée de secours active : identifiant de station décalé de son rang (déclaré ou reçu),
    /// pour que le rover sache qu'il a changé de récepteur.
    #[test]
    fn identifiant_decale_sur_l_entree_de_secours() {
        let mut pr = Processor::new(Some(rewrite()), Filter::default());
        let mut st = status();
        pr.set_input(1);
        let out = pr
            .process(&frame(&encode_1005(&pos(7))), 0, &mut st)
            .unwrap();
        let mut f = Framer::new();
        f.push(&out.frame);
        assert_eq!(station_id_of(f.next_frame().unwrap().payload()), Some(43));

        let mut pr = Processor::new(None, Filter::default());
        let f7 = frame(&encode_1005(&pos(7)));
        assert_eq!(&pr.process(&f7, 0, &mut st).unwrap().frame[..], &f7.raw[..]);
        pr.set_input(2);
        let out = pr.process(&f7, 0, &mut st).unwrap();
        let mut f = Framer::new();
        f.push(&out.frame);
        assert_eq!(station_id_of(f.next_frame().unwrap().payload()), Some(9));
    }

    /// `drop_types` vaut aussi pour les trames injectées : le récepteur filtré ne paraît pas muet.
    #[test]
    fn le_filtre_vaut_pour_l_injection() {
        let mut pr = Processor::new(
            Some(rewrite()),
            Filter {
                drop_types: vec![1033],
                keep_types: vec![],
            },
        );
        let mut st = status();
        pr.last_obs_ms = 100_000;
        let v = pr.tick(100_500, &mut st);
        assert_eq!(v.iter().map(|o| o.msg_type).collect::<Vec<_>>(), vec![1005]);
    }
}
