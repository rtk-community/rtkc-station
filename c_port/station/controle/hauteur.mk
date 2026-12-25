.PHONY: test-hauteur
test-hauteur: $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) station/controle/hauteur.c $^ $(STLIBS) $(LDLIBS) -o $(BUILD)/test_hauteur
	$(BUILD)/test_hauteur
