# SPDX-License-Identifier: AGPL-3.0-or-later
.PHONY: station-vigie-depannage
station-controles-ui: station-vigie-depannage
station-vigie-depannage:
	node ../scripts/test-station-vigie-depannage.cjs
