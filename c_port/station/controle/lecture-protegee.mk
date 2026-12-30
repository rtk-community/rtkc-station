# SPDX-License-Identifier: AGPL-3.0-or-later
# Ce que lit un visiteur selon sa provenance et le mot de passe choisi ; adresses d'alerte masquées.
.PHONY: test-lecture-protegee
test-lecture-protegee: $(BUILD)/rtkc-station
	$(SCLSANS) python3 -I station/controle/lecture-protegee.py "$<" "$(ST_RUN)"
