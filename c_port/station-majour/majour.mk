# Lot A, tranche 2, point 5 : port C23 de station-core/src/update.rs, manualupd.rs, firmware.rs,
# firmware_unicore.rs et receiver_job.rs (mises à jour de la Station et du récepteur), avec leurs
# routes HTTP et leurs boucles sur la liaison au hub. Inclus par le Makefile de c_port ; dossier
# de compilation propre (MJBUILD, build-station16/majour par défaut), oracle Rust séparé
# (oracle-station-majour, cible Cargo dans MJCARGO).
#   make station-majour          objets (dans libstation_reseau.a) et test_station_majour
#   make test-station-majour     oracle -> corpus (par un tube, jamais écrit sur disque) -> comparaison, puis le banc
#   make banc-station-majour     banc : Rust et C sur 127.0.0.1, faux hub, sans accès extérieur
#   make normes-station-majour   gcc-14 et clang 18 en -std=c23 -Werror, corpus et banc
#   make asan-station-majour     ASan + UBSan (fuites comprises) : corpus et banc
#   make valgrind-station-majour valgrind : corpus échantillonné et banc
#   make fuzz-station-majour     libFuzzer (clang) sur chaque nouvelle entrée lue
# Les cibles normes-station, asan-station, valgrind-station, fuzz-station et test-station les
# appellent aussi. Les bancs tournent dans l'espace de noms réseau sans sortie de
# station-miseenroute/banc/sans-reseau.

MJBUILD    ?= $(ST16BUILD)/majour
MJCARGO    ?= $(ST16CARGO)
MJSRCS     := $(wildcard station-majour/src/*.c)
MJOBJS     := $(patsubst station-majour/src/%.c,$(BUILD)/mjobj/%.o,$(MJSRCS))
MJTSRCS    := $(wildcard station-majour/tests/*.c)
MJTOBJS    := $(patsubst station-majour/tests/%.c,$(BUILD)/mjtobj/%.o,$(MJTSRCS)) $(BUILD)/tobj/harness.o
MJTEST     := $(BUILD)/test_station_majour
MJHDRS     := $(SMHDRS) $(wildcard station-majour/src/*.h station-majour/tests/*.h include/station/st_update.h \
              include/station/st_manualupd.h include/station/st_diffusion.h include/station/st_firmware.h include/station/st_firmware_unicore.h include/station/st_rxjob.h)
MJORACLE   := $(MJCARGO)/release/station-majour-oracle
MJRUST     := $(MJCARGO)/release/rtkc-station
# Le corpus passe par un tube (environ 290 Mo, jamais écrit sur disque).
MJCONTROLES := test-station-majour normes-station-majour asan-station-majour valgrind-station-majour
$(MJCONTROLES): private SHELL := /bin/bash
$(MJCONTROLES): private .SHELLFLAGS := -o pipefail -c
MJCORPUS   = $(MJORACLE) | LC_ALL=C awk -F '\t' 'NR==FNR { if ($$1=="*") total=$$2; else n[$$1]=$$2; next } \
  { print; n[$$1]--; vus++ } END { if (!total || vus!=total) { print "corpus de mise à jour incomplet" > "/dev/stderr"; exit 1 } \
  for (k in n) if (n[k]) { print "nombre de cas inattendu pour " k > "/dev/stderr"; exit 1 } }' station/gel-oracles/station-majour.sommes.tsv - |
MJTMP      := /tmp/essai-0
# Créé s'il manque (machine neuve) : le corpus et les essais y prennent leurs dossiers temporaires.
$(MJTMP):
	mkdir -p $@

$(SRLIB): $(MJOBJS)
SRSRCS     += $(MJSRCS)

.PHONY: station-majour oracle-station-majour test-station-majour banc-station-majour station-rust-majour \
        normes-station-majour asan-station-majour valgrind-station-majour fuzz-station-majour

$(BUILD)/mjobj/%.o: station-majour/src/%.c $(MJHDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/mjtobj/%.o: station-majour/tests/%.c $(MJHDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(MJTEST): $(MJTOBJS) $(SRLIB) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) $(MJTOBJS) $(SRLIB) $(STLIB) $(ELIB) $(LIB) $(SMLIBS) $(LDLIBS) -o $@

# Pilote C du banc firmware.py (firmware.rs, firmware_unicore.rs).
MJBANCFW   := $(BUILD)/banc_firmware
$(MJBANCFW): station-majour/banc/banc_firmware.c $(SRLIB) $(STLIB) $(ELIB) $(LIB) $(MJHDRS)
	$(CC) $(CFLAGS) $(LDFLAGS) $< $(SRLIB) $(STLIB) $(ELIB) $(LIB) $(SRLIBS) -lpthread $(LDLIBS) -o $@

station-majour: $(MJTEST) $(SRBIN) $(BUILD)/rtkc-station-publication $(MJBANCFW) $(BUILD)/faux_recepteur

oracle-station-majour:
	$(ST_RUST_GARDE)
	cd oracle-station-majour && CARGO_TARGET_DIR=$(MJCARGO) RUSTUP_TOOLCHAIN=$(STATION_RUST) cargo build --release --offline --locked

station-rust-majour:
	$(ST_RUST_GARDE)
	cd $(ST16RUST) && CARGO_TARGET_DIR=$(MJCARGO) RUSTUP_TOOLCHAIN=$(STATION_RUST) cargo build --release --offline --locked -p rtkc-station

MJBANC = $(SMSANS) python3 -I station-majour/banc/majour.py $(MJRUST)
MJBANC2 = $(SMSANS) python3 -I station-majour/banc/manuelle.py $(MJRUST)
# Banc du firmware des récepteurs : pilote Rust (l'oracle, `banc-fw`) et pilote C (banc_firmware).
MJBANC3 = $(SMSANS) python3 -I station-majour/banc/firmware.py $(MJORACLE)
# Bancs de receiver_job.rs : ordre du hub et tâche au redémarrage (rxjob.py), firmware depuis la
# page de maintenance (maintfw.py) ; exécutables Rust et C, faux hub et faux récepteurs.
MJBANC4 = $(SMSANS) python3 -I station-majour/banc/rxjob.py $(MJRUST)
MJBANC5 = $(SMSANS) python3 -I station-majour/banc/maintfw.py $(MJRUST)
# Relances pendant l'écriture d'un firmware ou un envoi rclone (propre au C, sans Rust) : arguments
# rtkc-station, faux_recepteur, rtkc-station-publication, préfixe.
MJBANC6 = $(SMSANS) python3 -I station-majour/banc/relance.py

banc-station-majour: station-rust-majour oracle-station-majour
	$(MAKE) -s BUILD=$(MJBUILD) station-majour
	$(MJBANC) $(CURDIR)/$(MJBUILD)/rtkc-station-publication $(MJBANC_PREFIXE)
	$(MJBANC2) $(CURDIR)/$(MJBUILD)/rtkc-station $(MJBANC_PREFIXE)
	$(MJBANC3) $(CURDIR)/$(MJBUILD)/banc_firmware $(MJBANC_PREFIXE)
	$(MJBANC4) $(CURDIR)/$(MJBUILD)/rtkc-station $(MJBANC_PREFIXE)
	$(MJBANC5) $(CURDIR)/$(MJBUILD)/rtkc-station $(MJBANC_PREFIXE)
	$(MJBANC6) $(CURDIR)/$(MJBUILD)/rtkc-station $(CURDIR)/$(MJBUILD)/faux_recepteur $(CURDIR)/$(MJBUILD)/rtkc-station-publication $(MJBANC_PREFIXE)

test-station-majour: oracle-station-majour | $(MJTMP)
	$(MAKE) -s BUILD=$(MJBUILD) station-majour
	TMPDIR=$(MJTMP) $(MJCORPUS) TMPDIR=$(MJTMP) $(MJBUILD)/test_station_majour /dev/stdin
	$(MAKE) -s banc-station-majour
	$(MAKE) -s BUILD=$(MJBUILD) essai-maj-confirmation

normes-station-majour: oracle-station-majour station-rust-majour | $(MJTMP)
	@set -e; for cc in $(NORMES_CC); do \
	  echo "== station (tranche 2, point 5) : $$cc -std=c23"; \
	  $(MAKE) -s CC=$$cc BUILD=$(MJBUILD)/normes-$$cc station-majour; \
	  TMPDIR=$(MJTMP) $(MJCORPUS) TMPDIR=$(MJTMP) $(MJBUILD)/normes-$$cc/test_station_majour -q /dev/stdin; \
	  $(MJBANC) $(CURDIR)/$(MJBUILD)/normes-$$cc/rtkc-station-publication; \
	  $(MJBANC2) $(CURDIR)/$(MJBUILD)/normes-$$cc/rtkc-station; \
	  $(MJBANC3) $(CURDIR)/$(MJBUILD)/normes-$$cc/banc_firmware; \
	  $(MJBANC4) $(CURDIR)/$(MJBUILD)/normes-$$cc/rtkc-station; \
	  $(MJBANC5) $(CURDIR)/$(MJBUILD)/normes-$$cc/rtkc-station; \
	  $(MJBANC6) $(CURDIR)/$(MJBUILD)/normes-$$cc/rtkc-station $(CURDIR)/$(MJBUILD)/normes-$$cc/faux_recepteur $(CURDIR)/$(MJBUILD)/normes-$$cc/rtkc-station-publication; \
	done

asan-station-majour: oracle-station-majour station-rust-majour | $(MJTMP)
	$(MAKE) -s BUILD=$(MJBUILD)/asan OPT="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all" \
		LDFLAGS="-fsanitize=address,undefined" station-majour
	TMPDIR=$(MJTMP) $(MJCORPUS) TMPDIR=$(MJTMP) $(STRUN) $(MJBUILD)/asan/test_station_majour -q /dev/stdin
	@set -e; d=$(CURDIR)/$(MJBUILD)/asan/banc-$$(date +%s%N); mkdir -p $$d; \
	  export ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:log_path=$$d/asan \
	    UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1; \
	  $(MJBANC) $(CURDIR)/$(MJBUILD)/asan/rtkc-station-publication; \
	  $(MJBANC2) $(CURDIR)/$(MJBUILD)/asan/rtkc-station; \
	  $(MJBANC3) $(CURDIR)/$(MJBUILD)/asan/banc_firmware; \
	  $(MJBANC4) $(CURDIR)/$(MJBUILD)/asan/rtkc-station; \
	  $(MJBANC5) $(CURDIR)/$(MJBUILD)/asan/rtkc-station; \
	  $(MJBANC6) $(CURDIR)/$(MJBUILD)/asan/rtkc-station $(CURDIR)/$(MJBUILD)/asan/faux_recepteur $(CURDIR)/$(MJBUILD)/asan/rtkc-station-publication; \
	  if ls $$d/asan* >/dev/null 2>&1; then cat $$d/asan*; exit 1; fi

# valgrind : au plus MJVG_N cas de chaque fonction, puis le banc avec l'exécutable C sous valgrind
# (suppressions de station-reseau/banc/valgrind.supp).
MJVG_N ?= 150
valgrind-station-majour: oracle-station-majour station-rust-majour | $(MJTMP)
	@command -v valgrind >/dev/null || { echo "valgrind absent"; exit 1; }
	$(MAKE) -s BUILD=$(MJBUILD)/vg OPT="-O1 -g" station-majour
	TMPDIR=$(MJTMP) $(MJCORPUS) awk -F '\t' 'n[$$1]++ < $(MJVG_N)' | TMPDIR=$(MJTMP) valgrind -q --error-exitcode=99 \
		--leak-check=full --show-leak-kinds=all --errors-for-leak-kinds=all \
		$(MJBUILD)/vg/test_station_majour -q /dev/stdin
	@set -e; d=$(CURDIR)/$(MJBUILD)/vg/banc-$$(date +%s%N); mkdir -p $$d; \
	  for b in "$(MJBANC)" "$(MJBANC2)" "$(MJBANC4)" "$(MJBANC5)"; do \
	  exe=rtkc-station; if test "$$b" = "$(MJBANC)"; then exe=rtkc-station-publication; fi; \
	  $$b $(CURDIR)/$(MJBUILD)/vg/$$exe valgrind -q --leak-check=full \
	    --suppressions=$(CURDIR)/station-reseau/banc/valgrind.supp \
	    --show-leak-kinds=all --errors-for-leak-kinds=all --trace-children=no --child-silent-after-fork=yes \
	    --log-file=$$d/vg-%p.log; done; \
	  $(MJBANC6) $(CURDIR)/$(MJBUILD)/vg/rtkc-station $(CURDIR)/$(MJBUILD)/vg/faux_recepteur $(CURDIR)/$(MJBUILD)/vg/rtkc-station-publication valgrind -q \
	    --leak-check=full --suppressions=$(CURDIR)/station-reseau/banc/valgrind.supp \
	    --show-leak-kinds=all --errors-for-leak-kinds=all --trace-children=no --child-silent-after-fork=yes \
	    --log-file=$$d/vg-%p.log; \
	  $(MJBANC3) $(CURDIR)/$(MJBUILD)/vg/banc_firmware valgrind -q --leak-check=full \
	    --show-leak-kinds=all --errors-for-leak-kinds=all --log-file=$$d/vg-%p.log; \
	  if grep -l . $$d/vg-*.log >/dev/null 2>&1; then cat $$d/vg-*.log; exit 1; fi

# libFuzzer (clang, ASan + UBSan) : une cible par entrée lue, numérotée dans
# station-majour/fuzz/fz_majour.c ; graines versionnées dans station-majour/fuzz/graines/<cible>.
MJFUZZ_TOUTES := mj_announce mj_marker mj_extract mj_version mj_fw_ident mj_fw_proc mj_fwu_pkg mj_fwu_proc mj_rx_order mj_rx_job mj_rx_flash
MJFUZZ_CIBLES ?= $(MJFUZZ_TOUTES)
MJFUZZ_UI     := $(MJBUILD)/fuzz/st_ui_data.c
$(MJFUZZ_UI): station-reseau/gen_ui.py $(SRUI_SRC)
	@mkdir -p $(dir $@)
	$(ST_GEN_UI) $@
fuzz-station-majour: $(MJFUZZ_UI) | $(MJTMP)
	@mkdir -p $(MJBUILD)/fuzz
	@set -e; for c in $(MJFUZZ_CIBLES); do \
	  k=$$(echo "$(MJFUZZ_TOUTES)" | tr ' ' '\n' | grep -nx "$$c" | cut -d: -f1); k=$$((k-1)); \
	  clang $(FUZZ_FLAGS) -DFZ_CIBLE=$$k station-majour/fuzz/fz_majour.c $(SRSRCS) $(SPFUZZ) $(MJFUZZ_UI) $(STSRCS) $(ESRCS) $(SRCS) $(SMLIBS) -lm -o $(MJBUILD)/fuzz/fz_$$c; \
	  mkdir -p $(MJBUILD)/fuzz/corpus-$$c; \
	  if ! TMPDIR=$(MJTMP) $(MJBUILD)/fuzz/fz_$$c -max_total_time=$(FUZZ_SECONDS) -max_len=8192 -rss_limit_mb=2048 \
	       -artifact_prefix=$(MJBUILD)/fuzz/ -print_final_stats=1 $(MJBUILD)/fuzz/corpus-$$c station-majour/fuzz/graines/$$c \
	       > $(MJBUILD)/fuzz/fz_$$c.log 2>&1; then \
	    tail -n 40 $(MJBUILD)/fuzz/fz_$$c.log; exit 1; fi; \
	  echo "fz_$$c : $$(grep -E '^stat::number_of_executed_units' $(MJBUILD)/fuzz/fz_$$c.log | tr -s ' ') ; aucun plantage en $(FUZZ_SECONDS) s"; \
	done

fuzz-station: fuzz-station-majour
# Hors de la parité (Station Rust absente) : station/sans-rust.mk.
ifneq ($(ST_RUST_LA),)
normes-station: normes-station-majour
asan-station: asan-station-majour
valgrind-station: valgrind-station-majour
test-station: test-station-majour
endif

# Clé publique de publication distincte de la clé de chaque hub.
$(BUILD)/cle_publication.h: ../deploy/station/cle-publication.pub
	@mkdir -p $(dir $@)
	@grep -Eq '^ed25519:[A-Za-z0-9+/]{43}=$$' $<
	@printf '#define ST_PUBLICATION "%s"\n' "$$(cat $<)" > $@

$(BUILD)/mjobj/st_enligne.o: $(BUILD)/cle_publication.h
$(BUILD)/mjobj/st_enligne.o: CFLAGS += -I$(BUILD)

.PHONY: test-enligne
test-enligne: $(SRLIB) $(STLIB) $(ELIB) $(LIB) | $(BUILD)/rtkc-station
	$(CC) $(CFLAGS) $(LDFLAGS) -DST_ONLINE_TEST station-majour/tests/g_enligne.c -Wl,--wrap=st_http_request,--wrap=st_mu_install,--wrap=statvfs $^ $(SMLIBS) $(LDLIBS) -o $(BUILD)/test_enligne
	$(CC) $(CFLAGS) $(LDFLAGS) -DST_ONLINE_TEST -DST_REAL_INSTALL station-majour/tests/g_enligne.c -Wl,--wrap=st_http_request,--wrap=st_upd_identity,--wrap=statvfs $^ $(SMLIBS) $(LDLIBS) -o $(BUILD)/test_lanceur
	ST_RUN="$(ST_RUN)" python3 -I ../tools/test_manifestes.py $(abspath $(BUILD)/test_enligne) $(abspath $(BUILD)/test_lanceur) $(abspath $(BUILD)/rtkc-station)

.PHONY: test-version-enligne
test-version-enligne: $(SRLIB) $(STLIB) $(ELIB) $(LIB) | $(BUILD)/rtkc-station
	$(CC) $(CFLAGS) $(LDFLAGS) -DST_ONLINE_TEST station-majour/tests/version_enligne.c $(SOURCE_VERSION_TEST) $^ $(SMLIBS) $(LDLIBS) -o $(BUILD)/test_version_enligne
	$(BUILD)/rtkc-station --version | $(ST_RUN) $(BUILD)/test_version_enligne

.PHONY: fuzz-enligne
fuzz-enligne: $(SRLIB) $(STLIB) $(ELIB) $(LIB) | $(BUILD)/cle_publication.h
	clang-18 $(CFLAGS) -I$(BUILD) -fsanitize=fuzzer,address,undefined station-majour/fuzz/fz_enligne.c station-majour/src/st_enligne.c $^ $(SMLIBS) $(LDLIBS) -o $(BUILD)/fz_enligne
	$(BUILD)/fz_enligne -max_total_time=$(FUZZ_SECONDS)

.PHONY: test-publication-hub
test-publication-hub: $(BUILD)/rtkc-station-publication $(BUILD)/rtkc-station
	$(SMSANS) python3 -I station/controle/publication.py $(abspath $<) $(abspath $(BUILD)/rtkc-station)

ST_ONLINE_TESTS := test-enligne test-version-enligne test-publication-hub
test-station-c test-station-majour: $(ST_ONLINE_TESTS)
fuzz-station-majour: fuzz-enligne
.PHONY: station-enligne-asan station-enligne-vg
asan-station-majour: station-enligne-asan
station-enligne-asan:
	$(MAKE) BUILD=$(BUILD)/enligne-asan OPT="$(ST_SAN)" LDFLAGS="-fsanitize=address,undefined" $(ST_ONLINE_TESTS)
valgrind-station-majour: station-enligne-vg
station-enligne-vg:
	$(MAKE) BUILD=$(BUILD)/enligne-vg ST_RUN="$(ST_VG)" $(ST_ONLINE_TESTS)
