# SPDX-License-Identifier: AGPL-3.0-or-later
.PHONY: test-rapport-technique
.PHONY: rapport-technique-check essai-rapport-technique
test-rapport-technique: rapport-technique-check essai-rapport-technique
RT_COMMUN := station-reseau/tests/test_rapport_technique.c station-reseau/src/rapport_technique.c
# Même vérification du module commun que dans le Hub. La cible Valgrind
# utilise son propre exécutable sans instrumentation ASan.
RT_EXE := $(BUILD)/test_rapport_commun$(if $(ST_RUN),-vg,-san)
rapport-technique-check: $(RT_EXE)
	cd station-reseau && sha256sum --check rapport-technique.sha256
	$(ST_RUN) $<
$(RT_EXE): $(RT_COMMUN) station-reseau/src/rapport_technique.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(LDFLAGS) $(if $(ST_RUN),,$(ST_SAN)) -D_POSIX_C_SOURCE=200809L -Istation-reseau/src $(RT_COMMUN) -lm -o $@

essai-rapport-technique: $(SCLIB) $(SRXLIB) $(SRLIB) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) -Wl,--wrap=st_mon_view station/controle/rapport-technique.c $^ $(SCLIB) $(SRXLIB) $(SRLIB) $(STLIB) $(ELIB) $(LIB) $(SCLIBS) $(LDLIBS) -o $(BUILD)/test_rapport_station
	$(SCLSANS) python3 -I -c 'import os,shlex,subprocess,tempfile; t=tempfile.TemporaryDirectory(); subprocess.run(shlex.split("$(ST_RUN)")+[os.path.abspath("$(BUILD)/test_rapport_station")],cwd=t.name,check=True); t.cleanup()'
