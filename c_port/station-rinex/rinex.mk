# Lot A, tranche 2 (partie « rinex en réseau et boucles de fond ») : port C23 des parties réseau
# et en arrière-plan de station-core/src/rinex.rs (rclone, publication hors de la boucle, reprise,
# boucle de la sortie), des boucles de fond de sigqual.rs, fluxhist.rs et etats.rs sur libevent,
# et de `correction_intent::Journal::declare` (HTTP vers le hub). Inclus par le Makefile de
# c_port ; dossier de compilation propre (SRXBUILD, build-station16/rinex par défaut), oracle Rust
# séparé (oracle-station-rinex, cible Cargo dans $(SRXBUILD)/cargo).
#   make station-rinex          bibliothèque et test_station_rinex
#   make test-station-rinex     oracle -> corpus (scénarios sur 127.0.0.1) -> comparaison
#   make normes-station-rinex   gcc-14 et clang 18 en -std=c23 -Werror, puis le corpus
#   make asan-station-rinex     ASan + UBSan (fuites comprises)
#   make valgrind-station-rinex valgrind sur le corpus (échantillonné)
#   make fuzz-station-rinex     libFuzzer (clang) sur chaque entrée lue
# Les cibles normes-station, asan-station, valgrind-station, fuzz-station et test-station les
# appellent aussi.

SRXBUILD   ?= $(ST16BUILD)/rinex
SRXSRCS    := $(wildcard station-rinex/src/*.c)
SRXOBJS    := $(patsubst station-rinex/src/%.c,$(BUILD)/srxobj/%.o,$(SRXSRCS))
SRXTSRCS   := $(wildcard station-rinex/tests/*.c)
# h_state.o (tranche 1) : relecture de PipelineStatus depuis son JSON (th_pipe_of).
SRXTOBJS   := $(patsubst station-rinex/tests/%.c,$(BUILD)/srxtobj/%.o,$(SRXTSRCS)) $(BUILD)/tobj/harness.o \
              $(BUILD)/sttobj/h_state.o
SRXLIB     := $(BUILD)/libstation_rinex.a
SRXTEST    := $(BUILD)/test_station_rinex
SRXHDRS    := $(SRHDRS) $(wildcard station-rinex/src/*.h station-rinex/tests/*.h)
SRXLIBS    := $(SRLIBS) -lpthread
SRXORACLE_DIR ?= $(ST16CARGO)
SRXORACLE  := $(SRXORACLE_DIR)/release/station-rinex-oracle
SRXCORPUS  := $(SRXBUILD)/corpus-station-rinex.txt
# Doublure de rclone (POSIX sh) partagée par l'oracle et le banc C.
SRXENV     := ST_FAUX_RCLONE=$(CURDIR)/station-rinex/banc/faux-rclone

.PHONY: station-rinex oracle-station-rinex corpus-station-rinex test-station-rinex \
        normes-station-rinex asan-station-rinex valgrind-station-rinex fuzz-station-rinex

$(BUILD)/srxobj/%.o: station-rinex/src/%.c $(SRXHDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/srxtobj/%.o: station-rinex/tests/%.c $(SRXHDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(SRXLIB): $(SRXOBJS)
	@rm -f $@
	ar rcs $@ $^

$(SRXTEST): $(SRXTOBJS) $(SRXLIB) $(SRLIB) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) $(SRXTOBJS) $(SRXLIB) $(SRLIB) $(STLIB) $(ELIB) $(LIB) $(SRXLIBS) $(LDLIBS) -o $@

station-rinex: $(SRXLIB) $(SRXTEST)

oracle-station-rinex:
	$(ST_RUST_GARDE)
	cd oracle-station-rinex && CARGO_TARGET_DIR=$(SRXORACLE_DIR) RUSTUP_TOOLCHAIN=$(STATION_RUST) cargo build --release --offline --locked

$(SRXCORPUS): oracle-station-rinex
	@mkdir -p $(SRXBUILD)
	$(SRXENV) $(SRXORACLE) > $(SRXCORPUS).tmp && mv $(SRXCORPUS).tmp $(SRXCORPUS)

corpus-station-rinex: $(SRXCORPUS)

test-station-rinex: corpus-station-rinex
	$(MAKE) -s BUILD=$(SRXBUILD) station-rinex
	$(SRXENV) $(SRXBUILD)/test_station_rinex $(SRXCORPUS)

normes-station-rinex: corpus-station-rinex
	@set -e; for cc in $(NORMES_CC); do \
	  echo "== station (tranche 2, rinex et boucles) : $$cc -std=c23"; \
	  $(MAKE) -s CC=$$cc BUILD=$(SRXBUILD)/normes-$$cc station-rinex; \
	  $(SRXENV) $(SRXBUILD)/normes-$$cc/test_station_rinex -q $(SRXCORPUS); \
	done

asan-station-rinex: corpus-station-rinex
	$(MAKE) -s BUILD=$(SRXBUILD)/asan OPT="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all" \
		LDFLAGS="-fsanitize=address,undefined" station-rinex
	$(SRXENV) $(STRUN) $(SRXBUILD)/asan/test_station_rinex -q $(SRXCORPUS)

# valgrind : au plus SRXVG_N cas de chaque fonction (tous passent sous AddressSanitizer) ; les
# scénarios dans le temps attendent le calme de la boucle C, ils restent donc justes sous valgrind.
SRXVG_N ?= 300
valgrind-station-rinex: corpus-station-rinex
	@command -v valgrind >/dev/null || { echo "valgrind absent"; exit 1; }
	$(MAKE) -s BUILD=$(SRXBUILD)/vg OPT="-O1 -g" station-rinex
	awk -F '\t' 'n[$$1]++ < (($$1 ~ /^srx_run/) ? 12 : $(SRXVG_N))' $(SRXCORPUS) > $(SRXBUILD)/corpus-station-rinex-vg.txt
	$(SRXENV) valgrind -q --error-exitcode=99 --leak-check=full --show-leak-kinds=all --errors-for-leak-kinds=all \
		--trace-children=no --child-silent-after-fork=yes $(SRXBUILD)/vg/test_station_rinex -q $(SRXBUILD)/corpus-station-rinex-vg.txt

# libFuzzer (clang, ASan + UBSan) : une cible par entrée lue, numérotée dans
# station-rinex/fuzz/fz_rinex.c ; graines versionnées dans station-rinex/fuzz/graines/<cible>.
SRXFUZZ_TOUTES := srx_rclone srx_flux srx_hub
SRXFUZZ_CIBLES ?= $(SRXFUZZ_TOUTES)
fuzz-station-rinex: $(SRVIGIE_C)
	@mkdir -p $(SRXBUILD)/fuzz
	@set -e; for c in $(SRXFUZZ_CIBLES); do \
	  k=$$(echo "$(SRXFUZZ_TOUTES)" | tr ' ' '\n' | grep -nx "$$c" | cut -d: -f1); k=$$((k-1)); \
	  clang $(FUZZ_FLAGS) -DFZ_CIBLE=$$k station-rinex/fuzz/fz_rinex.c $(filter-out station-reseau/src/st_api.c station-reseau/src/st_restauration.c station-reseau/src/st_ui.c station-cli/src/%,$(sort $(SCSRCS) $(SRSRCS) $(SRXSRCS))) $(STSRCS) $(ESRCS) $(SRCS) $(SRXLIBS) -lm -o $(SRXBUILD)/fuzz/fz_$$c; \
	  mkdir -p $(SRXBUILD)/fuzz/corpus-$$c; \
	  if ! $(SRXENV) $(SRXBUILD)/fuzz/fz_$$c -max_total_time=$(FUZZ_SECONDS) -max_len=8192 -rss_limit_mb=2048 \
	       -artifact_prefix=$(SRXBUILD)/fuzz/ -print_final_stats=1 $(SRXBUILD)/fuzz/corpus-$$c station-rinex/fuzz/graines/$$c \
	       > $(SRXBUILD)/fuzz/fz_$$c.log 2>&1; then \
	    tail -n 40 $(SRXBUILD)/fuzz/fz_$$c.log; exit 1; fi; \
	  echo "fz_$$c : $$(grep -E '^stat::number_of_executed_units' $(SRXBUILD)/fuzz/fz_$$c.log | tr -s ' ') ; aucun plantage en $(FUZZ_SECONDS) s"; \
	done

fuzz-station: fuzz-station-rinex
# Hors de la parité (Station Rust absente) : station/sans-rust.mk.
ifneq ($(ST_RUST_LA),)
normes-station: normes-station-rinex
asan-station: asan-station-rinex
valgrind-station: valgrind-station-rinex
test-station: test-station-rinex
endif
