.PHONY: test-diagnostic
test-diagnostic: $(SRLIB) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) station/controle/diagnostic.c $^ $(SDLIBS) $(LDLIBS) -o $(BUILD)/test_diagnostic
	$(BUILD)/test_diagnostic
