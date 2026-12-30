<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Programmes du système (Debian)

Debian les installe et les corrige. En garder une copie ici laisserait des failles ouvertes : ils n'ont
donc pas de dossier. Leur version est celle de la machine.

| Programme | Employé pour | Par |
|---|---|---|
| journalctl | lire les journaux du service et du noyau (page Diagnostics) | la Station |
| systemctl | relancer la Station après un mot de passe remis à zéro ; installer, mettre à jour, arrêter la machine | la Station et nos scripts |
| apt-get | compter les mises à jour du système, sans rien changer ; les installer à la demande, par un service à part | la Station et nos scripts |
| bash | lancer la bonne version après une mise à jour (`station-launcher.sh`) | la Station et systemd |
| openssl | vérifier la signature d'un paquet | nos scripts |
| curl, tar, sha256sum, python3 | télécharger et contrôler un paquet | nos scripts |
| nftables | pare-feu, par l'outil `rtkc-pare-feu` du dépôt du hub (révision et empreinte écrites dans `deploy/station/install.sh`) | nos scripts |
| chrony ou systemd-timesyncd | heure de la machine ; la Station lit seulement son état | le système |
| Docker | Station en conteneur, facultatif | l'administrateur |

- Licence de systemd, dont journalctl et systemctl : LGPL-2.1-or-later pour l'essentiel, lue le
  29/12/2026 dans <https://github.com/systemd/systemd/blob/v257/LICENSES/README.md>.
- Licences des autres : non vérifié. Debian les range dans `/usr/share/doc/PAQUET/copyright`.
