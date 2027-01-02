# SPDX-License-Identifier: AGPL-3.0-or-later
# Makefile de c_port/ dans le dépôt séparé de la Station C (posé par
# scripts/separation-station/exporter.sh du dépôt du hub ; variante « oracle/ »).
#
# Même socle que c_port/Makefile du dépôt du hub (options, règles des bibliothèques gnss-codec et
# gnss-engine, banc d'essai commun), sans le hub, le rover ni la station virtuelle. Les cibles de
# la Station viennent, inchangées, des fichiers station*/*.mk.
#
#   make                 toute la Station C (bibliothèques, essais, rtkc-station[-master])
#   make test            oracles Rust -> corpus -> comparaison, puis les bancs (= test-station)
#   make normes          gcc-14 et clang 18, -std=c23 -Werror, puis les corpus
#   make asan            ASan + UBSan, fuites comprises
#   make valgrind        valgrind (corpus échantillonnés)
#   make fuzz            libFuzzer sur chaque entrée lue (FUZZ_SECONDS par cible)
#   make clean

CC      ?= gcc-14
ifeq ($(origin CC),default)
CC      := gcc-14
endif
CSTD    := c23
WARN    := -std=$(CSTD) -Wall -Wextra -Wpedantic -Werror
# -ffp-contract=off : aucune fusion multiplication-addition implicite, pour l'égalité au bit
# près avec le Rust.
OPT     ?= -O2
CFLAGS  += $(WARN) $(OPT) -ffp-contract=off -Iinclude $(EXTRA_CFLAGS)
LDLIBS  += -lm

BUILD   ?= build
# ---- gnss-codec (socle) ----
SRCS    := $(filter-out src/gc_rtcm_full.c,$(wildcard src/*.c))
OBJS    := $(patsubst src/%.c,$(BUILD)/obj/%.o,$(SRCS))
LIB     := $(BUILD)/libgnss_codec.a
HDRS    := $(wildcard include/gnss_codec/*.h include/gc_test/*.h include/c_port/*.h)
# ---- gnss-engine (socle) ----
ESRCS   := $(wildcard engine/src/*.c)
EOBJS   := $(patsubst engine/src/%.c,$(BUILD)/eobj/%.o,$(ESRCS))
ELIB    := $(BUILD)/libgnss_engine.a
EHDRS   := $(HDRS) $(wildcard include/gnss_engine/*.h include/ge_test/*.h engine/src/*.h)

.PHONY: all test check-igs-ssr normes asan valgrind fuzz clean

all: station station-reseau station-rinex station-chaines station-diag station-miseenroute \
     station-appairage station-cli station-majour station-antennes station-osnma station-pride station-position

$(BUILD)/obj/%.o: src/%.c $(HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

# Banc d'essai commun (tests/harness.c) : lit un corpus et appelle les fonctions de chaque module.
$(BUILD)/tobj/%.o: tests/%.c $(HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

# Isoler VFPv4 dans un seul objet. Le reste du programme fonctionne aussi sur Cortex-A9.
$(BUILD)/eobj/cp_fma_arm.o: engine/src/cp_fma_arm.c $(EHDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(if $(filter arm%,$(shell $(CC) $(CFLAGS) -dumpmachine)),-mfpu=vfpv4-d16) -c $< -o $@

$(BUILD)/eobj/%.o: engine/src/%.c $(EHDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(LIB): $(OBJS)
	@rm -f $@
	ar rcs $@ $^

$(ELIB): $(EOBJS)
	@rm -f $@
	ar rcs $@ $^

# Cibles générales : les fichiers station*/*.mk y ajoutent leurs prérequis.
NORMES_CC ?= gcc-14 clang
$(BUILD)/tobj/test_igs_ssr.o: $(EHDRS)

$(BUILD)/test_igs_ssr: $(BUILD)/tobj/test_igs_ssr.o $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(LDLIBS) -o $@

check-igs-ssr: $(BUILD)/test_igs_ssr
	$(BUILD)/test_igs_ssr

test: check-igs-ssr
normes:
asan:
valgrind:
fuzz:

# Toutes les cibles de fuzz s'éditent (aucune n'est jouée) : un fichier oublié d'une règle se voit en deux minutes.
.PHONY: controle-fuzz-construit
controle-fuzz-construit:
	python3 -I ../tools/controle_fuzz.py
test: controle-fuzz-construit

# libFuzzer (clang, ASan + UBSan). Le moteur libFuzzer se lie à libstdc++ : on désigne à clang une
# installation de GCC qui l'a.
FUZZ_SECONDS ?= 30
FUZZ_GCC_DIR ?= $(patsubst %/,%,$(dir $(lastword $(wildcard /usr/lib/gcc/x86_64-linux-gnu/*/libstdc++.so))))
FUZZ_FLAGS   := -std=$(CSTD) -Wall -Wextra -Wpedantic -Werror -O1 -g -ffp-contract=off -Iinclude \
                -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all \
                $(if $(FUZZ_GCC_DIR),--gcc-install-dir=$(FUZZ_GCC_DIR))

clean:
	rm -rf build $(ST16BUILD)

# Station Rust de référence (oracles des preuves) : sous ../oracle dans ce dépôt, jamais livrée.
ST16RUST := ../oracle

# ---- Station C ----
include station/station.mk
include station-reseau/reseau.mk
include station-rinex/rinex.mk
include station-chaines/chaines.mk
include station-diag/diag.mk
include station-miseenroute/miseenroute.mk
include station-appairage/appairage.mk
include station-cli/cli.mk
include station-majour/majour.mk
include station-antennes/antennes.mk
include station-osnma/osnma.mk
include station-pride/pride.mk
include station-position/position.mk

include $(sort $(wildcard station/controle/*.mk))
