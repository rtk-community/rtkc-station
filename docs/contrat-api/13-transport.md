# 13. Transport — implémenté le 1/11/2026 (suite à la revue)

**Objet.** Fixer comment une station joint le hub pour l'API de station, de façon que l'identité du
hub soit vérifiée même dans le tunnel. un agent a retenu **HTTPS vérifié partout, VPN compris** : un
indicateur « via_vpn » ne prouve pas la route empruntée. Ce document décrit ce que le hub doit
servir pour cela.

## Règles

| Élément | Règle |
| --- | --- |
| Schéma | `https://` uniquement ; `http://` accepté seulement sur la boucle locale (essais sur PC) |
| Adresse | IP ou nom DNS complet configuré sur la Station. Garder l’adresse saisie, sans suivre une autre destination annoncée par le hub. |
| Redirections | aucune suivie ; le hub n'en émet pas sur `/api/v1/station/*` |
| TLS | 1.2 au minimum, 1.3 de préférence ; vérification du certificat et de l'adresse (IP ou nom DNS dans le `subjectAltName`) |
| Certificat du hub | délivré par une **autorité propre au hub** (« Hub de RTK Community - AC de station », ECDSA P-256, 10 ans), créée au premier démarrage du back-office ; certificat serveur ECDSA P-256 de 90 jours avec les adresses du hub en `subjectAltName` (`HUB_TLS_SANS`), `Authority Key Identifier` et `serverAuth` (profil accepté par la vérification stricte de Python 3.13), réémis 30 jours avant l'échéance ou si les adresses changent, rechargé sans redémarrage |
| Confiance côté station | le certificat **racine** de l'AC du hub (public, sans secret) est remis hors bande au propriétaire de la station, par l'interface du hub (*Bases › Accès station*) avec son empreinte SHA-256 à comparer, et installé comme fichier d'AC du client ; la station ne fait confiance qu'à cette AC pour l'adresse du hub |
| Port | 8443 (TLS), distinct de l'interface d'administration ; tout `/api/v1` y est servi (les routes de station et `/meta` en particulier) |
| Refus | sur le port HTTP du hub, `/api/v1/station/*` répond `403 https_required` à toute adresse autre que la boucle locale |
| Taille et délais | réponses ≤ 256 Kio (limite du client) ; délai de lecture 8 s, 35 s pour la lecture longue |

Pour une liaison par nom, la Station compare l’empreinte SHA-256 du certificat racine
avec `ca_fingerprint_sha256` de l’annonce HTTPS sur 443 validée par le système.
La valeur annoncée est en hexadécimal majuscule, octets séparés par des deux-points.
Le premier contact et les connexions suivantes suivent le [contrat 20](20-appairage.md).
L’ajout d’un nom à `HUB_TLS_SANS` réémet seulement le certificat du serveur.
Le nom doit être complet, sans joker, en ASCII ou en forme internationale A-label.

## Pourquoi une AC propre au hub

Le hub peut être joint par une adresse numérique privée : aucune autorité publique ne délivre de
certificat pour `10.88.0.1`. Un certificat auto-signé épinglé par empreinte fonctionnerait, mais
chaque renouvellement obligerait à reconfigurer chaque station. Avec une AC propre, la station
n'installe qu'une fois le certificat racine ; les certificats serveur se renouvellent sans
intervention. La clé privée de l'AC reste sur le hub (fichier 0600), jamais exportée.

## Côté station (un agent, 1/11)

`PinnedTransport(…, cafile=…)` : magasin privé par `ssl.create_default_context(cafile=…)`,
vérification du certificat et de l'adresse IP conservée, aucun repli sans vérification ; fichier
absent → échec fermé. Qualifié par un agent sur un serveur TLS de référence (bonne AC, renouvellement,
magasin système, autre AC, SAN erroné).

Station de RTK Community (Rust, `crates/station-core/src/hub.rs`) suit la même règle : magasin privé réduit
à l'AC enregistrée (`ca_file`), aucune autorité publique, aucune redirection. Depuis le 10/11, un
certificat refusé n'est plus rapporté comme une panne de réseau : code `certificate`, état de la
liaison `error` (« Erreur avec le hub », voyant en avertissement), raison en clair (certificat non
signé par l'AC enregistrée, adresse absente du certificat, certificat expiré) dans l'onglet Hub et
dans « Échanges avec le hub ». Les essais continuent avec le recul habituel (2 s à 5 min) : rien
n'est envoyé, ni jeton ni données, tant que la poignée de main échoue. Un tunnel coupé ou un hub
arrêté reste `network` / `retry` (« Hub momentanément injoignable »). Essais sans matériel :
`crates/hub/tests/liaison_station.rs` (vraie Station face au vrai certificat du hub).

## Côté hub (implémenté le 1/11)

- `crates/hub/src/tls.rs` : AC et certificat serveur (rcgen), dans `HUB_TLS_DIR` (`data/tls` sur
  le Pi). Durci après la revue du 1/11 :
  - une seule source de vérité par élément, écrite d'un bloc : `ca-bundle.json` (certificat et clé
    de l'AC, 0600) et `server-bundle.json` (certificat, clé, adresses, échéance, empreinte de l'AC,
    0600) ; `ca.pem` n'est qu'une copie publique réécrite depuis le lot ; écriture atomique avec
    synchronisation du fichier **et du dossier** ;
  - l'AC n'est créée que dans un dossier **neuf**. Un état partiel ou illisible, une clé qui ne
    correspond pas à son certificat, un certificat qui n'est pas une AC : le **HTTPS ne démarre
    pas** (erreur journalisée, interface et reste du hub en service), jamais d'AC régénérée en
    silence. Changer d'AC est une décision de l'opérateur ;
  - le certificat serveur n'est repris que s'il est émis par l'AC courante (empreinte, émetteur,
    signature vérifiée), avec sa propre clé, pour les adresses demandées, au profil courant et à
    plus de 30 jours de l'échéance ; sinon il est réémis par l'AC courante ;
  - la disposition du commit b184f97 (`ca.pem` + `ca.key`) est reprise après vérification : même
    AC, anciens fichiers retirés ;
  - pas de revendication de tenue à une coupure d'alimentation pendant l'écriture.
- Back-office : écoute HTTPS sur `HUB_TLS_BIND` (rustls, fournisseur `ring`), vérification de
  l'échéance toutes les 6 h et rechargement à chaud ; les routes de station arrivées en HTTP clair
  d'une autre adresse que la boucle locale répondent `403 https_required`
  (`HUB_STATION_HTTP=any` pour lever cette règle, déconseillé).
- Remise de l'AC : `GET /api/v1/station-ca` (opérateur) rend le certificat de l'AC, son empreinte
  SHA-256, les adresses et l'échéance du certificat serveur ; jamais de clé privée.
- Docker : port 8443 publié (`HUB_TLS_PORT`), volume `data/tls`, `HUB_TLS_SANS` complété par
  `deploy/update.sh` avec l'adresse locale du Pi. Le premier nom hors boucle locale et tunnel est
  l'adresse annoncée aux Stations. S'il a été choisi par l'administrateur, l'ordre est conservé et
  les adresses manquantes sont ajoutées à la fin.

## Essais

- Sur mon poste, avec le **client réel d’un agent** (`hub_client.py` du 1/11) contre le hub réel : AC
  du hub → les huit ressources lues en HTTPS vérifié ; magasin système, autre AC, adresse absente
  du certificat → refusés ; HTTP clair hors boucle locale → `403 https_required` ; redémarrage du
  hub → même AC. Un premier certificat sans `Authority Key Identifier` était refusé par Python 3.13
  (vérification stricte) alors qu'OpenSSL l'acceptait : profil corrigé, et un certificat d'un
  profil antérieur est réémis automatiquement.
- `scripts/e2e.sh` : contrat complet vérifié en HTTPS avec l'AC remise par l'opérateur, refus sans
  l'AC, client en HTTPS.
- Non qualifié : expiration réelle (90 jours), révocation de l'AC (procédure : supprimer
  `data/tls`, redémarrer, remettre la nouvelle AC à chaque station).
