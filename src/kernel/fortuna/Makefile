CC ?= cc
CFLAGS ?= -std=c11 -Wall -Wextra -Werror -pedantic -O2 -I.
BUILD ?= build/host

PROCESS_OBJ := $(BUILD)/process.o
TEST_BIN := $(BUILD)/test_process

.PHONY: all test clean

all: $(TEST_BIN)

$(BUILD):
	mkdir -p $(BUILD)

$(PROCESS_OBJ): process.c process.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c process.c -o $(PROCESS_OBJ)

$(TEST_BIN): test_process.c $(PROCESS_OBJ) process.h types.h | $(BUILD)
	$(CC) $(CFLAGS) test_process.c $(PROCESS_OBJ) -o $(TEST_BIN)

test: $(TEST_BIN)
	./$(TEST_BIN)

clean:
	rm -rf $(BUILD)
