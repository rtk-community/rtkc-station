# SPDX-License-Identifier: AGPL-3.0-or-later
.PHONY: test-place
test-place: $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) -Wl,--wrap=unlinkat,--wrap=statx station/controle/place.c $^ $(STLIBS) $(LDLIBS) -o $(BUILD)/test_place
	python3 -I -c 'import os,shlex,subprocess,tempfile; temp=tempfile.TemporaryDirectory(); subprocess.run(shlex.split("$(ST_RUN)")+[os.path.abspath("$(BUILD)/test_place")],cwd=temp.name,check=True); temp.cleanup()'
# Fils : ThreadSanitizer, une seule fois (ni sous ASan ni sous valgrind, qui jouent déjà test-place).
.PHONY: test-place-fils
test-place-fils: $(STLIB) $(ELIB) $(LIB)
ifeq ($(findstring sanitize,$(OPT))$(ST_RUN),)
	clang-18 $(CFLAGS) -O1 -g -fsanitize=thread station/controle/place_fils.c station/src/st_place.c $^ $(STLIBS) $(LDLIBS) -lpthread -o $(BUILD)/test_place_fils
	python3 -I -c 'import os,subprocess,tempfile; temp=tempfile.TemporaryDirectory(); subprocess.run(["setarch","-R",os.path.abspath("$(BUILD)/test_place_fils")],cwd=temp.name,check=True); temp.cleanup()'
endif
