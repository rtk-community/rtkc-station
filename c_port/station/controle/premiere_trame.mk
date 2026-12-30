# SPDX-License-Identifier: AGPL-3.0-or-later
.PHONY: test-premiere-trame
test-premiere-trame: $(SCLIB) $(SRXLIB) $(SRLIB) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) station/controle/premiere_trame.c $^ $(SCLIBS) $(LDLIBS) -o $(BUILD)/test_premiere_trame
	$(ST_RUN) $(BUILD)/test_premiere_trame
