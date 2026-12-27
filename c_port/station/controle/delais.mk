.PHONY: test-delais-station
test-delais-station: $(SRLIB) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) station/controle/delais.c station-chaines/src/st_route.c station-chaines/src/st_fin.c $^ $(SMLIBS) $(LDLIBS) -o $(BUILD)/test_delais_station
	$(ST_RUN) $(BUILD)/test_delais_station
