# SPDX-License-Identifier: AGPL-3.0-or-later
.PHONY: test-acces-reseau
test-acces-reseau: $(SCLIB) $(SRXLIB) $(SRLIB) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) station/controle/acces-reseau.c $^ $(SCLIB) $(SRXLIB) $(SRLIB) $(STLIB) $(ELIB) $(LIB) $(SCLIBS) $(LDLIBS) -o $(BUILD)/test_acces_reseau
	$(SCLSANS) python3 -I -c 'import os,re,shlex,subprocess,tempfile; routes=re.findall(r"\{\"(/[^\"]*)\",\s*[a-zA-Z_]\w*,[^\n]*\"[^\"]*GET",open("station-reseau/src/st_api.c").read()); temp=tempfile.TemporaryDirectory(); subprocess.run(shlex.split("$(ST_RUN)")+[os.path.abspath("$(BUILD)/test_acces_reseau")]+routes,cwd=temp.name,check=True); temp.cleanup()'
