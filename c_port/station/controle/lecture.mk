.PHONY: test-lecture-position
test-lecture-position: $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) station/controle/lecture.c $^ $(STLIBS) $(LDLIBS) -o $(BUILD)/test_lecture_position
	$(BUILD)/test_lecture_position
