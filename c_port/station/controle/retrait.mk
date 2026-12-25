.PHONY: test-retrait
test-retrait: $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) station/controle/retrait.c $^ $(STLIBS) $(LDLIBS) -o $(BUILD)/test_retrait
	python3 -I -c 'import os,subprocess,tempfile; temp=tempfile.TemporaryDirectory(); subprocess.run([os.path.abspath("$(BUILD)/test_retrait")],cwd=temp.name,check=True); temp.cleanup()'
