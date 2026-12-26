.PHONY: test-code_reponse
test-code_reponse: $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) station/controle/code_reponse.c $^ $(STLIBS) $(LDLIBS) -o $(BUILD)/test_code_reponse
	$(ST_RUN) $(BUILD)/test_code_reponse
