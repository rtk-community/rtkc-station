.PHONY: test-nom_rinex
test-nom_rinex: $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) station/controle/nom_rinex.c $^ $(STLIBS) $(LDLIBS) -o $(BUILD)/test_nom_rinex
	$(ST_RUN) $(BUILD)/test_nom_rinex
