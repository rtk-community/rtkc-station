# SPDX-License-Identifier: AGPL-3.0-or-later
# Réponses du hub lues comme le contrat les écrit, puis une Station entière devant un hub simulé.
.PHONY: test-contrat-hub
test-contrat-hub: $(BUILD)/rtkc-station $(SRLIB) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) station/controle/contrat-hub.c $(filter %.a,$^) $(SDLIBS) $(LDLIBS) -o $(BUILD)/test_contrat_hub
	$(ST_RUN) $(BUILD)/test_contrat_hub ../docs/contrat-api
	$(SCLSANS) python3 -I station/controle/contrat-hub.py "$<" "$(ST_RUN)"

# Page : jouée avec les autres par station-controles-ui.
ST_UI += ../scripts/test-station-repere-correction.cjs
