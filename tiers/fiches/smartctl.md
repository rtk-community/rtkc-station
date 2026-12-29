<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# smartctl (smartmontools)

- Rôle : lire l'état de santé d'un disque, en lecture seule. Les cartes SD et eMMC sont ignorées.
- Appelé par : `c_port/station-diag/src/st_storage.c`, à l'adresse fixe `/usr/sbin/smartctl`, 2 secondes
  au plus par disque.
- Version : celle du paquet Debian `smartmontools`. Aucun de nos scripts ne l'installe, et il n'est pas
  dans nos images.
- Absent : la page dit que l'état du disque n'est pas disponible.
- Non vérifié : si le compte `rtkc`, sans droit d'administrateur, suffit pour lire un vrai disque.
- Licence : GPL-2.0-or-later, lue le 29/12/2026 dans l'en-tête de
  <https://github.com/smartmontools/smartmontools/blob/RELEASE_7_4/smartmontools/smartctl.cpp> et le
  fichier `COPYING` à côté. Programme séparé, jamais lié au nôtre.
- Pourquoi pas de dossier : paquet du système, corrigé par Debian.
