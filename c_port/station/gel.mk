# Bancs de la Station figés (sortie du Rust de la Station, étape 4 : c_port/docs/station-sortie-du-rust.md).
# Inclus par le Makefile de c_port après tous les modules de la Station.
#
# Les bancs qui lançaient la Station Rust à côté de la Station C (API, alertes, hub, appairage,
# chaînes, mise en route, exécutable, firmware et baux de l'exécutable, mises à jour, mise à jour
# manuelle, travail du récepteur, firmware depuis la page) sont coupés en deux temps par
# tools/banc_gel.py, sur le modèle du banc figé du hub :
#
#   make geler-bancs-station   (Station Rust présente) chaque banc avec la Station Rust seule aux deux
#                              places ; chaque point de mesure écrit dans $(STG_DIR)/<banc>.json.gz ;
#                              LISEZ-MOI.md (commande, commit, date, rustc, SHA-256 de chaque fichier)
#   make gel-bancs-station     (sans Rust) chaque banc avec la Station C seule aux deux places, jugé
#                              point par point contre la référence ; appelé aussi par station-c-un
#                              (test-, normes-, asan-, valgrind-station-c)
#   make banc-station-<module> inchangé : Rust contre C pas à pas, tant que le Rust est là
#
# Les jeux du banc des chaînes (station-chaines-oracle --jeux) sont figés dans $(STG_DIR)/jeux-chaines
# (52 Ko) ; au gel, l'oracle les réécrit dans un dossier neuf et ils doivent être identiques.
# Figés à part (station/gel-oracles.mk), parce qu'ils lancent aussi des outils de l'oracle Rust :
# station-majour/banc/firmware.py (étape 5, $(STF_DIR)) et station-diag/banc/diag.py (étape 6,
# $(STD_DIR) : outils remplacés au rejeu par la Station C et flux_pilier).

STG_DIR    ?= station/gel-bancs
STG_JEUX   := $(CURDIR)/$(STG_DIR)/jeux-chaines
STG_SANS   := unshare -rn python3 -I $(CURDIR)/station-miseenroute/banc/sans-reseau
# Machine fictive (station/machine_banc.c, LD_PRELOAD aux deux temps) : disque, horloge et charge fixes,
# pour que les alertes de la Station ne dépendent pas de la machine du banc. ASan accepte qu'elle
# passe avant lui (verify_asan_link_order=0) ; faketime ou un autre LD_PRELOAD restent après.
STG_MACHINE := $(CURDIR)/$(ST16BUILD)/machine-banc/machine_banc.so
STG_ENV     = ST_RUST_RACINE=$(abspath $(ST16RUST)) ST_JEUX=$(STG_JEUX) \
  LD_PRELOAD=$(STG_MACHINE)$${LD_PRELOAD:+:$$LD_PRELOAD} \
  ASAN_OPTIONS=$${ASAN_OPTIONS:+$$ASAN_OPTIONS:}verify_asan_link_order=0
STG_REF     = BANC_GEL_REF=$(CURDIR)/$(STG_DIR)
STG_RUSTD  := $(ST16CARGO)/release
STG_CIBLES := station-reseau station-appairage station-chaines station-miseenroute station-cli station-majour

.PHONY: geler-bancs-station gel-bancs-station gel-bancs-station-un

$(STG_MACHINE): station/machine_banc.c
	@mkdir -p $(dir $@)
	$(CC) -std=c23 -Wall -Wextra -Wpedantic -Werror -O2 -shared -fPIC $< -o $@

# $(call STG_BANCS,mode,programme place Rust,programme place C,dossier place C,préfixe place C)
# Même protection explicite qu’en comparaison directe, aux deux places du rejeu C.
STG_SM = $(CURDIR)/station/controle/protection-locale.py
define STG_BANCS
	BANC_GEL=$(1) $(STG_REF)/reseau-api.json.gz $(STG_ENV) python3 -I station-reseau/banc/api.py $(2) $(3) $(5)
	BANC_GEL=$(1) $(STG_REF)/reseau-alertes.json.gz $(STG_ENV) python3 -I station-reseau/banc/alertes.py $(2) $(3) $(5)
	BANC_GEL=$(1) $(STG_REF)/reseau-hub.json.gz $(STG_ENV) python3 -I station-reseau/banc/hub.py $(2) $(3) $(5)
	BANC_GEL=$(1) $(STG_REF)/appairage-apply.json.gz $(STG_ENV) $(SANS_SORTIE) python3 -I station-appairage/banc/apply.py $(2) $(3) $(5)
	BANC_GEL=$(1) $(STG_REF)/chaines.json.gz $(STG_ENV) python3 -I station-chaines/banc/chaines.py $(2) $(3) $(5)
	BANC_GEL=$(1) $(STG_REF)/miseenroute.json.gz $(STG_ENV) SM_CHEMIN="$$PATH" SM_PROGRAMME=$(2) $(STG_SANS) python3 -I station-miseenroute/banc/miseenroute.py $(if $(filter gel,$(1)),$(STG_SM),$(2)) $(3) $(if $(filter gel,$(1)),$(SMPROTECTION)) $(5)
	BANC_GEL=$(1) $(STG_REF)/cli-cli.json.gz $(STG_ENV) $(STG_SANS) python3 -I station-cli/banc/cli.py $(2) $(4) $(5)
	BANC_GEL=$(1) $(STG_REF)/cli-firmware.json.gz $(STG_ENV) $(STG_SANS) python3 -I station-cli/banc/firmware.py $(2) $(4) $(5)
	BANC_GEL=$(1) $(STG_REF)/cli-baux.json.gz $(STG_ENV) $(STG_SANS) python3 -I station-cli/banc/baux.py $(2) $(4) $(5)
	BANC_GEL=$(1) $(STG_REF)/majour-majour.json.gz $(STG_ENV) $(STG_SANS) python3 -I station-majour/banc/majour.py $(2)$(if $(filter gel,$(1)),-publication) $(3)$(if $(filter gel,$(1)),-publication) $(5)
	BANC_GEL=$(1) $(STG_REF)/majour-manuelle.json.gz $(STG_ENV) $(STG_SANS) python3 -I station-majour/banc/manuelle.py $(2) $(3) $(5)
	BANC_GEL=$(1) $(STG_REF)/majour-rxjob.json.gz $(STG_ENV) $(STG_SANS) python3 -I station-majour/banc/rxjob.py $(2) $(3) $(5)
	BANC_GEL=$(1) $(STG_REF)/majour-maintfw.json.gz $(STG_ENV) $(STG_SANS) python3 -I station-majour/banc/maintfw.py $(2) $(3) $(5)
endef

# Gel (avec la Station Rust) : jeux des chaînes réécrits par l'oracle dans un dossier neuf et
# comparés aux jeux figés (copiés s'il n'y en a pas encore), puis les bancs, puis LISEZ-MOI.md.
geler-bancs-station: station-rust-reseau oracle-station-chaines $(STG_MACHINE)
	@mkdir -p $(BUILD)
	@set -e; d=$$(mktemp -u $(CURDIR)/$(BUILD)/jeux-chaines-gel.XXXXXX); $(SCORACLE) --jeux $$d; \
	  if [ -d $(STG_JEUX) ]; then diff -r $$d $(STG_JEUX) || \
	    { echo "jeux des chaînes changés : effacer $(STG_JEUX) pour les refiger"; exit 1; }; \
	  else mkdir -p $(dir $(STG_JEUX)) && cp -r $$d $(STG_JEUX); fi
	$(call STG_BANCS,geler,$(SRRUST),$(SRRUST),$(STG_RUSTD),)
	RUSTUP_TOOLCHAIN=$(STATION_RUST) python3 -I tools/banc_gel_lisez.py $(STG_DIR) $(SRRUST) make geler-bancs-station

# Rejeu (sans Rust) dans $(BUILD), avec le préfixe STC_PREFIXE (valgrind…) à la place C.
gel-bancs-station-un: $(STG_CIBLES) $(STG_MACHINE)
	@test -f $(STG_DIR)/LISEZ-MOI.md || { echo "références figées absentes ($(STG_DIR)) : make geler-bancs-station"; exit 1; }
	@cd $(STG_DIR) && grep '^[0-9a-f]\{64\}  jeux-chaines/' LISEZ-MOI.md | sha256sum --quiet --strict -c - && \
	  test "$$(find jeux-chaines -type f | wc -l)" -eq "$$(grep -c '^[0-9a-f]\{64\}  jeux-chaines/' LISEZ-MOI.md)" || \
	  { echo "jeux des chaînes figés abîmés (SHA-256 du LISEZ-MOI.md)"; exit 1; }
	$(call STG_BANCS,gel,$(CURDIR)/$(BUILD)/rtkc-station,$(CURDIR)/$(BUILD)/rtkc-station,$(CURDIR)/$(BUILD),$(STC_PREFIXE))

gel-bancs-station:
	@echo "Bancs de la Station figés : Station C seule, jugée contre les relevés du Rust ($(STG_DIR)/LISEZ-MOI.md)."
	$(MAKE) -s BUILD=$(STC_BUILD) gel-bancs-station-un

# Contre-épreuves (station/essai_gel_bancs.py) : référence changée (refusée, puis écart), point
# retiré, Station C changée (copie des sources de c_port, message des 404 modifié, ancien nom gardé
# dans la description SNMP : écart voulu refusé au rejeu), relevé du Rust de la référence qui dit
# déjà le nouveau nom (écart voulu refusé). Sans Rust.
STG_MUTANT := $(STC_BUILD)/mutant
essai-gel-bancs-station: $(STG_MACHINE)
	$(MAKE) -s BUILD=$(STC_BUILD) station-reseau
	@set -e; test ! -e $(STG_MUTANT) || { echo "$(STG_MUTANT) existe : l'effacer d'abord"; exit 1; }; \
	  mkdir -p $(STG_MUTANT)/src; \
	  tar -C $(CURDIR) --exclude='./build*' -cf - . | tar -C $(STG_MUTANT)/src -xf -; \
	  sed -i 's/sj_str("route inconnue")/sj_str("route inconnue (changée)")/' $(STG_MUTANT)/src/station-reseau/src/st_api.c; \
	  grep -q 'route inconnue (changée)' $(STG_MUTANT)/src/station-reseau/src/st_api.c; \
	  sed -i 's/st_prov_texte("Station de RTK Community", "RTKC Station"), version, edition/"Station de RTK Community", version, edition/' \
	    $(STG_MUTANT)/src/station-reseau/src/st_snmp.c; \
	  grep -q '"Station de RTK Community", version, edition' $(STG_MUTANT)/src/station-reseau/src/st_snmp.c; \
	  $(MAKE) -s -C $(STG_MUTANT)/src BUILD=build-mutant ST16RUST=$(abspath $(ST16RUST)) \
	    SRUI_DIR=$(abspath $(SRUI_DIR)) build-mutant/rtkc-station
	$(STG_ENV) python3 -I station/essai_gel_bancs.py $(STG_DIR) $(CURDIR)/$(STC_BUILD)/rtkc-station \
	  $(CURDIR)/$(STG_MUTANT)/src/build-mutant/rtkc-station
.PHONY: essai-gel-bancs-station
