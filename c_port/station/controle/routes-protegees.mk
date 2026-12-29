# SPDX-License-Identifier: AGPL-3.0-or-later
# Mot de passe choisi : toutes les routes qui écrivent demandent une session.
.PHONY: test-routes-protegees
test-routes-protegees: $(BUILD)/rtkc-station
	$(SCLSANS) python3 -I station/controle/routes-protegees.py "$<" "$(ST_RUN)"
