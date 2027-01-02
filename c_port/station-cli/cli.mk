# Lot A, tranche 2, point 7 : port C23 des commandes de l'exécutable `rtkc-station`
# (crates/station/src/lib.rs : arguments, commandes hors service), de l'assistant de mise en route
# autonome (station-core/src/setup.rs : `run`, `run_add`, `save`, `build_config`, `write_files`,
# `add_receiver`, `test_caster`, `ports`, `login`), de l'écriture de la configuration comme
# `toml::to_string_pretty` et de l'appairage initial (enrollment.rs : boucle réseau, journal de
# reprise), des commandes de profil (apply.rs, ubxcfg.rs : --apply-profile, --diff-profile,
# --restore-profile), des doublures --simulate-ublox, --simulate-septentrio, --simulate-unicore,
# de --upgrade-firmware, --launcher-guard, --reset-password et du chien de garde systemd de
# l'assistant. Inclus par le
# Makefile de c_port ; dossier de compilation propre (SCLBUILD, build-station16/cli par défaut),
# oracle Rust séparé (oracle-station-cli, cible Cargo SCLCARGO).
#   make station-cli          objets (dans libstation_reseau.a), test_station_cli, exécutables
#   make test-station-cli     oracle -> corpus -> comparaison, puis le banc
#   make banc-station-cli     banc : exécutables Rust et C, sorties, codes, fichiers, faux serveurs
#   make normes-station-cli   gcc-14 et clang 18 en -std=c23 -Werror, corpus et banc
#   make asan-station-cli     ASan + UBSan (fuites comprises) : corpus et banc
#   make valgrind-station-cli valgrind : corpus échantillonné et banc
#   make fuzz-station-cli     libFuzzer (clang) sur chaque nouvelle entrée lue
# Les bancs tournent dans un espace de noms réseau sans sortie (station-miseenroute/banc/sans-reseau).

SCLBUILD   ?= $(ST16BUILD)/cli
SCLCARGO   ?= $(ST16CARGO)
SCLSRCS    := $(wildcard station-cli/src/*.c)
SCLOBJS    := $(patsubst station-cli/src/%.c,$(BUILD)/sclobj/%.o,$(SCLSRCS))
SCLTSRCS   := $(wildcard station-cli/tests/*.c)
SCLTOBJS   := $(patsubst station-cli/tests/%.c,$(BUILD)/scltobj/%.o,$(SCLTSRCS)) $(BUILD)/tobj/harness.o
SCLTEST    := $(BUILD)/test_station_cli
SCLHDRS    := $(SRHDRS) include/station/st_cli.h $(wildcard station-cli/src/*.h station-cli/src/*.inc)
SCLLIBS    := $(SRLIBS) -lpthread
SCLORACLE  := $(SCLCARGO)/release/station-cli-oracle
SCLCORPUS  := $(SCLBUILD)/corpus-station-cli.txt
SCLRUST    := $(SCLCARGO)/release/rtkc-station
SCLSANS    := unshare -rn python3 -I $(CURDIR)/station-miseenroute/banc/sans-reseau
# Bancs : commandes, assistant, appairage, profils (cli.py) ; firmware, doublures Septentrio et
# Unicore, --launcher-guard (firmware.py) ; baux de stockage RTKC_STORAGE_* (baux.py ; anciens noms
# RTKC_*) ; mot de passe d'origine et accès à l'assistant (mots_de_passe.py, C seulement) ; noms d'appel
# rtkc-station et anciens noms (noms_rtkc.sh, C seulement). À part, car il lui faut plusieurs comptes :
# --reset-password avec sudo (mot_de_passe_sudo.py, tâche deploy de la CI).
SCLBANC     = sh -c '$(SCLSANS) python3 -I station-cli/banc/cli.py $(SCLRUST) "$$@" && \
              $(SCLSANS) python3 -I station-cli/banc/firmware.py $(SCLRUST) "$$@" && \
              $(SCLSANS) python3 -I station-cli/banc/baux.py $(SCLRUST) "$$@" && \
              $(SCLSANS) python3 -I station-cli/banc/mots_de_passe.py "$$1/rtkc-station" && \
              $(SCLSANS) python3 -I station-cli/banc/essai_caster.py "$$1/rtkc-station" && \
              $(SCLSANS) python3 -I station-cli/banc/restauration.py "$$1/rtkc-station" && \
              $(SCLSANS) sh station-cli/banc/noms_rtkc.sh "$$@"' banc

$(SRLIB): $(SCLOBJS)
# La maintenance est incluse dans l'API (station-reseau/src/st_api.c).
$(BUILD)/srobj/st_api.o: station-cli/src/st_api_rx.inc station-cli/src/cli_int.h include/station/st_cli.h
# L'API (st_api.c) inclut la maintenance, qui appelle l'exécutable (station-cli) et le client NTRIP
# (station-chaines) : les cibles de fuzz qui compilent st_api.c reçoivent aussi ces sources ; celles
# qui l'écartent écartent aussi station-cli/src.
SRSRCS     += $(SCLSRCS) $(SCSRCS)

.PHONY: station-cli oracle-station-cli corpus-station-cli test-station-cli banc-station-cli station-rust-cli \
        normes-station-cli asan-station-cli valgrind-station-cli fuzz-station-cli

$(BUILD)/sclobj/%.o: station-cli/src/%.c $(SCLHDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/scltobj/%.o: station-cli/tests/%.c $(SCLHDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(SCLTEST): $(SCLTOBJS) $(SCLIB) $(SRXLIB) $(SRLIB) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) $(SCLTOBJS) $(SCLIB) $(SRXLIB) $(SRLIB) $(SCLIB) $(SRXLIB) $(SRLIB) $(STLIB) $(ELIB) $(LIB) $(SCLLIBS) $(LDLIBS) -o $@

station-cli: $(SCLTEST) $(SRBIN) $(SRBINM)

oracle-station-cli:
	$(ST_RUST_GARDE)
	cd oracle-station-cli && CARGO_TARGET_DIR=$(SCLCARGO) RUSTUP_TOOLCHAIN=$(STATION_RUST) cargo build --release --offline --locked

# Corpus : moins de 100 Mo, écrit dans le dossier de compilation.
$(SCLCORPUS): oracle-station-cli
	@mkdir -p $(SCLBUILD)
	$(SCLORACLE) > $(SCLCORPUS).tmp && mv $(SCLCORPUS).tmp $(SCLCORPUS)

corpus-station-cli: $(SCLCORPUS)

station-rust-cli:
	$(ST_RUST_GARDE)
	cd $(ST16RUST) && CARGO_TARGET_DIR=$(SCLCARGO) RUSTUP_TOOLCHAIN=$(STATION_RUST) cargo build --release --offline --locked -p rtkc-station

.PHONY: test-reglage-recepteur test-reglage-accueil
test-reglage-accueil: $(BUILD)/rtkc-station
	$(SCLSANS) python3 -I station-cli/banc/reglage_accueil.py $(abspath $(BUILD)/rtkc-station)

test-reglage-recepteur: $(BUILD)/rtkc-station
	$(SCLSANS) python3 -I station-cli/banc/reglage_auto.py $(abspath $(BUILD)/rtkc-station)

banc-station-cli: station-rust-cli
	$(MAKE) -s BUILD=$(SCLBUILD) station-cli
	$(SCLBANC) $(CURDIR)/$(SCLBUILD) $(SCLBANC_PREFIXE)

test-station-cli: corpus-station-cli
	$(SCLSANS) python3 -I station-cli/banc/essai_ports.py
	$(MAKE) -s BUILD=$(SCLBUILD) station-cli
	$(SCLBUILD)/test_station_cli $(SCLCORPUS)
	$(MAKE) -s banc-station-cli

normes-station-cli: corpus-station-cli station-rust-cli
	@set -e; for cc in $(NORMES_CC); do \
	  echo "== station (tranche 2, point 7, exécutable) : $$cc -std=c23"; \
	  $(MAKE) -s CC=$$cc BUILD=$(SCLBUILD)/normes-$$cc station-cli; \
	  $(SCLBUILD)/normes-$$cc/test_station_cli -q $(SCLCORPUS); \
	  $(SCLBANC) $(CURDIR)/$(SCLBUILD)/normes-$$cc; \
	done

asan-station-cli: corpus-station-cli station-rust-cli
	$(MAKE) -s BUILD=$(SCLBUILD)/asan OPT="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all" \
		LDFLAGS="-fsanitize=address,undefined" station-cli
	$(STRUN) $(SCLBUILD)/asan/test_station_cli -q $(SCLCORPUS)
	@set -e; d=$(CURDIR)/$(SCLBUILD)/asan/banc-$$(date +%s%N); mkdir -p $$d; \
	  ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:log_path=$$d/asan \
	  UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
	  $(SCLBANC) $(CURDIR)/$(SCLBUILD)/asan; \
	  if ls $$d/asan* >/dev/null 2>&1; then cat $$d/asan*; exit 1; fi

SCLVG_N ?= 300
valgrind-station-cli: corpus-station-cli station-rust-cli
	@command -v valgrind >/dev/null || { echo "valgrind absent"; exit 1; }
	$(MAKE) -s BUILD=$(SCLBUILD)/vg OPT="-O1 -g" station-cli
	awk -F '\t' 'n[$$1]++ < $(SCLVG_N)' $(SCLCORPUS) > $(SCLBUILD)/corpus-station-cli-vg.txt
	@# Enfants arrêtés net par l'essai des coupures : muets. Le même code passe entier dans le parent.
	valgrind -q --error-exitcode=99 --leak-check=full --show-leak-kinds=all --errors-for-leak-kinds=all \
		--child-silent-after-fork=yes \
		$(SCLBUILD)/vg/test_station_cli -q $(SCLBUILD)/corpus-station-cli-vg.txt
	@set -e; d=$(CURDIR)/$(SCLBUILD)/vg/banc-$$(date +%s%N); mkdir -p $$d; \
	  SCL_VALGRIND="valgrind --vgdb=no -q --leak-check=full --suppressions=$(CURDIR)/station-reseau/banc/valgrind.supp \
	    --suppressions=$(CURDIR)/station-cli/banc/valgrind.supp \
	    --show-leak-kinds=all --errors-for-leak-kinds=all --trace-children=no --child-silent-after-fork=yes \
	    --log-file=$$d/vg-%p.log" $(SCLBANC) $(CURDIR)/$(SCLBUILD)/vg; \
	  if grep -l . $$d/vg-*.log >/dev/null 2>&1; then cat $$d/vg-*.log; exit 1; fi

# libFuzzer (clang, ASan + UBSan) : une cible par entrée lue, numérotée dans
# station-cli/fuzz/fz_cli.c ; graines versionnées dans station-cli/fuzz/graines/<cible>.
SCLFUZZ_TOUTES := scl_args scl_save scl_invitation scl_journal scl_toml scl_reponses scl_sauvegarde scl_doublure scl_rxreq scl_flux scl_doublure_fw
SCLFUZZ_CIBLES ?= $(SCLFUZZ_TOUTES)
fuzz-station-cli: $(SRFUZZ_UI)
	@mkdir -p $(SCLBUILD)/fuzz
	@set -e; for c in $(SCLFUZZ_CIBLES); do \
	  k=$$(echo "$(SCLFUZZ_TOUTES)" | tr ' ' '\n' | grep -nx "$$c" | cut -d: -f1); k=$$((k-1)); \
	  clang $(FUZZ_FLAGS) -DFZ_CIBLE=$$k station-cli/fuzz/fz_cli.c $(sort $(SRSRCS) $(SRXSRCS) $(SPFUZZ)) $(SRFUZZ_UI) $(STSRCS) $(ESRCS) $(SRCS) $(SCLLIBS) -lm -o $(SCLBUILD)/fuzz/fz_$$c; \
	  mkdir -p $(SCLBUILD)/fuzz/corpus-$$c; \
	  if ! $(SCLBUILD)/fuzz/fz_$$c -max_total_time=$(FUZZ_SECONDS) -max_len=8192 -rss_limit_mb=2048 \
	       -artifact_prefix=$(SCLBUILD)/fuzz/ -print_final_stats=1 $(SCLBUILD)/fuzz/corpus-$$c station-cli/fuzz/graines/$$c \
	       > $(SCLBUILD)/fuzz/fz_$$c.log 2>&1; then \
	    tail -n 40 $(SCLBUILD)/fuzz/fz_$$c.log; exit 1; fi; \
	  echo "fz_$$c : $$(grep -E '^stat::number_of_executed_units' $(SCLBUILD)/fuzz/fz_$$c.log | tr -s ' ') ; aucun plantage en $(FUZZ_SECONDS) s"; \
	done

fuzz-station: fuzz-station-cli
# Hors de la parité (Station Rust absente) : station/sans-rust.mk.
ifneq ($(ST_RUST_LA),)
normes-station: normes-station-cli
asan-station: asan-station-cli
valgrind-station: valgrind-station-cli
test-station: test-station-cli
endif
