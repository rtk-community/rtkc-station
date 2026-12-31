# Lot A, tranche 2 (moteur des chaînes) : port C23 sur libevent 2.1 de input.rs, output.rs, de la
# boucle `route` et de `start_pipeline` de lib.rs, de pipeline.rs (moteur), localcaster.rs,
# complete.rs et du client et de la source de crates/ntrip ; l'exécutable C lance en plus la
# tâche RINEX et les boucles de fond (sigqual, fluxhist, etats). Inclus par le Makefile de c_port ;
# dossier de compilation propre (SCBUILD, build-station16/chaines par défaut), oracle Rust séparé
# (oracle-station-chaines, cible Cargo dans $(SCBUILD)/cargo).
#   make station-chaines          bibliothèque, test_station_chaines, exécutables
#   make essai-compteurs-caster   compte des clients du caster local, sans réseau
#   make test-station-chaines     oracle -> corpus -> comparaison, puis le banc des chaînes et
#                                 l'essai de la position de la base
#   make essai-position-base      vraie Station C seule, en 2 min 20 : pourquoi la 1005 ou la 1006
#                                 part ou non sur chaque sortie (faux récepteurs, faux casters)
#   make essai-serie-age          vraie Station C seule, en 1 min 30 : une sortie série bloquée ou trop
#                                 lente ne livre jamais de vieilles corrections (pseudo-terminaux)
#   make essai-secours-rinex      vraie Station C seule, en 1 min : chaque fichier RINEX porte l'antenne et
#                                 la position de la base qui l'a mesuré, secours compris
#   make essai-place              vraie Station C seule, en 5 min : disque des enregistrements qui se remplit,
#                                 pause ou anciens jours effacés selon le choix, diffusion jamais arrêtée
#   make essai-reserve            vraie Station C seule, en 9 min : place gardée pour le système et la Station,
#                                 jamais prise par les enregistrements
#   make essai-enregistrement-muet vraie Station C seule, en 3 min : disque des enregistrements qui ne répond
#                                 plus, diffusion, page et autres disques jamais arrêtés
#   make banc-station-chaines     banc : exécutables Rust et C sur 127.0.0.1 (faux récepteurs,
#                                 faux casters, rovers, pty)
#   make normes-station-chaines   gcc-14 et clang 18 en -std=c23 -Werror, corpus et banc
#   make asan-station-chaines     ASan + UBSan (fuites comprises) : corpus et banc
#   make valgrind-station-chaines valgrind : corpus échantillonné et banc
#   make fuzz-station-chaines     libFuzzer (clang) sur chaque nouvelle entrée lue
# Les cibles normes-station, asan-station, valgrind-station, fuzz-station et test-station les
# appellent aussi.

SCBUILD    ?= $(ST16BUILD)/chaines
SCSRCS     := $(wildcard station-chaines/src/*.c)
SCOBJS     := $(patsubst station-chaines/src/%.c,$(BUILD)/scobj/%.o,$(SCSRCS))
SCTSRCS    := $(wildcard station-chaines/tests/*.c)
SCTOBJS    := $(patsubst station-chaines/tests/%.c,$(BUILD)/sctobj/%.o,$(SCTSRCS)) $(BUILD)/tobj/harness.o
SCLIB      := $(BUILD)/libstation_chaines.a
SCTOBJS += $(BUILD)/sctobj/rejeu_ids.o
SCTEST     := $(BUILD)/test_station_chaines
SCHDRS     := $(SRHDRS) $(wildcard station-chaines/src/*.h station-chaines/tests/*.h)
SCLIBS     := $(SRLIBS) -lpthread
SCTOBJS += $(BUILD)/sctobj/rejeu_route.o
SCORACLE_DIR ?= $(ST16CARGO)
SCORACLE   := $(SCORACLE_DIR)/release/station-chaines-oracle
SCCORPUS   := $(SCBUILD)/corpus-station-chaines.txt
SCRUST_DIR ?= $(SRRUST_DIR)
SCBANC     = python3 -I station-chaines/banc/chaines.py $(SCRUST_DIR)/release/rtkc-station

.PHONY: station-chaines oracle-station-chaines corpus-station-chaines test-station-chaines banc-station-chaines jeux-station-chaines \
        essai-position-base essai-serie-age essai-secours-rinex essai-arret-enregistrement essai-enregistrement-muet essai-place essai-reserve normes-station-chaines asan-station-chaines valgrind-station-chaines fuzz-station-chaines

$(BUILD)/scobj/%.o: station-chaines/src/%.c $(SCHDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/sctobj/%.o: station-chaines/tests/%.c $(SCHDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

# Le banc compare les deux décisions de début d'époque au même flux.
$(BUILD)/sctobj/rejeu_route.o: station-chaines/src/st_route.c $(SCHDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -DST_REPLAY_BOUNDARY -c $< -o $@

$(SCLIB): $(SCOBJS)
	@rm -f $@
	ar rcs $@ $^

# Le banc compare les deux attributions RTCM au même flux.
$(BUILD)/sctobj/rejeu_ids.o: station-reseau/src/st_pipeline.c $(SCHDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -DST_REPLAY_IDS -c $< -o $@

$(SCTEST): $(SCTOBJS) $(SCLIB) $(SRXLIB) $(SRLIB) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) $(SCTOBJS) $(SCLIB) $(SRXLIB) $(SRLIB) $(STLIB) $(ELIB) $(LIB) $(SCLIBS) $(LDLIBS) -o $@

station-chaines: $(SCLIB) $(SCTEST) $(SRBIN) $(SRBINM)

.PHONY: essai-compteurs-caster
$(BUILD)/test_compteurs_caster: station-chaines/banc/compteurs_caster.c $(SCLIB) $(SRXLIB) $(SRLIB) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(SCLIBS) $(LDLIBS) -o $@

essai-compteurs-caster: $(BUILD)/test_compteurs_caster
	$(STRUN) $<

# Exécution à partir de c_port, uniquement dans le banc isolé.
.PHONY: banc-ressources
DUREE ?= 120
ARCHIVE ?= 0
banc-ressources: station-chaines/banc/ressources.c $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) -DLENGTH=$(DUREE) $(if $(filter 1,$(ARCHIVE)),-DARCHIVE) $^ $(LDLIBS) -o $(BUILD)/ressources
	unshare -rn python3 -I station-miseenroute/banc/sans-reseau $(BUILD)/ressources "$(AVANT)" "$(APRES)"

oracle-station-chaines:
	$(ST_RUST_GARDE)
	cd oracle-station-chaines && CARGO_TARGET_DIR=$(SCORACLE_DIR) RUSTUP_TOOLCHAIN=$(STATION_RUST) cargo build --release --offline --locked

$(SCCORPUS): oracle-station-chaines
	@mkdir -p $(SCBUILD)
	$(SCORACLE) > $(SCCORPUS).tmp && mv $(SCCORPUS).tmp $(SCCORPUS)

corpus-station-chaines: $(SCCORPUS)

# Comparer les lignes entières, version du champ Server comprise. Le binaire
# distribué continue de porter station/VERSION. Le gel historique reste distinct.
# Version annoncée par la référence : celle de son manifeste.
ST_VERSION_ORACLE ?= $(shell sed -n 's/^version = "\([^"]*\)"/\1/p' ../oracle/Cargo.toml | head -n 1)
.PHONY: test-parite-chaines
test-parite-chaines: corpus-station-chaines
	@test -n "$(ST_VERSION_ORACLE)" || { echo "Version de référence absente"; exit 1; }
	$(MAKE) -s BUILD=$(SCBUILD)/parite ST_VERSION=$(ST_VERSION_ORACLE) $(SCBUILD)/parite/test_station_chaines
	$(STRUN) $(SCBUILD)/parite/test_station_chaines -q $(SCCORPUS)

# Jeux du banc : produits par l'oracle s'ils manquent (dossier ST_JEUX, comme le banc).
ST_JEUX ?= /tmp/essai-0/sc-jeux
export ST_JEUX
jeux-station-chaines: oracle-station-chaines
	@test -d $(ST_JEUX) || $(SCORACLE) --jeux $(ST_JEUX)

banc-station-chaines: station-rust-reseau jeux-station-chaines
	$(MAKE) -s BUILD=$(SCBUILD) station-chaines
	$(SCBANC) $(CURDIR)/$(SCBUILD)/rtkc-station $(SCBANC_PREFIXE)

test-station-chaines: corpus-station-chaines
	$(MAKE) -s BUILD=$(SCBUILD) station-chaines
	$(MAKE) -s BUILD=$(SCBUILD) essai-compteurs-caster
	$(SCBUILD)/test_station_chaines $(SCCORPUS)
	$(MAKE) -s test-parite-chaines
	$(MAKE) -s banc-station-chaines
	$(MAKE) -s BUILD=$(SCBUILD) banc-ressources DUREE=5 AVANT=$(SCBUILD)/rtkc-station APRES=$(SCBUILD)/rtkc-station
	$(MAKE) -s BUILD=$(SCBUILD) essai-routage-rtcm
	$(MAKE) -s BUILD=$(SCBUILD) essai-position-base
	$(MAKE) -s BUILD=$(SCBUILD) essai-temoin-rtk
	$(MAKE) -s BUILD=$(SCBUILD) essai-serie-age
	$(MAKE) -s BUILD=$(SCBUILD) essai-secours-rinex
	$(MAKE) -s BUILD=$(SCBUILD) essai-arret-enregistrement
	$(MAKE) -s BUILD=$(SCBUILD) essai-enregistrement-muet
	$(MAKE) -s BUILD=$(SCBUILD) essai-place
	$(MAKE) -s BUILD=$(SCBUILD) essai-connexion-pleine
	$(MAKE) -s BUILD=$(SCBUILD) essai-superviseur
	$(MAKE) -s BUILD=$(SCBUILD) essai-reserve
	$(MAKE) -s BUILD=$(SCBUILD) essai-endurance
	$(MAKE) -s BUILD=$(SCBUILD) test-delais-station

# Verdict « position de la base » (propre au C, constat A7) : six vraies Stations, dans un espace
# réseau sans sortie. Jouée par la CI avec test-station-chaines.
essai-position-base: station-chaines $(BUILD)/faux_recepteur
	unshare -rn python3 -I $(CURDIR)/station-miseenroute/banc/sans-reseau \
	  python3 -I station-chaines/banc/position_base.py --station $(BUILD)/rtkc-station \
	  --faux-recepteur $(BUILD)/faux_recepteur

SCGUARD := station-chaines/superviseur
.PHONY: essai-superviseur fuzz-superviseur
essai-superviseur: $(SCGUARD)/veille.c $(SCGUARD)/essai.c $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(LDLIBS) -o $(BUILD)/essai-superviseur
	$(BUILD)/essai-superviseur

fuzz-superviseur:
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all $(SCGUARD)/veille.c $(SCGUARD)/fuzz.c -o $(BUILD)/fz-superviseur
	$(BUILD)/fz-superviseur -runs=200000 -max_len=4096 -print_final_stats=1

# Âge des corrections sur la sortie série (propre au C). Jouée par la CI avec test-station-chaines,
# et sous ASan avec asan-station-chaines.
$(BUILD)/ecriture_courte.so: station-chaines/banc/ecriture_courte.c
	@mkdir -p $(dir $@)
	$(CC) -std=c23 -Wall -Wextra -Wpedantic -Werror -O2 -fPIC -shared $< -o $@ -ldl

essai-serie-age: station-chaines $(BUILD)/ecriture_courte.so
	unshare -rn python3 -I $(CURDIR)/station-miseenroute/banc/sans-reseau \
	  python3 -I station-chaines/banc/serie_age.py --station $(BUILD)/rtkc-station \
	  --ecriture-courte $(BUILD)/ecriture_courte.so

# Secours par une base voisine et RINEX (propre au C). Jouée par la CI avec test-station-chaines, et sous ASan
# avec asan-station-chaines.
essai-secours-rinex: station-chaines $(BUILD)/faux_recepteur
	unshare -rn python3 -I $(CURDIR)/station-miseenroute/banc/sans-reseau \
	  python3 -I station-chaines/banc/secours_rinex.py --station $(BUILD)/rtkc-station \
	  --faux-recepteur $(BUILD)/faux_recepteur

# Enregistrement arrêté puis repris depuis la page, diffusion en marche (propre au C). Jouée par la CI avec
# test-station-chaines, et sous ASan avec asan-station-chaines.
essai-arret-enregistrement: station-chaines $(BUILD)/faux_recepteur
	unshare -rn python3 -I $(CURDIR)/station-miseenroute/banc/sans-reseau \
	  python3 -I station-chaines/banc/arret_enregistrement.py --station $(BUILD)/rtkc-station \
	  --faux-recepteur $(BUILD)/faux_recepteur
	unshare -rnm python3 -I $(CURDIR)/station-miseenroute/banc/sans-reseau \
	  python3 -I station-chaines/banc/arret_cas.py --station $(BUILD)/rtkc-station \
	  --faux-recepteur $(BUILD)/faux_recepteur

# Disque des enregistrements qui ne répond plus (propre au C). Jouée par la CI avec test-station-chaines, et sous ASan
# avec asan-station-chaines.
$(BUILD)/disque_muet.so: station-chaines/banc/disque_muet.c
	@mkdir -p $(dir $@)
	$(CC) -std=gnu23 -Wall -Wextra -Werror -O2 -fPIC -shared $< -o $@ -ldl

essai-enregistrement-muet: station-chaines $(BUILD)/faux_recepteur $(BUILD)/disque_muet.so
	unshare -rnm python3 -I $(CURDIR)/station-miseenroute/banc/sans-reseau \
	  python3 -I station-chaines/banc/enregistrement_muet.py --station $(BUILD)/rtkc-station \
	  --faux-recepteur $(BUILD)/faux_recepteur --muet $(BUILD)/disque_muet.so

# 50 séries de 1 240 trames, trois filtres en mémoire. Aucun accès réseau.
.PHONY: essai-routage-rtcm
$(BUILD)/rejeu-sorties: station-chaines/banc/rejeu_sorties.c $(SCLIB) $(SRLIB) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(SCLIBS) $(LDLIBS) -o $@
essai-routage-rtcm: $(BUILD)/rejeu-sorties
	$(STRUN) $<

# Contrôle sur tmpfs. Avec ST_CAPTURES_PLEIN=essai, vérifie aussi la page dans Chromium.
.PHONY: essai-connexion-pleine
$(BUILD)/test-connexion-pleine: station-chaines/banc/connexion_pleine.c $(SRBIN_LIBS) $(SRLIB) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) $< $(SRBIN_LIBS) $(SRLIB) $(SRBIN_LIBS) $(SRLIB) $(STLIB) $(ELIB) $(LIB) $(SRLIBS) -lpthread $(LDLIBS) -o $@
essai-connexion-pleine: $(BUILD)/rtkc-station $(BUILD)/test-connexion-pleine
	unshare -rnm python3 -I $(CURDIR)/station-miseenroute/banc/sans-reseau \
	  python3 -IB station-chaines/banc/connexion_pleine.py $(BUILD)/rtkc-station $(BUILD)/test-connexion-pleine

# Disque des enregistrements qui se remplit (propre au C), sur un petit disque en mémoire. Jouée par la CI avec
# test-station-chaines, et sous ASan avec asan-station-chaines.
.PHONY: essai-place
essai-place: station-chaines $(BUILD)/faux_recepteur
	unshare -rnm python3 -I $(CURDIR)/station-miseenroute/banc/sans-reseau \
	  python3 -I station-chaines/banc/place.py --station $(BUILD)/rtkc-station \
	  --faux-recepteur $(BUILD)/faux_recepteur

# Réserve du disque (propre au C), sur un petit disque en mémoire. Jouée par la CI avec test-station-chaines, et sous
# ASan avec asan-station-chaines.
essai-reserve: station-chaines $(BUILD)/faux_recepteur essai-hub-reserve
	unshare -rnm python3 -I $(CURDIR)/station-miseenroute/banc/sans-reseau \
	  python3 -I station-chaines/banc/reserve.py --station $(BUILD)/rtkc-station \
	  --faux-recepteur $(BUILD)/faux_recepteur

.PHONY: essai-hub-reserve
essai-hub-reserve: $(BUILD)/rtkc-station $(BUILD)/faux_recepteur
	unshare -rnm python3 -I $(CURDIR)/station-miseenroute/banc/sans-reseau \
	  python3 -I station/controle/contrat-hub.py "$(BUILD)/rtkc-station" "" --reserve "$(BUILD)/faux_recepteur"

normes-station-chaines: corpus-station-chaines station-rust-reseau jeux-station-chaines
	@set -e; for cc in $(NORMES_CC); do \
	  echo "== station (tranche 2, moteur des chaînes) : $$cc -std=c23"; \
	  $(MAKE) -s CC=$$cc BUILD=$(SCBUILD)/normes-$$cc station-chaines; \
	  $(SCBUILD)/normes-$$cc/test_station_chaines -q $(SCCORPUS); \
	  $(SCBANC) $(CURDIR)/$(SCBUILD)/normes-$$cc/rtkc-station; \
	  $(MAKE) -s CC=$$cc BUILD=$(SCBUILD)/normes-$$cc essai-temoin-rtk essai-endurance essai-superviseur; \
	done

asan-station-chaines: corpus-station-chaines station-rust-reseau jeux-station-chaines
	$(MAKE) -s BUILD=$(SCBUILD)/asan OPT="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all" \
		LDFLAGS="-fsanitize=address,undefined" station-chaines
	$(STRUN) $(SCBUILD)/asan/test_station_chaines -q $(SCCORPUS)
	@set -e; d=$(CURDIR)/$(SCBUILD)/asan/banc-$$(date +%s%N); mkdir -p $$d; \
	  ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:log_path=$$d/asan \
	  UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
	  $(SCBANC) $(CURDIR)/$(SCBUILD)/asan/rtkc-station; \
	  $(MAKE) -s BUILD=$(SCBUILD)/asan OPT="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all" \
	    LDFLAGS="-fsanitize=address,undefined" essai-serie-age essai-secours-rinex essai-arret-enregistrement essai-enregistrement-muet essai-place essai-reserve essai-temoin-rtk essai-endurance; \
	  if ls $$d/asan* >/dev/null 2>&1; then cat $$d/asan*; exit 1; fi

# Hors du programme installé. Essai court, 30 jours d'horloge simulée ou
# 30 jours à cadence réelle. Les deux derniers ne sont jamais automatiques.
.PHONY: essai-endurance endurance-30j endurance-temps-reel
endurance-30j: DUREE_ENDURANCE = 2592000
endurance-temps-reel: DUREE_ENDURANCE = 2592000
endurance-temps-reel: TEMPS_REEL = 1
DUREE_ENDURANCE ?= 7200
TEMPS_REEL ?= 0
essai-endurance endurance-30j endurance-temps-reel: $(SCLIB) $(SRXLIB) $(SRLIB) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) -DSECONDS=$(DUREE_ENDURANCE) -DPACED=$(TEMPS_REEL) \
	  station-chaines/banc/endurance.c $^ $(SCLIBS) $(LDLIBS) -o $(BUILD)/$@
	$(STRUN) $(BUILD)/$@

# valgrind : au plus SCVG_N cas de chaque fonction (tous passent sous AddressSanitizer), puis le
# banc avec l'exécutable C sous valgrind (suppression versionnée de station-reseau).
SCVG_N ?= 150
# Scénarios du banc sous valgrind : ceux dont l'issue ne dépend pas de la vitesse de l'exécutable
# (le rejeu en pty et la conversion SBF, dix fois plus lents sous valgrind, tournent sous ASan).
SCVG_SCENARIOS ?= tcp-rtcm,ntrip-ubx,ntrip-fin,ntrip-bizarre,erreurs,flux,branchement,branchement-ajout
valgrind-station-chaines: corpus-station-chaines station-rust-reseau jeux-station-chaines
	@command -v valgrind >/dev/null || { echo "valgrind absent"; exit 1; }
	$(MAKE) -s BUILD=$(SCBUILD)/vg OPT="-O1 -g" station-chaines
	awk -F '\t' 'n[$$1]++ < (($$1 == "sc_sink" || $$1 == "sc_route") ? 60 : $(SCVG_N))' $(SCCORPUS) > $(SCBUILD)/corpus-station-chaines-vg.txt
	valgrind -q --error-exitcode=99 --leak-check=full --show-leak-kinds=all --errors-for-leak-kinds=all \
		$(SCBUILD)/vg/test_station_chaines -q $(SCBUILD)/corpus-station-chaines-vg.txt
	@set -e; d=$(CURDIR)/$(SCBUILD)/vg/banc-$$(date +%s%N); mkdir -p $$d; \
	  SC_SCENARIOS=$(SCVG_SCENARIOS) $(SCBANC) $(CURDIR)/$(SCBUILD)/vg/rtkc-station valgrind -q --leak-check=full \
	    --suppressions=$(CURDIR)/station-reseau/banc/valgrind.supp \
	    --show-leak-kinds=all --errors-for-leak-kinds=all --log-file=$$d/vg-%p.log; \
	  if grep -l . $$d/vg-*.log >/dev/null 2>&1; then cat $$d/vg-*.log; exit 1; fi

# Banc déporté. Aucune liaison avec le démon.
.PHONY: temoin-rtk essai-temoin-rtk fuzz-temoin-rtk
temoin-rtk: $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) station-chaines/banc/temoin.c $< $(LDLIBS) -o $(BUILD)/temoin-rtk

essai-temoin-rtk: $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) -DTEST_TEMOIN station-chaines/banc/temoin.c $< $(LDLIBS) -o $(BUILD)/test_temoin
	$(STRUN) $(BUILD)/test_temoin
	$(MAKE) -s BUILD=$(BUILD) temoin-rtk
	python3 -I station-chaines/banc/essai_temoin.py $(BUILD)/temoin-rtk

fuzz-temoin-rtk: $(LIB)
	clang $(FUZZ_FLAGS) -DFUZZ_TEMOIN station-chaines/banc/temoin.c $< $(LDLIBS) -o $(BUILD)/fz_temoin
	mkdir -p $(BUILD)/graines-temoin
	$(BUILD)/fz_temoin -max_total_time=$(FUZZ_SECONDS) -max_len=512 $(BUILD)/graines-temoin station-chaines/banc/gga

# libFuzzer (clang, ASan + UBSan) : une cible par entrée lue, numérotée dans
# station-chaines/fuzz/fz_chaines.c ; graines versionnées dans station-chaines/fuzz/graines/<cible>.
# sc_lc_requete : équivalent C de la cible Rust localcaster_request (fuzz/fuzz_targets).
SCFUZZ_TOUTES := sc_lcaster sc_sink sc_route sc_ntrip sc_hotplug sc_receivers sc_lc_requete
SCFUZZ_CIBLES ?= $(SCFUZZ_TOUTES)
# Cibles à part, chacune avec son propre fichier (fuzz/fz_<nom>.c).
SCFUZZ_SEULS ?= capture imu
fuzz-station-chaines: $(SRVIGIE_C)
	@mkdir -p $(SCBUILD)/fuzz
	@set -e; for c in $(SCFUZZ_CIBLES); do \
	  k=$$(echo "$(SCFUZZ_TOUTES)" | tr ' ' '\n' | grep -nx "$$c" | cut -d: -f1); k=$$((k-1)); \
	  clang $(FUZZ_FLAGS) -DFZ_CIBLE=$$k station-chaines/fuzz/fz_chaines.c $(filter-out station-reseau/src/st_api.c station-reseau/src/st_restauration.c station-reseau/src/st_ui.c station-cli/src/%,$(sort $(SCSRCS) $(SRSRCS) $(SRXSRCS))) $(STSRCS) $(ESRCS) $(SRCS) $(SCLIBS) -lm -o $(SCBUILD)/fuzz/fz_$$c; \
	  mkdir -p $(SCBUILD)/fuzz/corpus-$$c; \
	  if ! $(SCBUILD)/fuzz/fz_$$c -max_total_time=$(FUZZ_SECONDS) -max_len=8192 -rss_limit_mb=2048 \
	       -artifact_prefix=$(SCBUILD)/fuzz/ -print_final_stats=1 $(SCBUILD)/fuzz/corpus-$$c station-chaines/fuzz/graines/$$c \
	       > $(SCBUILD)/fuzz/fz_$$c.log 2>&1; then \
	    tail -n 40 $(SCBUILD)/fuzz/fz_$$c.log; exit 1; fi; \
	  echo "fz_$$c : $$(grep -E '^stat::number_of_executed_units' $(SCBUILD)/fuzz/fz_$$c.log | tr -s ' ') ; aucun plantage en $(FUZZ_SECONDS) s"; \
	done
	$(MAKE) -s CC=clang BUILD=$(SCBUILD)/fuzz fuzz-superviseur
	@set -e; for c in $(SCFUZZ_SEULS); do \
	  clang $(FUZZ_FLAGS) station-chaines/fuzz/fz_$$c.c $(STSRCS) $(ESRCS) $(SRCS) $(SCLIBS) -lm -o $(SCBUILD)/fuzz/fz_$$c; \
	  mkdir -p $(SCBUILD)/fuzz/corpus-$$c; \
	  if ! $(SCBUILD)/fuzz/fz_$$c -max_total_time=$(FUZZ_SECONDS) -max_len=8192 -rss_limit_mb=2048 \
	       -artifact_prefix=$(SCBUILD)/fuzz/ $(SCBUILD)/fuzz/corpus-$$c > $(SCBUILD)/fuzz/fz_$$c.log 2>&1; then \
	    tail -n 40 $(SCBUILD)/fuzz/fz_$$c.log; exit 1; fi; \
	  echo "fz_$$c : aucun plantage en $(FUZZ_SECONDS) s"; \
	done

fuzz-station: fuzz-station-chaines
# Hors de la parité (Station Rust absente) : station/sans-rust.mk.
ifneq ($(ST_RUST_LA),)
normes-station: normes-station-chaines
asan-station: asan-station-chaines
valgrind-station: valgrind-station-chaines
test-station: test-station-chaines
endif
