//! Accès à l'interface web du récepteur (mosaic-X5 et autres récepteurs à page web) depuis le
//! réseau local, par la station : relais TCP ouvert à la demande du propriétaire (code), pour
//! 30 min au plus, et pour la seule adresse IP qui l'a demandé.
//!
//! Un mosaic-X5 branché en USB présente une interface réseau (192.168.3.1 côté récepteur) que
//! seule la station voit ; un récepteur en réseau a sa propre adresse, qu'on peut aussi joindre
//! directement. La cible doit être une adresse privée (RFC 1918 ou lien local), port 80, 443 ou
//! 8080 : la station ne devient jamais un relais vers Internet.

use crate::sync::Recover;
use std::net::{IpAddr, SocketAddr};
use std::sync::Mutex;
use std::time::Duration;

use anyhow::{bail, Context, Result};
use serde_json::{json, Value};
use tokio::net::{TcpListener, TcpStream};

/// Port d'écoute du relais sur la station.
pub const PORT: u16 = 8091;
/// Durée d'ouverture maximale.
pub const MAX_S: u64 = 1800;
/// Adresse de l'interface web d'un mosaic branché en USB.
pub const MOSAIC_USB: &str = "192.168.3.1:80";

struct Open {
    target: SocketAddr,
    client: IpAddr,
    until_ms: i64,
    abort: tokio::task::AbortHandle,
    connections: u64,
}

static STATE: Mutex<Option<Open>> = Mutex::new(None);

/// Cible admise : adresse privée, ports d'une page web.
pub fn check_target(t: &str) -> Result<SocketAddr> {
    let a: SocketAddr = t
        .trim()
        .parse()
        .with_context(|| format!("adresse « {t} » : IPv4:port attendu (192.168.3.1:80)"))?;
    // Essais : la boucle locale tient lieu de récepteur, sur n'importe quel port.
    let test_loop = cfg!(test) && a.ip().is_loopback();
    let private = match a.ip() {
        IpAddr::V4(v) => v.is_private() || v.is_link_local(),
        IpAddr::V6(_) => false,
    };
    if !private && !test_loop {
        bail!("seules les adresses du réseau local sont admises (192.168.x.x, 10.x.x.x, 172.16–31.x.x)");
    }
    if ![80, 443, 8080].contains(&a.port()) && !test_loop {
        bail!("port {} : 80, 443 ou 8080 seulement", a.port());
    }
    Ok(a)
}

/// État pour la page.
pub fn status() -> Value {
    let now = crate::state::now_ms();
    let mut g = STATE.recover();
    if g.as_ref().is_some_and(|o| o.until_ms <= now) {
        if let Some(o) = g.take() {
            o.abort.abort();
        }
    }
    match g.as_ref() {
        None => json!({ "open": false, "port": PORT, "default_target": MOSAIC_USB }),
        Some(o) => json!({
            "open": true, "port": PORT, "target": o.target.to_string(), "client": o.client.to_string(),
            "remaining_s": (o.until_ms - now).max(0) / 1000, "connections": o.connections,
        }),
    }
}

/// Ferme le relais.
pub fn close() {
    if let Some(o) = STATE.recover().take() {
        o.abort.abort();
    }
}

/// Ouvre le relais vers `target` pour `client`, `minutes` au plus (30).
pub async fn open(target: &str, client: IpAddr, minutes: u64) -> Result<Value> {
    let target = check_target(target)?;
    // La cible répond-elle ? (sinon inutile d'ouvrir).
    tokio::time::timeout(Duration::from_secs(3), TcpStream::connect(target))
        .await
        .with_context(|| {
            format!("{target} ne répond pas (récepteur branché, interface USB réseau active ?)")
        })?
        .with_context(|| format!("{target} refuse la connexion"))?;
    close();
    let listener = TcpListener::bind(("0.0.0.0", PORT))
        .await
        .with_context(|| format!("port {PORT} déjà pris sur la station"))?;
    let secs = (minutes.max(1) * 60).min(MAX_S);
    let task = tokio::spawn(async move {
        let deadline = tokio::time::Instant::now() + Duration::from_secs(secs);
        loop {
            let acc = tokio::time::timeout_at(deadline, listener.accept()).await;
            let Ok(Ok((mut sock, peer))) = acc else { break };
            if peer.ip() != client {
                tracing::warn!(
                    "relais du récepteur : connexion de {} refusée (ouvert pour {client})",
                    peer.ip()
                );
                continue;
            }
            if let Some(o) = STATE.recover().as_mut() {
                o.connections += 1;
            }
            tokio::spawn(async move {
                if let Ok(mut up) = TcpStream::connect(target).await {
                    let _ = tokio::time::timeout_at(
                        deadline,
                        tokio::io::copy_bidirectional(&mut sock, &mut up),
                    )
                    .await;
                }
            });
        }
        STATE.recover().take();
        tracing::info!("relais vers l'interface du récepteur fermé");
    });
    *STATE.recover() = Some(Open {
        target,
        client,
        until_ms: crate::state::now_ms() + secs as i64 * 1000,
        abort: task.abort_handle(),
        connections: 0,
    });
    tracing::warn!("relais vers l'interface du récepteur {target} ouvert pour {client}, {secs} s");
    Ok(status())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn cibles_du_reseau_local_seulement() {
        assert!(check_target("192.168.3.1:80").is_ok());
        assert!(check_target("10.0.0.5:443").is_ok());
        assert!(check_target("8.8.8.8:80").is_err());
        assert!(check_target("192.168.3.1:22").is_err());
        assert!(check_target("caster.example.org:80").is_err());
    }

    #[tokio::test]
    async fn relais_pour_le_seul_demandeur_puis_ferme() {
        use tokio::io::{AsyncReadExt, AsyncWriteExt};
        // Faux récepteur à page web sur la boucle locale.
        let srv = TcpListener::bind("127.0.0.1:0").await.unwrap();
        let addr = srv.local_addr().unwrap();
        tokio::spawn(async move {
            loop {
                let Ok((mut s, _)) = srv.accept().await else {
                    return;
                };
                tokio::spawn(async move {
                    let mut b = [0u8; 4];
                    if s.read_exact(&mut b).await.is_ok() {
                        let _ = s.write_all(b"page").await;
                    }
                });
            }
        });
        let v = open(&addr.to_string(), "127.0.0.1".parse().unwrap(), 1)
            .await
            .unwrap();
        assert_eq!(v["open"], true);
        let mut c = TcpStream::connect(("127.0.0.1", PORT)).await.unwrap();
        c.write_all(b"GET ").await.unwrap();
        let mut r = [0u8; 4];
        c.read_exact(&mut r).await.unwrap();
        assert_eq!(&r, b"page", "la page du récepteur passe par la station");
        assert_eq!(status()["connections"], 1);
        close();
        assert_eq!(status()["open"], false);
        tokio::time::sleep(Duration::from_millis(100)).await;
        assert!(
            TcpStream::connect(("127.0.0.1", PORT)).await.is_err(),
            "port refermé"
        );
    }
}
