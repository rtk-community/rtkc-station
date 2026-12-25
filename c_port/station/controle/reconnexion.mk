.PHONY: test-reconnexion
test-reconnexion: $(SRLIB) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) station/controle/reconnexion.c $^ $(SRLIBS) $(LDLIBS) -o $(BUILD)/test_reconnexion
	$(BUILD)/test_reconnexion
