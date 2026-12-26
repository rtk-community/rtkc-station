.PHONY: test-liaison
test-liaison: $(SRLIB) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) station/controle/liaison.c $^ $(SDLIBS) $(LDLIBS) -o $(BUILD)/test_liaison
	$(ST_RUN) $(BUILD)/test_liaison
