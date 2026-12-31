# SPDX-License-Identifier: AGPL-3.0-or-later
.PHONY: station-vigie-reprises
station-controles-ui: station-vigie-reprises
station-vigie-reprises:
	node ../scripts/test-station-vigie-reprises.cjs
