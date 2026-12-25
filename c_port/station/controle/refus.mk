.PHONY: test-refus
test-refus: $(SRXLIB) $(SRLIB) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) station/controle/refus.c $^ $(SRXLIBS) $(LDLIBS) -o $(BUILD)/test_refus
	python3 -I -c 'import os,subprocess,tempfile; temp=tempfile.TemporaryDirectory(); subprocess.run([os.path.abspath("$(BUILD)/test_refus")],cwd=temp.name,check=True); temp.cleanup()'
