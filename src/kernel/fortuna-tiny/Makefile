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
            -I../common/geometry \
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
GEOM_OBJS := build/geom/fixed.o \
             build/geom/trig.o \
             build/geom/line.o \
             build/geom/arc.o \
             build/geom/path.o
OBJS     := $(addprefix build/,$(SRCS:=.o)) $(GEOM_OBJS)

HOST_CFLAGS := -std=c11 -O2 -g -Wall -Wextra -Werror \
               -Iinclude -Icore -Iarch/rv32m -I../common/geometry
HOST_TEST   := build/host/test_task
GEOM_TEST   := build/host/test_geometry

.PHONY: all test size clean

all: build/fortuna-tiny.elf build/fortuna-tiny.bin

build/%.o: %
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

build/geom/%.o: ../common/geometry/%.c
	@mkdir -p build/geom
	$(CC) $(CFLAGS) -c $< -o $@

build/fortuna-tiny.elf: $(OBJS) $(LINKER)
	@mkdir -p build
	$(CC) $(CFLAGS) $(LDFLAGS) -Wl,-e,_start $(OBJS) -o $@

build/fortuna-tiny.bin: build/fortuna-tiny.elf
	llvm-objcopy -O binary $< $@

$(HOST_TEST): tests/host/test_task.c core/task.c
	@mkdir -p build/host
	$(HOST_CC) $(HOST_CFLAGS) $^ -o $@

$(GEOM_TEST): ../common/geometry/fixed.c ../common/geometry/trig.c \
              ../common/geometry/line.c ../common/geometry/arc.c \
              ../common/geometry/path.c \
              ../common/geometry/tests/host/test_geometry.c
	@mkdir -p build/host
	$(HOST_CC) $(HOST_CFLAGS) \
		../common/geometry/fixed.c ../common/geometry/trig.c \
		../common/geometry/line.c ../common/geometry/arc.c \
		../common/geometry/path.c \
		../common/geometry/tests/host/test_geometry.c \
		-o $@

test: $(HOST_TEST) $(GEOM_TEST)
	./$(HOST_TEST)
	./$(GEOM_TEST)

size: build/fortuna-tiny.elf
	llvm-size $<

clean:
	rm -rf build
