.PHONY: test-ports
test-ports: $(STLIB) $(ELIB) $(LIB) | $(BUILD)/rtkc-station
	$(CC) $(CFLAGS) $(LDFLAGS) station/controle/ports.c $^ $(STLIBS) $(LDLIBS) -o $(BUILD)/test_ports
	python3 -I -c 'import os,shlex,subprocess,tempfile; temp=tempfile.TemporaryDirectory(); subprocess.run(shlex.split("$(ST_RUN)")+[os.path.abspath("$(BUILD)/test_ports")],cwd=temp.name,check=True); temp.cleanup()'
	python3 -I station/controle/ports-demarrage.py $(BUILD)/rtkc-station
