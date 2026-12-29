# Station C sans la Station Rust (sortie du Rust, étape 1 : c_port/docs/station-sortie-du-rust.md).
# Inclus par le Makefile de c_port après tous les modules de la Station.
#
# Quand la Station Rust de référence est là (ST_RUST_LA non vide), rien ne change : normes-,
# asan-, valgrind- et test-station lancent la parité (corpus des oracles, bancs Rust contre C).
# Quand elle n'est pas là, ces quatre cibles lancent les contrôles en C seul ci-dessous, et les
# cibles de parité appelées directement (oracle-station-*, station-rust-*, banc-station-*,
# test-station-<module>…) s'arrêtent en le disant (ST_RUST_GARDE). Le dernier résultat de la parité
# est dans c_port/docs/station-parite-instantane.md.
#
#   make test-station-c      toute la Station, chaque programme d'essai en --c-seul (contrôles
#                            propres au C, sans corpus), bibliotheques.json relu contre
#                            l'exécutable (readelf), essai de bout en bout banc/seul.py sur 127.0.0.1,
#                            limites de la page banc/limites.py, mot de passe d'origine et accès à
#                            l'assistant station-cli/banc/mots_de_passe.py, réglages gardés dans
#                            un fichier station-cli/banc/restauration.py,
#                            résolution des noms banc/noms.py (sauf sous valgrind et qemu),
#                            puis les bancs figés (station/gel.mk : Station C jugée contre les
#                            relevés de la Station Rust)
#   make normes-station-c    la même chose avec gcc-14 puis clang 18, -std=c23 -Werror
#   make asan-station-c      ASan + UBSan (fuites comprises)
#   make valgrind-station-c  valgrind (fuites comprises) : programmes d'essai et exécutable
#   make armv7-station-c ARMV7_RACINE=<racine Alpine armv7>
#                            la même chose pour armv7 (Raspberry Pi 32 bits) : clang 18 croisé,
#                            statique contre la racine (celle de station-paquet/construire.sh
#                            armv7), programmes d'essai et exécutable lancés sous qemu-arm
# Les antennes (station-antennes, sans Rust de toute façon) restent branchées comme avant.

STC_BUILD  ?= $(ST16BUILD)/c-seul
STC_CIBLES := station station-reseau station-rinex station-chaines station-diag station-miseenroute \
              station-appairage station-cli station-majour
STC_ESSAIS := test_station test_station_reseau test_station_rinex test_station_chaines test_station_diag \
              test_station_miseenroute test_station_appairage test_station_cli test_station_majour
STC_TMP    := /tmp/essai-0
# Préfixe des programmes d'essai (STC_LANCE) et de l'exécutable de l'essai de bout en bout
# (STC_PREFIXE) : valgrind, par exemple.
STC_LANCE   ?=
STC_PREFIXE ?=
STC_VG      := valgrind -q --error-exitcode=99 --leak-check=full --show-leak-kinds=all --errors-for-leak-kinds=all \
               --trace-children=no --child-silent-after-fork=yes \
               --suppressions=$(CURDIR)/station-reseau/banc/valgrind.supp

.PHONY: station-c-un test-station-c normes-station-c asan-station-c valgrind-station-c armv7-station-c

# Un passage complet dans $(BUILD) (appelé par les cibles ci-dessous, avec CC, BUILD, OPT).
station-c-un: $(STC_CIBLES)
	@mkdir -p $(STC_TMP)
	@set -e; for t in $(STC_ESSAIS); do \
	  echo "== $$t --c-seul"; \
	  case $$t in \
	    test_station_rinex) env TMPDIR=$(STC_TMP) $(SRXENV) $(STC_LANCE) $(BUILD)/$$t -q --c-seul ;; \
	    test_station_diag) env TMPDIR=$(STC_TMP) SD_AGENTS_CAS=0 $(SDENV) $(SDMESURE) $(STC_LANCE) $(BUILD)/$$t -q --c-seul ;; \
	    *) env TMPDIR=$(STC_TMP) $(STC_LANCE) $(BUILD)/$$t -q --c-seul ;; \
	  esac; \
	done
	$(ST_GEN_UI) --json > $(BUILD)/bibliotheques-attendues.json
	$(ST_GEN_UI) --verifier $(BUILD)/rtkc-station
	cmp -s $(BUILD)/rtkc-station $(BUILD)/rtkc-station-master
	$(if $(STC_PREFIXE),@echo "alertes_fiables.py : non lancé avec $(firstword $(STC_PREFIXE))",$(SRBANC_ALF) --court $(CURDIR)/$(BUILD)/rtkc-station)
	python3 -I station-reseau/banc/seul.py $(CURDIR)/$(BUILD)/rtkc-station \
	  $(CURDIR)/$(BUILD)/bibliotheques-attendues.json $(STC_PREFIXE)
	$(SRBANC_LIM) $(CURDIR)/$(BUILD)/rtkc-station $(STC_PREFIXE) \
	  $(if $(findstring valgrind,$(STC_PREFIXE)),--suppressions=$(CURDIR)/station-cli/banc/valgrind.supp)
	$(SCLSANS) python3 -I station-cli/banc/mots_de_passe.py $(CURDIR)/$(BUILD)/rtkc-station $(STC_PREFIXE)
	$(SCLSANS) python3 -I station-cli/banc/restauration.py $(CURDIR)/$(BUILD)/rtkc-station $(STC_PREFIXE)
	$(if $(STC_PREFIXE),@echo "noms.py : non lancé avec $(firstword $(STC_PREFIXE))",$(SRBANC_NOMS) $(CURDIR)/$(BUILD)/rtkc-station)
	$(MAKE) -s gel-bancs-station-un
	$(MAKE) -s gel-oracles-station-un
	$(MAKE) -s gel-banc-firmware-station-un
	$(MAKE) -s gel-banc-diag-station-un

test-station-c:
	@echo "Station C seule : la parité contre la Station Rust n'est PAS vérifiée ici (dernier résultat : c_port/docs/station-parite-instantane.md)."
	$(MAKE) -s BUILD=$(STC_BUILD) station-c-un

normes-station-c:
	@echo "Station C seule : la parité contre la Station Rust n'est PAS vérifiée ici (dernier résultat : c_port/docs/station-parite-instantane.md)."
	@set -e; for cc in $(NORMES_CC); do \
	  echo "== Station C seule : $$cc -std=c23 -Werror"; \
	  $(MAKE) -s CC=$$cc BUILD=$(STC_BUILD)/normes-$$cc station-c-un; \
	done

asan-station-c:
	@set -e; d=$(CURDIR)/$(STC_BUILD)/asan/journaux-$$(date +%s%N); mkdir -p $$d; \
	  ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:log_path=$$d/asan \
	  UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1:log_path=$$d/ubsan \
	  $(MAKE) -s BUILD=$(STC_BUILD)/asan OPT="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all" \
	    LDFLAGS="-fsanitize=address,undefined" station-c-un; \
	  if ls $$d/*san* >/dev/null 2>&1; then cat $$d/*san*; exit 1; fi; \
	  echo "asan-station-c : aucun rapport d'ASan ni d'UBSan"

valgrind-station-c:
	@command -v valgrind >/dev/null || { echo "valgrind absent"; exit 1; }
	@set -e; d=$(CURDIR)/$(STC_BUILD)/vg/journaux-$$(date +%s%N); mkdir -p $$d; \
	  $(MAKE) -s BUILD=$(STC_BUILD)/vg OPT="-O1 -g" STC_LANCE="$(STC_VG)" \
	    STC_PREFIXE="$(STC_VG) --log-file=$$d/vg-%p.log" station-c-un; \
	  if grep -l . $$d/vg-*.log >/dev/null 2>&1; then cat $$d/vg-*.log; exit 1; fi; \
	  echo "valgrind-station-c : aucune erreur ni fuite"

ARMV7_RACINE ?=
armv7-station-c:
	@test -f "$(ARMV7_RACINE)/usr/lib/libevent_core.a" || { echo "ARMV7_RACINE : racine Alpine armv7 (station-paquet/construire.sh armv7)"; exit 1; }
	@command -v qemu-arm >/dev/null || { echo "qemu-arm absent (paquet qemu-user)"; exit 1; }
	$(MAKE) -s BUILD=$(STC_BUILD)/armv7 CC="clang-18 --target=armv7-alpine-linux-musleabihf --sysroot=$(abspath $(ARMV7_RACINE))" \
	  CC_HOTE=clang-18 LDFLAGS="-static -fuse-ld=lld" STC_LANCE=qemu-arm STC_PREFIXE=qemu-arm station-c-un

ifeq ($(ST_RUST_LA),)
normes-station: normes-station-c
asan-station: asan-station-c
valgrind-station: valgrind-station-c
test-station: test-station-c
endif
