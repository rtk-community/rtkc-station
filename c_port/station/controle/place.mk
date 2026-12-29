# SPDX-License-Identifier: AGPL-3.0-or-later
.PHONY: test-place
test-place: $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) station/controle/place.c $^ $(STLIBS) $(LDLIBS) -o $(BUILD)/test_place
	python3 -I -c 'import os,shlex,subprocess,tempfile; temp=tempfile.TemporaryDirectory(); subprocess.run(shlex.split("$(ST_RUN)")+[os.path.abspath("$(BUILD)/test_place")],cwd=temp.name,check=True); temp.cleanup()'
