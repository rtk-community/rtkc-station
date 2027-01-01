# Lot A, tranche 2, points 4 et 5 : port C23 de station-core/src/rxlogin.rs, rtkbase.rs, des
# parties de setup.rs servies par la station en service, de maintenance.rs, et des mises à jour
# (update.rs, manualupd.rs, osupdate.rs…) avec leurs routes HTTP. Inclus par le Makefile de
# c_port ; dossier de compilation propre (SMBUILD, build-station16/miseenroute par défaut), oracle Rust séparé
# (oracle-station-miseenroute, cible Cargo dans SMCARGO).
#   make station-miseenroute          objets (dans libstation_reseau.a) et test_station_miseenroute
#   make test-station-miseenroute     oracle -> corpus -> comparaison, puis le banc HTTP
#   make banc-station-miseenroute     banc HTTP : Rust et C sur 127.0.0.1, sans accès extérieur
#   make normes-station-miseenroute   gcc-14 et clang 18 en -std=c23 -Werror, corpus et banc
#   make asan-station-miseenroute     ASan + UBSan (fuites comprises) : corpus et banc
#   make valgrind-station-miseenroute valgrind : corpus échantillonné et banc
#   make fuzz-station-miseenroute     libFuzzer (clang) sur chaque nouvelle entrée lue
# Les cibles normes-station, asan-station, valgrind-station, fuzz-station et test-station les
# appellent aussi.
#
# Les bancs tournent dans un espace de noms réseau sans sortie (`unshare -rn`, puis lo allumée par
# station-miseenroute/banc/sans-reseau, qui vérifie que 1.1.1.1:443 est injoignable) : le
# diagnostic de la station tente 1.1.1.1:443 et 9.9.9.9:443 quand aucun caster ne répond.

SMBUILD    ?= $(ST16BUILD)/miseenroute
SMCARGO    ?= $(ST16CARGO)
SMSRCS     := $(wildcard station-miseenroute/src/*.c)
SMOBJS     := $(patsubst station-miseenroute/src/%.c,$(BUILD)/smobj/%.o,$(SMSRCS))
SMTSRCS    := $(wildcard station-miseenroute/tests/*.c)
SMTOBJS    := $(patsubst station-miseenroute/tests/%.c,$(BUILD)/smtobj/%.o,$(SMTSRCS)) $(BUILD)/tobj/harness.o
SMTEST     := $(BUILD)/test_station_miseenroute
SMHDRS     := $(SRHDRS) $(wildcard station-miseenroute/src/*.h station-miseenroute/tests/*.h)
SMLIBS     := $(SRLIBS) -lpthread
SMORACLE   := $(SMCARGO)/release/station-miseenroute-oracle
SMCORPUS   := $(SMBUILD)/corpus-station-miseenroute.txt
SMRUST     := $(SMCARGO)/release/rtkc-station
SMSANS     := unshare -rn python3 -I $(CURDIR)/station-miseenroute/banc/sans-reseau

$(SRLIB): $(SMOBJS)
SRSRCS     += $(SMSRCS)

.PHONY: station-miseenroute oracle-station-miseenroute corpus-station-miseenroute test-station-miseenroute \
        banc-station-miseenroute station-rust-miseenroute normes-station-miseenroute asan-station-miseenroute \
        valgrind-station-miseenroute fuzz-station-miseenroute

$(BUILD)/smobj/%.o: station-miseenroute/src/%.c $(SMHDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/smtobj/%.o: station-miseenroute/tests/%.c $(SMHDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(SMTEST): $(SMTOBJS) $(SRLIB) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) $(SMTOBJS) $(SRLIB) $(STLIB) $(ELIB) $(LIB) $(SMLIBS) $(LDLIBS) -o $@

station-miseenroute: $(SMTEST) $(SRBIN)

oracle-station-miseenroute:
	$(ST_RUST_GARDE)
	cd oracle-station-miseenroute && CARGO_TARGET_DIR=$(SMCARGO) RUSTUP_TOOLCHAIN=$(STATION_RUST) cargo build --release --offline --locked

$(SMCORPUS): oracle-station-miseenroute
	@mkdir -p $(SMBUILD)
	$(SMORACLE) > $(SMCORPUS).tmp && mv $(SMCORPUS).tmp $(SMCORPUS)

corpus-station-miseenroute: $(SMCORPUS)

station-rust-miseenroute:
	$(ST_RUST_GARDE)
	cd $(ST16RUST) && CARGO_TARGET_DIR=$(SMCARGO) RUSTUP_TOOLCHAIN=$(STATION_RUST) cargo build --release --offline --locked -p rtkc-station

# Le banc compare les deux Stations avec la même exigence de connexion locale.
SMPROTECTION = python3 -I $(CURDIR)/station/controle/protection-locale.py
SMBANC = SM_CHEMIN="$$PATH" $(SMSANS) python3 -I station-miseenroute/banc/miseenroute.py $(SMRUST)

banc-station-miseenroute: station-rust-miseenroute
	$(MAKE) -s BUILD=$(SMBUILD) station-miseenroute
	$(SMBANC) $(CURDIR)/$(SMBUILD)/rtkc-station $(SMPROTECTION) $(SMBANC_PREFIXE)

test-station-miseenroute: corpus-station-miseenroute
	$(MAKE) -s BUILD=$(SMBUILD) station-miseenroute
	$(SMBUILD)/test_station_miseenroute $(SMCORPUS)
	$(MAKE) -s banc-station-miseenroute

normes-station-miseenroute: corpus-station-miseenroute station-rust-miseenroute
	@set -e; for cc in $(NORMES_CC); do \
	  echo "== station (tranche 2, points 4 et 5) : $$cc -std=c23"; \
	  $(MAKE) -s CC=$$cc BUILD=$(SMBUILD)/normes-$$cc station-miseenroute; \
	  $(SMBUILD)/normes-$$cc/test_station_miseenroute -q $(SMCORPUS); \
	  $(SMBANC) $(CURDIR)/$(SMBUILD)/normes-$$cc/rtkc-station $(SMPROTECTION); \
	done

asan-station-miseenroute: corpus-station-miseenroute station-rust-miseenroute
	$(MAKE) -s BUILD=$(SMBUILD)/asan OPT="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all" \
		LDFLAGS="-fsanitize=address,undefined" station-miseenroute
	$(STRUN) $(SMBUILD)/asan/test_station_miseenroute -q $(SMCORPUS)
	@set -e; d=$(CURDIR)/$(SMBUILD)/asan/banc-$$(date +%s%N); mkdir -p $$d; \
	  ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:log_path=$$d/asan \
	  UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
	  $(SMBANC) $(CURDIR)/$(SMBUILD)/asan/rtkc-station $(SMPROTECTION); \
	  if ls $$d/asan* >/dev/null 2>&1; then cat $$d/asan*; exit 1; fi

# valgrind : au plus SMVG_N cas de chaque fonction, puis le banc HTTP avec l'exécutable C sous
# valgrind (suppressions de station-reseau/banc/valgrind.supp).
SMVG_N ?= 300
valgrind-station-miseenroute: corpus-station-miseenroute station-rust-miseenroute
	@command -v valgrind >/dev/null || { echo "valgrind absent"; exit 1; }
	$(MAKE) -s BUILD=$(SMBUILD)/vg OPT="-O1 -g" station-miseenroute
	awk -F '\t' 'n[$$1]++ < $(SMVG_N)' $(SMCORPUS) > $(SMBUILD)/corpus-station-miseenroute-vg.txt
	valgrind -q --error-exitcode=99 --leak-check=full --show-leak-kinds=all --errors-for-leak-kinds=all \
		$(SMBUILD)/vg/test_station_miseenroute -q $(SMBUILD)/corpus-station-miseenroute-vg.txt
	@set -e; d=$(CURDIR)/$(SMBUILD)/vg/banc-$$(date +%s%N); mkdir -p $$d; \
	  $(SMBANC) $(CURDIR)/$(SMBUILD)/vg/rtkc-station $(SMPROTECTION) valgrind -q --leak-check=full \
	    --suppressions=$(CURDIR)/station-reseau/banc/valgrind.supp \
	    --show-leak-kinds=all --errors-for-leak-kinds=all --trace-children=no --child-silent-after-fork=yes \
	    --log-file=$$d/vg-%p.log; \
	  if grep -l . $$d/vg-*.log >/dev/null 2>&1; then cat $$d/vg-*.log; exit 1; fi

# libFuzzer (clang, ASan + UBSan) : une cible par entrée lue, numérotée dans
# station-miseenroute/fuzz/fz_miseenroute.c ; graines versionnées dans station-miseenroute/fuzz/graines/<cible>.
SMFUZZ_TOUTES := sm_rxlogin sm_rtkbase sm_maint sm_os
SMFUZZ_CIBLES ?= $(SMFUZZ_TOUTES)
SMFUZZ_UI     := $(SMBUILD)/fuzz/st_ui_data.c
$(SMFUZZ_UI): station-reseau/gen_ui.py $(SRUI_SRC)
	@mkdir -p $(dir $@)
	$(ST_GEN_UI) $@
fuzz-station-miseenroute: $(SMFUZZ_UI)
	@mkdir -p $(SMBUILD)/fuzz
	@set -e; for c in $(SMFUZZ_CIBLES); do \
	  k=$$(echo "$(SMFUZZ_TOUTES)" | tr ' ' '\n' | grep -nx "$$c" | cut -d: -f1); k=$$((k-1)); \
	  clang $(FUZZ_FLAGS) -DFZ_CIBLE=$$k station-miseenroute/fuzz/fz_miseenroute.c $(SRSRCS) $(SPFUZZ) $(SMFUZZ_UI) $(STSRCS) $(ESRCS) $(SRCS) $(SMLIBS) -lm -o $(SMBUILD)/fuzz/fz_$$c; \
	  mkdir -p $(SMBUILD)/fuzz/corpus-$$c; \
	  if ! $(SMBUILD)/fuzz/fz_$$c -max_total_time=$(FUZZ_SECONDS) -max_len=8192 -rss_limit_mb=2048 \
	       -artifact_prefix=$(SMBUILD)/fuzz/ -print_final_stats=1 $(SMBUILD)/fuzz/corpus-$$c station-miseenroute/fuzz/graines/$$c \
	       > $(SMBUILD)/fuzz/fz_$$c.log 2>&1; then \
	    tail -n 40 $(SMBUILD)/fuzz/fz_$$c.log; exit 1; fi; \
	  echo "fz_$$c : $$(grep -E '^stat::number_of_executed_units' $(SMBUILD)/fuzz/fz_$$c.log | tr -s ' ') ; aucun plantage en $(FUZZ_SECONDS) s"; \
	done

fuzz-station: fuzz-station-miseenroute
# Hors de la parité (Station Rust absente) : station/sans-rust.mk.
ifneq ($(ST_RUST_LA),)
normes-station: normes-station-miseenroute
asan-station: asan-station-miseenroute
valgrind-station: valgrind-station-miseenroute
test-station: test-station-miseenroute
endif
