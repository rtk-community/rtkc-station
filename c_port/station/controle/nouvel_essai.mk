.PHONY: test-nouvel_essai
test-nouvel_essai: $(SCLIB) $(SRXLIB) $(SRLIB) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) station/controle/nouvel_essai.c $^ $(SCLIBS) $(LDLIBS) -o $(BUILD)/test_nouvel_essai
	$(ST_RUN) $(BUILD)/test_nouvel_essai
