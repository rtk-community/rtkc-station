# Oracles de parité de la Station figés (sortie du Rust de la Station, étape 5 :
# station/gel-oracles/README.md). Inclus par le Makefile de c_port après station/gel.mk.
#
# Les corpus des oracles Rust (c_port/oracle-station*) sont trop gros pour le dépôt. Pour les oracles
# figés, on garde, comme pour le moteur (lot 3 bis), les sommes SHA-256 des colonnes d'entrées et de
# sorties de chaque fonction, et un générateur C des entrées (station-*/tests/g_*.c) qui refait la
# colonne des entrées de l'oracle au bit près :
#
#   make geler-oracles-station   (avec le Rust) deux passages de chaque oracle, comparés ; sommes,
#                                blocs, instants et LISEZ-MOI.md dans $(GO_DIR)
#   make gel-oracles-station     (sans Rust) générateur C, sorties du C, comparaison aux sommes ;
#                                appelé aussi par station-c-un (test-, normes-, asan-, valgrind-station-c)
#
# Figés : station-miseenroute (30 400 cas), station-appairage (48 000), station-rinex (1 076),
# station-cli (49 000), station-chaines (22 000), station-diag (30 697, sd_bk_archive mise à part),
# station-reseau (184 300), station-socle (station-oracle, 746 437 cas, étape 8), station-majour
# (82 556 cas, étape 8).
# Les autres : voir le README.

GO_DIR     ?= station/gel-oracles
GO_CIBLES  := station-miseenroute station-appairage station-rinex station-cli station-chaines station-diag \
              station-reseau station-socle station-majour
GO_RUSTD   := $(ST16CARGO)/release

.PHONY: geler-oracles-station gel-oracles-station gel-oracles-station-un station-socle oracle-station-socle

# Le socle garde ses noms (station, oracle-station, test_station) ; alias pour la liste ci-dessus.
station-socle: station
oracle-station-socle: oracle-station

# GO_REFAIRE="station-cli …" : seulement ces oracles (les sommes des autres sont gardées, vérifiées).
GO_REFAIRE ?=
geler-oracles-station: $(addprefix oracle-,$(or $(GO_REFAIRE),$(GO_CIBLES)))
	$(MAKE) -s BUILD=$(STC_BUILD) $(GO_CIBLES)
	RUSTUP_TOOLCHAIN=$(STATION_RUST) python3 -I station/geler_oracles.py $(CURDIR)/$(STC_BUILD) $(GO_RUSTD) $(CURDIR)/$(GO_DIR) $(GO_REFAIRE)

# Rejeu (sans Rust) dans $(BUILD), avec le lanceur STC_LANCE (valgrind…).
gel-oracles-station-un: $(GO_CIBLES)
	@test -f $(GO_DIR)/LISEZ-MOI.md || { echo "oracles figés absents ($(GO_DIR)) : make geler-oracles-station"; exit 1; }
	@cd $(GO_DIR) && sed -n '/^```$$/,/^```$$/p' LISEZ-MOI.md | grep '^[0-9a-f]\{64\}  ' | sha256sum --quiet --strict -c - && \
	  test "$$(ls *.tsv *.instants *.lus | wc -l)" -eq "$$(sed -n '/^```$$/,/^```$$/p' LISEZ-MOI.md | grep -c '^[0-9a-f]\{64\}  ')" || \
	  { echo "oracles figés abîmés (SHA-256 du LISEZ-MOI.md)"; exit 1; }
	env TMPDIR=$(STC_TMP) sh station/gel_oracles.sh rejouer $(CURDIR)/$(BUILD) $(CURDIR)/$(GO_DIR) "$(STC_LANCE)"

gel-oracles-station:
	@echo "Oracles de la Station figés : entrées refaites par le C, sorties du C jugées contre les sommes du Rust ($(GO_DIR))."
	$(MAKE) -s BUILD=$(STC_BUILD) gel-oracles-station-un

# Banc du firmware des récepteurs figé (station-majour/banc/firmware.py, étape 5) : au gel, le
# pilote et les doublures de l'oracle Rust aux deux places ; au rejeu, le pilote C (banc_firmware)
# aux deux places et les doublures de la Station C (--simulate-septentrio, --simulate-unicore).
# Référence et LISEZ-MOI.md à part, dans $(STF_DIR).
STF_DIR ?= station/gel-bancs-fw

.PHONY: geler-banc-firmware-station gel-banc-firmware-station-un

geler-banc-firmware-station: oracle-station-majour
	@mkdir -p $(STF_DIR)
	BANC_GEL=geler BANC_GEL_REF=$(CURDIR)/$(STF_DIR)/majour-firmware.json.gz $(STG_SANS) python3 -I station-majour/banc/firmware.py $(MJORACLE) $(MJORACLE)
	RUSTUP_TOOLCHAIN=$(STATION_RUST) python3 -I tools/banc_gel_lisez.py $(STF_DIR) $(MJORACLE) make geler-banc-firmware-station

gel-banc-firmware-station-un: station-majour
	@test -f $(STF_DIR)/LISEZ-MOI.md || { echo "référence figée absente ($(STF_DIR)) : make geler-banc-firmware-station"; exit 1; }
	BANC_GEL=gel BANC_GEL_REF=$(CURDIR)/$(STF_DIR)/majour-firmware.json.gz $(STG_SANS) python3 -I station-majour/banc/firmware.py \
	  $(CURDIR)/$(BUILD)/rtkc-station $(CURDIR)/$(BUILD)/banc_firmware $(STC_PREFIXE)

# Banc du diagnostic figé (station-diag/banc/diag.py, étape 6) : au gel, la Station Rust aux deux
# places et l'oracle Rust pour les outils (clé, déchiffrement et liste des sauvegardes, flux du
# contrôle de position) ; au rejeu, la Station C aux deux places, ses options --backup-keygen,
# --restore-backup, --list-backup et flux_pilier (port C de flux-pilier). Machine fictive et réseau
# coupé (127.0.0.1 seul) aux deux temps. Référence et LISEZ-MOI.md à part, dans $(STD_DIR).
STD_DIR ?= station/gel-bancs-diag

.PHONY: geler-banc-diag-station gel-banc-diag-station-un essai-flux-pilier

geler-banc-diag-station: station-rust-reseau oracle-station-diag $(STG_MACHINE)
	@mkdir -p $(STD_DIR)
	BANC_GEL=geler BANC_GEL_REF=$(CURDIR)/$(STD_DIR)/diag.json.gz $(STG_ENV) $(STG_SANS) python3 -I station-diag/banc/diag.py \
	  $(SRRUST) $(SDORACLE) $(SRRUST)
	RUSTUP_TOOLCHAIN=$(STATION_RUST) python3 -I tools/banc_gel_lisez.py $(STD_DIR) $(SRRUST) make geler-banc-diag-station

gel-banc-diag-station-un: station-diag $(STG_MACHINE)
	@test -f $(STD_DIR)/LISEZ-MOI.md || { echo "référence figée absente ($(STD_DIR)) : make geler-banc-diag-station"; exit 1; }
	BANC_GEL=gel BANC_GEL_REF=$(CURDIR)/$(STD_DIR)/diag.json.gz $(STG_ENV) $(STG_SANS) python3 -I station-diag/banc/diag.py \
	  $(CURDIR)/$(BUILD)/rtkc-station $(CURDIR)/$(BUILD)/flux_pilier $(CURDIR)/$(BUILD)/rtkc-station $(STC_PREFIXE)

# flux_pilier (C) contre flux-pilier (oracle Rust) : mêmes fichiers et même sortie, octet pour
# octet, pour plusieurs débuts (dont l'heure du passage). Avec le Rust.
essai-flux-pilier: oracle-station-diag station-diag
	@set -e; d=$$(mktemp -d $(STC_TMP)/flux-pilier.XXXXXX); \
	  for t in 0 1700000123 1797508800 1800000000 $$(date +%s); do \
	    mkdir -p $$d/r $$d/c; \
	    $(SDORACLE) flux-pilier $$d/r $$t > $$d/r.txt; $(BUILD)/flux_pilier $$d/c $$t > $$d/c.txt; \
	    cmp $$d/r.txt $$d/c.txt && cmp $$d/r/ref.rtcm $$d/c/ref.rtcm && cmp $$d/r/rov.rtcm $$d/c/rov.rtcm; \
	    echo "flux-pilier, début $$t : identique ($$(stat -c %s $$d/r/ref.rtcm) + $$(stat -c %s $$d/r/rov.rtcm) octets)"; \
	  done; \
	  for a in "" x 1e3 9223372036854775808; do \
	    r=0; $(SDORACLE) flux-pilier $$d/r $$a >/dev/null 2>&1 || r=$$?; c=0; $(BUILD)/flux_pilier $$d/c $$a >/dev/null 2>&1 || c=$$?; \
	    test $$r = $$c || { echo "flux-pilier « $$a » : code Rust $$r, C $$c"; exit 1; }; \
	  done; \
	  rm -rf $$d; echo "essai-flux-pilier : C et Rust identiques"
