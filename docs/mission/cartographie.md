<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Cartographie de la Station (lot ST0)

Révision examinée : `main` à `6d357eec0853bfa2176f1065b59f427323d912d6` (« première version
publique de la Station »), seul commit de `main` au 21/12/2026. C'est aussi la révision de
l'audit initial : **aucun changement n'est intervenu sur `main` depuis l'audit**. Une seule
branche de travail est ouverte en plus des mises à jour automatiques de dépendances :
`rendu-partiel` (PR #5, rafraîchissement partiel de la page Accueil, non fusionnée).

> **Mise à jour.** Depuis cet examen, `main` a reçu deux changements : le rafraîchissement partiel
> de la page Accueil (PR #5) et la mise à jour du README (PR #6). Les constats A1 (README) et A9
> (rafraîchissement) sont donc à revoir sur la révision actuelle ; les autres ne touchent pas ces
> fichiers.

Niveaux de preuve utilisés dans tout le dossier :

- **prouvé par essai** : observé en lançant le programme ou un essai du dépôt, dans ce conteneur,
  avec des faux récepteurs et des faux casters sur 127.0.0.1 (jamais du matériel réel) ;
- **lu dans le code** : constaté dans les sources de la révision ci-dessus, sans essai ;
- **annoncé seulement** : écrit dans un document, sans preuve trouvée dans le code ni par essai.

## 1. Ce qui est livré

| Élément | Où | Niveau |
| --- | --- | --- |
| Programme `rtkc-station` (C23, un seul exécutable, boucle d'événements libevent, un seul fil d'exécution observé) | `c_port/station-reseau/bin/rtkc_station.c` + bibliothèques `c_port/station*/` | prouvé par essai (construit, lancé) |
| `rtkc-station-master` : **copie octet pour octet** de `rtkc-station` (compatibilité) | règle `$(SRBINM)` de `c_port/station-reseau/reseau.mk` | prouvé par essai (`cmp` identique) |
| Socle GNSS partagé (codec RTCM, moteur : UBX, SBF, MSM7, RINEX, simulateur) — copie du dépôt du hub, contrôlée par empreintes | `c_port/src`, `c_port/engine/src`, `c_port/include/{gnss_codec,gnss_engine,…}`, fichier `EXPORT` | lu dans le code ; contrôle `socle` de la CI |
| Station Rust de référence (oracle des preuves de parité, **jamais livrée**) | `oracle/`, `c_port/oracle-station*/` | lu dans le code |
| Interface web « Vigie » (HTML/JS/CSS intégrés au programme, rien lu sur disque) | `c_port/station-reseau/vigie/`, `c_port/vigie/` | prouvé par essai (pages servies ; Accueil, État › Liaisons et Flux ouvertes dans Chrome) ; essais Vigie du dépôt (`essai-vigie-*`) non relancés |
| Installation systemd, lanceur A/B, service d'appairage | `deploy/station/install.sh`, `station-launcher.sh`, `rtkc-station.service`, `rtkc-station-enrollment.service` | lu dans le code ; essais `deploy/station/test-*.py` du dépôt |
| Paquet statique `aarch64`, `armv7`, `x86_64` | `c_port/station-paquet/construire.sh` | annoncé seulement (non construit ici ; **aucune publication** : 0 Release, 0 étiquette sur le dépôt) |
| Image de conteneur | `deploy/station/conteneur/` | annoncé seulement : le lanceur cite `deploy/docker/station.Dockerfile`, **absent** du dépôt |

Numéro de version : `c_port/station/VERSION` vaut `1.0.0` ; un programme construit par `make`
annonce `0.1.0` (numéro de la Station Rust de référence, choisi exprès pour les preuves de
parité) ; seul `construire.sh` donne `1.0.0`. **Prouvé par essai** (`/api/status` → `"version":
"0.1.0"`). Les outils cités pour relever ce numéro (`tools/paquet/nouvelle-version.sh`,
`tools/paquet/versions.py`) ne sont pas dans ce dépôt.

## 2. Service et fichiers

| Chemin | Rôle |
| --- | --- |
| `/usr/local/bin/rtkc-station` | programme installé (statique) |
| `/usr/local/libexec/rtkc/station-launcher.sh` | lanceur : choisit `bin/current` (mise à jour A/B) ou le programme installé ; retour à `bin/previous` si une mise à jour n'est pas confirmée (3 démarrages ou 900 s) |
| `/etc/rtkc-station/station.toml` (+ `secrets/`, 0600) | configuration ; mots de passe dans des fichiers à part |
| `/var/lib/rtkc-station/` | état : `bin/{current,previous,pending.json,rollback.json}`, enregistrements RINEX/RTCM, `etat-programme.json`, `diag-demarrages.json`, `mode-transition/` |
| Service `rtkc-station` | `Type=simple`, compte `rtkc`, `WatchdogSec=120` (le programme notifie systemd), durci (`ProtectSystem=strict`, `NoNewPrivileges`…), attente de l'heure (`--attendre-heure 90`) avant le lancement |
| `rtkc-station-power` (`.path` + `.service`), `rtkc-station-os` | écrits par `install.sh` : exécutent, hors du compte de la Station, les demandes de redémarrage, d'extinction et de mise à jour du système faites depuis la page |
| `rtkc-station-enrollment` | appairage initial hors service (`--enroll-invitation`) |

## 3. Carte des flux

```
                 ┌──────────────────────────── processus rtkc-station (un fil, libevent) ─────────────────────────────┐
 Récepteur(s)    │  Entrées            Tramage / conversion        Choix de l'entrée     Traitement          Diffusion │   Sorties
 série, USB ───► │  serial, tcp,  ──►  RTCM 3 (CRC-24Q)       ──►  principal / secours ─► filtre drop/keep ─► file par │ ─► NTRIP 1/2 (TLS possible) vers 1..n casters
 TCP, NTRIP,     │  file, ntrip,       UBX → MSM7 + éph.           (failover_after_s,   réécriture 1005/  abonné     │ ─► caster NTRIP local (rovers du site)
 fichier         │  chain,             SBF → MSM7 + éph.           id station + 1)      1033, id station, (2 048     │ ─► serveur TCP
                 │  role ephemeris     OSNMA (lecture)                                  injection 1005/   trames,    │ ─► port série
                 │                                                                      1033/1230         les plus   │ ─► fichiers RTCM, RINEX 3.04/3.05/4.02
                 │                                                                                        vieilles   │    (rotation, gzip, Hatanaka, envoi rclone)
                 │                                                                                        écartées)  │
                 │  Contrôle croisé de récepteurs d'un même groupe d'antenne ; pilier (stabilité de la position)    │
                 │  API HTTP + Vigie (:8080) ; surveillance, agents, alertes (ntfy, webhook, Telegram, courriel) ;   │
                 │  SNMP en lecture ; sauvegarde chiffrée (age, rclone) ; liaison hub (appairage, état, rapports,    │
                 │  mises à jour signées, conseils de flux, contrôle de position)                                   │
                 └──────────────────────────────────────────────────────────────────────────────────────────────────┘
```

Chemin d'une trame (lu dans le code, puis prouvé par essai pour RTCM 3 → NTRIP 1 et 2, serveur
TCP) :

1. **Entrée** (`station-chaines/src/st_chaines.c`, `in_*`) : série (termios brut), TCP, fichier,
   NTRIP (client), `chain` (entrée de secours prise sur une autre chaîne), rôle `ephemeris`
   (éphémérides d'un flux réseau mêlées sans remplacer le récepteur). Délai d'inactivité 30 s.
2. **Tramage et conversion** (`st_sink.c`) : trames RTCM 3 gardées telles quelles ; UBX
   (RXM-RAWX, RXM-SFRBX) et SBF (MeasEpoch, navigation) convertis en MSM7 et éphémérides RTCM
   **seulement si le récepteur n'envoie pas lui-même d'observations RTCM** depuis 5 s
   (éphémérides : 120 s). Aucun décodeur du format binaire propriétaire Unicore.
3. **Choix de l'entrée et complément** (`st_route.c`) : entrée principale, secours après
   `failover_after_s` sans observations, identifiant de station + 1 pendant le secours. Le complément de
   constellations vient d'un récepteur de la même antenne ; il s'arrête tant que la chaîne diffuse le
   secours d'une autre antenne (groupe d'antenne différent ou absent) ou une seconde entrée directe
   (`[[pipeline.input]]` sans antenne déclarée), et reprend au retour. Un secours direct garde la position
   déclarée de la chaîne : une base distante se met en secours par sa propre chaîne (`kind = "chain"`).
4. **Traitement** (`station-reseau/src/st_pipeline.c`) : filtre de la chaîne ; réécriture de la
   1005/1006 avec la position déclarée, de la 1033 avec le matériel déclaré, de l'identifiant de
   station ; injection d'une 1005/1033/1230 si le récepteur n'en envoie pas.
5. **Diffusion** (`st_chaines.c`, `bcast_*`) : chaque sortie (et chaque client local) a sa propre
   file de 2 048 trames ; si elle est pleine, la plus vieille trame est écartée et comptée
   (`lagged_frames`). Chaque sortie écrit **une trame à la fois** et attend que la précédente soit
   passée au système ; écriture bloquée 15 s → coupure ; rien à envoyer pendant 30 s → coupure.
   Sortie série : une trame qui a attendu plus que l'âge maximal (`age_max_s`, 10 s d'origine) est
   écartée et comptée ; le port reste ouvert et une trame commencée est toujours finie. Ce que le
   port a déjà pris s'ajoute à cet âge. Port en erreur : les trames en attente sont comptées
   (`lagged_frames`).
6. **Sortie NTRIP** : filtre propre à la destination (`drop_types`, `keep_types`), antenne nulle
   possible, reconnexion avec attente croissante et gigue aléatoire (`st_backoff.c`), état
   `connecting / connected / retry / auth_refused / not_found / conflict`.

## 4. Interfaces

### 4.1 API HTTP de la Station (servie sur `[api] listen`, défaut `0.0.0.0:8080`)

114 routes relevées dans `c_port/station-*/src` (table principale : `station-reseau/src/st_api.c`,
lignes 2880–2990 environ). Familles :

| Famille | Routes (exemples) |
| --- | --- |
| État | `/api/status`, `/api/position`, `/api/flux/*` (compteurs, constellations, coupures, disponibilité, ciel, historique), `/api/journal/etats`, `/api/monitor`, `/api/agents`, `/api/pilier` |
| Vigie | `/api/vigie`, `/api/vigie/{24h,access,references,reglages,rovers,settings,…}` |
| Réglages | `/api/settings`, `/api/settings/apply`, `/api/settings/copy-diff`, `/api/vigie/settings/{export,import,apply}`, `/api/config` |
| Mise en route | `/api/setup/{detect,ports,survey,save,test-caster}`, `/api/login` (mot de passe d’origine `admin`, réseau local seulement), `/api/setup/receiver/{preview,apply,restore}` |
| Récepteur (envoi de commandes, sur action explicite) | `/api/setup/receiver/apply`, `/api/maintenance/firmware`, `/api/receiver/webui/*` |
| Enregistrements | `/api/records`, `/api/records/{file,check,delete,purge,push,push/retry}` |
| Sauvegarde | `/api/backup`, `/api/backup/now`, `/api/vigie/sauvegarde` (copie locale de la configuration, liste, téléchargement) |
| Système | `/api/system`, `/api/system/{logs,os,power,restart,storage}`, `/api/update`, `/api/update/upload`, `/api/maintenance/*` |
| Connexion | `/api/login`, `/api/login/{setup,forgot,reset}`, `/api/logout` |
| Hub, appairage | `/api/pairing/*`, `/api/hub/{exchanges,history}`, `/api/vigie/hub/*`, `/api/correction/apply`, `/api/advice/apply` |
| Divers | `/api/notify/test`, `/api/osnma`, `/api/antennes/*`, `/api/diagnostics/*` |

Une interface en lecture seule SNMP (v1/v2c) est disponible en option (`[snmp]`).

### 4.2 Appels de la Station vers le hub

Routes `/api/v1/station/{status,telemetry,metadata,generations,position-check,stream-advice,
survey-request,update,receiver-update,fleet-context}`, `/api/v1/{meta,reports,station-ca}`,
décrites par le contrat `docs/contrat-api/` (23 documents, `openapi-station-v1.yaml`). Le contrat
est une copie du dépôt du hub, contrôlée par empreintes dans la CI.

### 4.3 Ligne de commande

`rtkc-station --help` : `--check`, `--add-receiver`, profils de récepteurs
(`--print-profile`, `--apply-profile`, `--diff-profile`, `--restore-profile` pour
`ublox_x20p`, `ublox_brut`, `unicore_um980`, `unicore_um982`, `septentrio_mosaic`), mise à jour du
firmware (`--upgrade-firmware`, Septentrio `.suf`, Unicore `.pkg`), doublures de récepteurs pour
les essais (`--simulate-ublox`, `--simulate-septentrio`, `--simulate-unicore`), reprise RTKBase
(`--import-rtkbase`), mot de passe (`--reset-password`), sauvegarde (`--backup-now`,
`--backup-keygen`, `--list-backup`, `--restore-backup`), appairage (`--enroll-invitation`).

## 5. Formats

| Format | Entrée | Sortie | Niveau |
| --- | --- | --- | --- |
| RTCM 3 (toutes trames à CRC juste) | oui, passées telles quelles (sauf réécritures du § 3) | NTRIP, TCP, série, fichiers | prouvé par essai (MSM7 1077/1097, éph. 1019/1046, 1005 et 1033 injectées) |
| UBX (u-blox : RXM-RAWX, RXM-SFRBX, NAV-PVT) | converti en MSM7 + éphémérides | — | lu dans le code ; parité contre l'oracle (`make test`) |
| SBF (Septentrio : MeasEpoch, navigation brute) | converti en MSM7 + éphémérides | — | lu dans le code ; parité contre l'oracle |
| Binaire propriétaire Unicore | **non pris en charge** | — | lu dans le code (aucun décodeur) |
| NMEA GGA | lu (position du récepteur, GGA des rovers du caster local) | — | lu dans le code |
| RINEX 3.04, 3.05, 4.02 (gzip, Hatanaka) | — | oui | lu dans le code ; parité `make test` |
| NTRIP 1 (`SOURCE`) et NTRIP 2 (`POST`), TLS | client NTRIP en entrée | sources vers casters ; caster local | prouvé par essai pour NTRIP 1 et 2 sans TLS |

## 6. Configuration

`station.toml` (exemple commenté : `deploy/station/station.example.toml`) : `[station]`, `[api]`,
`[[pipeline]]` (une chaîne par récepteur) avec `[[pipeline.input]]` (`serial`, `tcp`, `file`,
`ntrip`, `chain`), `[pipeline.station]` (identifiant, `llh` ou `ecef`, hauteur, antenne, récepteur,
groupe d'antenne, biais GLONASS), `[pipeline.filter]`, `[[pipeline.output]]` (`ntrip`,
`ntrip_caster`, `serial`, `tcp_server`, `file`, `rinex`), `[notify]`, `[backup]`, `[snmp]`.

**Station unique** (prouvé par essai) : `--check` accepte quatre chaînes de quatre destinations
NTRIP chacune avec une ancienne clé `mode = "simple"`, qui est ignorée ; `rtkc-station` et
`rtkc-station-master` donnent le même résultat.

## 7. Mises à jour et dépendances

- **Mise à jour** : proposée par le hub ou déposée dans la page (`/api/update/upload`) ;
  signature exigée ; installation à côté (`bin/current` / `bin/previous`) ; confirmation après
  redémarrage si la base diffuse comme avant (`st_diffusion.c`), sinon retour arrière par le lanceur (lu dans le code ; essais
  `deploy/station/test-*.py` et bancs `station-majour/banc/` du dépôt).
- **Installation** : `install.sh` télécharge un paquet depuis les « Releases » du dépôt et vérifie
  son SHA-256. **Aucune Release n'existe** : l'installation en ligne échoue aujourd'hui ; seules
  `--binary` ou `--from-source` fonctionnent. `install.sh` télécharge aussi l'outil de pare-feu
  depuis la branche `main` du dépôt du hub, **sans version ni empreinte fixée** (lu dans le code,
  ligne 1038).
- **Bibliothèques** : libevent 2.1, OpenSSL 3, jansson, zlib ; musl en statique pour le paquet.
- **Construction et preuves** : gcc-14, clang-18, valgrind, Python 3 (`python3-cryptography`),
  Rust 1.100.1 (référence et oracles seulement), libfaketime (banc des chaînes sous valgrind).

## 8. Documents et sources : écarts

| Document | Ce qu'il dit | Ce que montrent les sources |
| --- | --- | --- |
| `README.md` (FR et EN), `CHANGELOG.md` | « Deux éditions : Station (mode simple) et Master (mode pro) », deux programmes | un seul programme, toutes les fonctions d'origine ; `rtkc-station-master` est une copie |
| `docs/guides/fonction-station-simple-pro.md`, `docs/exploitation/station-unique.md` | un programme, mais deux **modes** (simple, pro) avec limites | aucune limite de mode : la clé `mode` est ignorée (`station.example.toml`, `st_mode.c`) |
| `deploy/station/install.sh` | demande l'édition (1 Station / 2 Master), option `--edition` | sans effet sur les fonctions (même programme) |
| `INSTALL.md` | « le script du dépôt vise encore une ancienne adresse » | `install.sh` vise déjà les Releases de ce dépôt (qui n'existent pas) |
| `docs/station/INSTALLATION.md` § 3 | une seule Station, tout d'origine, clé `mode` ignorée | **conforme** aux sources (seul document à jour sur ce point) |
| `station.example.toml` | « la station n'envoie aucune commande au récepteur » | vrai en service ; faux sur action explicite (profils, firmware, page de mise en route) |
| Plusieurs fiches | citent `crates/station-core/…`, `docs/manuel/…`, `docs/migration-c/…`, `deploy/docker/station.Dockerfile`, `tools/paquet/…` | absents de ce dépôt (restés dans le dépôt d'origine) |

## 9. Chantiers prioritaires : chemin d'exécution et méthode de vérification

| Chantier | Chemin d'exécution | Vérification disponible ou à créer |
| --- | --- | --- |
| Isolement et fraîcheur des sorties (STA02, STA03, R04, R05) | `st_chaines.c` : `bcast_send`, `src_pump`, `cl_pump`, `ser_pump` | `parcours_minimal.py --scenario lent` (ce lot) |
| Reprise d'entrée et secours (STA04, R02, R06) | `st_chaines.c` `in_*`, `st_route.c` | à créer : relais qui coupe et rétablit le flux ; banc `station-chaines/banc/chaines.py` existant |
| États datés (STA06) | `/api/status`, `st_etats.c`, Vigie | à créer : jeux d'état « absent / périmé / partiel » (les jeux `vigie_jeux_*` existent) |
| Métadonnées 1005/1033/RINEX (STA05, R08) | `st_pipeline.c`, `station-rinex/` | parité `make test` ; comparaison indépendante à créer |
| Sauvegarde et restauration (STA08, R10) | `st_backup.c`, `/api/vigie/sauvegarde`, `--restore-backup` | bancs `station-diag/banc/` ; essai sur machine neuve à créer |
| Mises à jour et retour arrière (STA09, R12) | `station-launcher.sh`, `station-majour/` | `deploy/station/test-*.py`, `station-majour/banc/` |
| Hub (STA10, STA11, R13–R15) | `st_hub.c`, `st_hub_run.c` | `station-reseau/banc/hub.py` (faux hub) ; budget d'appels à mesurer |
| Installation et publication (ST8) | `install.sh`, `construire.sh` | aucune Release : à publier, puis essai d'installation neuve |
