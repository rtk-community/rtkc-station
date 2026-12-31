# SPDX-License-Identifier: AGPL-3.0-or-later
.PHONY: station-vigie-trajet
station-controles-ui: station-vigie-trajet
station-vigie-trajet:
	node ../scripts/test-station-vigie-trajet.cjs
