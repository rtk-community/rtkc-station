# SPDX-License-Identifier: AGPL-3.0-or-later
# La vraie Station dans un espace réseau privé : réseau local, routeur, autre réseau, conteneurs.
.PHONY: test-gestes-proteges
test-gestes-proteges: $(BUILD)/rtkc-station
	$(SCLSANS) python3 -I station/controle/gestes-proteges.py "$<" "$(ST_RUN)"
