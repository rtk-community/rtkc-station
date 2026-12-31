# SPDX-License-Identifier: AGPL-3.0-or-later
# Les tâches CI sont réparties par module. Les petits essais de régression
# accompagnent le diagnostic, y compris si plusieurs correctifs sont réunis.
ST_CASES := $(wildcard station/controle/*.mk)
ST_CHECKS := test-hub-avis $(if $(ST_CASES),$(shell sed -n 's/^\.PHONY: \(test-.*\)/\1/p' $(ST_CASES)))
ST_PAGES := avertissements maj-en-ligne presentation demarrage premier-reglage bilan-coupures
ST_UI := $(wildcard $(addprefix ../scripts/test-station-vigie-,$(addsuffix .cjs,$(ST_PAGES))))
ST_EXTRAS := calendrier antennes-et-valeurs relecture-listes liaison-hub resultat-alerte signal-retabli mesure ports saisie-nombres
ST_UI += $(wildcard $(addprefix ../scripts/test-station-,$(addsuffix .cjs,$(ST_EXTRAS))))
ST_UI += $(wildcard ../scripts/test-station-vigie-signal-directions.cjs)
ST_SAN := -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all
ST_VG := valgrind -q --error-exitcode=99 --leak-check=full --errors-for-leak-kinds=all
ST_UI += $(wildcard ../scripts/test-station-cadence-rtcm.cjs)
.PHONY: test-station-controles station-controles-ui station-controles-asan station-controles-vg
test-station-c test-station-diag: test-station-controles
test-station-controles: $(ST_CHECKS) station-controles-ui
station-controles-ui:
	@if test -f station-majour/tests/test_corpus.py; then python3 -I station-majour/tests/test_corpus.py; fi
	@set -e; for page in $(ST_UI); do echo "$$page"; node "$$page"; done
asan-station-diag: station-controles-asan
station-controles-asan:
	$(MAKE) BUILD=$(BUILD)/controles-asan OPT="$(ST_SAN)" LDFLAGS="-fsanitize=address,undefined" $(ST_CHECKS)
valgrind-station-diag: station-controles-vg
station-controles-vg:
	$(MAKE) BUILD=$(BUILD)/controles-vg ST_RUN="$(ST_VG)" $(ST_CHECKS)
fuzz-station-diag: fuzz-hub-avis
