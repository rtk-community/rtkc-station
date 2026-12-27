.PHONY: test-liaison
test-liaison: $(SRLIB) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) station/controle/liaison.c $^ $(SDLIBS) $(LDLIBS) -o $(BUILD)/test_liaison
	$(ST_RUN) $(BUILD)/test_liaison

$(BUILD)/liaison-dns.so: station/controle/liaison-dns.c
	@mkdir -p $(@D)
	$(CC) $(WARN) -O2 -shared -fPIC $< -o $@ -ldl

.PHONY: essai-liaison-service
test-station-diag: essai-liaison-service essai-appairage-durable
essai-liaison-service: $(BUILD)/rtkc-station $(BUILD)/liaison-dns.so
	$(SCLSANS) python3 -I station/controle/liaison-service.py $^

.PHONY: essai-appairage-durable
essai-appairage-durable: $(BUILD)/rtkc-station $(BUILD)/liaison-dns.so
	$(SCLSANS) python3 -I station/controle/appairage-durable.py $^
