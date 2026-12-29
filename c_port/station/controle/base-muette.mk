# SPDX-License-Identifier: AGPL-3.0-or-later
# Récepteur retiré ou sans mesures : alerte tenue jusqu'à la reprise de la diffusion.
.PHONY: test-base-muette
test-base-muette: test-base-muette-service $(SRLIB) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) station/controle/base-muette.c $(filter %.a,$^) $(SDLIBS) $(LDLIBS) -o $(BUILD)/test_base_muette
	python3 -I -c 'import os,shlex,subprocess,tempfile; temp=tempfile.TemporaryDirectory(); subprocess.run(shlex.split("$(ST_RUN)")+[os.path.abspath("$(BUILD)/test_base_muette")],cwd=temp.name,check=True); temp.cleanup()'

# La même chose avec le programme entier : port série simulé retiré, mesures arrêtées, Station relancée (six minutes).
.PHONY: test-base-muette-service
test-base-muette-service: $(BUILD)/rtkc-station
	$(SCLSANS) python3 -I station/controle/base-muette.py "$<" "$(ST_RUN)"
