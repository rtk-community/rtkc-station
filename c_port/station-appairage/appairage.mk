# Lot A, tranche 2 (appairage) : port C23 de crates/pairing-protocol, de pairing.rs (session
# ed25519, code d'appairage, liaison remise par le hub, `paired_change`, `discover`),
# enrollment.rs, webrelay.rs et des routes `/api/pairing/*`, `/api/settings/apply`,
# `/api/correction/apply`, `/api/advice/apply`. Inclus par le Makefile de c_port ; dossier de
# compilation propre (SABUILD, build-station16/appairage par défaut), oracle Rust séparé
# (oracle-station-appairage, cible Cargo SAORACLE_DIR).
#   make station-appairage          bibliothèque, test_station_appairage, exécutables
#   make test-station-appairage     oracle -> corpus -> comparaison, puis le banc
#   make normes-station-appairage   gcc-14 et clang 18 en -std=c23 -Werror, corpus et banc
#   make asan-station-appairage     ASan + UBSan (fuites comprises) : corpus et banc
#   make valgrind-station-appairage valgrind : corpus échantillonné et banc
#   make fuzz-station-appairage     libFuzzer (clang) sur chaque nouvelle entrée lue
# Les bancs tournent dans un espace de noms réseau sans sortie (banc/sans_sortie.py).

SABUILD    ?= $(ST16BUILD)/appairage
# Sources compilées dans la bibliothèque de station-reseau (SRSRCS, voir reseau.mk).
SASRCS     := $(wildcard station-appairage/src/*.c)
SATSRCS    := $(wildcard station-appairage/tests/*.c)
SATOBJS    := $(patsubst station-appairage/tests/%.c,$(BUILD)/satobj/%.o,$(SATSRCS)) $(BUILD)/tobj/harness.o
SATEST     := $(BUILD)/test_station_appairage
SAHDRS     := $(SCHDRS) $(wildcard station-appairage/src/*.h station-appairage/tests/*.h)
SALIBS     := $(SCLIBS)
SAORACLE_DIR ?= $(ST16CARGO)
SAORACLE   := $(SAORACLE_DIR)/release/station-appairage-oracle
SACORPUS   := $(SABUILD)/corpus-station-appairage.txt
SANS_SORTIE := python3 -I station-appairage/banc/sans_sortie.py
# Banc des routes d'écriture : exécutables Rust et C sur 127.0.0.1, sans sortie réseau.
SABANC      = $(SANS_SORTIE) python3 -I station-appairage/banc/apply.py $(SRRUST)

.PHONY: station-appairage oracle-station-appairage corpus-station-appairage test-station-appairage \
        banc-station-appairage normes-station-appairage asan-station-appairage valgrind-station-appairage \
        fuzz-station-appairage

$(BUILD)/satobj/%.o: station-appairage/tests/%.c $(SAHDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(SATEST): $(SATOBJS) $(SCLIB) $(SRXLIB) $(SRLIB) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) $(SATOBJS) $(SCLIB) $(SRXLIB) $(SRLIB) $(SRXLIB) $(SRLIB) $(STLIB) $(ELIB) $(LIB) $(SALIBS) $(LDLIBS) -o $@

station-appairage: $(SATEST) $(SRBIN) $(SRBINM)

oracle-station-appairage:
	$(ST_RUST_GARDE)
	cd oracle-station-appairage && CARGO_TARGET_DIR=$(SAORACLE_DIR) RUSTUP_TOOLCHAIN=$(STATION_RUST) cargo build --release --offline --locked

$(SACORPUS): oracle-station-appairage
	@mkdir -p $(SABUILD)
	$(SAORACLE) > $(SACORPUS).tmp && mv $(SACORPUS).tmp $(SACORPUS)

corpus-station-appairage: $(SACORPUS)

test-station-appairage: corpus-station-appairage
	$(MAKE) -s BUILD=$(SABUILD) station-appairage
	$(SABUILD)/test_station_appairage $(SACORPUS)
	$(MAKE) -s banc-station-appairage

banc-station-appairage: station-rust-reseau
	$(MAKE) -s BUILD=$(SABUILD) station-appairage
	$(SABANC) $(CURDIR)/$(SABUILD)/rtkc-station

normes-station-appairage: corpus-station-appairage station-rust-reseau
	@set -e; for cc in $(NORMES_CC); do \
	  echo "== station (tranche 2, appairage) : $$cc -std=c23"; \
	  $(MAKE) -s CC=$$cc BUILD=$(SABUILD)/normes-$$cc station-appairage; \
	  $(SABUILD)/normes-$$cc/test_station_appairage -q $(SACORPUS); \
	  $(SABANC) $(CURDIR)/$(SABUILD)/normes-$$cc/rtkc-station; \
	done

asan-station-appairage: corpus-station-appairage station-rust-reseau
	$(MAKE) -s BUILD=$(SABUILD)/asan OPT="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all" \
		LDFLAGS="-fsanitize=address,undefined" station-appairage
	$(STRUN) $(SABUILD)/asan/test_station_appairage -q $(SACORPUS)
	@set -e; d=$(CURDIR)/$(SABUILD)/asan/banc-$$(date +%s%N); mkdir -p $$d; \
	  ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:log_path=$$d/asan \
	  UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
	  $(SABANC) $(CURDIR)/$(SABUILD)/asan/rtkc-station; \
	  if ls $$d/asan* >/dev/null 2>&1; then cat $$d/asan*; exit 1; fi

SAVG_N ?= 300
valgrind-station-appairage: corpus-station-appairage station-rust-reseau
	@command -v valgrind >/dev/null || { echo "valgrind absent"; exit 1; }
	$(MAKE) -s BUILD=$(SABUILD)/vg OPT="-O1 -g" station-appairage
	awk -F '\t' 'n[$$1]++ < $(SAVG_N)' $(SACORPUS) > $(SABUILD)/corpus-station-appairage-vg.txt
	valgrind -q --error-exitcode=99 --leak-check=full --show-leak-kinds=all --errors-for-leak-kinds=all \
		$(SABUILD)/vg/test_station_appairage -q $(SABUILD)/corpus-station-appairage-vg.txt
	@set -e; d=$(CURDIR)/$(SABUILD)/vg/banc-$$(date +%s%N); mkdir -p $$d; \
	  $(SABANC) $(CURDIR)/$(SABUILD)/vg/rtkc-station valgrind -q --leak-check=full \
	    --suppressions=$(CURDIR)/station-reseau/banc/valgrind.supp \
	    --show-leak-kinds=all --errors-for-leak-kinds=all --log-file=$$d/vg-%p.log; \
	  if grep -l . $$d/vg-*.log >/dev/null 2>&1; then cat $$d/vg-*.log; exit 1; fi

# libFuzzer (clang, ASan + UBSan) : une cible par entrée lue, numérotée dans
# station-appairage/fuzz/fz_appairage.c ; graines versionnées dans station-appairage/fuzz/graines/<cible>.
SAFUZZ_TOUTES := sa_code sa_signe sa_hub sa_invitation
SAFUZZ_CIBLES ?= $(SAFUZZ_TOUTES)
fuzz-station-appairage: $(SRFUZZ_UI)
	@mkdir -p $(SABUILD)/fuzz
	@set -e; for c in $(SAFUZZ_CIBLES); do \
	  k=$$(echo "$(SAFUZZ_TOUTES)" | tr ' ' '\n' | grep -nx "$$c" | cut -d: -f1); k=$$((k-1)); \
	  clang $(FUZZ_FLAGS) -DFZ_CIBLE=$$k station-appairage/fuzz/fz_appairage.c $(filter-out station-reseau/src/st_api.c station-reseau/src/st_restauration.c station-reseau/src/st_ui.c station-cli/src/%,$(sort $(SCSRCS) $(SRSRCS) $(SRXSRCS))) $(STSRCS) $(ESRCS) $(SRCS) $(SALIBS) -lm -o $(SABUILD)/fuzz/fz_$$c; \
	  mkdir -p $(SABUILD)/fuzz/corpus-$$c; \
	  if ! $(SABUILD)/fuzz/fz_$$c -max_total_time=$(FUZZ_SECONDS) -max_len=8192 -rss_limit_mb=2048 \
	       -artifact_prefix=$(SABUILD)/fuzz/ -print_final_stats=1 $(SABUILD)/fuzz/corpus-$$c station-appairage/fuzz/graines/$$c \
	       > $(SABUILD)/fuzz/fz_$$c.log 2>&1; then \
	    tail -n 40 $(SABUILD)/fuzz/fz_$$c.log; exit 1; fi; \
	  echo "fz_$$c : $$(grep -E '^stat::number_of_executed_units' $(SABUILD)/fuzz/fz_$$c.log | tr -s ' ') ; aucun plantage en $(FUZZ_SECONDS) s"; \
	done
# Corps des routes d'écriture et d'appairage reçus par l'API (requête entière, sans réseau) :
# cible sr_http de station-reseau (FZ_CIBLE=3) avec les graines des nouvelles routes.
	@set -e; clang $(FUZZ_FLAGS) -DFZ_CIBLE=3 station-reseau/fuzz/fz_reseau.c $(sort $(SRSRCS) $(SRXSRCS) $(SPFUZZ)) $(SRFUZZ_UI) $(STSRCS) $(ESRCS) $(SRCS) $(SRLIBS) -lm -o $(SABUILD)/fuzz/fz_sa_routes; \
	  mkdir -p $(SABUILD)/fuzz/corpus-sa_routes; \
	  if ! $(SABUILD)/fuzz/fz_sa_routes -max_total_time=$(FUZZ_SECONDS) -max_len=8192 -rss_limit_mb=2048 \
	       -artifact_prefix=$(SABUILD)/fuzz/ -print_final_stats=1 $(SABUILD)/fuzz/corpus-sa_routes station-reseau/fuzz/graines/sr_http \
	       > $(SABUILD)/fuzz/fz_sa_routes.log 2>&1; then tail -n 40 $(SABUILD)/fuzz/fz_sa_routes.log; exit 1; fi; \
	  echo "fz_sa_routes : $$(grep -E '^stat::number_of_executed_units' $(SABUILD)/fuzz/fz_sa_routes.log | tr -s ' ') ; aucun plantage en $(FUZZ_SECONDS) s"

fuzz-station: fuzz-station-appairage
# Hors de la parité (Station Rust absente) : station/sans-rust.mk.
ifneq ($(ST_RUST_LA),)
normes-station: normes-station-appairage
asan-station: asan-station-appairage
valgrind-station: valgrind-station-appairage
test-station: test-station-appairage
endif
