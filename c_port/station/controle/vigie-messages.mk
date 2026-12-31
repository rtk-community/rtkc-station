# SPDX-License-Identifier: AGPL-3.0-or-later
.PHONY: station-vigie-messages
station-controles-ui: station-vigie-messages
station-vigie-messages:
	node ../scripts/test-station-vigie-messages.cjs
