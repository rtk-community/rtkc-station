# SPDX-License-Identifier: AGPL-3.0-or-later
# Premier mot de passe d'une Station qui a déjà des secrets.
.PHONY: test-premier-mot-de-passe
test-premier-mot-de-passe: $(BUILD)/rtkc-station
	$(SCLSANS) python3 -I station/controle/premier-mot-de-passe.py "$<" "$(ST_RUN)"
