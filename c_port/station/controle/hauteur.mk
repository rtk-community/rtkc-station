.PHONY: test-hauteur
test-hauteur: $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) station/controle/hauteur.c $^ $(STLIBS) $(LDLIBS) -o $(BUILD)/test_hauteur
	$(ST_RUN) $(BUILD)/test_hauteur
