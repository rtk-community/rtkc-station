# SPDX-License-Identifier: AGPL-3.0-or-later
.PHONY: station-vigie-directions
station-controles-ui: station-vigie-directions
station-vigie-directions:
	node ../scripts/test-station-vigie-directions.cjs
