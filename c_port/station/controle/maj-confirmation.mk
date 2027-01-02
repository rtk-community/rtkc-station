# SPDX-License-Identifier: AGPL-3.0-or-later
# Mise à jour confirmée seulement si la base diffuse comme avant (horloge simulée : quelques secondes).
MAJ_HUB_SIMULE := ,--wrap=mj_hub_state,--wrap=mj_hub_stopping,--wrap=mj_hub_resource,--wrap=mj_hub_set_status,--wrap=mj_hub_post_json,--wrap=st_upd_check_delivery,--wrap=st_sd_exit
.PHONY: test-maj-confirmation
test-maj-confirmation: $(SRLIB) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) -Wl,--wrap=clock_gettime,--wrap=event_add$(MAJ_HUB_SIMULE) station/controle/maj-confirmation.c $^ $(SDLIBS) $(LDLIBS) -o $(BUILD)/test_maj_confirmation
	python3 -I -c 'import os,shlex,subprocess,tempfile; temp=tempfile.TemporaryDirectory(); subprocess.run(shlex.split("$(ST_RUN)")+[os.path.abspath("$(BUILD)/test_maj_confirmation")],cwd=temp.name,check=True); temp.cleanup()'

# La même chose avec le programme entier et le lanceur, à la vraie heure (cinq minutes) : jouée une fois,
# avec test-station-majour.
.PHONY: essai-maj-confirmation essai-lanceur-repli
essai-maj-confirmation: $(BUILD)/rtkc-station
	$(SCLSANS) python3 -I station/controle/maj-confirmation.py "$<"
	$(MAKE) -s BUILD=$(BUILD) essai-lanceur-repli

essai-lanceur-repli: $(BUILD)/rtkc-station
	$(SCLSANS) unshare --mount --propagation private python3 -I station/controle/lanceur-repli.py "$<"
