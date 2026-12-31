# SPDX-License-Identifier: AGPL-3.0-or-later
.PHONY: station-vigie-ecritures
station-controles-ui: station-vigie-ecritures
station-vigie-ecritures:
	node ../scripts/test-station-vigie-ecritures.cjs
