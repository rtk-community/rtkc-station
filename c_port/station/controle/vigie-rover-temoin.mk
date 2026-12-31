# SPDX-License-Identifier: AGPL-3.0-or-later
.PHONY: station-vigie-rover-temoin
station-controles-ui: station-vigie-rover-temoin
station-vigie-rover-temoin:
	node ../scripts/test-vigie-rover-temoin.cjs
