# Lot A, tranche 2, point 6 : port C23 de station-core/src/pilier.rs, system.rs, backup.rs,
# agents.rs (+ agents/*), diag.rs (+ diag/*) et storage_inventory.rs, et de leurs routes HTTP.
# Inclus par le Makefile de c_port ; dossier de compilation propre (SDBUILD, build-station16/diag par
# défaut), oracle Rust séparé (oracle-station-diag, cible Cargo dans SDCARGO).
#   make station-diag           bibliothèque (dans libstation_reseau.a) et test_station_diag
#   make test-station-diag      oracle -> corpus -> comparaison, puis le banc HTTP
#   make banc-station-diag      banc HTTP : Rust et C sur 127.0.0.1 (réponses, fichiers)
#   make normes-station-diag    gcc-14 et clang 18 en -std=c23 -Werror, corpus et banc
#   make asan-station-diag      ASan + UBSan (fuites comprises) : corpus et banc
#   make valgrind-station-diag  valgrind : corpus échantillonné et banc
#   make fuzz-station-diag      libFuzzer (clang) sur chaque entrée lue
# Les cibles normes-station, asan-station, valgrind-station, fuzz-station et test-station les
# appellent aussi.
#
# Les objets de ce point vont dans libstation_reseau.a (prérequis ajoutés à $(SRLIB), sans
# toucher reseau.mk) : l'API (st_api.c) et l'exécutable les appellent. Ceux de la tâche RINEX
# (rclone, station-rinex) y vont aussi : la sauvegarde s'en sert.

SDBUILD    ?= $(ST16BUILD)/diag
SDCARGO    ?= $(ST16CARGO)
SDSRCS     := $(wildcard station-diag/src/*.c)
SDOBJS     := $(patsubst station-diag/src/%.c,$(BUILD)/sdobj/%.o,$(SDSRCS))
SDTSRCS    := $(wildcard station-diag/tests/*.c)
SDTOBJS    := $(patsubst station-diag/tests/%.c,$(BUILD)/sdtobj/%.o,$(SDTSRCS)) $(BUILD)/tobj/harness.o
SDTEST     := $(BUILD)/test_station_diag
SDHDRS     := $(SRHDRS) $(wildcard station-diag/src/*.h station-diag/tests/*.h)
SDLIBS     := $(SRLIBS) -lpthread
SDORACLE   := $(SDCARGO)/release/station-diag-oracle
SDCORPUS   := $(SDBUILD)/corpus-station-diag.txt
SDRUST     := $(SDCARGO)/release/rtkc-station

$(SRLIB): $(SDOBJS) $(SRXOBJS)
SRSRCS     += $(SDSRCS) $(SRXSRCS)

.PHONY: station-diag oracle-station-diag corpus-station-diag test-station-diag banc-station-diag \
        station-rust-diag normes-station-diag asan-station-diag valgrind-station-diag fuzz-station-diag \
        essai-mesure-fixe-diag

$(BUILD)/sdobj/%.o: station-diag/src/%.c $(SDHDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/sdtobj/%.o: station-diag/tests/%.c $(SDHDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

# L'API (dans libstation_reseau.a) appelle l'assistant de l'exécutable, qui appelle les chaînes et
# station-rinex : mêmes bibliothèques, relues deux fois, que test_station_cli.
$(SDTEST): $(SDTOBJS) $(SCLIB) $(SRXLIB) $(SRLIB) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) $(SDTOBJS) $(SCLIB) $(SRXLIB) $(SRLIB) $(SCLIB) $(SRXLIB) $(SRLIB) $(STLIB) $(ELIB) $(LIB) $(SDLIBS) -lpthread $(LDLIBS) -o $@

# Flux du banc du contrôle de position (port C de `flux-pilier` de l'oracle, banc figé).
SDFLUX     := $(BUILD)/flux_pilier
$(SDFLUX): station-diag/banc/flux_pilier.c $(ELIB) $(LIB) $(SDHDRS)
	$(CC) $(CFLAGS) $(LDFLAGS) $< $(ELIB) $(LIB) -lm $(LDLIBS) -o $@

station-diag: $(SDTEST) $(SRBIN) $(SDFLUX)

oracle-station-diag:
	$(ST_RUST_GARDE)
	cd oracle-station-diag && CARGO_TARGET_DIR=$(SDCARGO) RUSTUP_TOOLCHAIN=$(STATION_RUST) cargo build --release --offline --locked

# Doublure de rclone (POSIX sh) partagée par l'oracle et le programme d'essai C (sauvegarde).
SDENV      := ST_FAUX_RCLONE_SAUVEGARDE=$(CURDIR)/station-diag/banc/faux-rclone
# Le cas sd_storage écrit son arbre sur un petit tmpfs neuf (SD_STOCKAGE_DOSSIER) : l'alerte ne
# dépend plus du remplissage du disque de la machine (voir station-diag/tests/mesure-fixe.sh).
SDMESURE   := sh $(CURDIR)/station-diag/tests/mesure-fixe.sh

$(SDCORPUS): oracle-station-diag
	@mkdir -p $(SDBUILD)
	$(SDENV) $(SDMESURE) $(SDORACLE) > $(SDCORPUS).tmp && mv $(SDCORPUS).tmp $(SDCORPUS)

corpus-station-diag: $(SDCORPUS)

station-rust-diag:
	$(ST_RUST_GARDE)
	cd $(ST16RUST) && CARGO_TARGET_DIR=$(SDCARGO) RUSTUP_TOOLCHAIN=$(STATION_RUST) cargo build --release --offline --locked -p rtkc-station

SDBANC = python3 -I station-diag/banc/diag.py $(SDRUST) $(SDORACLE)

banc-station-diag: station-rust-diag oracle-station-diag
	$(MAKE) -s BUILD=$(SDBUILD) station-diag
	$(SDBANC) $(CURDIR)/$(SDBUILD)/rtkc-station $(SDBANC_PREFIXE)

# Mesure du stockage (sd_storage) : l'alerte d'un volume vient de la place libre du dossier où
# l'essai écrit. Essai : disque simulé plein à plus de 90 %, l'alerte doit rester « ok » et le C
# égal à l'oracle (station-diag/tests/essai_mesure_fixe.py).
essai-mesure-fixe-diag: oracle-station-diag
	$(MAKE) -s BUILD=$(SDBUILD) station-diag
	$(SDENV) python3 -I station-diag/tests/essai_mesure_fixe.py $(SDORACLE) $(SDBUILD)/test_station_diag \
		$(SDBUILD)/essai-mesure-fixe $(SDMESURE)

test-station-diag: corpus-station-diag
	$(MAKE) -s BUILD=$(SDBUILD) station-diag
	$(SDENV) $(SDMESURE) $(SDBUILD)/test_station_diag $(SDCORPUS)
	$(MAKE) -s essai-mesure-fixe-diag
	$(MAKE) -s banc-station-diag

normes-station-diag: corpus-station-diag station-rust-diag
	@set -e; for cc in $(NORMES_CC); do \
	  echo "== station (tranche 2, point 6) : $$cc -std=c23"; \
	  $(MAKE) -s CC=$$cc BUILD=$(SDBUILD)/normes-$$cc station-diag; \
	  $(SDENV) $(SDMESURE) $(SDBUILD)/normes-$$cc/test_station_diag -q $(SDCORPUS); \
	  $(SDBANC) $(CURDIR)/$(SDBUILD)/normes-$$cc/rtkc-station; \
	done

asan-station-diag: corpus-station-diag station-rust-diag
	$(MAKE) -s BUILD=$(SDBUILD)/asan OPT="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all" \
		LDFLAGS="-fsanitize=address,undefined" station-diag
	$(SDENV) $(STRUN) $(SDMESURE) $(SDBUILD)/asan/test_station_diag -q $(SDCORPUS)
	@set -e; d=$(CURDIR)/$(SDBUILD)/asan/banc-$$(date +%s%N); mkdir -p $$d; \
	  ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:log_path=$$d/asan \
	  UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
	  $(SDBANC) $(CURDIR)/$(SDBUILD)/asan/rtkc-station; \
	  if ls $$d/asan* >/dev/null 2>&1; then cat $$d/asan*; exit 1; fi

# valgrind : au plus SDVG_N cas de chaque fonction (tous passent sous AddressSanitizer), les
# scénarios longs (lignes de base, archives) réduits à SDVG_LONG, déclaré au programme d'essai
# (SD_AGENTS_CAS : sinon il exige les 48 cas du moteur des agents) ; puis le banc HTTP avec
# l'exécutable C sous valgrind.
SDVG_N    ?= 300
SDVG_LONG ?= 4
valgrind-station-diag: corpus-station-diag station-rust-diag
	@command -v valgrind >/dev/null || { echo "valgrind absent"; exit 1; }
	$(MAKE) -s BUILD=$(SDBUILD)/vg OPT="-O1 -g" station-diag
	awk -F '\t' 'n[$$1]++ < (($$1 ~ /^sd_(pilier|backup_archive|ag_engine)$$/) ? $(SDVG_LONG) : $(SDVG_N))' $(SDCORPUS) > $(SDBUILD)/corpus-station-diag-vg.txt
	$(SDENV) SD_AGENTS_CAS=$(SDVG_LONG) $(SDMESURE) valgrind -q --error-exitcode=99 --leak-check=full --show-leak-kinds=all --errors-for-leak-kinds=all \
		--trace-children=no --child-silent-after-fork=yes \
		$(SDBUILD)/vg/test_station_diag -q $(SDBUILD)/corpus-station-diag-vg.txt
	@set -e; d=$(CURDIR)/$(SDBUILD)/vg/banc-$$(date +%s%N); mkdir -p $$d; \
	  $(SDBANC) $(CURDIR)/$(SDBUILD)/vg/rtkc-station valgrind -q --leak-check=full \
	    --show-leak-kinds=all --errors-for-leak-kinds=all --trace-children=no --child-silent-after-fork=yes \
	    --log-file=$$d/vg-%p.log; \
	  if grep -l . $$d/vg-*.log >/dev/null 2>&1; then cat $$d/vg-*.log; exit 1; fi

# libFuzzer (clang, ASan + UBSan) : une cible par entrée lue, numérotée dans
# station-diag/fuzz/fz_diag.c ; graines versionnées dans station-diag/fuzz/graines/<cible>.
SDFUZZ_TOUTES := sd_pilier sd_logs sd_storage sd_serde sd_age sd_tar sd_agents sd_diag sd_flotte
SDFUZZ_CIBLES ?= $(SDFUZZ_TOUTES)
SDFUZZ_UI     := $(SDBUILD)/fuzz/st_ui_data.c
$(SDFUZZ_UI): station-reseau/gen_ui.py $(SRUI_SRC)
	@mkdir -p $(dir $@)
	$(ST_GEN_UI) $@
fuzz-station-diag: $(SDFUZZ_UI)
	@mkdir -p $(SDBUILD)/fuzz
	@set -e; for c in $(SDFUZZ_CIBLES); do \
	  k=$$(echo "$(SDFUZZ_TOUTES)" | tr ' ' '\n' | grep -nx "$$c" | cut -d: -f1); k=$$((k-1)); \
	  clang $(FUZZ_FLAGS) -DFZ_CIBLE=$$k station-diag/fuzz/fz_diag.c $(SRSRCS) $(SPFUZZ) $(SDFUZZ_UI) $(STSRCS) $(ESRCS) $(SRCS) $(SDLIBS) -lm -o $(SDBUILD)/fuzz/fz_$$c; \
	  mkdir -p $(SDBUILD)/fuzz/corpus-$$c; \
	  if ! $(SDBUILD)/fuzz/fz_$$c -max_total_time=$(FUZZ_SECONDS) -max_len=8192 -rss_limit_mb=2048 \
	       -artifact_prefix=$(SDBUILD)/fuzz/ -print_final_stats=1 $(SDBUILD)/fuzz/corpus-$$c station-diag/fuzz/graines/$$c \
	       > $(SDBUILD)/fuzz/fz_$$c.log 2>&1; then \
	    tail -n 40 $(SDBUILD)/fuzz/fz_$$c.log; exit 1; fi; \
	  echo "fz_$$c : $$(grep -E '^stat::number_of_executed_units' $(SDBUILD)/fuzz/fz_$$c.log | tr -s ' ') ; aucun plantage en $(FUZZ_SECONDS) s"; \
	done

fuzz-station: fuzz-station-diag
# Hors de la parité (Station Rust absente) : station/sans-rust.mk.
ifneq ($(ST_RUST_LA),)
normes-station: normes-station-diag
asan-station: asan-station-diag
valgrind-station: valgrind-station-diag
test-station: test-station-diag
endif

.PHONY: test-hub-avis fuzz-hub-avis
test-hub-avis: $(SRLIB) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) -DST_AVIS_TEST station-diag/tests/g_hub_avis.c $^ $(SDLIBS) $(LDLIBS) -o $(BUILD)/test_hub_avis
	$(ST_RUN) $(BUILD)/test_hub_avis
fuzz-hub-avis: $(STLIB) $(ELIB) $(LIB)
	clang-18 $(CFLAGS) -fsanitize=fuzzer,address,undefined station-diag/fuzz/fz_avis.c station-diag/src/st_hub_avis.c $^ $(SDLIBS) $(LDLIBS) -o $(BUILD)/fz_avis
	@mkdir -p $(BUILD)/corpus-fz_avis
	$(BUILD)/fz_avis -runs=0 station-diag/fuzz/graines/sd_avis
	$(BUILD)/fz_avis -max_total_time=$(FUZZ_SECONDS) -max_len=8192 -artifact_prefix=$(BUILD)/ $(BUILD)/corpus-fz_avis station-diag/fuzz/graines/sd_avis

include station/controles.mk
