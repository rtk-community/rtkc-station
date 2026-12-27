# SPDX-License-Identifier: AGPL-3.0-or-later
.PHONY: test-liaison-sortie
test-liaison-sortie: $(SRLIB) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) station/controle/liaison-sortie.c $^ $(SDLIBS) $(LDLIBS) -o $(BUILD)/test_liaison_sortie
	python3 -I -c 'import os,shlex,subprocess,tempfile; temp=tempfile.TemporaryDirectory(); subprocess.run(shlex.split("$(ST_RUN)")+[os.path.abspath("$(BUILD)/test_liaison_sortie")],cwd=temp.name,check=True); temp.cleanup()'
