# Station C : second calcul de la position par PRIDE PPP-AR, programme extérieur et facultatif
# (station-pride/README.md ; propre au C). PRIDE n'est ni dans ce dépôt ni dans nos paquets. Inclus par le
# Makefile de c_port ; dossier de compilation propre (PRBUILD).
#   make station-pride           essais
#   make test-station-pride      lecture, entrées, comparaison, puis le calcul entier avec un faux PRIDE
#   make normes-station-pride    gcc-14 et clang 18 en -std=c23 -Werror, essais compris
#   make asan-station-pride      ASan + UBSan (fuites comprises)
#   make valgrind-station-pride  valgrind (sans le lancement de processus)
#   make fuzz-station-pride      libFuzzer (clang) : chaque fichier lu
# Les objets entrent dans libstation_reseau.a : le paquet statique (musl) les compile aussi.

PRBUILD    ?= $(ST16BUILD)/pride
PRSRCS     := $(wildcard station-pride/src/*.c)
PROBJS     := $(patsubst station-pride/src/%.c,$(BUILD)/probj/%.o,$(PRSRCS))
PRHDRS     := $(STHDRS) $(wildcard station-pride/tests/*.h)
PRTEST     := $(BUILD)/test_station_pride
PRCMD      := $(BUILD)/second-calcul
PRBANC      = python3 -I station-pride/banc/faux_pride.py

$(SRLIB): $(PROBJS)
SRSRCS     += $(PRSRCS)

.PHONY: station-pride test-station-pride normes-station-pride asan-station-pride valgrind-station-pride \
        fuzz-station-pride

$(BUILD)/probj/%.o: station-pride/src/%.c $(PRHDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/prtobj/%.o: station-pride/tests/%.c $(PRHDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(PRTEST) $(PRCMD): $(BUILD)/%: $(PROBJS) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) $(filter-out $(PROBJS) %.a,$^) $(PROBJS) $(STLIB) $(ELIB) $(LIB) $(STLIBS) $(LDLIBS) -o $@
$(PRTEST): $(BUILD)/prtobj/t_pride.o
$(PRCMD): $(BUILD)/prtobj/second_calcul.o

station-pride: $(PRTEST) $(PRCMD)

test-station-pride:
	$(MAKE) -s BUILD=$(PRBUILD) station-pride
	$(PRBUILD)/test_station_pride
	$(PRBANC) $(CURDIR)/$(PRBUILD)/second-calcul

normes-station-pride:
	@set -e; for cc in $(NORMES_CC); do \
	  echo "== station (pride) : $$cc -std=c23"; \
	  $(MAKE) -s CC=$$cc BUILD=$(PRBUILD)/normes-$$cc station-pride; \
	  $(PRBUILD)/normes-$$cc/test_station_pride; \
	done

asan-station-pride:
	$(MAKE) -s BUILD=$(PRBUILD)/asan OPT="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all" \
		LDFLAGS="-fsanitize=address,undefined" station-pride
	$(STRUN) $(PRBUILD)/asan/test_station_pride
	$(STRUN) $(PRBANC) $(CURDIR)/$(PRBUILD)/asan/second-calcul

valgrind-station-pride:
	@command -v valgrind >/dev/null || { echo "valgrind absent"; exit 1; }
	$(MAKE) -s BUILD=$(PRBUILD)/vg OPT="-O1 -g" station-pride
	valgrind -q --error-exitcode=99 --leak-check=full --show-leak-kinds=all --errors-for-leak-kinds=all \
		$(PRBUILD)/vg/test_station_pride --sans-lancement

fuzz-station-pride:
	@mkdir -p $(PRBUILD)/fuzz
	@set -e; k=0; for c in pos demande reponse mesures ephemerides orbites horloges biais rotation antennes maree; do \
	  clang $(FUZZ_FLAGS) -DFZ_CIBLE=$$k station-pride/fuzz/fz_pride.c $(PRSRCS) $(STSRCS) $(ESRCS) $(SRCS) $(STLIBS) -lm \
	    -o $(PRBUILD)/fuzz/fz_$$c; \
	  mkdir -p $(PRBUILD)/fuzz/corpus-$$c; \
	  if ! $(PRBUILD)/fuzz/fz_$$c -max_total_time=$(FUZZ_SECONDS) -max_len=40000 -rss_limit_mb=2048 \
	       -artifact_prefix=$(PRBUILD)/fuzz/ -print_final_stats=1 $(PRBUILD)/fuzz/corpus-$$c station-pride/fuzz/graines/$$c \
	       > $(PRBUILD)/fuzz/fz_$$c.log 2>&1; then tail -n 40 $(PRBUILD)/fuzz/fz_$$c.log; exit 1; fi; \
	  echo "fz_$$c : $$(grep -E '^stat::number_of_executed_units' $(PRBUILD)/fuzz/fz_$$c.log | tr -s ' ') ; aucun plantage en $(FUZZ_SECONDS) s"; \
	  k=$$((k+1)); \
	done

normes-station: normes-station-pride
asan-station: asan-station-pride
valgrind-station: valgrind-station-pride
fuzz-station: fuzz-station-pride
test-station: test-station-pride
