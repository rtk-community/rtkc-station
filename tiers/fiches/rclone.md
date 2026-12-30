<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# rclone

- Rôle : envoyer au loin les sauvegardes déjà chiffrées (`remote` de `[backup]`) et les fichiers RINEX
  terminés (`push` d'une sortie `rinex`). Rien ne part tant qu'aucun des deux n'est réglé.
- Appelé par : `c_port/station-rinex/src/st_rinex_run.c` (`st_rclone_start`), aussi pour les sauvegardes
  (`c_port/station-diag/src/st_backup.c`). Sans passer par un shell, 30 minutes au plus par envoi.
- Version : celle du paquet Debian, installé à la main (`sudo apt install rclone`). Aucune n'est imposée.
- Programme : `rclone` cherché dans le `PATH`, ou celui que désigne la variable `STATION_RCLONE`.
- Absent : la Station le dit dans l'historique et continue de diffuser. L'image de conteneur ne le
  contient pas.
- Accès au cloud : dans la configuration de rclone du compte qui lance la Station, jamais dans
  `station.toml` ni ici. Voir le [guide des sauvegardes](../../docs/guides/sauvegarde-station.md).
- Licence : MIT, « Copyright (C) 2012 by Nick Craig-Wood », lue le 29/12/2026 dans
  <https://github.com/rclone/rclone/blob/v1.60.1/COPYING>.
- Pourquoi une fiche : son dossier `tiers/rclone/`, avec une version vérifiée, vient dans un autre
  changement. L'installation par Debian continuera de marcher.
