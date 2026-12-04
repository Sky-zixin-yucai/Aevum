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
RT_BG_TASKS ?= 0

CFLAGS   := --target=riscv32-unknown-elf \
            -march=rv32imc -mabi=ilp32 -mcmodel=medany \
            -ffreestanding -fno-builtin -fno-stack-protector -fno-pic \
            -O2 -g -Wall -Wextra -Werror \
            -Iinclude -Ikernel-core -Iarch/rv32m -Iboard/c3_luatos_core \
            -I../common/geometry -I../common/sched -I../common/rt \
            -I../common/proc \
            -DRT_BG_TASKS=$(RT_BG_TASKS) \
            -DCONFIG_BOARD_C3_LUATOS_CORE=1
LINKER   := arch/rv32m/linker.ld
LDFLAGS  := -nostdlib -fuse-ld=lld \
            -Wl,-T,$(LINKER) \
            -Wl,--gc-sections \
            -Wl,-Map=build/fortuna-tiny.map

SRCS     := main.c \
            kernel-core/task.c \
            kernel-core/process.c \
            kernel-core/rt_platform.c \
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
SCHED_POLICY_OBJ := build/sched_policy.o
SIGNAL_OBJ       := build/proc/signal.o
TABLE_OBJ        := build/proc/table.o
RT_LOOP_OBJ      := build/rt/rt_loop.o
OBJS     := $(addprefix build/,$(SRCS:=.o)) $(GEOM_OBJS) $(SCHED_POLICY_OBJ) \
            $(SIGNAL_OBJ) $(TABLE_OBJ) $(RT_LOOP_OBJ)

HOST_CFLAGS := -std=c11 -O2 -g -Wall -Wextra -Werror \
               -Iinclude -Ikernel-core -Iarch/rv32m -Iboard/c3_luatos_core \
               -I../common/geometry -I../common/sched -I../common/proc
HOST_TEST   := build/host/test_task
PROC_TEST   := build/host/test_process
PROC_CORE_TEST := build/host/test_proc_core
GEOM_TEST   := build/host/test_geometry

.PHONY: all test size clean

all: build/fortuna-tiny.elf build/fortuna-tiny.bin

build/%.o: %
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

build/geom/%.o: ../common/geometry/%.c
	@mkdir -p build/geom
	$(CC) $(CFLAGS) -c $< -o $@

$(SCHED_POLICY_OBJ): ../common/sched/sched_policy.c ../common/sched/sched_policy.h
	@mkdir -p build
	$(CC) $(CFLAGS) -c ../common/sched/sched_policy.c -o $@

$(SIGNAL_OBJ): ../common/proc/signal.c ../common/proc/signal.h \
               ../common/proc/proc_types.h
	@mkdir -p build/proc
	$(CC) $(CFLAGS) -c ../common/proc/signal.c -o $@

$(TABLE_OBJ): ../common/proc/table.c ../common/proc/table.h \
              ../common/proc/proc_types.h
	@mkdir -p build/proc
	$(CC) $(CFLAGS) -c ../common/proc/table.c -o $@

$(RT_LOOP_OBJ): ../common/rt/rt_loop.c ../common/rt/rt_loop.h
	@mkdir -p build/rt
	$(CC) $(CFLAGS) -c ../common/rt/rt_loop.c -o $@

build/fortuna-tiny.elf: $(OBJS) $(LINKER)
	@mkdir -p build
	$(CC) $(CFLAGS) $(LDFLAGS) -Wl,-e,_start $(OBJS) -o $@

build/fortuna-tiny.bin: build/fortuna-tiny.elf
	llvm-objcopy -O binary $< $@

$(HOST_TEST): tests/test_task.c kernel-core/task.c ../common/sched/sched_policy.c
	@mkdir -p build/host
	$(HOST_CC) $(HOST_CFLAGS) $^ -o $@

$(PROC_TEST): tests/test_process.c kernel-core/process.c kernel-core/task.c \
              ../common/sched/sched_policy.c ../common/proc/signal.c \
              ../common/proc/table.c
	@mkdir -p build/host
	$(HOST_CC) $(HOST_CFLAGS) $^ -o $@

$(GEOM_TEST): ../common/geometry/fixed.c ../common/geometry/trig.c \
              ../common/geometry/line.c ../common/geometry/arc.c \
              ../common/geometry/path.c \
              ../common/tests/geometry/test_geometry.c
	@mkdir -p build/host
	$(HOST_CC) $(HOST_CFLAGS) \
		../common/geometry/fixed.c ../common/geometry/trig.c \
		../common/geometry/line.c ../common/geometry/arc.c \
		../common/geometry/path.c \
		../common/tests/geometry/test_geometry.c \
		-o $@

$(PROC_CORE_TEST): ../common/proc/signal.c ../common/proc/table.c \
                   ../common/tests/proc/test_proc_core.c
	@mkdir -p build/host
	$(HOST_CC) $(HOST_CFLAGS) ../common/proc/signal.c \
		../common/proc/table.c ../common/tests/proc/test_proc_core.c \
		-o $@

test: $(HOST_TEST) $(PROC_TEST) $(PROC_CORE_TEST) $(GEOM_TEST)
	./$(HOST_TEST)
	./$(PROC_TEST)
	./$(PROC_CORE_TEST)
	./$(GEOM_TEST)

size: build/fortuna-tiny.elf
	llvm-size $<

clean:
	rm -rf build
