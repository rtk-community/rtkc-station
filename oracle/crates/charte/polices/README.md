<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Police des titres de la charte

`BricolageGrotesque-variable.ttf` : fichier d'origine, **non modifié**, repris de
`docs/maquettes/station-accueil/vigie/polices/` (copie du dépôt Google Fonts du 06/12/2026,
`ofl/bricolagegrotesque/BricolageGrotesque[opsz,wdth,wght].ttf`), SHA-256
`413e7357809ddd12fd80a96a8a396de0e401638d4acd3cb3e37532f0472ac682`. Licence : SIL Open Font
License 1.1, texte complet dans `OFL-BricolageGrotesque.txt`, servi à côté de la police.

Servie à `/polices/BricolageGrotesque-variable.ttf` par le hub C (lue au démarrage à côté de
`MH_CHARTE_CSS`) et par la Station C (embarquée par `c_port/station-reseau/gen_ui.py`), gardée un an
par le navigateur. Le hub et la Station en Rust ne la servent pas : leurs pages gardent la police du
système (`font-display: swap` dans `charte.css`).

Gardée en TTF : le sous-ensemble WOFF2 demanderait fontTools, absent de la machine de travail. Une
nouvelle version prendra un autre nom de fichier (le navigateur garde celle-ci un an).
