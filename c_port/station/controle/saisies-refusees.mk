# SPDX-License-Identifier: AGPL-3.0-or-later
# Montage, utilisateur et dossier d'enregistrement refusés.
.PHONY: test-saisies-refusees
test-saisies-refusees: $(BUILD)/rtkc-station $(BUILD)/disque_muet.so
	$(SCLSANS) python3 -I station/controle/saisies-refusees.py "$<" "$(ST_RUN)"
	$(SCLSANS) python3 -I station/controle/dossiers-rinex.py "$<" "$(ST_RUN)" "$(BUILD)/disque_muet.so"
