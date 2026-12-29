# SPDX-License-Identifier: AGPL-3.0-or-later
# Courriel « mot de passe oublié » : le lien mène toujours à la Station.
.PHONY: test-lien-mot-de-passe
test-lien-mot-de-passe: $(BUILD)/rtkc-station
	$(SCLSANS) python3 -I station/controle/lien-mot-de-passe.py "$<" "$(ST_RUN)"
