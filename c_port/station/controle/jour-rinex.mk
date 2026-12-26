# SPDX-License-Identifier: AGPL-3.0-or-later
.PHONY: test-jour-rinex
test-jour-rinex: $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) station/controle/jour-rinex.c $^ $(STLIBS) $(LDLIBS) -o $(BUILD)/test_jour_rinex
	python3 -I -c 'import os,shlex,subprocess,tempfile; temp=tempfile.TemporaryDirectory(); subprocess.run(shlex.split("$(ST_RUN)")+[os.path.abspath("$(BUILD)/test_jour_rinex")],cwd=temp.name,check=True); temp.cleanup()'
