CC ?= cc
CFLAGS ?= -std=c99 -Wall -Wextra -Werror -Iinclude -Iports/host
BUILD ?= build

SRC = src/ae_link.c src/ae_devices.c src/ae_vehicle.c src/ae_node.c \
      ports/host/host_port.c tests/test_node.c

.PHONY: test clean

test: $(BUILD)/test_node
	./$(BUILD)/test_node

$(BUILD)/test_node: $(SRC)
	mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(SRC) -o $@

clean:
	rm -rf $(BUILD)
