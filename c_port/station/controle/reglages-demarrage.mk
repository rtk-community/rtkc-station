.PHONY: test-reglages-demarrage
test-reglages-demarrage: $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) station/controle/reglages-demarrage.c $^ $(STLIBS) $(LDLIBS) -o $(BUILD)/test_reglages_demarrage
	python3 -I -c 'import os,shlex,subprocess,tempfile; temp=tempfile.TemporaryDirectory(); subprocess.run(shlex.split("$(ST_RUN)")+[os.path.abspath("$(BUILD)/test_reglages_demarrage")],cwd=temp.name,check=True); temp.cleanup()'
