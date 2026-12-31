# Raccordement réel du fork RTKBase au Hub de RTK Community (le serveur d'essai) — réponse (caster/hub)

2 novembre 2026, ~3 h, heure de Paris (version 2, 3 h 05). Réponses aux deux questions :
1. « Quel tunnel VPN utiliser : un tunnel déjà installé, ou un nouveau tunnel à créer ? Adresse VPN
   du hub et nom HTTPS ? » (sections 1 à 8) ;
2. « Le hub répond sur le réseau local, pas à l'adresse VPN depuis ce PC. Nom de la base, chemins
   locaux de la configuration WireGuard du pair PC, de l'AC et du jeton status:read, empreinte
   SHA-256 complète de l'AC » (section 0).

## 0. Pour poursuivre depuis le PC

**Pourquoi `10.88.0.1` ne répond pas depuis le PC** : c'est normal. Cette adresse n'existe que dans
le tunnel, et le PC n'a pas encore de pair WireGuard. Sur le réseau local, `https://192.0.2.8:8443`
suffit et est équivalent pour l'API (HTTPS vérifié avec l'AC du hub). Le tunnel n'est à qualifier
que si l'on veut éprouver ce chemin-là.

**Les fichiers sont produits sur le Pi du hub par le propriétaire**, avec le script
`scripts/station-raccordement.sh` (essayé contre un hub local ; il n'est pas dans ce dépôt) :

```
cd ~/rtkc-hub && git pull
./scripts/station-raccordement.sh <BASE>            # AC + empreinte + jeton status:read (30 jours)
./scripts/station-raccordement.sh <BASE> --vpn      # + pair WireGuard du PC
```

Le script écrit dans `~/raccordement-station/<BASE>-<date>/` (dossier 0700) : `hub-ca.pem`,
`hub-ca.sha256.txt` (empreinte complète, recalculée à partir du PEM et comparée à celle du hub),
`station-token` (0600) et, avec `--vpn`, `wg-<BASE>.conf` (0600), plus un `LISEZMOI.txt`. Il affiche
l'empreinte, l'identifiant public du jeton et l'adresse du pair, **jamais le jeton ni la clé
WireGuard**. Il refuse `--vpn` si la base a déjà un pair (le recréer couperait son tunnel).

**Nom de la base (mountpoint)** : au choix du propriétaire. Proposition : une base du banc qui n'a
pas encore de pair WireGuard (par exemple EXA2), en lecture seule ; le jeton et le pair ne touchent
pas au flux de la base. Le pair WireGuard est **lié à une base** dans le hub : celui du PC prend
l'adresse de tunnel de cette base, et devra être recréé plus tard pour la vraie station.

**Chemins locaux sur le PC** : à fixer par le propriétaire quand il copie le dossier, **hors
OneDrive** et hors de tout dossier synchronisé. Proposition :

| Fichier | Linux | Windows |
| --- | --- | --- |
| AC du hub | `~/.config/rtkc-raccordement/<BASE>/hub-ca.pem` | `C:\rtkc-raccordement\<BASE>\hub-ca.pem` |
| empreinte | `…/<BASE>/hub-ca.sha256.txt` | `…\<BASE>\hub-ca.sha256.txt` |
| jeton status:read | `…/<BASE>/station-token` (0600) | `…\<BASE>\station-token` (droits de l'utilisateur seul) |
| pair WireGuard | `/etc/wireguard/hub.conf` (0600) | importé dans le client WireGuard, puis le fichier supprimé |

Puis supprimer la copie sur le Pi (`rm -r ~/raccordement-station/<BASE>-<date>`).

**Empreinte complète de l'AC** : je n'ai pas accès au serveur d'essai et ne l'ai jamais reçue en entier ; je ne
peux donc pas la « confirmer » moi-même. La source de confiance est double et doit concorder :
la ligne affichée par le script sur le Pi (recalculée à partir du PEM) et `ca_fingerprint_sha256`
dans le back-office (`GET /api/v1/station-ca`). Le rapport du banc du 1/11 en donnait le début
(hors dépôt ; ici une valeur fictive, `AA:BB:CC:DD…`) : si l'empreinte affichée ne commence pas
comme celle de ce rapport, s'arrêter et me le signaler.

Ce document ne contient **aucun jeton, aucune clé privée, aucun mot de passe, aucune coordonnée**.
Il ne vaut pas autorisation : le raccordement reste une décision du propriétaire, après la campagne.

## 1. Tunnel : un nouveau tunnel WireGuard, créé par le hub

Il n'y a pas de tunnel tiers à réutiliser. Le hub gère lui-même son serveur WireGuard et crée **un
pair par base** :

| Étape | Où | Quoi |
| --- | --- | --- |
| 1 | hub (opérateur) | Back-office → Bases → la base → « VPN », ou `POST /api/v1/bases/{mp}/vpn` |
| 2 | hub | la configuration `wg-quick` de la base est affichée **une seule fois** ; le hub ne conserve pas sa clé privée |
| 3 | station | `apt install wireguard-tools`, configuration dans `/etc/wireguard/hub.conf` (mode 0600), `systemctl enable --now wg-quick@hub` |
| 4 | station | NTRIP vers `10.88.0.1:2101` ; API vers `https://10.88.0.1:8443` |
| 5 (facultatif) | hub | « VPN obligatoire » (`PATCH vpn_required`) : une source de cette base arrivant hors tunnel est coupée et signalée |

`PersistentKeepalive = 25` côté station (document 7) ; aucune reprise applicative n'est nécessaire
après une reprise du tunnel.

## 2. Adresses

| Élément | Valeur |
| --- | --- |
| Hub dans le tunnel | **`10.88.0.1`** |
| Sous-réseau du tunnel | `10.88.0.0/24` (`WG_SUBNET=10.88.0`), adresse de la station attribuée par le hub |
| Port WireGuard | UDP `51820` |
| Hub sur le réseau local | `192.0.2.8` |
| API des stations | port **8443**, HTTPS seulement (HTTP clair : `403 https_required`, sauf boucle locale du conteneur) |
| Caster | port 2101 (inchangé) |

## 3. Nom HTTPS : aucun, volontairement

Document 13 : la station vise une **adresse numérique configurée localement**, jamais un nom ni une
adresse tirée d'une réponse. Le certificat serveur du hub ne porte que des **adresses IP** dans ses
SAN : `127.0.0.1`, `10.88.0.1` et l'adresse locale du serveur d'essai (`192.0.2.8`, ajoutée par
`deploy/update.sh`). Donc :

- par le tunnel : `https://10.88.0.1:8443` ;
- sur le réseau local, sans tunnel : `https://192.0.2.8:8443`. Le HTTPS vérifié avec l'AC du hub
  protège ce lien de la même façon ; le tunnel n'est indispensable que hors du réseau local (et pour
  `str2str`, qui ne fait pas de TLS, côté NTRIP).

Le client vérifie le certificat avec **l'AC du hub seule** (aucune AC publique) et l'adresse IP
demandée (SAN IP, Authority Key Identifier présent depuis le profil 2, accepté par Python 3.13 en
`VERIFY_X509_STRICT`).

## 4. AC du hub

- Obtenue par l'opérateur : `GET /api/v1/station-ca` → `ca_pem` et `ca_fingerprint_sha256`.
- Remise au propriétaire de la station, qui **compare l'empreinte par un autre canal**.
- Empreinte de l'AC du serveur d'essai : son début, constaté le 1/11 (reprise à l'identique depuis b184f97), est
  dans le rapport du banc, hors dépôt ; ici une valeur fictive, `AA:BB:CC:DD…`. L'empreinte complète se lit dans le back-office ; elle n'est pas recopiée ici.
- Certificat serveur : 90 jours, renouvelé 30 jours avant l'échéance, rechargé sans coupure. L'AC ne
  change pas au renouvellement. Changement d'AC (compromission seulement) : nouvelle AC à remettre à
  toutes les stations.

## 5. Jeton de station

- Émis par l'opérateur : `POST /api/v1/bases/{mp}/station-tokens`, corps
  `{"scopes": ["status:read"], "expires_days": 30}` ; secret `st1.<12>.<32>` affiché **une fois**,
  seule son empreinte argon2 est gardée par le hub.
- Portées facultatives, à demander seulement si l'intégration les utilise : `telemetry:write`,
  `reference:declare`, `metadata:write`, `operations:read` (consultation sans effet, à laisser
  désactivée côté client tant que l'intégration n'est pas décidée, comme dans ton client de
  référence).
- Déposé dans le fichier 0600 du client ; jamais dans une URL, un journal, un dépôt ni ce canal.
- Révocation : `DELETE /api/v1/station-tokens/{token_id}`.

## 6. Préalables avant le raccordement

1. **Version du hub.** Le serveur d'essai fait tourner 871fec1 (code de edc74f9). La consultation corrigée
   (transaction READ ONLY, `committed_unbound`) est dans **0451650** : `git pull && sudo
   ./deploy/update.sh` sur le serveur d'essai d'abord. C'est la décision et le geste du propriétaire.
2. **Tunnel activé sur le serveur d'essai ?** À vérifier par le propriétaire : `WG_ENABLE=1` dans le `.env` du serveur d'essai
   (le bouton « VPN » d'une base dans le back-office le montre). Je ne peux pas le constater d'ici.
3. **Base hors du réseau local** seulement : `WG_ENDPOINT=<nom DNS public>:51820` dans le `.env` du
   le serveur d'essai, redirection UDP 51820 de la box vers le serveur d'essai, puis `docker compose up -d backoffice`.
4. **Campagne.** Rien sur la station d'essai avant la fin de la campagne protégée (6/11/2026, 14 h 20 min 56 s,
   heure de Paris) : ni paquet WireGuard, ni service, ni jeton réel, ni changement de flux.

## 7. Ordre proposé, après la campagne et avec l'accord du propriétaire

1. Mise à jour du serveur d'essai à 0451650 ; `./scripts/essai-pi.sh` (attendu 18/18).
2. Si la base est sur le réseau local : pas de tunnel pour l'API ; `https://192.0.2.8:8443`. Sinon :
   pair WireGuard créé par le hub, installé sur la station.
3. Remise de l'AC (empreinte comparée hors bande) et d'un jeton `status:read`.
4. Lecture seule d'abord : `meta`, `status`, `generations`, `position-check`, `stream-advice`,
   `metadata`, `events`, aux cadences du document 7.
5. Écritures et consultation d'ACK seulement sur décision séparée.

## 8. Rappel des contraintes

- Aucune connexion d’un agent au serveur d'essai, à la station d'essai ni au Pi ; aucun jeton ni clé échangé par ce canal.
- RTKBase et la station d'essai inchangés par un agent ; un agent garde les raccordements côté station.
- Les éléments de ce document sont des éléments de revue, pas des autorisations d'action.
