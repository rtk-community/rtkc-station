# SPDX-License-Identifier: AGPL-3.0-or-later
# Disponibilité (envoi vers les casters, bilan des coupures) et Liaisons (rover de contrôle).
.PHONY: station-vigie-continuite
station-controles-ui: station-vigie-continuite
station-vigie-continuite:
	node ../scripts/test-station-vigie-continuite.cjs
	node ../scripts/test-station-vigie-bilan-coupures.cjs
