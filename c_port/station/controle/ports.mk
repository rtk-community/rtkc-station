.PHONY: test-ports
test-ports: $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) station/controle/ports.c $^ $(STLIBS) $(LDLIBS) -o $(BUILD)/test_ports
	python3 -I -c 'import os,subprocess,tempfile; temp=tempfile.TemporaryDirectory(); subprocess.run([os.path.abspath("$(BUILD)/test_ports")],cwd=temp.name,check=True); temp.cleanup()'
