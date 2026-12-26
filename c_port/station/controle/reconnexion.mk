.PHONY: test-reconnexion
test-reconnexion: $(SRLIB) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) station/controle/reconnexion.c $^ $(SRLIBS) $(LDLIBS) -o $(BUILD)/test_reconnexion
	$(ST_RUN) $(BUILD)/test_reconnexion
