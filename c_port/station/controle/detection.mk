# SPDX-License-Identifier: AGPL-3.0-or-later
.PHONY: test-detection
test-detection: $(SCLIB) $(SRXLIB) $(SRLIB) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) station/controle/detection.c $^ $(SCLIBS) $(LDLIBS) -o $(BUILD)/test_detection
	python3 -I -c 'import os,shlex,subprocess,tempfile; temp=tempfile.TemporaryDirectory(); subprocess.run(shlex.split("$(ST_RUN)")+[os.path.abspath("$(BUILD)/test_detection")],cwd=temp.name,check=True); temp.cleanup()'
