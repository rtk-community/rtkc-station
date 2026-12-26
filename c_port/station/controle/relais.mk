.PHONY: test-relais
test-relais: $(SRLIB) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) station/controle/relais.c $^ $(SDLIBS) $(LDLIBS) -o $(BUILD)/test_relais
	$(ST_RUN) $(BUILD)/test_relais
