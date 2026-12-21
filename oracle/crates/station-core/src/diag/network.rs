//! Diagnostic du réseau : interfaces, adresses, route par défaut, résolution des noms, accès à
//! Internet, joignabilité et latence de chaque caster (simple ouverture TCP, aucun identifiant
//! envoyé), reconnexions des sorties NTRIP, débit d'envoi, horloge (NTP).

use std::net::IpAddr;
use std::path::Path;
use std::time::{Duration, Instant};

use serde::Serialize;

use super::Check;

const PROBE_TIMEOUT: Duration = Duration::from_secs(5);

#[derive(Debug, Clone, Serialize, Default)]
pub struct Iface {
    pub name: String,
    /// `up`, `down`, `dormant`, `unknown`…
    pub state: String,
    pub carrier: Option<bool>,
    pub wireless: bool,
    pub addresses: Vec<String>,
    pub speed_mbps: Option<i64>,
    /// Qualité du lien Wi-Fi (/proc/net/wireless, sur 70).
    pub wifi_quality: Option<f64>,
}

fn rd(p: &Path) -> Option<String> {
    std::fs::read_to_string(p)
        .ok()
        .map(|s| s.trim().to_string())
}

/// Interfaces réseau (sans `lo` ni interfaces virtuelles de conteneurs).
pub fn interfaces(sys: &Path) -> Vec<Iface> {
    let addrs = addresses();
    let wireless = std::fs::read_to_string("/proc/net/wireless").unwrap_or_default();
    let mut v: Vec<Iface> = std::fs::read_dir(sys.join("class/net"))
        .into_iter()
        .flatten()
        .flatten()
        .filter_map(|e| {
            let name = e.file_name().to_string_lossy().to_string();
            if name == "lo"
                || ["veth", "docker", "br-", "virbr", "tailscale", "zt"]
                    .iter()
                    .any(|p| name.starts_with(p))
            {
                return None;
            }
            let p = e.path();
            Some(Iface {
                state: rd(&p.join("operstate")).unwrap_or_else(|| "unknown".into()),
                carrier: rd(&p.join("carrier")).map(|c| c == "1"),
                wireless: p.join("wireless").exists() || p.join("phy80211").exists(),
                addresses: addrs
                    .iter()
                    .filter(|(n, _)| *n == name)
                    .map(|(_, a)| a.clone())
                    .collect(),
                speed_mbps: rd(&p.join("speed"))
                    .and_then(|s| s.parse().ok())
                    .filter(|s: &i64| *s > 0),
                wifi_quality: parse_wireless(&wireless, &name),
                name,
            })
        })
        .collect();
    v.sort_by(|a, b| a.name.cmp(&b.name));
    v
}

/// Qualité du lien d'une interface dans `/proc/net/wireless`.
pub fn parse_wireless(s: &str, iface: &str) -> Option<f64> {
    s.lines().find_map(|l| {
        let (n, rest) = l.trim().split_once(':')?;
        if n != iface {
            return None;
        }
        rest.split_whitespace()
            .nth(1)?
            .trim_end_matches('.')
            .parse()
            .ok()
    })
}

/// Adresses IPv4 et IPv6 globales des interfaces.
#[cfg(unix)]
fn addresses() -> Vec<(String, String)> {
    let mut out = Vec::new();
    let mut ifap: *mut libc::ifaddrs = std::ptr::null_mut();
    // SAFETY : getifaddrs remplit une liste chaînée que l'on parcourt puis libère.
    unsafe {
        if libc::getifaddrs(&mut ifap) != 0 {
            return out;
        }
        let mut cur = ifap;
        while !cur.is_null() {
            let ifa = &*cur;
            if !ifa.ifa_addr.is_null() {
                let name = std::ffi::CStr::from_ptr(ifa.ifa_name)
                    .to_string_lossy()
                    .to_string();
                let fam = (*ifa.ifa_addr).sa_family as i32;
                let ip: Option<IpAddr> = if fam == libc::AF_INET {
                    let a = &*(ifa.ifa_addr as *const libc::sockaddr_in);
                    Some(IpAddr::from(u32::from_be(a.sin_addr.s_addr).to_be_bytes()))
                } else if fam == libc::AF_INET6 {
                    let a = &*(ifa.ifa_addr as *const libc::sockaddr_in6);
                    let ip = std::net::Ipv6Addr::from(a.sin6_addr.s6_addr);
                    // Adresses de lien local (fe80::) écartées : sans intérêt ici.
                    ((ip.segments()[0] & 0xffc0) != 0xfe80).then_some(IpAddr::V6(ip))
                } else {
                    None
                };
                if let Some(ip) = ip {
                    out.push((name, ip.to_string()));
                }
            }
            cur = ifa.ifa_next;
        }
        libc::freeifaddrs(ifap);
    }
    out
}

#[cfg(not(unix))]
fn addresses() -> Vec<(String, String)> {
    vec![]
}

/// Route IPv4 par défaut (`/proc/net/route`) : (interface, passerelle).
pub fn default_route_v4(s: &str) -> Option<(String, String)> {
    s.lines().skip(1).find_map(|l| {
        let f: Vec<&str> = l.split_whitespace().collect();
        if f.len() < 3 || f[1] != "00000000" {
            return None;
        }
        let g = u32::from_str_radix(f[2], 16).ok()?;
        let ip = std::net::Ipv4Addr::from(g.to_le_bytes());
        Some((f[0].to_string(), ip.to_string()))
    })
}

/// Route IPv6 par défaut (`/proc/net/ipv6_route`) : interface.
pub fn default_route_v6(s: &str) -> Option<String> {
    s.lines().find_map(|l| {
        let f: Vec<&str> = l.split_whitespace().collect();
        (f.len() >= 10 && f[0].chars().all(|c| c == '0') && f[1] == "00" && f[9] != "lo")
            .then(|| f[9].to_string())
    })
}

/// Serveurs de noms (`/etc/resolv.conf`).
pub fn nameservers(s: &str) -> Vec<String> {
    s.lines()
        .filter_map(|l| l.trim().strip_prefix("nameserver"))
        .map(|x| x.trim().to_string())
        .collect()
}

/// Résultat d'un essai vers un caster ou le hub.
#[derive(Debug, Clone, Serialize, Default)]
pub struct Probe {
    pub name: String,
    pub host: String,
    pub port: u16,
    pub dns_ms: Option<u64>,
    pub dns_error: Option<String>,
    pub tcp_ms: Option<u64>,
    pub tcp_error: Option<String>,
    pub at_ms: i64,
}

/// Résout puis ouvre une connexion TCP (fermée aussitôt : rien n'est envoyé).
pub async fn probe(name: &str, host: &str, port: u16) -> Probe {
    let mut p = Probe {
        name: name.into(),
        host: host.into(),
        port,
        at_ms: crate::state::now_ms(),
        ..Default::default()
    };
    let t0 = Instant::now();
    let addrs: Vec<std::net::SocketAddr> =
        match tokio::time::timeout(PROBE_TIMEOUT, tokio::net::lookup_host((host, port))).await {
            Ok(Ok(a)) => a.collect(),
            Ok(Err(e)) => {
                p.dns_error = Some(format!("nom introuvable ({e})"));
                return p;
            }
            Err(_) => {
                p.dns_error = Some("pas de réponse du serveur de noms en 5 s".into());
                return p;
            }
        };
    p.dns_ms = Some(t0.elapsed().as_millis() as u64);
    let Some(addr) = addrs.first() else {
        p.dns_error = Some("aucune adresse".into());
        return p;
    };
    let t1 = Instant::now();
    match tokio::time::timeout(PROBE_TIMEOUT, tokio::net::TcpStream::connect(addr)).await {
        Ok(Ok(_)) => p.tcp_ms = Some(t1.elapsed().as_millis() as u64),
        Ok(Err(e)) => {
            p.tcp_error = Some(match e.kind() {
                std::io::ErrorKind::ConnectionRefused => "connexion refusée (port fermé)".into(),
                _ => e.to_string(),
            })
        }
        Err(_) => p.tcp_error = Some("pas de réponse en 5 s".into()),
    }
    p
}

/// Hôte et port d'une adresse `https://hub.example:8443/…`.
pub fn host_port(url: &str) -> Option<(String, u16)> {
    let (scheme, rest) = url.split_once("://")?;
    let auth = rest.split('/').next()?;
    let auth = auth.rsplit('@').next()?;
    let default = if scheme == "https" { 443 } else { 80 };
    if let Some(r) = auth.strip_prefix('[') {
        let (h, p) = r.split_once(']')?;
        let port = p
            .strip_prefix(':')
            .and_then(|x| x.parse().ok())
            .unwrap_or(default);
        return Some((h.to_string(), port));
    }
    match auth.rsplit_once(':') {
        Some((h, p)) => Some((h.to_string(), p.parse().ok()?)),
        None => Some((auth.to_string(), default)),
    }
}

/// Horloge du noyau : synchronisée, erreur maximale (µs).
#[cfg(target_os = "linux")]
pub fn clock() -> (Option<bool>, Option<i64>) {
    let mut t: libc::timex = unsafe { std::mem::zeroed() };
    // SAFETY : `modes` à 0 : lecture seule.
    let r = unsafe { libc::adjtimex(&mut t) };
    if r < 0 {
        return (None, None);
    }
    (
        Some(r != libc::TIME_ERROR && (t.status & libc::STA_UNSYNC) == 0),
        Some(t.maxerror as i64),
    )
}

#[cfg(not(target_os = "linux"))]
pub fn clock() -> (Option<bool>, Option<i64>) {
    (None, None)
}

/// Service de synchronisation de l'heure présent.
pub fn time_daemon() -> &'static str {
    if Path::new("/run/systemd/timesync").exists() {
        "systemd-timesyncd"
    } else if Path::new("/run/chrony").exists() || Path::new("/var/run/chrony").exists() {
        "chrony"
    } else if Path::new("/run/ntpd.pid").exists() {
        "ntpd"
    } else {
        "inconnu"
    }
}

/// Sortie NTRIP vue par la station (état, reconnexions, débit).
#[derive(Debug, Clone, Serialize, Default)]
pub struct OutputView {
    pub chain: String,
    pub name: String,
    pub host: String,
    pub port: u16,
    pub state: String,
    pub sessions: u64,
    pub bps: Option<f64>,
    pub last_error: Option<String>,
}

/// Ce que l'on sait du réseau à un pas.
#[derive(Debug, Clone, Default)]
pub struct Facts<'a> {
    pub ifaces: &'a [Iface],
    pub route4: Option<&'a (String, String)>,
    pub route6: Option<&'a String>,
    pub dns: &'a [String],
    pub probes: &'a [Probe],
    pub internet: Option<bool>,
    pub outputs: &'a [OutputView],
    pub clock: (Option<bool>, Option<i64>),
    pub daemon: &'a str,
}

/// Lignes du domaine Réseau.
pub fn checks(f: &Facts) -> Vec<Check> {
    let Facts {
        ifaces,
        route4,
        route6,
        dns,
        probes,
        internet,
        outputs,
        clock,
        daemon,
    } = *f;
    let mut v = Vec::new();
    // Interfaces.
    let mut c = Check::new("interfaces", "Interfaces réseau");
    let up: Vec<&Iface> = ifaces
        .iter()
        .filter(|i| i.state == "up" || i.carrier == Some(true) && !i.addresses.is_empty())
        .collect();
    c.detail = ifaces
        .iter()
        .map(|i| {
            format!(
                "{} {}{}{}",
                i.name,
                if i.state == "up" {
                    "active"
                } else {
                    "inactive"
                },
                if i.addresses.is_empty() {
                    " (sans adresse)".to_string()
                } else {
                    format!(" {}", i.addresses.join(", "))
                },
                i.wifi_quality
                    .map(|q| format!(", Wi-Fi {:.0} %", q / 70.0 * 100.0))
                    .unwrap_or_default()
            )
        })
        .collect::<Vec<_>>()
        .join(" ; ");
    if up.iter().any(|i| !i.addresses.is_empty()) {
        c.level = "ok";
        if let Some(w) = up.iter().find(|i| i.wifi_quality.is_some_and(|q| q < 30.0)) {
            c.level = "warning";
            c.cause = Some(format!(
                "signal Wi-Fi faible sur {} : coupures probables",
                w.name
            ));
            c.check = vec!["Rapprocher la borne Wi-Fi ou passer en câble Ethernet".into()];
        }
    } else {
        c.level = "critical";
        if c.detail.is_empty() {
            c.detail = "aucune interface réseau".into();
        }
        c.cause = Some(
            "câble Ethernet débranché, Wi-Fi non connecté, box éteinte ou pas d'adresse (DHCP)"
                .into(),
        );
        c.check = vec![
            "Vérifier le câble réseau et les voyants de la prise".into(),
            "Redémarrer la box ou le commutateur".into(),
        ];
    }
    v.push(c);
    // Route par défaut.
    let mut c = Check::new("route", "Passerelle (route par défaut)");
    match (route4, route6) {
        (Some((i, g)), _) => {
            c.level = "ok";
            c.detail = format!("par {g} sur {i}");
        }
        (None, Some(i)) => {
            c.level = "ok";
            c.detail = format!("IPv6 seulement, sur {i}");
        }
        (None, None) => {
            c.level = "critical";
            c.detail =
                "aucune route par défaut : la station ne peut pas sortir du réseau local".into();
            c.cause =
                Some("box injoignable, DHCP sans passerelle, ou adresse fixe mal réglée".into());
            c.check = vec!["Vérifier la configuration réseau de la machine (DHCP)".into()];
        }
    }
    v.push(c);
    // Noms.
    let mut c = Check::new("dns", "Résolution des noms (DNS)");
    let failed: Vec<&Probe> = probes.iter().filter(|p| p.dns_error.is_some()).collect();
    let ok: Vec<&Probe> = probes.iter().filter(|p| p.dns_ms.is_some()).collect();
    let servers = if dns.is_empty() {
        "aucun serveur déclaré".to_string()
    } else {
        format!("serveurs {}", dns.join(", "))
    };
    if probes.is_empty() {
        c.level = "unknown";
        c.detail = format!("{servers} ; aucun nom à résoudre (pas de caster configuré)");
    } else if ok.is_empty() {
        c.level = "critical";
        c.detail = format!(
            "{servers} ; aucun nom résolu ({})",
            failed
                .iter()
                .map(|p| format!("{} : {}", p.host, p.dns_error.clone().unwrap_or_default()))
                .collect::<Vec<_>>()
                .join(" ; ")
        );
        c.cause = Some("serveur de noms injoignable ou mal réglé, ou accès Internet coupé".into());
        c.check = vec!["Vérifier /etc/resolv.conf (ou les DNS distribués par la box)".into()];
    } else if !failed.is_empty() {
        c.level = "warning";
        c.detail = format!(
            "{servers} ; introuvable : {}",
            failed
                .iter()
                .map(|p| p.host.clone())
                .collect::<Vec<_>>()
                .join(", ")
        );
        c.cause = Some("nom de caster mal saisi, ou nom retiré par son exploitant".into());
        c.check = vec!["Vérifier l'adresse du caster (Réglages)".into()];
    } else {
        c.level = "ok";
        let worst = ok.iter().filter_map(|p| p.dns_ms).max().unwrap_or(0);
        c.detail = format!(
            "{servers} ; {} nom(s) résolu(s), le plus lent en {worst} ms",
            ok.len()
        );
    }
    v.push(c);
    // Internet.
    let mut c = Check::new("internet", "Accès à Internet");
    match internet {
        Some(true) => {
            c.level = "ok";
            c.detail = "joignable".into();
        }
        Some(false) => {
            c.level = "critical";
            c.detail = "aucun caster ni serveur public joignable".into();
            c.cause = Some(
                "box sans connexion, pare-feu qui bloque les sorties, ou panne de l'opérateur"
                    .into(),
            );
            c.check = vec![
                "Vérifier la box (voyant Internet)".into(),
                "Les enregistrements locaux continuent : rien n'est perdu".into(),
            ];
        }
        None => {
            c.level = "unknown";
            c.detail = "premier essai en cours".into();
        }
    }
    v.push(c);
    // Casters.
    for p in probes {
        let mut c = Check::new(
            &format!("caster:{}:{}", p.host, p.port),
            &format!("Caster {}", p.name),
        );
        let outs: Vec<&OutputView> = outputs
            .iter()
            .filter(|o| o.host == p.host && o.port == p.port)
            .collect();
        let state = outs
            .iter()
            .map(|o| {
                format!(
                    "{} {} ({} reconnexion(s) depuis le démarrage{})",
                    o.chain,
                    match o.state.as_str() {
                        "connected" => "reliée",
                        "retry" => "nouvel essai",
                        "auth_refused" => "mot de passe refusé",
                        "not_found" => "point de montage inconnu",
                        "conflict" => "point occupé",
                        "connecting" => "connexion…",
                        "waiting_data" => "attend le récepteur",
                        x => x,
                    },
                    o.sessions.saturating_sub(1),
                    o.bps
                        .map(|b| format!(", envoi {:.2} ko/s", b / 1000.0))
                        .unwrap_or_default()
                )
            })
            .collect::<Vec<_>>()
            .join(" ; ");
        let target = format!("{}:{}", p.host, p.port);
        if let Some(e) = &p.dns_error {
            c.level = "critical";
            c.detail = format!("{target} : {e}");
            c.cause = Some("nom du caster introuvable".into());
        } else if let Some(e) = &p.tcp_error {
            c.level = "critical";
            c.detail = format!("{target} injoignable : {e}");
            c.cause = Some(
                "caster en panne, port fermé, ou pare-feu qui bloque ce port en sortie".into(),
            );
            c.check = vec![
                "Vérifier l'adresse et le port du caster (Réglages)".into(),
                "Essayer depuis un autre réseau (partage de connexion du téléphone)".into(),
            ];
        } else {
            let ms = p.tcp_ms.unwrap_or(0);
            c.level = if ms > 1000 { "warning" } else { "ok" };
            c.detail = format!("{target} joignable en {ms} ms");
            if ms > 1000 {
                c.cause = Some(
                    "liaison lente ou saturée (Wi-Fi faible, 4G, envoi d'autres données)".into(),
                );
            }
        }
        if !state.is_empty() {
            c.detail = format!("{} ; {state}", c.detail);
        }
        let flapping = outs.iter().any(|o| o.sessions > 20);
        if flapping && c.level == "ok" {
            c.level = "info";
            c.cause = Some(
                "nombreuses reconnexions : liaison instable ou caster qui coupe les sources".into(),
            );
        }
        v.push(c);
    }
    // Horloge.
    let mut c = Check::new("ntp", "Horloge (NTP)");
    match clock {
        (Some(true), err) => {
            c.level = "ok";
            c.detail = format!(
                "synchronisée par {daemon}{}",
                err.map(|e| format!(", erreur maximale {:.0} ms", e as f64 / 1000.0))
                    .unwrap_or_default()
            );
        }
        (Some(false), _) => {
            c.level = "warning";
            c.detail = format!("non synchronisée (service : {daemon})");
            c.cause = Some("serveur de temps injoignable (port UDP 123 bloqué), service de temps arrêté, ou pas d'Internet".into());
            c.check = vec!["Sur la machine : timedatectl status".into()];
        }
        (None, _) => {
            c.level = "unknown";
            c.detail = "non mesurable sous ce système".into();
        }
    }
    v.push(c);
    v
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn routes_noms_et_wifi() {
        let r = "Iface\tDestination\tGateway \tFlags\nwlan0\t0000A8C0\t00000000\t0001\neth0\t00000000\t0101A8C0\t0003\n";
        assert_eq!(
            default_route_v4(r),
            Some(("eth0".into(), "192.168.1.1".into()))
        );
        assert_eq!(default_route_v4("Iface\n"), None);
        let r6 = "00000000000000000000000000000000 00 00000000000000000000000000000000 00 fe800000000000000000000000000001 00000400 00000001 00000000 00000003 eth0\n";
        assert_eq!(default_route_v6(r6), Some("eth0".into()));
        assert_eq!(
            nameservers("# x\nnameserver 127.0.0.53\nsearch lan\nnameserver ::1"),
            vec!["127.0.0.53", "::1"]
        );
        let w = "Inter-| sta-|   Quality        |\n face | tus | link level noise\n wlan0: 0000   54.  -56.  -256\n";
        assert_eq!(parse_wireless(w, "wlan0"), Some(54.0));
        assert_eq!(
            host_port("https://hub.example/api"),
            Some(("hub.example".into(), 443))
        );
        assert_eq!(
            host_port("http://u:p@10.0.0.2:8080/x"),
            Some(("10.0.0.2".into(), 8080))
        );
        assert_eq!(host_port("https://[::1]:9/"), Some(("::1".into(), 9)));
    }

    #[test]
    fn lignes_du_reseau() {
        let ifs = vec![Iface {
            name: "eth0".into(),
            state: "up".into(),
            carrier: Some(true),
            addresses: vec!["192.168.1.20".into()],
            ..Default::default()
        }];
        let probes = vec![
            Probe {
                name: "exemple".into(),
                host: "caster.example.org".into(),
                port: 2101,
                dns_ms: Some(12),
                tcp_ms: Some(40),
                ..Default::default()
            },
            Probe {
                name: "autre".into(),
                host: "x.invalid".into(),
                port: 2101,
                dns_error: Some("nom introuvable".into()),
                ..Default::default()
            },
        ];
        let outs = vec![OutputView {
            chain: "A".into(),
            name: "exemple".into(),
            host: "caster.example.org".into(),
            port: 2101,
            state: "connected".into(),
            sessions: 3,
            bps: Some(1500.0),
            last_error: None,
        }];
        let r4 = ("eth0".to_string(), "192.168.1.1".to_string());
        let dns = vec!["127.0.0.53".to_string()];
        let v = checks(&Facts {
            ifaces: &ifs,
            route4: Some(&r4),
            route6: None,
            dns: &dns,
            probes: &probes,
            internet: Some(true),
            outputs: &outs,
            clock: (Some(true), Some(20_000)),
            daemon: "systemd-timesyncd",
        });
        let g = |k: &str| v.iter().find(|c| c.key == k).unwrap();
        assert_eq!(g("interfaces").level, "ok");
        assert_eq!(g("route").detail, "par 192.168.1.1 sur eth0");
        assert_eq!(g("dns").level, "warning");
        let c = g("caster:caster.example.org:2101");
        assert_eq!(c.level, "ok");
        assert!(
            c.detail.contains("40 ms")
                && c.detail.contains("2 reconnexion(s)")
                && c.detail.contains("1.50 ko/s")
        );
        assert_eq!(g("caster:x.invalid:2101").level, "critical");
        assert!(g("ntp").detail.contains("systemd-timesyncd"));
        let v = checks(&Facts {
            internet: Some(false),
            clock: (Some(false), None),
            daemon: "inconnu",
            ..Default::default()
        });
        assert!(v.iter().all(|c| c.level != "ok"));
    }
}
