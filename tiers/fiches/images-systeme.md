<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Images du système

- Rôle : carte microSD prête à l'emploi (Raspberry Pi, Orange Pi Zero 3), Station en conteneur, et
  racine Alpine qui sert à construire le programme.
- Rien de ces systèmes n'est dans le dépôt : tout est téléchargé à la construction.

| Logiciel | Version écrite dans |
|---|---|
| Debian 13 | `deploy/station/image/commun.sh` ; versions exactes dans `/etc/rtkc-image` de l'image |
| Noyau et démarrage du Raspberry Pi | `deploy/station/image/amorcage/raspberry-pi.sh` |
| U-Boot et Trusted Firmware-A | `deploy/station/image/amorcage/orange-pi-zero3.sh`, à un commit exact |
| Alpine 3.22 | `c_port/station-paquet/construire.sh`, avec son empreinte |

- Licences et conditions de redistribution : [`THIRD_PARTY.md`](../../THIRD_PARTY.md), § 1 et 5. Elles
  n'ont pas été relues pour cette fiche.
- Pourquoi pas de dossier : la recette de chaque image a déjà le sien.
