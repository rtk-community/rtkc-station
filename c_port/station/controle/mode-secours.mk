# SPDX-License-Identifier: AGPL-3.0-or-later
# Réglages refusés ou page empêchée de s'ouvrir : la Station continue et la page répare.
.PHONY: test-mode-secours
test-mode-secours: $(BUILD)/rtkc-station
	$(SCLSANS) python3 -I station/controle/mode-secours.py "$<" "$(ST_RUN)"

# Remise d'une copie quand le fichier refusé appartient à un autre compte.
.PHONY: test-remise-copie
test-remise-copie: $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) station/controle/remise-copie.c $^ $(STLIBS) $(LDLIBS) -o $(BUILD)/test_remise_copie
	$(ST_RUN) $(BUILD)/test_remise_copie

.PHONY: fuzz-secours
fuzz-station-socle: fuzz-secours
fuzz-secours: $(STLIB) $(ELIB) $(LIB)
	@mkdir -p $(BUILD)/fuzz-secours
	clang $(FUZZ_FLAGS) station/fuzz/fz_secours.c $^ $(STLIBS) $(LDLIBS) -o $(BUILD)/fz_secours
	$(BUILD)/fz_secours -max_total_time=$(FUZZ_SECONDS) -max_len=4096 -artifact_prefix=$(BUILD)/fuzz-secours/ -print_final_stats=1 \
	    $(BUILD)/fuzz-secours station/fuzz/graines/secours

# Page : jouée avec les autres par station-controles-ui.
ST_UI += ../scripts/test-station-reparation.cjs ../scripts/test-station-ecart-position.cjs
