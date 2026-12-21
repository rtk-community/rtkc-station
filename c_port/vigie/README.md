<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Interface Vigie : pièces communes au hub C et à la Station C

Décisions du propriétaire du 15/12/2026 : l'interface « Vigie » des maquettes est celle des
programmes C23, et tout doit correspondre aux maquettes et fonctionner comme elles (feuilles de
style, HTML5, polices, thèmes). Inventaire et ordre des pages : `docs/maquettes/INVENTAIRE-VIGIE.md`.

| Fichier | Rôle |
| --- | --- |
| `polices/` | les cinq polices des maquettes et leurs licences, octet pour octet (`polices/README.md`) |
| `vigie_fichiers.h` | type d'une entrée de la table des fichiers intégrés, et recherche par nom exact |
| `embarquer.c` | outil de construction en C23 : écrit la table (un tableau d'octets par fichier) que le programme intègre, sans `#embed` (refusé par clang-18) ; rien n'est lu sur le disque à l'exécution |

Le hub C s'en sert dans `c/rtkc-hub/vigie.mk` : feuille de style `c/rtkc-hub/vigie/hub.css`
(celle des maquettes, seules les adresses des polices changent), script `vigie/affichage.js` (menu
« Affichage » des maquettes), polices ; le tout servi à `/vigie/…` par `src/routes_vigie.c`.
La Station C s'en servira de la même façon (`c_port/station-reseau/`), avec `vigie.css`.
