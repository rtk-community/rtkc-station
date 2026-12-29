# SPDX-License-Identifier: AGPL-3.0-or-later
# Mise à jour d'une Station : la règle du mot de passe en local reste celle d'avant.
.PHONY: test-protection-conservee
test-protection-conservee: $(BUILD)/rtkc-station
	$(SCLSANS) python3 -I station/controle/protection-conservee.py "$<" "$(ST_RUN)"
