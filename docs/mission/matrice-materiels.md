<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Matrice des matériels et versions à qualifier (lot ST0)

Point de départ de la qualification (lot ST2). **Aucune ligne de ce tableau n'est encore
« qualifiée »** : la qualification demande une acquisition démontrée sur le matériel annoncé,
avec ses réglages et sa procédure de récupération.

Statuts employés :

- **vu en service (relais)** : récepteur observé en service sur une station de test, la Station
  ne faisant que relayer son flux, **sans aucune commande envoyée au récepteur** ; observation
  rapportée, non rejouée dans ce lot ;
- **simulé** : prouvé ici avec un flux simulé (faux récepteur du dépôt), sans matériel ;
- **code seulement** : pris en charge dans le code (profil, décodeur), jamais essayé sur matériel ;
- **non pris en charge**.

## 1. Récepteurs

| Récepteur | Formats lus par la Station | Profil de réglage (`--print-profile`) | Firmware / version connue | Port, débit | Statut | À faire (ST2) |
| --- | --- | --- | --- | --- | --- | --- |
| Septentrio mosaic-X5 | RTCM 3 ; SBF (MeasEpoch + navigation brute) converti en MSM7 | `septentrio_mosaic` (ports `uart1`, `uart2`, `usb`, `usb2`) | 4.15.x cité par la configuration d'essai du dépôt ; utilisateur requis à partir de 4.15 (`--septentrio-login`) | série 115 200, USB, TCP | **vu en service (relais)** ; SBF simulé dans les bancs du dépôt | relever firmware exact, port, messages ; essai d'acquisition RTCM 3 et SBF ; débranchement / rebranchement ; mise à jour `.suf` « à confirmer » |
| Unicore UM980 | RTCM 3 natif seulement | `unicore_um980` | non relevé | série 115 200 | **vu en service (relais)** en RTCM 3 | relever firmware et messages activés ; dire clairement que le binaire Unicore n'est pas lu ; mise à jour `.pkg` « à confirmer sur le banc » |
| Unicore UM982 | RTCM 3 natif seulement | `unicore_um982` | non relevé | série | **code seulement** | à essayer si un équipement est disponible |
| u-blox « X20P » | RTCM 3 ; UBX (RXM-RAWX, RXM-SFRBX, NAV-PVT) converti en MSM7 | `ublox_x20p` | non relevé | série, USB | **vu en service (relais)** ; UBX simulé dans les bancs du dépôt. Ce récepteur n'émet pas d'éphémérides en RTCM : entrée `role = "ephemeris"` prévue | identifier modèle et firmware exacts ; qualifier la voie UBX et la voie RTCM |
| u-blox ZED-F9P | UBX (RXM-RAWX, RXM-SFRBX) converti ; RTCM 3 | `ublox_brut` | non relevé | série, USB | **code seulement** (doublure `--simulate-ublox` pour les essais) | premier essai sur matériel, réglages persistants, récupération (`--restore-profile`) |
| Autres récepteurs NMEA / RTCM 3 génériques | RTCM 3 | — | — | série, TCP, NTRIP, fichier | **code seulement** | statut « essai » tant qu'aucun matériel n'est passé |
| Récepteurs Unicore en binaire propriétaire | — | — | — | — | **non pris en charge** | à annoncer comme tel dans le README |

Remarque : la configuration d'essai du dépôt (`c_port/station-paquet/banc/essai-station.sh`)
reproduit la forme d'une station de test à quatre récepteurs (mosaic-X5 en SBF, X20P en UBX, deux
UM980 en RTCM 3) avec des faux récepteurs ; elle ne prouve que le traitement des formats.

## 2. Plates-formes

| Plate-forme | Paquet prévu | Statut | À faire (ST8) |
| --- | --- | --- | --- |
| x86_64 Linux (Ubuntu 24.04), systemd | statique (musl) par `construire.sh` | construit et lancé ici **depuis les sources** (gcc-14, liaison dynamique), en conteneur, sans systemd | construire le paquet statique, l'installer sur machine neuve |
| Raspberry Pi 64 bits (aarch64) | statique (musl) | **annoncé seulement** (aucun paquet publié) | construire, publier, installer, mesurer (profils S1 à S3) |
| Raspberry Pi 32 bits (armv7) | statique (musl) | **annoncé seulement** | idem |
| Conteneur | image prévue | **annoncé seulement** (Dockerfile absent du dépôt) | décider si l'image est maintenue |

## 3. Versions de logiciel à figer pour la qualification

| Élément | Version de ce lot | Source |
| --- | --- | --- |
| Station | `main` `6d357ee` ; numéro de paquet `1.0.0` ; programme construit par `make` : `0.1.0` | `c_port/station/VERSION`, `/api/status` |
| Socle GNSS et contrat | empreintes de `EXPORT` | contrôle `socle` de la CI |
| Compilateurs | gcc-14 14.2.0, clang-18 18.1.3 | `reproduire.md` |
| Bibliothèques | libevent 2.1.12, OpenSSL 3.0.13, jansson 2.14, zlib 1.3 | `reproduire.md` |
| Référence Rust (preuves seulement) | Rust 1.100.1 | `rust-toolchain.toml` |
