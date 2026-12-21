# Station C : OSNMA en lecture seule (Galileo, état calculé par le récepteur ; propre au C, sans
# équivalent Rust, aucune commande envoyée au récepteur). Inclus par le Makefile de c_port ; dossier
# de compilation propre (OSBUILD, build-station17/osnma par défaut). Pas d'oracle Rust : voir
# station-osnma/README.md et docs/guides/osnma.md (format du bloc SBF non vérifié sur un récepteur).
#   make station-osnma           essai unitaire, fabricant de flux du banc, exécutable de la Station
#   make test-station-osnma      essai unitaire puis banc de bout en bout (Station C sur 127.0.0.1,
#                                rejeu d'un fichier de trames fabriquées)
#   make normes-station-osnma    gcc-14 et clang 18 en -std=c23 -Werror : essai unitaire (et banc, gcc seul)
#   make asan-station-osnma      ASan + UBSan (fuites comprises) : essai unitaire et banc
#   make valgrind-station-osnma  valgrind : essai unitaire et banc
#   make fuzz-station-osnma      libFuzzer (clang) : bloc, flux, osnma.json, vue en JSON, filtre de blocage
# Le code est dans station/src/st_osnma.c (bibliothèque de la Station) ; la route de l'API est
# station-osnma/src/st_api_osnma.inc, incluse par st_api.c.

OSBUILD    ?= $(ST16BUILD)/osnma
OSHDRS     := $(STHDRS) station-osnma/tests/osnma_trames.h
OSTEST     := $(BUILD)/test_station_osnma
OSBTEST    := $(BUILD)/test_station_osnma_bloc
OSGEN      := $(BUILD)/osnma_flux
OSBANC     = python3 -I station-osnma/banc/osnma.py

# L'API inclut la route (st_api_osnma.inc).
$(BUILD)/srobj/st_api.o: station-osnma/src/st_api_osnma.inc include/station/st_osnma.h

.PHONY: station-osnma test-station-osnma normes-station-osnma asan-station-osnma valgrind-station-osnma \
        fuzz-station-osnma

$(BUILD)/ostobj/%.o: station-osnma/tests/%.c $(OSHDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/ostobj/gen/%.o: station-osnma/banc/%.c $(OSHDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -Istation-osnma/tests -c $< -o $@

$(OSTEST): $(BUILD)/ostobj/t_osnma.o $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) $< $(STLIB) $(ELIB) $(LIB) $(STLIBS) $(LDLIBS) -o $@

$(OSBTEST): $(BUILD)/ostobj/t_osnma_bloc.o $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) $< $(STLIB) $(ELIB) $(LIB) $(STLIBS) $(LDLIBS) -o $@

$(OSGEN): $(BUILD)/ostobj/gen/osnma_flux.o $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) $< $(STLIB) $(ELIB) $(LIB) $(STLIBS) $(LDLIBS) -o $@

station-osnma: $(OSTEST) $(OSBTEST) $(OSGEN) $(SRBIN)

test-station-osnma:
	$(MAKE) -s BUILD=$(OSBUILD) station-osnma
	$(OSBUILD)/test_station_osnma
	$(OSBUILD)/test_station_osnma_bloc
	$(OSBANC) $(CURDIR)/$(OSBUILD)/rtkc-station $(CURDIR)/$(OSBUILD)/osnma_flux

normes-station-osnma:
	@set -e; for cc in $(NORMES_CC); do \
	  echo "== station (osnma) : $$cc -std=c23"; \
	  $(MAKE) -s CC=$$cc BUILD=$(OSBUILD)/normes-$$cc $(OSBUILD)/normes-$$cc/test_station_osnma $(OSBUILD)/normes-$$cc/test_station_osnma_bloc $(OSBUILD)/normes-$$cc/osnma_flux; \
	  $(OSBUILD)/normes-$$cc/test_station_osnma; $(OSBUILD)/normes-$$cc/test_station_osnma_bloc; \
	done
	@set -e; echo "== station (osnma) : banc avec la Station, $(firstword $(NORMES_CC))"; \
	  $(MAKE) -s CC=$(firstword $(NORMES_CC)) BUILD=$(OSBUILD)/normes-$(firstword $(NORMES_CC)) station-osnma; \
	  $(OSBANC) $(CURDIR)/$(OSBUILD)/normes-$(firstword $(NORMES_CC))/rtkc-station $(CURDIR)/$(OSBUILD)/normes-$(firstword $(NORMES_CC))/osnma_flux

asan-station-osnma:
	$(MAKE) -s BUILD=$(OSBUILD)/asan OPT="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all" \
		LDFLAGS="-fsanitize=address,undefined" station-osnma
	$(STRUN) $(OSBUILD)/asan/test_station_osnma
	$(STRUN) $(OSBUILD)/asan/test_station_osnma_bloc
	@set -e; d=$(CURDIR)/$(OSBUILD)/asan/banc-$$(date +%s%N); mkdir -p $$d; \
	  ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:log_path=$$d/asan \
	  UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1:log_path=$$d/ubsan \
	  $(OSBANC) $(CURDIR)/$(OSBUILD)/asan/rtkc-station $(CURDIR)/$(OSBUILD)/asan/osnma_flux; \
	  if ls $$d/*san* >/dev/null 2>&1; then cat $$d/*san*; exit 1; fi

valgrind-station-osnma:
	@command -v valgrind >/dev/null || { echo "valgrind absent"; exit 1; }
	$(MAKE) -s BUILD=$(OSBUILD)/vg OPT="-O1 -g" station-osnma
	valgrind -q --error-exitcode=99 --leak-check=full --show-leak-kinds=all --errors-for-leak-kinds=all \
		$(OSBUILD)/vg/test_station_osnma
	valgrind -q --error-exitcode=99 --leak-check=full --show-leak-kinds=all --errors-for-leak-kinds=all \
		$(OSBUILD)/vg/test_station_osnma_bloc
	@set -e; d=$(CURDIR)/$(OSBUILD)/vg/banc-$$(date +%s%N); mkdir -p $$d; \
	  $(OSBANC) $(CURDIR)/$(OSBUILD)/vg/rtkc-station $(CURDIR)/$(OSBUILD)/vg/osnma_flux valgrind -q --leak-check=full \
	    --suppressions=$(CURDIR)/station-reseau/banc/valgrind.supp \
	    --show-leak-kinds=all --errors-for-leak-kinds=all --log-file=$$d/vg-%p.log; \
	  if grep -l . $$d/vg-*.log >/dev/null 2>&1; then cat $$d/vg-*.log; exit 1; fi

# libFuzzer : cinq cibles sur le seul code d'OSNMA (st_osnma.c et ce qu'il appelle).
fuzz-station-osnma:
	@mkdir -p $(OSBUILD)/fuzz
	@set -e; k=0; for c in bloc flux reglages vue filtre; do \
	  clang $(FUZZ_FLAGS) -DFZ_CIBLE=$$k station-osnma/fuzz/fz_osnma.c $(STSRCS) $(ESRCS) $(SRCS) $(STLIBS) -lm -o $(OSBUILD)/fuzz/fz_$$c; \
	  mkdir -p $(OSBUILD)/fuzz/corpus-$$c; \
	  if ! $(OSBUILD)/fuzz/fz_$$c -max_total_time=$(FUZZ_SECONDS) -max_len=4096 -rss_limit_mb=2048 \
	       -artifact_prefix=$(OSBUILD)/fuzz/ -print_final_stats=1 $(OSBUILD)/fuzz/corpus-$$c station-osnma/fuzz/graines/$$c \
	       > $(OSBUILD)/fuzz/fz_$$c.log 2>&1; then tail -n 40 $(OSBUILD)/fuzz/fz_$$c.log; exit 1; fi; \
	  echo "fz_$$c : $$(grep -E '^stat::number_of_executed_units' $(OSBUILD)/fuzz/fz_$$c.log | tr -s ' ') ; aucun plantage en $(FUZZ_SECONDS) s"; \
	  k=$$((k+1)); \
	done

normes-station: normes-station-osnma
asan-station: asan-station-osnma
valgrind-station: valgrind-station-osnma
fuzz-station: fuzz-station-osnma
test-station: test-station-osnma
