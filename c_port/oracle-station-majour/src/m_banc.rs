//! Pilote Rust du banc `station-majour/banc/firmware.py` (même interface que le pilote C
//! `banc_firmware`) : `load_suf`/`load_pkg`, connexion TCP au faux récepteur, `upgrade`, rapport
//! sur la sortie (« OK <JSON> » ou « ERR <texte> »), ligne de journal dans <dossier>. Et les
//! doublures du dépôt (`Simulator::serve`), pour un essai contre elles.

use std::path::Path;
use std::time::Duration;

use station_core::firmware;
use station_core::rxlogin::RxLogin;

fn ms(s: &str) -> Duration {
    Duration::from_millis(s.parse().unwrap())
}

/// `Utc::now().to_rfc3339_opts(Secs, true)` sans chrono (l'oracle n'en dépend pas).
fn chrono_like_now() -> String {
    let s = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_secs() as i64;
    let (days, rem) = (s.div_euclid(86400), s.rem_euclid(86400));
    let z = days + 719_468;
    let era = z.div_euclid(146_097);
    let doe = z - era * 146_097;
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146_096) / 365;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = doy - (153 * mp + 2) / 5 + 1;
    let m = if mp < 10 { mp + 3 } else { mp - 9 };
    let y = yoe + era * 400 + i64::from(m <= 2);
    format!("{y:04}-{m:02}-{d:02}T{:02}:{:02}:{:02}Z", rem / 3600, rem % 3600 / 60, rem % 60)
}

fn opt(s: &str) -> Option<String> {
    (s != "-").then(|| s.to_string())
}

pub fn main(a: &[String]) {
    let rt = tokio::runtime::Runtime::new().unwrap();
    match a[0].as_str() {
        "sept" => {
            let suf = match firmware::load_suf(Path::new(&a[2])) {
                Ok(s) => s,
                Err(e) => return println!("ERR load: {e:#}"),
            };
            let o = firmware::UpgradeOptions {
                identify_timeout: ms(&a[3]),
                ready_timeout: ms(&a[4]),
                chunk: a[5].parse().unwrap(),
                restart_timeout: ms(&a[6]),
                expect_version: opt(&a[7]),
                expect_product: opt(&a[8]),
                login: opt(&a[9]).and_then(|u| RxLogin::new(&u, &a[10]).ok()),
            };
            let r = rt.block_on(async {
                let mut link = tokio::net::TcpStream::connect(&a[1]).await?;
                firmware::upgrade(&mut link, &suf, &o).await
            });
            match r {
                Ok(r) => {
                    println!("OK {}", serde_json::to_string(&r).unwrap());
                    firmware::journal(Path::new(&a[11]), &a[1], &r);
                }
                Err(e) => println!("ERR {e:#}"),
            }
        }
        "unicore" => {
            use station_core::firmware_unicore as unicore;
            let pkg = match unicore::load_pkg(Path::new(&a[2])) {
                Ok(s) => s,
                Err(e) => return println!("ERR load: {e:#}"),
            };
            let o = unicore::Options {
                version_timeout: ms(&a[3]),
                menu_timeout: ms(&a[4]),
                ack_timeout: ms(&a[5]),
                verify_timeout: ms(&a[6]),
                restart_timeout: ms(&a[7]),
                expect_build: opt(&a[8]).map(|b| b.parse().unwrap()),
            };
            let r = rt.block_on(async {
                let mut link = tokio::net::TcpStream::connect(&a[1]).await?;
                unicore::upgrade(&mut link, &pkg, &o).await
            });
            match r {
                Ok(r) => {
                    println!("OK {}", serde_json::to_string(&r).unwrap());
                    // Ligne de journal de crates/station/src/lib.rs (upgrade_firmware), reprise.
                    let mut l = crate::m_unicore::journal_line(&a[1], &r);
                    l["at_utc"] = serde_json::Value::String(
                        chrono_like_now(),
                    );
                    firmware::journal_value(Path::new(&a[9]), &l);
                }
                Err(e) => println!("ERR {e:#}"),
            }
        }
        "sim-unicore" => {
            let expected = std::fs::read(&a[2]).unwrap();
            let sim = station_core::firmware_unicore::Simulator {
                model: station_core::firmware_unicore::pkg_product(&expected).unwrap_or_else(|| "UM980".into()),
                firmware: "R4.10Build11833".into(),
                new_firmware: "R4.10Build20739".into(),
                expected,
            };
            let _ = rt.block_on(sim.serve(&a[1]));
        }
        "sim-sept" => {
            let expected = std::fs::read(&a[2]).unwrap();
            let sim = firmware::Simulator {
                product: "mosaic-X5".into(),
                firmware: "4.14.10.1".into(),
                new_firmware: "4.15.0".into(),
                expected,
                prompt: "USB1>".into(),
                restart: Duration::from_millis(500),
                login: None,
            };
            let _ = rt.block_on(sim.serve(&a[1]));
        }
        _ => panic!("banc-fw : mode inconnu"),
    }
}
