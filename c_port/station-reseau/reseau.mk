# Lot A, tranche 2 : port C23 du reste de crates/station-core et de crates/station (réseau, API
# HTTP sur libevent, lien vers le hub, surveillance, SNMP, interface…). Inclus par le Makefile de
# c_port ; dossier de compilation propre (SRBUILD, build-station16/reseau par défaut), oracle Rust
# séparé (oracle-station-reseau) et exécutable Rust de référence du banc, cible Cargo commune
# (ST16CARGO, /tmp/essai-0/station16-target par défaut).
#   make station-reseau          bibliothèque, test_station_reseau, rtkc-station(-master)
#   make test-station-reseau     oracle -> corpus -> comparaison, puis le banc de l'API
#   make banc-station-reseau     banc de l'API : Rust et C sur 127.0.0.1
#                                (et limites.py : limites de la page, Station C seule)
#                                (dont noms.py : résolution des noms, Station C seule)
#   make normes-station-reseau   gcc-14 et clang 18 en -std=c23 -Werror, corpus et banc
#   make asan-station-reseau     ASan + UBSan (fuites comprises) : corpus et banc
#   make valgrind-station-reseau valgrind : corpus échantillonné et banc
#   make fuzz-station-reseau     libFuzzer (clang) sur chaque entrée lue
# Les cibles normes-station, asan-station, valgrind-station, fuzz-station et test-station les
# appellent aussi.

SRBUILD   ?= $(ST16BUILD)/reseau
# L'appairage (station-appairage/src : protocole, session, inscription, relais) est compilé dans la
# même bibliothèque : l'API l'appelle et il appelle le client du hub.
SRSRCS    := $(wildcard station-reseau/src/*.c) $(wildcard station-appairage/src/*.c)
SROBJS    := $(patsubst station-appairage/src/%.c,$(BUILD)/srobj/%.o,$(patsubst station-reseau/src/%.c,$(BUILD)/srobj/%.o,$(SRSRCS))) $(BUILD)/srobj/st_vigie_ui.o
# Interface web : fichiers de l'ancienne interface (SRUI_DIR, station/station.mk) et la charte,
# engendrés en C ; bibliotheques.json tiré de la ligne de liens et de bibliotheques-c.tsv.
SRUI_SRC  := $(wildcard $(SRUI_DIR)/*) $(ST16RUST)/crates/charte/charte.css $(wildcard $(ST16RUST)/crates/charte/polices/*) \
             station-reseau/ui_construire.py station-reseau/bibliotheques-c.tsv
SRUI_C    := $(BUILD)/gen/st_ui_data.c
SRBIN     := $(BUILD)/rtkc-station
SRBINM    := $(BUILD)/rtkc-station-master
# Le banc commun au Hub possède son propre main (rapport-technique-check).
SRTSRCS   := $(filter-out station-reseau/tests/test_rapport_technique.c,$(wildcard station-reseau/tests/*.c))
SRTOBJS   := $(patsubst station-reseau/tests/%.c,$(BUILD)/srtobj/%.o,$(SRTSRCS)) $(BUILD)/tobj/harness.o
SRLIB     := $(BUILD)/libstation_reseau.a
SRTEST    := $(BUILD)/test_station_reseau
SRHDRS    := $(STHDRS) $(wildcard station-reseau/src/*.h station-reseau/src/*.inc station-reseau/tests/*.h)
# Jansson n'est appelé que par les sources du levé partagées avec le hub (c_port/leve) : lié seulement
# si elles sont là, pour que bibliotheques.json (station-reseau/bibliotheques-c.tsv) ne nomme que ce
# qui est lié.
SRLIBS    := -levent_extra -levent_openssl -levent_core -lssl -lcrypto -lz $(if $(wildcard leve/*.c),-ljansson)
SRORACLE_DIR ?= $(ST16CARGO)
SRORACLE  := $(SRORACLE_DIR)/release/station-reseau-oracle
SRCORPUS  := $(SRBUILD)/corpus-station-reseau.txt
SRRUST_DIR ?= $(ST16CARGO)
SRRUST    := $(SRRUST_DIR)/release/rtkc-station
# Le banc API lit un fichier RINEX des essais de gnss-engine, sous la racine de la Station Rust.
SRBANC    := ST_RUST_RACINE=$(abspath $(ST16RUST)) python3 -I station-reseau/banc/api.py $(SRRUST)
# Banc des alertes envoyées (notify.rs) : faux serveurs ntfy, webhook, HTTPS et SMTP.
SRBANC_AL := python3 -I station-reseau/banc/alertes.py $(SRRUST)
# Alertes jamais perdues ni répétées (Station C seule) : silence, canal en panne, redémarrage.
SRBANC_ALF := python3 -I station-reseau/banc/alertes_fiables.py
# Banc de la liaison au hub (hub.rs) : faux hub HTTP et HTTPS (AC du banc).
SRBANC_HUB := python3 -I station-reseau/banc/hub.py $(SRRUST)
# Limites de la page (Station C seule) : corps, connexions, travaux longs ; espace réseau privé.
SRBANC_LIM := unshare -rn python3 -I station-reseau/banc/limites.py
# Résolution des noms (Station C seule) : serveur de noms muet, nom à deux adresses dont la première
# est muette ; espace réseau et de montage privé.
SRBANC_NOMS := unshare -rnm python3 -I station-reseau/banc/noms.py

.PHONY: station-reseau oracle-station-reseau corpus-station-reseau test-station-reseau \
        normes-station-reseau asan-station-reseau valgrind-station-reseau fuzz-station-reseau \
        station-rust-reseau banc-station-reseau

$(BUILD)/srobj/%.o: station-reseau/src/%.c $(SRHDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/srobj/%.o: station-appairage/src/%.c $(SRHDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

# gmtime_r : musl ne la déclare qu'à la demande. Le fichier reste la copie exacte de celui du hub
# (rapport-technique.sha256) ; la demande se fait donc ici, pour lui seul.
$(BUILD)/srobj/rapport_technique.o: CFLAGS += -D_POSIX_C_SOURCE=200809L

$(BUILD)/srtobj/%.o: station-reseau/tests/%.c $(SRHDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(SRUI_C): station-reseau/gen_ui.py station-reseau/ui_unique.py $(SRUI_SRC)
	@mkdir -p $(dir $@)
	$(ST_GEN_UI) $@

# Interface Vigie de la Station C (décision du propriétaire du 15/12/2026 : l'interface est celle des
# programmes C23) : tout ce qui est dans station-reseau/vigie/ (pages .html, scripts .js, feuilles
# .css), la liste des pages faites (pages.js, écrite ici) et les polices de c_port/vigie/polices,
# intégrés au programme par vigie/embarquer.c (C23, sans #embed). Liste fermée à la construction :
# rien d'autre n'est servi, rien n'est lu sur le disque à l'exécution, rien ne vient de crates/.
SRVIGIE_DIR  := station-reseau/vigie
SRVIGIE_HTML := $(sort $(notdir $(wildcard $(SRVIGIE_DIR)/*.html)))
SRVIGIE_JS   := $(sort $(notdir $(wildcard $(SRVIGIE_DIR)/*.js)))
SRVIGIE_CSS  := $(sort $(notdir $(wildcard $(SRVIGIE_DIR)/*.css)))
ifneq ($(filter pages.js,$(SRVIGIE_JS)),)
$(error station-reseau/vigie/pages.js est écrit à la construction : ce nom est réservé)
endif
SRVIGIE_POLICES := BricolageGrotesque-variable.ttf IBMPlexSans-variable.ttf IBMPlexMono-Regular.ttf \
                   IBMPlexMono-Medium.ttf IBMPlexMono-SemiBold.ttf
SRVIGIE_LICENCES := OFL-BricolageGrotesque.txt OFL-IBMPlex.txt
# Fichiers produits : un seul exemplaire (dossier de SRBUILD), quel que soit le compilateur ; la table
# est aussi compilée par les cibles de fuzz qui compilent l'API (ajoutée à SRSRCS et, pour qu'elle
# soit produite avant elles, à SRUI_SRC, dont dépendent leurs fichiers d'interface).
SRVIGIE_GEN  := $(SRBUILD)/gen/vigie
SRVIGIE_PAGES := $(SRVIGIE_GEN)/pages.js
srvirgule    := ,
SRVIGIE_FICHIERS = $(foreach f,$(SRVIGIE_HTML),'$(f):text/html; charset=utf-8:$(SRVIGIE_DIR)/$(f)') \
                   $(foreach f,$(SRVIGIE_JS),'$(f):text/javascript; charset=utf-8:$(SRVIGIE_DIR)/$(f)') \
                   $(foreach f,$(SRVIGIE_CSS),'$(f):text/css; charset=utf-8:$(SRVIGIE_DIR)/$(f)') \
                   'pages.js:text/javascript; charset=utf-8:$(SRVIGIE_PAGES)' \
                   $(foreach f,$(SRVIGIE_POLICES),'polices/$(f):font/ttf:vigie/polices/$(f)') \
                   $(foreach f,$(SRVIGIE_LICENCES),'polices/$(f):text/plain; charset=utf-8:vigie/polices/$(f)')
SRVIGIE_DEPS = $(addprefix $(SRVIGIE_DIR)/,$(SRVIGIE_HTML) $(SRVIGIE_JS) $(SRVIGIE_CSS)) $(SRVIGIE_DIR) $(SRVIGIE_PAGES) \
               $(addprefix vigie/polices/,$(SRVIGIE_POLICES) $(SRVIGIE_LICENCES)) vigie/vigie_fichiers.h

# Pages faites, pour les liens de la coquille (coquille.js) : une page pas encore faite ouvre
# l'ancienne interface. Récrit quand une page est ajoutée ou retirée (date du dossier vigie/).
$(SRVIGIE_PAGES): $(SRVIGIE_DIR) station-reseau/reseau.mk
	@mkdir -p $(dir $@)
	printf '%s\n' '// SPDX-License-Identifier: AGPL-3.0-or-later' '// Écrit par station-reseau/reseau.mk : pages Vigie intégrées au programme.' \
	  'var VIGIE_PAGES = [$(subst $(eval) ,$(srvirgule),$(foreach f,$(SRVIGIE_HTML),"$(f)"))];' > $@.tmp
	mv $@.tmp $@

# Outil de construction (mêmes exigences que la Station). Il tourne sur la machine qui construit :
# en construction croisée (c_port/station-paquet/construire.sh), CC vise la Station et CC_HOTE
# reste le compilateur de la machine.
CC_HOTE ?= $(CC)
$(SRVIGIE_GEN)/embarquer: vigie/embarquer.c
	@mkdir -p $(dir $@)
	$(CC_HOTE) -std=$(CSTD) -Wall -Wextra -Wpedantic -Werror -O2 $< -o $@

# Table produite : écrite à côté puis renommée, jamais laissée à moitié ; elle inclut l'en-tête de
# la Station (déclarations, type vg_fichier) et se compile avec les seuls -Iinclude.
$(SRVIGIE_GEN)/vigie_brut.c: $(SRVIGIE_GEN)/embarquer $(SRVIGIE_DEPS) station-reseau/reseau.mk
	@mkdir -p $(dir $@)
	$(SRVIGIE_GEN)/embarquer st_vigie_ui $(SRVIGIE_FICHIERS) | sed '2s|^#include "vigie_fichiers.h"$$|#include "station/st_vigie_ui.h"|' > $@.tmp
	grep -q '^#include "station/st_vigie_ui.h"$$' $@.tmp
	mv $@.tmp $@

# La table comprimée est propre à BUILD (versions des bibliothèques liées).
SRVIGIE_C := $(BUILD)/gen/ressources.c
$(SRVIGIE_C): $(SRVIGIE_GEN)/vigie_brut.c $(SRUI_C) station-reseau/tools/compacter.c include/station/st_ui.h include/station/st_vigie_ui.h
	$(CC_HOTE) $(WARN) -O2 -Iinclude -I$(BUILD)/gen -I$(SRVIGIE_GEN) station-reseau/tools/compacter.c -lz -lcrypto -o $(BUILD)/gen/compacter
	$(BUILD)/gen/compacter > $@.tmp
	grep -q '^const st_web_file st_web_files' $@.tmp
	mv $@.tmp $@

$(BUILD)/srobj/st_vigie_ui.o: $(SRVIGIE_C) include/station/st_vigie_ui.h vigie/vigie_fichiers.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

SRSRCS  += $(SRVIGIE_C)
SRUI_SRC += $(SRVIGIE_C)

# De bout en bout, sur 127.0.0.1 : la vraie Station C, deux faux récepteurs, la page Accueil dans
# Chromium (scripts/test-station-vigie-accueil.cjs) ; avec MAQUETTES=dossier
# (docs/maquettes/station-accueil/vigie/ de la branche travail/maquettes-complements) : chaque jeu de
# station-reseau/tests/vigie/ comparé à sa maquette (scripts/vigie-comparer.cjs, septième amendement).
$(BUILD)/faux_recepteur: station-paquet/banc/faux_recepteur.c $(BUILD)/libgnss_engine.a $(BUILD)/libgnss_codec.a
	$(CC) $(CFLAGS) $< $(BUILD)/libgnss_engine.a $(BUILD)/libgnss_codec.a -lm -o $@

# La Station jetable de Diagnostics reçoit une alerte horloge reproductible.
# Seul ce processus charge la machine fictive existante des bancs.
$(BUILD)/machine_banc.so: station/machine_banc.c
	@mkdir -p $(@D)
	$(CC) $(WARN) -O2 -shared -fPIC $< -o $@

.PHONY: essai-vigie-station essai-vigie-station-maquettes
essai-vigie-station: station-reseau $(BUILD)/rtkc-station-publication $(BUILD)/faux_recepteur $(BUILD)/machine_banc.so
	python3 -I station-reseau/tools/essai_vigie_station.py --station $(BUILD)/rtkc-station \
	  --faux-recepteur $(BUILD)/faux_recepteur --pages $(SRVIGIE_PAGES)
essai-vigie-station-maquettes: station-reseau $(BUILD)/faux_recepteur
	@test -n "$(MAQUETTES)" || { echo "MAQUETTES=dossier des maquettes de la Station"; exit 2; }
	python3 -I station-reseau/tools/essai_vigie_station.py --station $(BUILD)/rtkc-station \
	  --faux-recepteur $(BUILD)/faux_recepteur --pages $(SRVIGIE_PAGES) --maquettes $(MAQUETTES)

# Parcours « Relier » et accès local sans mot de passe, dans Chromium contre la vraie Station C et un faux
# hub sur 127.0.0.1. Lancé par la CI avec le réglage des récepteurs simulés.
.PHONY: essai-vigie-appairage
essai-vigie-appairage: station-reseau $(BUILD)/faux_recepteur
	node ../scripts/test-station-vigie-reglages.cjs --station $(BUILD)/rtkc-station \
	  --faux $(BUILD)/faux_recepteur --page reglages-appairage.html
	node ../scripts/test-station-vigie-acces-local.cjs --station $(BUILD)/rtkc-station \
	  --faux $(BUILD)/faux_recepteur
	node ../scripts/test-station-vigie-session.cjs --station $(BUILD)/rtkc-station \
	  --faux $(BUILD)/faux_recepteur

# Secours et complément entre récepteurs (pages « Avancé » et « Récepteur N ») dans Chromium, réponses de
# la Station simulées (scripts/test-station-vigie-secours.cjs). Lancé par test-station-reseau.
.PHONY: essai-vigie-secours
essai-vigie-secours: $(SRVIGIE_PAGES)
	node ../scripts/test-station-vigie-secours.cjs --vigie $(SRVIGIE_DIR) --pages $(SRVIGIE_PAGES)
# Durées de conservation (pages « Disques et données » et « Récepteur N ») dans Chromium, réponses de la
# Station simulées (scripts/test-station-vigie-conservation.cjs). Lancé par test-station-reseau.
.PHONY: essai-vigie-conservation
essai-vigie-conservation: $(SRVIGIE_PAGES)
	node ../scripts/test-station-vigie-conservation.cjs --vigie $(SRVIGIE_DIR) --pages $(SRVIGIE_PAGES)
# Arrêt et reprise des enregistrements, case de l'ajout d'un récepteur, dans Chromium, réponses de la Station
# simulées (scripts/test-station-vigie-arret.cjs). Lancé par test-station-reseau.
.PHONY: essai-vigie-arret
essai-vigie-arret: $(SRVIGIE_PAGES)
	node ../scripts/test-station-vigie-arret.cjs --vigie $(SRVIGIE_DIR) --pages $(SRVIGIE_PAGES)
# Position confirmée, identité et alertes envoyées par leur bouton, dans Chromium, réponses de la Station
# simulées (scripts/test-station-vigie-saisie.cjs). Lancé par test-station-reseau.
.PHONY: essai-vigie-saisie
essai-vigie-saisie: $(SRVIGIE_PAGES)
	node ../scripts/test-station-vigie-saisie.cjs --vigie $(SRVIGIE_DIR) --pages $(SRVIGIE_PAGES)
# Affichage honnête des mesures (pages « Position », « Ciel et signal », « Accueil », « Flux ») dans Chromium,
# réponses de la Station simulées (scripts/test-station-vigie-affichage.cjs). Lancé par test-station-reseau.
.PHONY: essai-vigie-affichage
essai-vigie-affichage: $(SRVIGIE_PAGES)
	node ../scripts/test-station-vigie-affichage.cjs --vigie $(SRVIGIE_DIR) --pages $(SRVIGIE_PAGES)
# « Garder » et « Restaurer mes réglages » : aperçu, boutons, refus en deux langues, tailles et thèmes,
# réponses de la Station simulées (scripts/test-station-vigie-restauration.cjs). Lancé par test-station-reseau ;
# contre la vraie Station : essai-vigie-station (tools/essai_vigie_restauration.py).
.PHONY: essai-vigie-restauration
essai-vigie-restauration: $(SRVIGIE_PAGES)
	node ../scripts/test-station-vigie-restauration.cjs --vigie $(SRVIGIE_DIR) --pages $(SRVIGIE_PAGES)

# Banc du rendu partiel de la Vigie (c_port/docs/station-vigie-rendu-partiel.md) : la vraie Station C et deux
# faux récepteurs sur 127.0.0.1, les pages relues à intervalle ouvertes 3 minutes dans Chromium. Mesure,
# pas un essai : n'échoue pas sur un seuil. SORTIE=fichier.json (et .md à côté).
.PHONY: banc-vigie-rendu-partiel
banc-vigie-rendu-partiel: station-reseau $(BUILD)/faux_recepteur
	@test -n "$(SORTIE)" || { echo "SORTIE=fichier.json"; exit 2; }
	python3 -I station-reseau/tools/banc_rendu_partiel.py --station $(BUILD)/rtkc-station \
	  --faux-recepteur $(BUILD)/faux_recepteur --sortie $(SORTIE) $(if $(DUREE),--duree $(DUREE)) $(if $(PAGES_BANC),--pages $(PAGES_BANC))

# Fonctions de l'ancienne page (Rust) liées au hub, remises dans la Vigie (correction suggérée, conseils
# du flux, échanges avec le hub, SSR régional) et défauts des réglages : la vraie Station C, un faux hub
# et un faux récepteur sur 127.0.0.1 (scripts/test-station-vigie-hub.cjs). HUB_VALGRIND=1 : sous valgrind.
.PHONY: essai-vigie-hub
essai-vigie-hub: station-reseau $(BUILD)/faux_recepteur
	python3 -I station-reseau/tools/essai_vigie_hub.py --station $(BUILD)/rtkc-station \
	  --faux-recepteur $(BUILD)/faux_recepteur $(if $(HUB_VALGRIND),--valgrind)

# Saut d'horloge (C seulement) : la vraie Station C et un faux récepteur sur 127.0.0.1, l'heure murale
# de la Station avancée de 69 min pendant qu'elle tourne (libfaketime, horloge monotone vraie) ; le saut
# est consigné « heure corrigée de +4140 s » et n'est compté ni comme coupure ni dans la disponibilité.
.PHONY: essai-saut-horloge
essai-saut-horloge: station-reseau $(BUILD)/faux_recepteur
	python3 -I station-reseau/tools/essai_saut_horloge.py --station $(BUILD)/rtkc-station \
	  --faux-recepteur $(BUILD)/faux_recepteur

# Même contrôle strict, avec un retard unique pendant le contrôle du pilier après le saut.
.PHONY: essai-saut-horloge-retard
essai-saut-horloge-retard: $(BUILD)/rtkc-station-horloge $(BUILD)/faux_recepteur
	@set -e; temoin=$$(mktemp); trap 'rm -f -- "$$temoin"' EXIT; \
	  ST_ESSAI_RETARD="$$temoin" python3 -I station-reseau/tools/essai_saut_horloge.py \
	    --station $(BUILD)/rtkc-station-horloge --faux-recepteur $(BUILD)/faux_recepteur; \
	  test -s "$$temoin" || { echo "retard du contrôle du pilier non provoqué"; exit 1; }

# Retour à une version publiée : elle et la Station de ce dépôt se relaient dans le même dossier, sur
# 127.0.0.1, dans un espace réseau sans sortie ; aucun réglage de la page ne doit se perdre.
# ANCIEN=<rtkc-station du paquet publié 1.0.0-rc.2>
.PHONY: essai-retour-version
essai-retour-version: station-reseau
	@test -x "$(ANCIEN)" || { echo "ANCIEN=<rtkc-station du paquet publié 1.0.0-rc.2>"; exit 2; }
	unshare -rn python3 -I $(CURDIR)/station-miseenroute/banc/sans-reseau \
	  python3 -I station-reseau/tools/essai_retour_version.py --station $(BUILD)/rtkc-station --publiee "$(ANCIEN)"

# Parcours minimal récepteur → Station → caster → client : la
# vraie Station C, un faux récepteur, un relais qui date les trames, un faux caster NTRIP, un rover
# et un client TCP, dans un espace réseau sans sortie (unshare -rn). PARCOURS_SCENARIO=s1|lent,
# PARCOURS_DUREE (s), PARCOURS_RESULTAT (fichier JSON), PARCOURS_ARGS (autres options).
PARCOURS_SCENARIO ?= s1
PARCOURS_DUREE    ?= 60
PARCOURS_RESULTAT ?= $(BUILD)/parcours-$(PARCOURS_SCENARIO).json
.PHONY: essai-parcours-minimal
essai-parcours-minimal: station-reseau $(BUILD)/faux_recepteur
	unshare -rn python3 -I $(CURDIR)/station-miseenroute/banc/sans-reseau \
	  python3 -I station-paquet/banc/parcours_minimal.py --station $(BUILD)/rtkc-station \
	  --faux-recepteur $(BUILD)/faux_recepteur --scenario $(PARCOURS_SCENARIO) --duree $(PARCOURS_DUREE) \
	  --resultat $(PARCOURS_RESULTAT) $(PARCOURS_ARGS)

# Demande de nouvelle moyenne au hub (contrat 23), de bout en bout sur 127.0.0.1 : la vraie Station C
# et le vrai hub C (sous assainisseurs, base PostgreSQL jetable), pages dans Chromium
# (scripts/test-station-vigie-moyenne.cjs). MOY_VALGRIND=1 : les Stations sous valgrind.
# MOY_DEPOT : racine du dépôt dont viennent le hub et ses migrations (défaut : ce dépôt).
MOY_DEPOT ?= $(abspath ..)
MOY_HUB   ?= $(MOY_DEPOT)/c/rtkc-hub/build/mh-backoffice-san
.PHONY: essai-vigie-moyenne-hub
essai-vigie-moyenne-hub: station-reseau
	@test -x "$(MOY_HUB)" || { echo "hub C absent : make -C $(MOY_DEPOT)/c/rtkc-hub build/mh-backoffice-san"; exit 2; }
	$(MOY_DEPOT)/c/rtkc-hub/tools/base_jetable.sh python3 -I station-reseau/tools/essai_vigie_moyenne_hub.py \
	  --station $(BUILD)/rtkc-station --hub $(MOY_HUB) --depot-hub $(MOY_DEPOT) $(if $(MOY_VALGRIND),--valgrind)

# L'exécutable lance aussi le moteur des chaînes (station-chaines) et les boucles de fond
# (station-rinex), comme `run` de lib.rs.
SRBIN_LIBS := $(BUILD)/libstation_chaines.a $(BUILD)/libstation_rinex.a

$(SRBIN) $(BUILD)/rtkc-station-publication $(BUILD)/rtkc-station-horloge: station-reseau/bin/rtkc_station.c $(SRBIN_LIBS) $(SRLIB) $(STLIB) $(ELIB) $(LIB) $(SRHDRS)
	$(CC) $(CFLAGS) $(LDFLAGS) $< $(SR_RETARD) $(SRBIN_LIBS) $(SRLIB) $(SRBIN_LIBS) $(SRLIB) $(STLIB) $(ELIB) $(LIB) $(SRLIBS) -lpthread $(LDLIBS) -o $@

$(BUILD)/rtkc-station-publication: private SR_RETARD := station/controle/publication.c -Wl,--wrap=st_online_key
$(BUILD)/rtkc-station-publication: station/controle/publication.c

$(BUILD)/rtkc-station-horloge: private SR_RETARD := station-reseau/tools/retard_horloge.c -Wl,--wrap=st_sd_pilier_conditions
$(BUILD)/rtkc-station-horloge: station-reseau/tools/retard_horloge.c

# Un seul programme (une seule Station) : `rtkc-station-master` n'est qu'une copie, octet pour
# octet, de `rtkc-station`, gardée pour la compatibilité (ancien service, mise à jour par une
# ancienne Master) ; l'édition d'origine se lit au démarrage (include/station/st_provenance.h).
$(SRBINM): $(SRBIN)
	cp -f $< $@

$(SRLIB): $(SROBJS)
	@rm -f $@
	ar rcs $@ $^

# Le test des représentations appelle directement le routeur HTTP complet.
$(SRTEST): $(SRTOBJS) $(SRLIB) $(SRBIN_LIBS) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) $(SRTOBJS) $(SRLIB) $(SRBIN_LIBS) $(SRLIB) $(STLIB) $(ELIB) $(LIB) $(SRLIBS) $(LDLIBS) -o $@

station-reseau: $(SRLIB) $(SRTEST) $(SRBIN) $(SRBINM)

oracle-station-reseau:
	$(ST_RUST_GARDE)
	cd oracle-station-reseau && CARGO_TARGET_DIR=$(SRORACLE_DIR) RUSTUP_TOOLCHAIN=$(STATION_RUST) cargo build --release --offline --locked

$(SRCORPUS): oracle-station-reseau
	@mkdir -p $(SRBUILD)
	$(SRORACLE) > $(SRCORPUS).tmp && mv $(SRCORPUS).tmp $(SRCORPUS)

corpus-station-reseau: $(SRCORPUS)

station-rust-reseau:
	$(ST_RUST_GARDE)
	cd $(ST16RUST) && CARGO_TARGET_DIR=$(SRRUST_DIR) RUSTUP_TOOLCHAIN=$(STATION_RUST) cargo build --release --offline --locked -p rtkc-station

banc-station-reseau: station-rust-reseau
	$(MAKE) -s BUILD=$(SRBUILD) station-reseau
	$(SRBANC) $(CURDIR)/$(SRBUILD)/rtkc-station $(SRBANC_PREFIXE)
	$(SRBANC_AL) $(CURDIR)/$(SRBUILD)/rtkc-station $(SRBANC_PREFIXE)
	$(SRBANC_ALF) $(CURDIR)/$(SRBUILD)/rtkc-station
	$(SRBANC_HUB) $(CURDIR)/$(SRBUILD)/rtkc-station $(SRBANC_PREFIXE)
	$(SRBANC_LIM) $(CURDIR)/$(SRBUILD)/rtkc-station $(SRBANC_PREFIXE)
	$(SRBANC_NOMS) $(CURDIR)/$(SRBUILD)/rtkc-station

# Compteurs de télémétrie envoyés au hub sur réglage, contre de faux hubs sur la boucle locale.
.PHONY: essai-diagnostic-hub
essai-diagnostic-hub: station-reseau
	unshare -rn python3 -I $(CURDIR)/station-miseenroute/banc/sans-reseau \
	  python3 -I -B station-reseau/banc/diagnostic_hub.py $(CURDIR)/$(BUILD)/rtkc-station

test-station-reseau: corpus-station-reseau
	$(MAKE) -s BUILD=$(SRBUILD) station-reseau
	$(SRBUILD)/test_station_reseau $(SRCORPUS)
	python3 -I station-reseau/tools/essai_accueil_reconnu.py $(CURDIR)/$(SRBUILD)/rtkc-station
	$(MAKE) -s essai-vigie-secours
	$(MAKE) -s essai-vigie-conservation
	$(MAKE) -s essai-vigie-arret
	$(MAKE) -s essai-vigie-saisie
	$(MAKE) -s essai-vigie-affichage
	$(MAKE) -s essai-vigie-restauration
	$(MAKE) -s BUILD=$(SRBUILD) essai-diagnostic-hub
	$(MAKE) -s banc-station-reseau

normes-station-reseau: corpus-station-reseau station-rust-reseau
	@set -e; for cc in $(NORMES_CC); do \
	  echo "== station (tranche 2) : $$cc -std=c23"; \
	  $(MAKE) -s CC=$$cc BUILD=$(SRBUILD)/normes-$$cc station-reseau; \
	  $(SRBUILD)/normes-$$cc/test_station_reseau -q $(SRCORPUS); \
	  $(SRBANC) $(CURDIR)/$(SRBUILD)/normes-$$cc/rtkc-station; \
	  $(SRBANC_AL) $(CURDIR)/$(SRBUILD)/normes-$$cc/rtkc-station; \
	  $(SRBANC_ALF) --court $(CURDIR)/$(SRBUILD)/normes-$$cc/rtkc-station; \
	  $(SRBANC_HUB) $(CURDIR)/$(SRBUILD)/normes-$$cc/rtkc-station; \
	  $(SRBANC_LIM) $(CURDIR)/$(SRBUILD)/normes-$$cc/rtkc-station; \
	  $(SRBANC_NOMS) $(CURDIR)/$(SRBUILD)/normes-$$cc/rtkc-station; \
	done

# Journaux des sanitiseurs et de valgrind : un dossier neuf par passage.
asan-station-reseau: corpus-station-reseau station-rust-reseau
	$(MAKE) -s BUILD=$(SRBUILD)/asan OPT="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all" \
		LDFLAGS="-fsanitize=address,undefined" station-reseau
	$(STRUN) $(SRBUILD)/asan/test_station_reseau -q $(SRCORPUS)
	@set -e; d=$(CURDIR)/$(SRBUILD)/asan/banc-$$(date +%s%N); mkdir -p $$d; \
	  export ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:log_path=$$d/asan \
	    UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1; \
	  $(SRBANC) $(CURDIR)/$(SRBUILD)/asan/rtkc-station; \
	  $(SRBANC_AL) $(CURDIR)/$(SRBUILD)/asan/rtkc-station; \
	  $(SRBANC_ALF) $(CURDIR)/$(SRBUILD)/asan/rtkc-station; \
	  $(SRBANC_HUB) $(CURDIR)/$(SRBUILD)/asan/rtkc-station; \
	  $(SRBANC_LIM) $(CURDIR)/$(SRBUILD)/asan/rtkc-station; \
	  $(SRBANC_NOMS) $(CURDIR)/$(SRBUILD)/asan/rtkc-station; \
	  if ls $$d/asan* >/dev/null 2>&1; then cat $$d/asan*; exit 1; fi

# (noms.py n'y passe pas : une recherche encore en cours à la sortie serait comptée comme fuite ; les
# essais de c_resolve.c y passent.)
# --fair-sched=yes (limites de la page) : valgrind ne joue qu'un fil à la fois ; sans cela, le fil du
# calcul peut passer toujours avant celui de la page.
# valgrind : au plus SRVG_N cas de chaque fonction (tous passent sous AddressSanitizer), puis le
# banc de l'API avec l'exécutable C sous valgrind.
SRVG_N ?= 300
valgrind-station-reseau: corpus-station-reseau station-rust-reseau
	@command -v valgrind >/dev/null || { echo "valgrind absent"; exit 1; }
	$(MAKE) -s BUILD=$(SRBUILD)/vg OPT="-O1 -g" station-reseau
	awk -F '\t' 'n[$$1]++ < (($$1 ~ /^st_auth_(hash|check|verify)$$/) ? 30 : $(SRVG_N))' $(SRCORPUS) > $(SRBUILD)/corpus-station-reseau-vg.txt
	valgrind -q --error-exitcode=99 --leak-check=full --show-leak-kinds=all --errors-for-leak-kinds=all \
		$(SRBUILD)/vg/test_station_reseau -q $(SRBUILD)/corpus-station-reseau-vg.txt
	@set -e; d=$(CURDIR)/$(SRBUILD)/vg/banc-$$(date +%s%N); mkdir -p $$d; \
	  $(SRBANC) $(CURDIR)/$(SRBUILD)/vg/rtkc-station valgrind -q --leak-check=full \
	    --show-leak-kinds=all --errors-for-leak-kinds=all --log-file=$$d/vg-%p.log; \
	  $(SRBANC_AL) $(CURDIR)/$(SRBUILD)/vg/rtkc-station valgrind -q --leak-check=full \
	    --suppressions=$(CURDIR)/station-reseau/banc/valgrind.supp \
	    --show-leak-kinds=all --errors-for-leak-kinds=all --log-file=$$d/vg-%p.log; \
	  $(SRBANC_HUB) $(CURDIR)/$(SRBUILD)/vg/rtkc-station valgrind -q --leak-check=full \
	    --suppressions=$(CURDIR)/station-reseau/banc/valgrind.supp \
	    --show-leak-kinds=all --errors-for-leak-kinds=all --log-file=$$d/vg-%p.log; \
	  $(SRBANC_LIM) $(CURDIR)/$(SRBUILD)/vg/rtkc-station valgrind -q --fair-sched=yes --leak-check=full \
	    --suppressions=$(CURDIR)/station-reseau/banc/valgrind.supp \
	    --suppressions=$(CURDIR)/station-cli/banc/valgrind.supp \
	    --show-leak-kinds=all --errors-for-leak-kinds=all --log-file=$$d/vg-%p.log; \
	  if grep -l . $$d/vg-*.log >/dev/null 2>&1; then cat $$d/vg-*.log; exit 1; fi

# libFuzzer (clang, ASan + UBSan) : une cible par entrée lue, numérotée dans
# station-reseau/fuzz/fz_reseau.c ; graines versionnées dans station-reseau/fuzz/graines/<cible>.
SRFUZZ_CIBLES := sr_proc sr_snmp sr_auth sr_http sr_notify sr_rtcm sr_mail sr_smtp sr_httpc sr_hub sr_vigie sr_reglages sr_systeme sr_restauration
SRFUZZ_UI     := $(SRBUILD)/fuzz/st_ui_data.c
$(SRFUZZ_UI): station-reseau/gen_ui.py station-reseau/ui_unique.py $(SRUI_SRC)
	@mkdir -p $(dir $@)
	$(ST_GEN_UI) $@
.PHONY: fuzz-ressources
fuzz-ressources: $(SRVIGIE_C)
	@mkdir -p $(SRBUILD)/fuzz/corpus-ressources
	clang $(FUZZ_FLAGS) station-reseau/fuzz/fz_ressources.c station-reseau/src/st_ui.c $(SRVIGIE_C) -lz -o $(SRBUILD)/fuzz/fz_ressources
	$(SRBUILD)/fuzz/fz_ressources -max_total_time=$(FUZZ_SECONDS) -max_len=8192 -print_final_stats=1 \
	    $(SRBUILD)/fuzz/corpus-ressources station-reseau/fuzz/graines/ressources

fuzz-station-reseau: $(SRFUZZ_UI) fuzz-ressources
	@mkdir -p $(SRBUILD)/fuzz
	@set -e; k=0; for c in $(SRFUZZ_CIBLES); do \
	  clang $(FUZZ_FLAGS) -DFZ_CIBLE=$$k station-reseau/fuzz/fz_reseau.c $(sort $(SRSRCS) $(SRXSRCS) $(SPFUZZ)) $(SRFUZZ_UI) $(STSRCS) $(ESRCS) $(SRCS) $(SRLIBS) -lm -o $(SRBUILD)/fuzz/fz_$$c; \
	  mkdir -p $(SRBUILD)/fuzz/corpus-$$c; \
	  if ! $(SRBUILD)/fuzz/fz_$$c -max_total_time=$(FUZZ_SECONDS) -max_len=8192 -rss_limit_mb=2048 \
	       -print_final_stats=1 $(SRBUILD)/fuzz/corpus-$$c station-reseau/fuzz/graines/$$c \
	       > $(SRBUILD)/fuzz/fz_$$c.log 2>&1; then \
	    tail -n 40 $(SRBUILD)/fuzz/fz_$$c.log; exit 1; fi; \
	  echo "fz_$$c : $$(grep -E '^stat::number_of_executed_units' $(SRBUILD)/fuzz/fz_$$c.log | tr -s ' ') ; aucun plantage en $(FUZZ_SECONDS) s"; \
	  k=$$((k+1)); \
	done

fuzz-station: fuzz-station-reseau
# Hors de la parité (Station Rust absente) : station/sans-rust.mk.
ifneq ($(ST_RUST_LA),)
normes-station: normes-station-reseau
asan-station: asan-station-reseau
valgrind-station: valgrind-station-reseau
test-station: test-station-reseau
endif
