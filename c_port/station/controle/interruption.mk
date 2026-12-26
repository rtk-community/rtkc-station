.PHONY: test-interruption
test-interruption: $(SRLIB) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) station/controle/interruption.c $^ $(SDLIBS) $(LDLIBS) -o $(BUILD)/test_interruption
	$(ST_RUN) $(BUILD)/test_interruption
