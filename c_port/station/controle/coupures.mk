# SPDX-License-Identifier: AGPL-3.0-or-later
.PHONY: test-coupures
test-coupures: $(SRLIB) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) station/controle/coupures.c $^ $(SRLIBS) -lpthread $(LDLIBS) -o $(BUILD)/test_coupures
	$(ST_RUN) $(BUILD)/test_coupures
