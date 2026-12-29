# SPDX-License-Identifier: AGPL-3.0-or-later
# Alertes et adresses des destinataires : mot de passe de la Station, ou celui du destinataire retapé.
.PHONY: test-adresses-changees
test-adresses-changees: $(BUILD)/rtkc-station
	$(SCLSANS) python3 -I station/controle/adresses-changees.py "$<" "$(ST_RUN)"
