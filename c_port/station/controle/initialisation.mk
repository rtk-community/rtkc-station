# SPDX-License-Identifier: AGPL-3.0-or-later
.PHONY: test-initialisation
test-initialisation: $(BUILD)/test_initialisation
	python3 -I station/controle/initialisation.py "$<" "$(ST_RUN)"

$(BUILD)/test_initialisation: station/controle/initialisation.c $(SCLIB) $(SRXLIB) $(SRLIB) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) -Wl,--wrap=st_cf_publish $< $(SCLIB) $(SRXLIB) $(SRLIB) $(SCLIB) $(SRXLIB) $(SRLIB) $(STLIB) $(ELIB) $(LIB) $(SCLLIBS) $(LDLIBS) -o $@
