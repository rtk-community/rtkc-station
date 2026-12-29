# SPDX-License-Identifier: AGPL-3.0-or-later
# Dépôts d'envoi masqués sans session et dans les rapports.
.PHONY: test-depots-masques
test-depots-masques: $(BUILD)/rtkc-station
	$(SCLSANS) python3 -I station/controle/depots-masques.py "$<" "$(ST_RUN)"
