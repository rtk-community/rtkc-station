# Station C : liste des antennes de l'IGS (lecture ANTEX 1.4 et 2.0, téléchargement, routes
# /api/antennes ; propre au C, sans équivalent Rust). Inclus par le Makefile de c_port ; dossier de compilation propre (ANXBUILD,
# build-station17/antennes par défaut). Pas d'oracle Rust : la référence est tools/antennes_igs.py
# (banc/compare_py.py), voir station-antennes/README.md.
#   make station-antennes          essais (test_station_antennes, test_station_antennes_dl),
#                                  outil du banc atx_liste, exécutable rtkc-station
#   make test-station-antennes     essais unitaires, comparaison avec tools/antennes_igs.py, puis
#                                  banc du téléchargement (faux serveurs HTTP et HTTPS sur
#                                  127.0.0.1, dans un espace de noms réseau sans sortie)
#   make normes-station-antennes   gcc-14 et clang 18 en -std=c23 -Werror : essais, comparaison, banc
#   make asan-station-antennes     ASan + UBSan (fuites comprises) : essais, comparaison, banc
#   make valgrind-station-antennes valgrind : essais, comparaison (2 000 fichiers), banc
#   make fuzz-station-antennes     libFuzzer (clang) : fichier ANTEX lu, puis antennes.toml,
#                                  antennes-igs.json, adresse saisie et fichier reçu
# Les objets entrent dans libstation_reseau.a (l'API les appelle) ; le Rust n'a pas ces routes.
# Les cibles normes-station, asan-station, valgrind-station, fuzz-station et test-station les
# appellent aussi.

ANXBUILD    ?= $(ST16BUILD)/antennes
ANXSRCS     := $(wildcard station-antennes/src/*.c)
ANXOBJS     := $(patsubst station-antennes/src/%.c,$(BUILD)/anxobj/%.o,$(ANXSRCS))
ANXHDRS     := $(SRHDRS) $(wildcard include/station/st_antex.h include/station/st_antennes.h station-antennes/src/*.h \
                 station-antennes/src/*.inc)
ANXTESTDL   := $(BUILD)/test_station_antennes_dl
ANXSANS     := unshare -rn python3 -I $(CURDIR)/station-miseenroute/banc/sans-reseau
ANXBANC     = $(ANXSANS) python3 -I $(CURDIR)/station-antennes/banc/telechargement.py

$(SRLIB): $(ANXOBJS)
SRSRCS      += $(ANXSRCS)
# L'API inclut les routes (st_api_antennes.inc).
$(BUILD)/srobj/st_api.o: station-antennes/src/st_api_antennes.inc include/station/st_antennes.h include/station/st_antex.h
ANXTEST     := $(BUILD)/test_station_antennes
ANXOUTIL    := $(BUILD)/atx_liste
ANXATX_OBJS := $(BUILD)/anxobj/st_antex.o
# Comparaison avec la référence Python : nombre de fichiers fabriqués.
ANXCMP_N    ?= 20000
ANXCMP      = python3 -I station-antennes/banc/compare_py.py

.PHONY: station-antennes test-station-antennes normes-station-antennes asan-station-antennes \
        valgrind-station-antennes fuzz-station-antennes

$(BUILD)/anxobj/%.o: station-antennes/src/%.c $(ANXHDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/anxtobj/%.o: station-antennes/tests/%.c $(ANXHDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/anxoutil/%.o: station-antennes/outils/%.c $(ANXHDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(ANXTEST): $(BUILD)/anxtobj/t_antex.o $(ANXATX_OBJS)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(LDLIBS) -o $@

$(ANXOUTIL): $(BUILD)/anxoutil/atx_liste.o $(ANXATX_OBJS)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(LDLIBS) -o $@

$(ANXTESTDL): $(BUILD)/anxtobj/t_antennes.o $(SRLIB) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) $< $(SRLIB) $(STLIB) $(ELIB) $(LIB) $(SRLIBS) $(LDLIBS) -o $@

station-antennes: $(ANXTEST) $(ANXOUTIL) $(ANXTESTDL) $(SRBIN)

test-station-antennes:
	$(MAKE) -s BUILD=$(ANXBUILD) station-antennes
	$(ANXBUILD)/test_station_antennes
	$(ANXCMP) $(CURDIR)/$(ANXBUILD)/atx_liste $(abspath ..) $(ANXCMP_N)
	$(ANXBUILD)/test_station_antennes_dl
	$(ANXBANC) $(CURDIR)/$(ANXBUILD)/rtkc-station $(abspath ..)

normes-station-antennes:
	@set -e; for cc in $(NORMES_CC); do \
	  echo "== station (antennes) : $$cc -std=c23"; \
	  $(MAKE) -s CC=$$cc BUILD=$(ANXBUILD)/normes-$$cc station-antennes; \
	  $(ANXBUILD)/normes-$$cc/test_station_antennes; \
	  $(ANXCMP) $(CURDIR)/$(ANXBUILD)/normes-$$cc/atx_liste $(abspath ..) $(ANXCMP_N); \
	  $(ANXBUILD)/normes-$$cc/test_station_antennes_dl; \
	  $(ANXBANC) $(CURDIR)/$(ANXBUILD)/normes-$$cc/rtkc-station $(abspath ..); \
	done

asan-station-antennes:
	$(MAKE) -s BUILD=$(ANXBUILD)/asan OPT="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all" \
		LDFLAGS="-fsanitize=address,undefined" station-antennes
	$(STRUN) $(ANXBUILD)/asan/test_station_antennes
	$(STRUN) $(ANXCMP) $(CURDIR)/$(ANXBUILD)/asan/atx_liste $(abspath ..) $(ANXCMP_N)
	$(STRUN) $(ANXBUILD)/asan/test_station_antennes_dl
	@set -e; d=$(CURDIR)/$(ANXBUILD)/asan/banc-$$(date +%s%N); mkdir -p $$d; \
	  ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:log_path=$$d/asan \
	  UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1:log_path=$$d/ubsan \
	  $(ANXBANC) $(CURDIR)/$(ANXBUILD)/asan/rtkc-station $(abspath ..); \
	  if ls $$d/*san* >/dev/null 2>&1; then cat $$d/*san*; exit 1; fi

valgrind-station-antennes:
	@command -v valgrind >/dev/null || { echo "valgrind absent"; exit 1; }
	$(MAKE) -s BUILD=$(ANXBUILD)/vg OPT="-O1 -g" station-antennes
	valgrind -q --error-exitcode=99 --leak-check=full --show-leak-kinds=all --errors-for-leak-kinds=all \
		$(ANXBUILD)/vg/test_station_antennes
	$(ANXCMP) "valgrind -q --error-exitcode=99 --leak-check=full --show-leak-kinds=all --errors-for-leak-kinds=all $(CURDIR)/$(ANXBUILD)/vg/atx_liste" \
		$(abspath ..) 2000
	valgrind -q --error-exitcode=99 --leak-check=full --show-leak-kinds=all --errors-for-leak-kinds=all \
		--suppressions=$(CURDIR)/station-reseau/banc/valgrind.supp $(ANXBUILD)/vg/test_station_antennes_dl
	@set -e; d=$(CURDIR)/$(ANXBUILD)/vg/banc-$$(date +%s%N); mkdir -p $$d; \
	  $(ANXBANC) $(CURDIR)/$(ANXBUILD)/vg/rtkc-station $(abspath ..) valgrind -q --leak-check=full \
	    --suppressions=$(CURDIR)/station-reseau/banc/valgrind.supp \
	    --show-leak-kinds=all --errors-for-leak-kinds=all --log-file=$$d/vg-%p.log; \
	  if grep -l . $$d/vg-*.log >/dev/null 2>&1; then cat $$d/vg-*.log; exit 1; fi

# libFuzzer : fz_atx (lecture ANTEX seule) et fz_ant (réglages, état, adresse, fichier reçu ;
# compilé avec toute la Station comme les cibles de station-reseau).
ANXFUZZ_UI := $(ANXBUILD)/fuzz/st_ui_data.c
$(ANXFUZZ_UI): station-reseau/gen_ui.py $(SRUI_SRC)
	@mkdir -p $(dir $@)
	$(ST_GEN_UI) $@
fuzz-station-antennes: $(ANXFUZZ_UI)
	@mkdir -p $(ANXBUILD)/fuzz
	clang $(FUZZ_FLAGS) -DFZ_CIBLE=0 station-antennes/fuzz/fz_antennes.c station-antennes/src/st_antex.c -lm -o $(ANXBUILD)/fuzz/fz_atx
	clang $(FUZZ_FLAGS) -DFZ_CIBLE=1 station-antennes/fuzz/fz_antennes.c $(sort $(SRSRCS) $(SPFUZZ)) $(ANXFUZZ_UI) $(STSRCS) $(ESRCS) $(SRCS) \
		$(SRLIBS) -lm -o $(ANXBUILD)/fuzz/fz_ant
	@set -e; for c in atx ant; do \
	  mkdir -p $(ANXBUILD)/fuzz/corpus-$$c; \
	  if ! $(ANXBUILD)/fuzz/fz_$$c -max_total_time=$(FUZZ_SECONDS) -max_len=65536 -rss_limit_mb=2048 \
	       -artifact_prefix=$(ANXBUILD)/fuzz/ -print_final_stats=1 $(ANXBUILD)/fuzz/corpus-$$c station-antennes/fuzz/graines/$$c \
	       > $(ANXBUILD)/fuzz/fz_$$c.log 2>&1; then tail -n 40 $(ANXBUILD)/fuzz/fz_$$c.log; exit 1; fi; \
	  echo "fz_$$c : $$(grep -E '^stat::number_of_executed_units' $(ANXBUILD)/fuzz/fz_$$c.log | tr -s ' ') ; aucun plantage en $(FUZZ_SECONDS) s"; \
	done

normes-station: normes-station-antennes
asan-station: asan-station-antennes
valgrind-station: valgrind-station-antennes
fuzz-station: fuzz-station-antennes
test-station: test-station-antennes
