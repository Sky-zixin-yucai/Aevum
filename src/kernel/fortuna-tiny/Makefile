# Fortuna Tiny: ESP32-C3 M-mode bring-up.
#
# The cross build needs a RISC-V-capable clang and ld.lld.  On this Windows
# host the current working setup is WSL:
#   cd /mnt/d/Aevum/src/kernel/fortuna-tiny && make
#
# This first cut produces a RAM-linked ELF plus a raw objcopy binary.  The
# flashable ESP32-C3 image is produced by tools/make-image.ps1 (esptool).

CROSS_CC ?= clang
CC       := $(CROSS_CC)
HOST_CC  ?= clang

CFLAGS   := --target=riscv32-unknown-elf \
            -march=rv32imc -mabi=ilp32 -mcmodel=medany \
            -ffreestanding -fno-builtin -fno-stack-protector -fno-pic \
            -O2 -g -Wall -Wextra -Werror \
            -Iinclude -Icore -Iarch/rv32m -Iboard/c3_luatos_core \
            -DCONFIG_BOARD_C3_LUATOS_CORE=1
LINKER   := arch/rv32m/linker.ld
LDFLAGS  := -nostdlib -fuse-ld=lld \
            -Wl,-T,$(LINKER) \
            -Wl,--gc-sections \
            -Wl,-Map=build/fortuna-tiny.map

SRCS     := main.c \
            core/task.c \
            arch/rv32m/start.S \
            arch/rv32m/context.S \
            arch/rv32m/trap.S \
            arch/rv32m/trap.c \
            arch/rv32m/timebase.c \
            board/c3_luatos_core/board.c \
            board/c3_luatos_core/uart.c
OBJS     := $(addprefix build/,$(SRCS:=.o))

HOST_CFLAGS := -std=c11 -O2 -g -Wall -Wextra -Werror -Iinclude -Icore -Iarch/rv32m
HOST_TEST   := build/host/test_task

.PHONY: all test size clean

all: build/fortuna-tiny.elf build/fortuna-tiny.bin

build/%.o: %
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

build/fortuna-tiny.elf: $(OBJS) $(LINKER)
	@mkdir -p build
	$(CC) $(CFLAGS) $(LDFLAGS) -Wl,-e,_start $(OBJS) -o $@

build/fortuna-tiny.bin: build/fortuna-tiny.elf
	llvm-objcopy -O binary $< $@

$(HOST_TEST): tests/host/test_task.c core/task.c
	@mkdir -p build/host
	$(HOST_CC) $(HOST_CFLAGS) $^ -o $@

test: $(HOST_TEST)
	./$(HOST_TEST)

size: build/fortuna-tiny.elf
	llvm-size $<

clean:
	rm -rf build
