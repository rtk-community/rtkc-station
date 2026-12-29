# Lot A, tranche 1 : port C23 de crates/station-core (modules sans réseau). Inclus par le
# Makefile de c_port ; dossier de compilation propre (STBUILD, build-station16/station par défaut).
#   make station           bibliothèque libstation.a et build-station16/station/test_station (gcc-14)
#   make test-station      oracle Rust (oracle-station) -> corpus -> comparaison
#   make normes-station    gcc-14 et clang 18 en -std=c23 -Werror, puis le corpus
#   make asan-station      ASan + UBSan (fuites comprises)
#   make valgrind-station  valgrind sur le corpus (échantillonné, voir plus bas)
#   make fuzz-station      libFuzzer (clang) sur les entrées lues (JSON, ...)
# Les cibles générales normes, asan, valgrind, fuzz et test les appellent aussi.

# Dossiers de compilation de toute la Station sous build-station16/ ; cible Cargo commune (ST16CARGO).
ST16BUILD ?= build-station17
ST16CARGO ?= /tmp/essai-0/station16-target
# Racine de la Station Rust de référence (Cargo.toml, crates/), relative à c_port/ : celle du hub
# par défaut ; le dépôt Station, variante « oracle/ », la règle sur ../oracle.
ST16RUST  ?= ..
# Sortie du Rust (c_port/docs/station-sortie-du-rust.md, étape 1) : la Station Rust de référence
# est-elle là ? Sans elle, les cibles de parité (oracles, corpus, bancs Rust contre C) refusent de
# tourner en le disant (ST_RUST_GARDE), et normes-, asan-, valgrind- et test-station passent aux
# contrôles en C seul (station/sans-rust.mk). Jamais de réussite silencieuse.
ST_RUST_LA := $(wildcard $(ST16RUST)/crates/station-core/Cargo.toml)
# Ancienne interface (données, pas du Rust) : dans crates/station-core/src/ui tant que la crate est
# là, dans station-reseau/ui-ancienne ensuite (étape 3) ; servie tant que les pages Vigie de la
# Station ne sont pas faites. gen_ui.py, inchangé, la lit par une racine d'emprunt
# (station-reseau/ui_construire.py), qui écrit aussi bibliotheques.json depuis la ligne de liens C.
SRUI_DIR  ?= $(firstword $(wildcard station-reseau/ui-ancienne $(ST16RUST)/crates/station-core/src/ui))
ST_GEN_UI  = python3 -I station-reseau/ui_construire.py --racine $(abspath $(ST16RUST)) --ui $(SRUI_DIR) \
             --libs "$(SRLIBS) -lpthread $(LDLIBS)" --cc "$(CC)"
ST_RUST_GARDE = @test -f $(ST16RUST)/crates/station-core/Cargo.toml || { \
  echo "PARITÉ NON LANCÉE : Station Rust de référence absente ($(ST16RUST)/crates/station-core)."; \
  echo "Dernier résultat contre l'oracle : c_port/docs/station-parite-instantane.md ; contrôles C seuls : make test-station-c"; \
  exit 1; }
STBUILD   ?= $(ST16BUILD)/station
# Numéro de la Station : une seule source, station/VERSION (MAJEUR.MINEUR.CORRECTIF) ; en-tête
# include/station/st_version.h (ST_VERSION, donné ici à toutes les compilations, fuzz compris).
# `make`, `make all` et le paquet (station-paquet/construire.sh) construisent un programme qui annonce
# ce numéro (--version, User-Agent, annonces au hub, rapports) ; `make controle-version-station`
# (lancé par `make test`) le vérifie.
# Écart voulu, pour les seules preuves de parité : elles comparent la Station C au bit près à la
# Station Rust de référence, qui garde le numéro de son Cargo.toml. Quand un but de preuve est demandé
# (test*, normes*, asan*, valgrind*, fuzz*, banc-*, gel-*, corpus-*), et seulement alors, les
# programmes des preuves portent le numéro de l'oracle. ST_VERSION=X.Y.Z sur la ligne de commande
# l'emporte toujours. Le numéro choisi est exporté aux sous-make et noté dans $(BUILD)/st_version.txt :
# un changement de numéro recompile ce qui l'utilise.
# Version candidate : station/VERSION garde le numéro X.Y.Z ; le paquet d'une candidate
# (station-paquet/construire.sh) donne ST_VERSION=X.Y.Z-rc.N, et le programme annonce alors
# « X.Y.Z-rc.N » partout. N est un entier à partir de 1, sans zéro devant. La mise à jour signée
# compare les versions selon SemVer (st_update.c, comme la Station Rust) : X.Y.Z-rc.1 < … <
# X.Y.Z-rc.9 < X.Y.Z-rc.10 < X.Y.Z. La forme collée « rcN » est refusée : SemVer la compare comme
# un texte (« rc10 » avant « rc2 »). `make controle-version-station` construit aussi une
# candidate et vérifie ce qu'elle annonce.
ST_VERSION_PAQUET := $(strip $(file < station/VERSION))
ifeq ($(ST_VERSION_PAQUET),)
$(error numéro de la Station illisible : fichier station/VERSION absent ou vide)
endif
ST_VERSION_ORACLE := $(strip $(shell sed -n 's/^version = "\(.*\)"/\1/p' $(ST16RUST)/Cargo.toml 2>/dev/null | head -n 1))
ST_BUTS_PREUVE := test% normes% asan% valgrind% fuzz% banc-% gel-% corpus-%
ifneq ($(filter $(ST_BUTS_PREUVE),$(MAKECMDGOALS)),)
ST_VERSION ?= $(or $(ST_VERSION_ORACLE),$(ST_VERSION_PAQUET))
else
ST_VERSION ?= $(ST_VERSION_PAQUET)
endif
export ST_VERSION
ifneq ($(shell printf '%s' '$(ST_VERSION_PAQUET)' | grep -Ex '[0-9]+\.[0-9]+\.[0-9]+'),$(ST_VERSION_PAQUET))
$(error station/VERSION invalide : « $(ST_VERSION_PAQUET) » (MAJEUR.MINEUR.CORRECTIF attendu, sans suffixe))
endif
ifneq ($(shell printf '%s' '$(ST_VERSION)' | grep -Ex '[0-9]+\.[0-9]+\.[0-9]+(-rc\.[1-9][0-9]*)?'),$(ST_VERSION))
$(error ST_VERSION invalide : « $(ST_VERSION) » (MAJEUR.MINEUR.CORRECTIF, ou MAJEUR.MINEUR.CORRECTIF-rc.N avec N entier à partir de 1, attendu))
endif
CFLAGS     += -DST_VERSION='"$(ST_VERSION)"'
FUZZ_FLAGS += -DST_VERSION='"$(ST_VERSION)"'
ST_VERSION_TEMOIN := $(BUILD)/st_version.txt
$(shell mkdir -p $(BUILD) && { [ "$$(cat $(ST_VERSION_TEMOIN) 2>/dev/null)" = '$(ST_VERSION)' ] || printf '%s' '$(ST_VERSION)' > $(ST_VERSION_TEMOIN); })
.PHONY: version-station controle-version-station
version-station:
	@echo "$(ST_VERSION_PAQUET)"
# Le programme construit par défaut annonce le numéro de station/VERSION (--version) ; celui d'une
# version candidate annonce « X.Y.Z-rc.N » ; un suffixe qui fausserait l'ordre des mises à jour
# (forme collée « rcN », rc.0, zéro devant, autre mot) est refusé avant toute compilation.
ST_VERSION_CANDIDATE := $(ST_VERSION_PAQUET)-rc.1
controle-version-station:
	$(MAKE) -s ST_VERSION=$(ST_VERSION_PAQUET) BUILD=$(ST16BUILD)/version $(ST16BUILD)/version/rtkc-station
	@v="$$($(ST16BUILD)/version/rtkc-station --version)"; \
	  case "$$v" in *" $(ST_VERSION_PAQUET)") echo "version : « $$v », comme station/VERSION" ;; \
	  *) echo "ÉCHEC version : « $$v » au lieu de $(ST_VERSION_PAQUET) (station/VERSION)"; exit 1 ;; esac
	$(MAKE) -s ST_VERSION=$(ST_VERSION_CANDIDATE) BUILD=$(ST16BUILD)/version-candidate $(ST16BUILD)/version-candidate/rtkc-station
	@v="$$($(ST16BUILD)/version-candidate/rtkc-station --version)"; \
	  case "$$v" in *" $(ST_VERSION_CANDIDATE)") echo "version candidate : « $$v »" ;; \
	  *) echo "ÉCHEC version candidate : « $$v » au lieu de $(ST_VERSION_CANDIDATE)"; exit 1 ;; esac
	@for v in $(ST_VERSION_PAQUET)-rc.9 $(ST_VERSION_PAQUET)-rc.10 $(ST_VERSION_PAQUET)-rc.123; do \
	  $(MAKE) -s ST_VERSION=$$v BUILD=$(ST16BUILD)/version-refus version-station >/dev/null 2>&1 || { \
	    echo "ÉCHEC version : ST_VERSION=$$v refusé"; exit 1; }; \
	done; echo "version : rc.9, rc.10 et rc.123 acceptés"
	@for v in $(ST_VERSION_PAQUET)-rc1 $(ST_VERSION_PAQUET)-rc10 $(ST_VERSION_PAQUET)-rc.0 $(ST_VERSION_PAQUET)-rc.01 $(ST_VERSION_PAQUET)-rc. $(ST_VERSION_PAQUET)-rc $(ST_VERSION_PAQUET)-beta.1 $(ST_VERSION_PAQUET)-rc.1.1 v$(ST_VERSION_PAQUET); do \
	  if $(MAKE) -s ST_VERSION=$$v BUILD=$(ST16BUILD)/version-refus version-station >/dev/null 2>&1; then \
	    echo "ÉCHEC version : ST_VERSION=$$v accepté"; exit 1; fi; \
	done; echo "version : rc1 et rc10 (forme collée), rc.0, rc.01, « rc. », rc, beta.1, rc.1.1 et « v » devant refusés"
test: controle-version-station
STSRCS    := $(wildcard station/src/*.c)
STOBJS    := $(patsubst station/src/%.c,$(BUILD)/stobj/%.o,$(STSRCS))
STTSRCS   := $(wildcard station/tests/*.c)
STTOBJS   := $(patsubst station/tests/%.c,$(BUILD)/sttobj/%.o,$(STTSRCS)) $(BUILD)/tobj/harness.o
STLIB     := $(BUILD)/libstation.a
STTEST    := $(BUILD)/test_station
STHDRS    := $(EHDRS) $(wildcard include/station/*.h station/src/*.h station/tests/*.h) station/VERSION $(ST_VERSION_TEMOIN)
STLIBS    := -lcrypto -lz
STORACLE_DIR ?= $(ST16CARGO)
STORACLE  := $(STORACLE_DIR)/release/station-oracle
STCORPUS  := $(STBUILD)/corpus-station.txt
STRUN     := ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1

.PHONY: station oracle-station corpus-station test-station normes-station asan-station \
        valgrind-station fuzz-station fuzz-station-socle test-station-socle normes-station-socle \
        asan-station-socle valgrind-station-socle

# Les intervalles IDNA restent propres à chaque passe. Seuls les deux
# tableaux vérifiés octet pour octet par le programme hôte sont partagés.
$(BUILD)/gen/idna-identiques: station/controle/tables_idna.c station/src/st_idna_tables.h
	@mkdir -p $(dir $@)
	$(CC_HOTE) $(WARN) -O2 $< -o $@.tmp
	$@.tmp
	mv $@.tmp $@

$(BUILD)/stobj/st_url.o: $(BUILD)/gen/idna-identiques

.PHONY: essai-partage-idna
essai-partage-idna: $(BUILD)/stobj/st_url.o
	@nm $< | awk '/ [rR] IDNA_(MAP|NV)_(DATA|EXPL)$$/ { n++ } END { if (n != 2) exit 1 }'
	@echo "IDNA : un seul exemplaire de chaque table commune"

$(BUILD)/stobj/%.o: station/src/%.c $(STHDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/sttobj/%.o: station/tests/%.c $(STHDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(STLIB): $(STOBJS)
	@rm -f $@
	ar rcs $@ $^

$(STTEST): $(STTOBJS) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) $(STTOBJS) $(STLIB) $(ELIB) $(LIB) $(STLIBS) $(LDLIBS) -o $@

station: $(STLIB) $(STTEST)

oracle-station:
	$(ST_RUST_GARDE)
	cd oracle-station && CARGO_TARGET_DIR=$(STORACLE_DIR) RUSTUP_TOOLCHAIN=$(STATION_RUST) cargo build --release --offline --locked

$(STCORPUS): oracle-station
	@mkdir -p $(STBUILD)
	$(STORACLE) > $(STCORPUS).tmp && mv $(STCORPUS).tmp $(STCORPUS)

corpus-station: $(STCORPUS)

test-station-socle: corpus-station
	$(MAKE) -s BUILD=$(STBUILD) essai-partage-idna
	$(MAKE) -s BUILD=$(STBUILD) station
	$(STBUILD)/test_station $(STCORPUS)

NORMES_CC ?= gcc-14 clang
normes-station-socle: corpus-station
	@set -e; for cc in $(NORMES_CC); do \
	  echo "== station : $$cc -std=c23"; \
	  $(MAKE) -s CC=$$cc BUILD=$(STBUILD)/normes-$$cc station; \
	  $(STBUILD)/normes-$$cc/test_station -q $(STCORPUS); \
	done

asan-station-socle: corpus-station
	$(MAKE) -s BUILD=$(STBUILD)/asan OPT="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all" \
		LDFLAGS="-fsanitize=address,undefined" station
	$(STRUN) $(STBUILD)/asan/test_station -q $(STCORPUS)

# Paquets (statiques, musl) : parité au bit près contre l'oracle Rust construit pour musl, sur
# x86_64, aarch64 (qemu-aarch64) et armv7 (qemu-arm) ; choix et mesures dans
# docs/station-calculs-musl.md. Racines Alpine : celles de station-paquet/construire.sh.
MUSL_RACINE_X86_64 ?=
MUSL_RACINE_AARCH64 ?=
.PHONY: test-station-musl
test-station-musl:
	$(ST_RUST_GARDE)
	@test -f "$(MUSL_RACINE_X86_64)/usr/lib/libcrypto.a" || { echo "MUSL_RACINE_X86_64 : racine Alpine x86_64 (station-paquet/construire.sh x86_64)"; exit 1; }
	CARGO_TARGET_DIR=$(STORACLE_DIR) station/parite_musl.sh $(STBUILD)/musl $(abspath $(MUSL_RACINE_X86_64)) \
	  "$(if $(MUSL_RACINE_AARCH64),$(abspath $(MUSL_RACINE_AARCH64)))" "$(if $(ARMV7_RACINE),$(abspath $(ARMV7_RACINE)))"

# valgrind : on garde au plus STVG_N cas de chaque fonction, et 6 flux simulés st_sky (SPP à
# chaque époque, lent sous valgrind) ; tous passent sous AddressSanitizer.
STVG_N ?= 400
valgrind-station-socle: corpus-station
	@command -v valgrind >/dev/null || { echo "valgrind absent"; exit 1; }
	$(MAKE) -s BUILD=$(STBUILD)/vg OPT="-O1 -g" station
	awk -F '\t' '($$1 != "st_sky" && $$1 != "st_sigqual" && n[$$1]++ < $(STVG_N)) || (($$1 == "st_sky" || $$1 == "st_sigqual") && n[$$1]++ < 4)' $(STCORPUS) > $(STBUILD)/corpus-station-vg.txt
	valgrind -q --error-exitcode=99 --leak-check=full --show-leak-kinds=all --errors-for-leak-kinds=all \
		$(STBUILD)/vg/test_station -q $(STBUILD)/corpus-station-vg.txt

# libFuzzer (clang, ASan + UBSan) : une cible par entrée lue, numérotée dans station/fuzz/fz_station.c
# (rang dans STFUZZ_TOUTES) ; STFUZZ_CIBLES choisit celles qui sont jouées. Graines versionnées
# dans station/fuzz/graines/<cible>/ (lues seulement) ; le corpus grandit dans $(STBUILD)/fuzz.
# fuzz-station-socle : les cibles de station/ seules ; fuzz-station : elles et celles de chaque
# module (fuzz-station-<module>, ajoutées par les .mk des modules). La CI du dépôt de la Station
# lance chaque prérequis de fuzz-station dans sa propre tâche.
STFUZZ_TOUTES := st_json st_texte st_rapport st_sky st_toml st_ubx st_records st_tedit st_url st_intent st_keyrot st_rinex st_lease st_prov
STFUZZ_CIBLES ?= $(STFUZZ_TOUTES)
fuzz-station: fuzz-station-socle
fuzz-station-socle:
	@mkdir -p $(STBUILD)/fuzz
	@set -e; for c in $(STFUZZ_CIBLES); do \
	  k=$$(echo "$(STFUZZ_TOUTES)" | tr ' ' '\n' | grep -nx "$$c" | cut -d: -f1); k=$$((k-1)); \
	  clang $(FUZZ_FLAGS) -DFZ_CIBLE=$$k station/fuzz/fz_station.c $(STSRCS) $(ESRCS) $(SRCS) $(STLIBS) -lm -o $(STBUILD)/fuzz/fz_$$c; \
	  mkdir -p $(STBUILD)/fuzz/corpus-$$c; \
	  g=; if [ -d station/fuzz/graines/$$c ]; then g=station/fuzz/graines/$$c; fi; \
	  if ! $(STBUILD)/fuzz/fz_$$c -max_total_time=$(FUZZ_SECONDS) -max_len=8192 -rss_limit_mb=2048 \
	       -artifact_prefix=$(STBUILD)/fuzz/ -print_final_stats=1 $(STBUILD)/fuzz/corpus-$$c $$g > $(STBUILD)/fuzz/fz_$$c.log 2>&1; then \
	    tail -n 40 $(STBUILD)/fuzz/fz_$$c.log; exit 1; fi; \
	  echo "fz_$$c : $$(grep -E '^stat::number_of_executed_units' $(STBUILD)/fuzz/fz_$$c.log | tr -s ' ') ; aucun plantage en $(FUZZ_SECONDS) s"; \
	done

# Branchement sur les cibles générales (prérequis seulement : les recettes restent celles du
# Makefile).
normes: normes-station
asan: asan-station
valgrind: valgrind-station
fuzz: fuzz-station
test: test-station
ifneq ($(ST_RUST_LA),)
normes-station: normes-station-socle
asan-station: asan-station-socle
valgrind-station: valgrind-station-socle
test-station: test-station-socle
endif
