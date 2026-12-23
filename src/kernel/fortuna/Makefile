RT_BG_TASKS ?= 0
RENODE ?= 0
CC := clang
LD := ld.lld
HOSTCC ?= cc
CFLAGS ?= --target=riscv32-unknown-elf -march=rv32imac -mabi=ilp32 \
               -ffreestanding -fno-builtin -nostdlib -O2 -Wall -Wextra -Werror \
               -I. -I../common/geometry -I../common/sched -I../common/rt -I../common/proc \
               -I../common/control_proto -I../common/motion \
               -I../common/memoria -I../common/skill \
               -I../common/libc -I../common/libc/include \
               -DRT_BG_TASKS=$(RT_BG_TASKS) -DMEM_W_DYNAMIC
# 分片机存储的帧数；物理板按可用内存传不同的值，默认仍是 4 MiB。
MEM_FRAMES ?= 1024
CFLAGS += -DVM_FRAME_COUNT=$(MEM_FRAMES)
HOSTCFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -I. -I../common/geometry \
                     -I../common/sched -I../common/proc -I../common/control_proto \
                     -I../common/motion -I../common/libc -I../common/libc/include
HOSTTOOL_CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror
LDFLAGS ?= -m elf32lriscv
ifeq ($(RENODE),1)
CFLAGS += -DFORTUNA_RENODE
BUILD ?= build/rv32-renode
else
BUILD ?= build/rv32
endif
CFLAGS += -I$(BUILD)
RENODE_BUILD := build/rv32-renode
RENODE_STUB_OBJ := $(RENODE_BUILD)/fortuna-mmode.o
RENODE_STUB := $(RENODE_BUILD)/fortuna-mmode.bin
HOST_BUILD ?= build/host
# 帧数是编译期常量，改了不会自动重编；用一个 stamp 记住上次的值，
# 值变了就让 vm.o 过期，免得 make MEM_FRAMES=128 却链回旧的 4 MiB 池。
FRAME_STAMP := $(BUILD)/mem-frames
.PHONY: FORCE
FORCE:
$(FRAME_STAMP): FORCE | $(BUILD)
	@echo $(MEM_FRAMES) > $@.tmp; \
	if cmp -s $@.tmp $@; then rm -f $@.tmp; else mv $@.tmp $@; fi

START_OBJ := $(BUILD)/start.o
TRAP_OBJ := $(BUILD)/trap_entry.o
UART_OBJ := $(BUILD)/uart.o
PLIC_OBJ := $(BUILD)/plic.o
PCI_OBJ := $(BUILD)/pci.o
XHCI_OBJ := $(BUILD)/xhci.o
USB_HCI_OBJ := $(BUILD)/usb_hci.o
VIRTIO_BLK_OBJ := $(BUILD)/virtio_blk.o
VIRTIO_NET_OBJ := $(BUILD)/virtio_net.o
NET_OBJ := $(BUILD)/net.o
VIRTIO_BT_OBJ := $(BUILD)/virtio_bt.o
BT_OBJ := $(BUILD)/bt.o
HFP_OBJ := $(BUILD)/hfp.o
NOTIFY_OBJ := $(BUILD)/notify.o
A2DP_OBJ := $(BUILD)/a2dp.o
A2DP_CLIP_BIN := tools/notify_sbc.bin
CLIP_INFO_H := $(BUILD)/clip_info.h
CLIP_BASE ?= 0x80C00000
CONTROL_GOAL_OBJ := $(BUILD)/goal.o
CONTROL_INTENT_OBJ := $(BUILD)/intent.o
CONTROL_JOINT_OBJ := $(BUILD)/joint.o
CONTROL_STATUS_OBJ := $(BUILD)/status.o
WAN_OBJ := $(BUILD)/wan.o
MOTION_OBJ := $(BUILD)/motion.o
# 主干统一后，memoria/ 一个目录就是整个环。内核侧只编"跨拍记忆 + 安全 + 目标"
# 内核只跑 mem_step：ring.c 自带读、投影、打分、写回整条链，project_math
# 与 score_predict 是它唯一的两个外部依赖。七段装配（core_step）、语言核、
# 动作核、姿态/安全/目标核都留在主机侧训练，不进内核镜像。
MEMORIA_SRCS := ../common/memoria/ring.c ../common/memoria/project_math.c \
                ../common/memoria/score_predict.c
MEMORIA_OBJS := $(patsubst ../common/memoria/%.c,$(BUILD)/memoria_%.o,$(MEMORIA_SRCS))
# ring.c 的快照口还要问语言网与思考环有多大，两个器官都不进镜像，
# 由 memoria_stub.c 把"没有"答成 0（段 1 只有行为网、不写段 6）。
MEMORIA_STUB_OBJ := $(BUILD)/memoria_stub.o
MEMORIA_TASK_OBJ := $(BUILD)/memoria_task.o
DIV64_OBJ := $(BUILD)/div64.o
SKILL_OBJS :=
LIBC_OBJ := $(BUILD)/libc.o
LIBC_HEADERS := $(wildcard ../common/libc/include/*.h)
BLOCK_CACHE_OBJ := $(BUILD)/block_cache.o
SCHED_OBJ := $(BUILD)/sched.o
SCHED_POLICY_OBJ := $(BUILD)/sched_policy.o
SIGNAL_OBJ := $(BUILD)/signal.o
TABLE_OBJ := $(BUILD)/table.o
RT_LOOP_OBJ := $(BUILD)/rt_loop.o
RT_PLATFORM_OBJ := $(BUILD)/rt_platform.o
TRAP_C_OBJ := $(BUILD)/trap.o
VM_OBJ := $(BUILD)/vm.o
PROCESS_OBJ := $(BUILD)/process.o
SYSCALL_OBJ := $(BUILD)/syscall.o
TTY_OBJ := $(BUILD)/tty.o
FD_OBJ := $(BUILD)/fd.o
PIPE_OBJ := $(BUILD)/pipe.o
VFS_OBJ := $(BUILD)/vfs.o
RAMFS_OBJ := $(BUILD)/ramfs.o
FORTUNAFS_OBJ := $(BUILD)/fortunafs.o
USER_RAW_OBJ := $(BUILD)/user_shell_raw.o
USER_OBJ := $(BUILD)/user_shell.o
EXEC_RAW_OBJ := $(BUILD)/exec_raw.o
EXEC_ELF := $(BUILD)/exec.elf
EXEC_BODY := $(BUILD)/exec.body
EXEC_BIN := $(BUILD)/exec.bin
EXEC_BLOB_C := $(BUILD)/exec_blob.c
EXEC_BLOB_OBJ := $(BUILD)/exec_blob.o
SIGTEST_RAW_OBJ := $(BUILD)/sigtest_raw.o
SIGTEST_ELF := $(BUILD)/sigtest.elf
SIGTEST_BODY := $(BUILD)/sigtest.body
SIGTEST_BIN := $(BUILD)/sigtest.bin
SIGTEST_BLOB_C := $(BUILD)/sigtest_blob.c
SIGTEST_BLOB_OBJ := $(BUILD)/sigtest_blob.o
PIPETEST_RAW_OBJ := $(BUILD)/pipetest_raw.o
PIPETEST_ELF := $(BUILD)/pipetest.elf
PIPETEST_BODY := $(BUILD)/pipetest.body
PIPETEST_BIN := $(BUILD)/pipetest.bin
PIPETEST_BLOB_C := $(BUILD)/pipetest_blob.c
PIPETEST_BLOB_OBJ := $(BUILD)/pipetest_blob.o
SUSPENDTEST_RAW_OBJ := $(BUILD)/suspendtest_raw.o
SUSPENDTEST_ELF := $(BUILD)/suspendtest.elf
SUSPENDTEST_BODY := $(BUILD)/suspendtest.body
SUSPENDTEST_BIN := $(BUILD)/suspendtest.bin
SUSPENDTEST_BLOB_C := $(BUILD)/suspendtest_blob.c
SUSPENDTEST_BLOB_OBJ := $(BUILD)/suspendtest_blob.o
SIGWAITTEST_RAW_OBJ := $(BUILD)/sigwaittest_raw.o
SIGWAITTEST_ELF := $(BUILD)/sigwaittest.elf
SIGWAITTEST_BODY := $(BUILD)/sigwaittest.body
SIGWAITTEST_BIN := $(BUILD)/sigwaittest.bin
SIGWAITTEST_BLOB_C := $(BUILD)/sigwaittest_blob.c
SIGWAITTEST_BLOB_OBJ := $(BUILD)/sigwaittest_blob.o
RESTARTTEST_RAW_OBJ := $(BUILD)/restarttest_raw.o
RESTARTTEST_ELF := $(BUILD)/restarttest.elf
RESTARTTEST_BODY := $(BUILD)/restarttest.body
RESTARTTEST_BIN := $(BUILD)/restarttest.bin
RESTARTTEST_BLOB_C := $(BUILD)/restarttest_blob.c
RESTARTTEST_BLOB_OBJ := $(BUILD)/restarttest_blob.o
ALTSTACKTEST_RAW_OBJ := $(BUILD)/altstacktest_raw.o
ALTSTACKTEST_ELF := $(BUILD)/altstacktest.elf
ALTSTACKTEST_BODY := $(BUILD)/altstacktest.body
ALTSTACKTEST_BIN := $(BUILD)/altstacktest.bin
ALTSTACKTEST_BLOB_C := $(BUILD)/altstacktest_blob.c
ALTSTACKTEST_BLOB_OBJ := $(BUILD)/altstacktest_blob.o
STOPCONTTEST_RAW_OBJ := $(BUILD)/stopconttest_raw.o
STOPCONTTEST_ELF := $(BUILD)/stopconttest.elf
STOPCONTTEST_BODY := $(BUILD)/stopconttest.body
STOPCONTTEST_BIN := $(BUILD)/stopconttest.bin
STOPCONTTEST_BLOB_C := $(BUILD)/stopconttest_blob.c
STOPCONTTEST_BLOB_OBJ := $(BUILD)/stopconttest_blob.o
PGRPTEST_RAW_OBJ := $(BUILD)/pgrptest_raw.o
PGRPTEST_ELF := $(BUILD)/pgrptest.elf
PGRPTEST_BODY := $(BUILD)/pgrptest.body
PGRPTEST_BIN := $(BUILD)/pgrptest.bin
PGRPTEST_BLOB_C := $(BUILD)/pgrptest_blob.c
PGRPTEST_BLOB_OBJ := $(BUILD)/pgrptest_blob.o
UNLINKTEST_RAW_OBJ := $(BUILD)/unlinktest_raw.o
UNLINKTEST_ELF := $(BUILD)/unlinktest.elf
UNLINKTEST_BODY := $(BUILD)/unlinktest.body
UNLINKTEST_BIN := $(BUILD)/unlinktest.bin
UNLINKTEST_BLOB_C := $(BUILD)/unlinktest_blob.c
UNLINKTEST_BLOB_OBJ := $(BUILD)/unlinktest_blob.o
RENAMETEST_RAW_OBJ := $(BUILD)/renametest_raw.o
RENAMETEST_ELF := $(BUILD)/renametest.elf
RENAMETEST_BODY := $(BUILD)/renametest.body
RENAMETEST_BIN := $(BUILD)/renametest.bin
RENAMETEST_BLOB_C := $(BUILD)/renametest_blob.c
RENAMETEST_BLOB_OBJ := $(BUILD)/renametest_blob.o
JOBCTLTEST_RAW_OBJ := $(BUILD)/jobctltest_raw.o
JOBCTLTEST_ELF := $(BUILD)/jobctltest.elf
JOBCTLTEST_BODY := $(BUILD)/jobctltest.body
JOBCTLTEST_BIN := $(BUILD)/jobctltest.bin
JOBCTLTEST_BLOB_C := $(BUILD)/jobctltest_blob.c
JOBCTLTEST_BLOB_OBJ := $(BUILD)/jobctltest_blob.o
FAULTTEST_RAW_OBJ := $(BUILD)/faulttest_raw.o
FAULTTEST_ELF := $(BUILD)/faulttest.elf
FAULTTEST_BODY := $(BUILD)/faulttest.body
FAULTTEST_BIN := $(BUILD)/faulttest.bin
FAULTTEST_BLOB_C := $(BUILD)/faulttest_blob.c
FAULTTEST_BLOB_OBJ := $(BUILD)/faulttest_blob.o
VMTEST_RAW_OBJ := $(BUILD)/vmtest_raw.o
VMTEST_ELF := $(BUILD)/vmtest.elf
VMTEST_BODY := $(BUILD)/vmtest.body
VMTEST_BIN := $(BUILD)/vmtest.bin
VMTEST_BLOB_C := $(BUILD)/vmtest_blob.c
VMTEST_BLOB_OBJ := $(BUILD)/vmtest_blob.o
TTICTEST_RAW_OBJ := $(BUILD)/ttictest_raw.o
TTICTEST_ELF := $(BUILD)/ttictest.elf
TTICTEST_BODY := $(BUILD)/ttictest.body
TTICTEST_BIN := $(BUILD)/ttictest.bin
TTICTEST_BLOB_C := $(BUILD)/ttictest_blob.c
TTICTEST_BLOB_OBJ := $(BUILD)/ttictest_blob.o
WAITTEST_RAW_OBJ := $(BUILD)/waittest_raw.o
WAITTEST_ELF := $(BUILD)/waittest.elf
WAITTEST_BODY := $(BUILD)/waittest.body
WAITTEST_BIN := $(BUILD)/waittest.bin
WAITTEST_BLOB_C := $(BUILD)/waittest_blob.c
WAITTEST_BLOB_OBJ := $(BUILD)/waittest_blob.o
PRIOTEST_RAW_OBJ := $(BUILD)/priotest_raw.o
PRIOTEST_ELF := $(BUILD)/priotest.elf
PRIOTEST_BODY := $(BUILD)/priotest.body
PRIOTEST_BIN := $(BUILD)/priotest.bin
PRIOTEST_BLOB_C := $(BUILD)/priotest_blob.c
PRIOTEST_BLOB_OBJ := $(BUILD)/priotest_blob.o
PRIOEXP_RAW_OBJ := $(BUILD)/prioexp_raw.o
PRIOEXP_ELF := $(BUILD)/prioexp.elf
PRIOEXP_BODY := $(BUILD)/prioexp.body
PRIOEXP_BIN := $(BUILD)/prioexp.bin
PRIOEXP_BLOB_C := $(BUILD)/prioexp_blob.c
PRIOEXP_BLOB_OBJ := $(BUILD)/prioexp_blob.o
MIXEXP_RAW_OBJ := $(BUILD)/mixexp_raw.o
MIXEXP_ELF := $(BUILD)/mixexp.elf
MIXEXP_BODY := $(BUILD)/mixexp.body
MIXEXP_BIN := $(BUILD)/mixexp.bin
MIXEXP_BLOB_C := $(BUILD)/mixexp_blob.c
MIXEXP_BLOB_OBJ := $(BUILD)/mixexp_blob.o
GEOM_FIXED_OBJ := $(BUILD)/geom_fixed.o
GEOM_TRIG_OBJ := $(BUILD)/geom_trig.o
GEOM_LINE_OBJ := $(BUILD)/geom_line.o
GEOM_ARC_OBJ := $(BUILD)/geom_arc.o
GEOM_PATH_OBJ := $(BUILD)/geom_path.o
GEOM_OBJS := $(GEOM_FIXED_OBJ) $(GEOM_TRIG_OBJ) $(GEOM_LINE_OBJ) \
                   $(GEOM_ARC_OBJ) $(GEOM_PATH_OBJ)
MAIN_OBJ := $(BUILD)/main.o
KERNEL := $(BUILD)/kernel.elf

HOST_TEST := $(HOST_BUILD)/test_process
PROC_CORE_TEST := $(HOST_BUILD)/test_proc_core
FD_TEST := $(HOST_BUILD)/test_fd
TTY_TEST := $(HOST_BUILD)/test_tty
VFS_TEST := $(HOST_BUILD)/test_vfs
GEOM_TEST := $(HOST_BUILD)/test_geometry
GOAL_TEST := $(HOST_BUILD)/test_goal
INTENT_TEST := $(HOST_BUILD)/test_intent
MOTION_TEST := $(HOST_BUILD)/test_motion
LIBC_TEST := $(HOST_BUILD)/test_libc
SCHED_POLICY_TEST := $(HOST_BUILD)/test_sched_policy
MKFFS := $(HOST_BUILD)/mkffs

ifeq ($(OS),Windows_NT)
HOST_EXE := .exe
HOST_TEST := $(HOST_TEST)$(HOST_EXE)
FD_TEST := $(FD_TEST)$(HOST_EXE)
TTY_TEST := $(TTY_TEST)$(HOST_EXE)
VFS_TEST := $(VFS_TEST)$(HOST_EXE)
GOAL_TEST := $(GOAL_TEST)$(HOST_EXE)
INTENT_TEST := $(INTENT_TEST)$(HOST_EXE)
MOTION_TEST := $(MOTION_TEST)$(HOST_EXE)
LIBC_TEST := $(LIBC_TEST)$(HOST_EXE)
SCHED_POLICY_TEST := $(SCHED_POLICY_TEST)$(HOST_EXE)
MKFFS := $(MKFFS)$(HOST_EXE)
else
HOST_EXE :=
endif

.PHONY: all run run-disk disk test clean renode

all: $(KERNEL)

$(BUILD):
	mkdir -p $(BUILD)

$(HOST_BUILD):
	mkdir -p $(HOST_BUILD)

$(START_OBJ): arch/riscv/start.S | $(BUILD)
	$(CC) $(CFLAGS) -c arch/riscv/start.S -o $(START_OBJ)

$(TRAP_OBJ): arch/riscv/trap.S | $(BUILD)
	$(CC) $(CFLAGS) -c arch/riscv/trap.S -o $(TRAP_OBJ)

$(UART_OBJ): drivers/uart.c drivers/uart.h ../common/control_proto/status.h tty.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c drivers/uart.c -o $(UART_OBJ)

$(PLIC_OBJ): drivers/plic.c drivers/plic.h drivers/uart.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c drivers/plic.c -o $(PLIC_OBJ)

$(PCI_OBJ): drivers/pci.c drivers/pci.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c drivers/pci.c -o $(PCI_OBJ)

$(XHCI_OBJ): drivers/xhci.c drivers/xhci.h drivers/pci.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c drivers/xhci.c -o $(XHCI_OBJ)

$(USB_HCI_OBJ): drivers/usb_hci.c drivers/usb_hci.h drivers/xhci.h drivers/uart.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c drivers/usb_hci.c -o $(USB_HCI_OBJ)

$(VIRTIO_BLK_OBJ): drivers/virtio_blk.c drivers/virtio_blk.h sbi.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c drivers/virtio_blk.c -o $(VIRTIO_BLK_OBJ)

$(VIRTIO_NET_OBJ): drivers/virtio_net.c drivers/virtio_net.h sbi.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c drivers/virtio_net.c -o $(VIRTIO_NET_OBJ)

$(NET_OBJ): net/net.c net/net.h drivers/virtio_net.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c net/net.c -o $(NET_OBJ)

$(VIRTIO_BT_OBJ): drivers/virtio_bt.c drivers/virtio_bt.h sbi.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c drivers/virtio_bt.c -o $(VIRTIO_BT_OBJ)

$(BT_OBJ): net/bt.c net/bt.h net/hfp.h drivers/uart.h drivers/usb_hci.h drivers/virtio_bt.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c net/bt.c -o $(BT_OBJ)

$(HFP_OBJ): net/hfp.c net/hfp.h drivers/usb_hci.h drivers/uart.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c net/hfp.c -o $(HFP_OBJ)

$(NOTIFY_OBJ): net/notify.c net/net.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c net/notify.c -o $(NOTIFY_OBJ)

$(A2DP_OBJ): net/a2dp.c net/a2dp.h drivers/usb_hci.h drivers/uart.h sched.h types.h $(CLIP_INFO_H) | $(BUILD)
	$(CC) $(CFLAGS) -c net/a2dp.c -o $(A2DP_OBJ)

# A2DP 的 SBC 载荷不进内核镜像：宿主编好 tools/notify_sbc.bin，
# 启动时由 QEMU loader 或板上的 flash 分区提供。内核只保留地址和长度。
$(CLIP_INFO_H): $(A2DP_CLIP_BIN) | $(BUILD)
	@printf '#define CLIP_BASE %su\n#define CLIP_LEN %uu\n' $(CLIP_BASE) "$$(wc -c < $(A2DP_CLIP_BIN))" > $@

$(CONTROL_GOAL_OBJ): ../common/control_proto/goal.c ../common/control_proto/goal.h ../common/geometry/geom_types.h | $(BUILD)
	$(CC) $(CFLAGS) -c ../common/control_proto/goal.c -o $(CONTROL_GOAL_OBJ)

$(CONTROL_INTENT_OBJ): ../common/control_proto/intent.c ../common/control_proto/intent.h ../common/geometry/geom_types.h | $(BUILD)
	$(CC) $(CFLAGS) -c ../common/control_proto/intent.c -o $(CONTROL_INTENT_OBJ)

$(CONTROL_JOINT_OBJ): ../common/control_proto/joint.c ../common/control_proto/joint.h ../common/geometry/geom_types.h | $(BUILD)
	$(CC) $(CFLAGS) -c ../common/control_proto/joint.c -o $(CONTROL_JOINT_OBJ)

$(WAN_OBJ): net/wan.c net/wan.h net/net.h drivers/uart.h ../common/control_proto/intent.h ../common/control_proto/joint.h ../common/motion/motion.h sched.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c net/wan.c -o $(WAN_OBJ)

$(CONTROL_STATUS_OBJ): ../common/control_proto/status.c ../common/control_proto/status.h ../common/geometry/geom_types.h | $(BUILD)
	$(CC) $(CFLAGS) -c ../common/control_proto/status.c -o $(CONTROL_STATUS_OBJ)

$(MOTION_OBJ): ../common/motion/motion.c ../common/motion/motion.h ../common/control_proto/goal.h ../common/geometry/path.h | $(BUILD)
	$(CC) $(CFLAGS) -c ../common/motion/motion.c -o $(MOTION_OBJ)

$(LIBC_OBJ): ../common/libc/libc.c ../common/libc/libc.h \
                   $(LIBC_HEADERS) | $(BUILD)
	$(CC) $(CFLAGS) -c ../common/libc/libc.c -o $(LIBC_OBJ)

$(BLOCK_CACHE_OBJ): block_cache.c block_cache.h drivers/virtio_blk.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c block_cache.c -o $(BLOCK_CACHE_OBJ)

$(SCHED_OBJ): sched.c sched.h process.h vm.h trap.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c sched.c -o $(SCHED_OBJ)

$(SCHED_POLICY_OBJ): ../common/sched/sched_policy.c ../common/sched/sched_policy.h | $(BUILD)
	$(CC) $(CFLAGS) -c ../common/sched/sched_policy.c -o $(SCHED_POLICY_OBJ)

$(RT_LOOP_OBJ): ../common/rt/rt_loop.c ../common/rt/rt_loop.h | $(BUILD)
	$(CC) $(CFLAGS) -c ../common/rt/rt_loop.c -o $(RT_LOOP_OBJ)

$(RT_PLATFORM_OBJ): rt_platform.c rt_platform.h sched.h ../common/geometry/path.h ../common/motion/motion.h net/net.h ../common/control_proto/goal.h ../common/control_proto/status.h | $(BUILD)
	$(CC) $(CFLAGS) -c rt_platform.c -o $(RT_PLATFORM_OBJ)

$(SIGNAL_OBJ): ../common/proc/signal.c ../common/proc/signal.h ../common/proc/proc_types.h | $(BUILD)
	$(CC) $(CFLAGS) -c ../common/proc/signal.c -o $(SIGNAL_OBJ)

$(TABLE_OBJ): ../common/proc/table.c ../common/proc/table.h ../common/proc/proc_types.h | $(BUILD)
	$(CC) $(CFLAGS) -c ../common/proc/table.c -o $(TABLE_OBJ)

$(PROCESS_OBJ): process.c process.h fd.h vm.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c process.c -o $(PROCESS_OBJ)

$(TRAP_C_OBJ): trap.c trap.h sbi.h sched.h syscall.h drivers/plic.h drivers/uart.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c trap.c -o $(TRAP_C_OBJ)

$(VM_OBJ): vm.c vm.h types.h $(FRAME_STAMP) | $(BUILD)
	$(CC) $(CFLAGS) -c vm.c -o $(VM_OBJ)

$(SYSCALL_OBJ): syscall.c syscall.h fortunafs.h trap.h sched.h tty.h vfs.h fd.h process.h block_cache.h vm.h drivers/uart.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c syscall.c -o $(SYSCALL_OBJ)

$(TTY_OBJ): tty.c tty.h sched.h drivers/uart.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c tty.c -o $(TTY_OBJ)

$(FD_OBJ): fd.c fd.h pipe.h tty.h vfs.h drivers/uart.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c fd.c -o $(FD_OBJ)

$(PIPE_OBJ): pipe.c pipe.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c pipe.c -o $(PIPE_OBJ)

$(VFS_OBJ): vfs.c vfs.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c vfs.c -o $(VFS_OBJ)

$(RAMFS_OBJ): ramfs.c ramfs.h vfs.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c ramfs.c -o $(RAMFS_OBJ)

$(FORTUNAFS_OBJ): fortunafs.c fortunafs.h vfs.h block_cache.h drivers/virtio_blk.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c fortunafs.c -o $(FORTUNAFS_OBJ)

$(USER_RAW_OBJ): user/shell.c user/lib.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -Oz -c user/shell.c -o $(USER_RAW_OBJ)

$(USER_OBJ): $(USER_RAW_OBJ)
	llvm-objcopy --rename-section .text=.user.text \
		--rename-section .rodata=.user.rodata \
		--rename-section .rodata.str1.1=.user.rodata \
		--rename-section .data=.user.data \
		$(USER_RAW_OBJ) $(USER_OBJ)

$(EXEC_RAW_OBJ): user/exec.c user/lib.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c user/exec.c -o $(EXEC_RAW_OBJ)

$(EXEC_ELF): $(EXEC_RAW_OBJ) user/user.ld
	$(LD) $(LDFLAGS) -T user/user.ld $(EXEC_RAW_OBJ) -o $(EXEC_ELF)

$(EXEC_BODY): $(EXEC_ELF)
	llvm-objcopy -O binary $(EXEC_ELF) $(EXEC_BODY)

$(EXEC_BIN): $(EXEC_BODY)
	printf 'FEXE' > $(EXEC_BIN)
	cat $(EXEC_BODY) >> $(EXEC_BIN)

$(EXEC_BLOB_C): $(EXEC_BIN)
	xxd -i -n exec_program_bin $(EXEC_BIN) > $(EXEC_BLOB_C)

$(EXEC_BLOB_OBJ): $(EXEC_BLOB_C)
	$(CC) $(CFLAGS) -c $(EXEC_BLOB_C) -o $(EXEC_BLOB_OBJ)

$(VMTEST_RAW_OBJ): user/vmtest.c user/lib.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c user/vmtest.c -o $(VMTEST_RAW_OBJ)

$(VMTEST_ELF): $(VMTEST_RAW_OBJ) user/user.ld
	$(LD) $(LDFLAGS) -T user/user.ld $(VMTEST_RAW_OBJ) -o $(VMTEST_ELF)

$(VMTEST_BODY): $(VMTEST_ELF)
	llvm-objcopy -O binary $(VMTEST_ELF) $(VMTEST_BODY)

$(VMTEST_BIN): $(VMTEST_BODY)
	printf 'FEXE' > $(VMTEST_BIN)
	cat $(VMTEST_BODY) >> $(VMTEST_BIN)

$(VMTEST_BLOB_C): $(VMTEST_BIN)
	xxd -i -n vmtest_program_bin $(VMTEST_BIN) > $(VMTEST_BLOB_C)

$(VMTEST_BLOB_OBJ): $(VMTEST_BLOB_C)
	$(CC) $(CFLAGS) -c $(VMTEST_BLOB_C) -o $(VMTEST_BLOB_OBJ)

$(SIGTEST_RAW_OBJ): user/sigtest.c user/lib.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c user/sigtest.c -o $(SIGTEST_RAW_OBJ)

$(SIGTEST_ELF): $(SIGTEST_RAW_OBJ) user/user.ld
	$(LD) $(LDFLAGS) -T user/user.ld $(SIGTEST_RAW_OBJ) -o $(SIGTEST_ELF)

$(SIGTEST_BODY): $(SIGTEST_ELF)
	llvm-objcopy -O binary $(SIGTEST_ELF) $(SIGTEST_BODY)

$(SIGTEST_BIN): $(SIGTEST_BODY)
	printf 'FEXE' > $(SIGTEST_BIN)
	cat $(SIGTEST_BODY) >> $(SIGTEST_BIN)

$(SIGTEST_BLOB_C): $(SIGTEST_BIN)
	xxd -i -n sigtest_program_bin $(SIGTEST_BIN) > $(SIGTEST_BLOB_C)

$(SIGTEST_BLOB_OBJ): $(SIGTEST_BLOB_C)
	$(CC) $(CFLAGS) -c $(SIGTEST_BLOB_C) -o $(SIGTEST_BLOB_OBJ)

$(PIPETEST_RAW_OBJ): user/pipetest.c user/lib.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c user/pipetest.c -o $(PIPETEST_RAW_OBJ)

$(PIPETEST_ELF): $(PIPETEST_RAW_OBJ) user/user.ld
	$(LD) $(LDFLAGS) -T user/user.ld $(PIPETEST_RAW_OBJ) -o $(PIPETEST_ELF)

$(PIPETEST_BODY): $(PIPETEST_ELF)
	llvm-objcopy -O binary $(PIPETEST_ELF) $(PIPETEST_BODY)

$(PIPETEST_BIN): $(PIPETEST_BODY)
	printf 'FEXE' > $(PIPETEST_BIN)
	cat $(PIPETEST_BODY) >> $(PIPETEST_BIN)

$(PIPETEST_BLOB_C): $(PIPETEST_BIN)
	xxd -i -n pipetest_program_bin $(PIPETEST_BIN) > $(PIPETEST_BLOB_C)

$(PIPETEST_BLOB_OBJ): $(PIPETEST_BLOB_C)
	$(CC) $(CFLAGS) -c $(PIPETEST_BLOB_C) -o $(PIPETEST_BLOB_OBJ)

$(SUSPENDTEST_RAW_OBJ): user/suspendtest.c user/lib.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c user/suspendtest.c -o $(SUSPENDTEST_RAW_OBJ)

$(SUSPENDTEST_ELF): $(SUSPENDTEST_RAW_OBJ) user/user.ld
	$(LD) $(LDFLAGS) -T user/user.ld $(SUSPENDTEST_RAW_OBJ) -o $(SUSPENDTEST_ELF)

$(SUSPENDTEST_BODY): $(SUSPENDTEST_ELF)
	llvm-objcopy -O binary $(SUSPENDTEST_ELF) $(SUSPENDTEST_BODY)

$(SUSPENDTEST_BIN): $(SUSPENDTEST_BODY)
	printf 'FEXE' > $(SUSPENDTEST_BIN)
	cat $(SUSPENDTEST_BODY) >> $(SUSPENDTEST_BIN)

$(SUSPENDTEST_BLOB_C): $(SUSPENDTEST_BIN)
	xxd -i -n suspendtest_program_bin $(SUSPENDTEST_BIN) > $(SUSPENDTEST_BLOB_C)

$(SUSPENDTEST_BLOB_OBJ): $(SUSPENDTEST_BLOB_C)
	$(CC) $(CFLAGS) -c $(SUSPENDTEST_BLOB_C) -o $(SUSPENDTEST_BLOB_OBJ)

$(SIGWAITTEST_RAW_OBJ): user/sigwaittest.c user/lib.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c user/sigwaittest.c -o $(SIGWAITTEST_RAW_OBJ)

$(SIGWAITTEST_ELF): $(SIGWAITTEST_RAW_OBJ) user/user.ld
	$(LD) $(LDFLAGS) -T user/user.ld $(SIGWAITTEST_RAW_OBJ) -o $(SIGWAITTEST_ELF)

$(SIGWAITTEST_BODY): $(SIGWAITTEST_ELF)
	llvm-objcopy -O binary $(SIGWAITTEST_ELF) $(SIGWAITTEST_BODY)

$(SIGWAITTEST_BIN): $(SIGWAITTEST_BODY)
	printf 'FEXE' > $(SIGWAITTEST_BIN)
	cat $(SIGWAITTEST_BODY) >> $(SIGWAITTEST_BIN)

$(SIGWAITTEST_BLOB_C): $(SIGWAITTEST_BIN)
	xxd -i -n sigwaittest_program_bin $(SIGWAITTEST_BIN) > $(SIGWAITTEST_BLOB_C)

$(SIGWAITTEST_BLOB_OBJ): $(SIGWAITTEST_BLOB_C)
	$(CC) $(CFLAGS) -c $(SIGWAITTEST_BLOB_C) -o $(SIGWAITTEST_BLOB_OBJ)

$(RESTARTTEST_RAW_OBJ): user/restarttest.c user/lib.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c user/restarttest.c -o $(RESTARTTEST_RAW_OBJ)

$(RESTARTTEST_ELF): $(RESTARTTEST_RAW_OBJ) user/user.ld
	$(LD) $(LDFLAGS) -T user/user.ld $(RESTARTTEST_RAW_OBJ) -o $(RESTARTTEST_ELF)

$(RESTARTTEST_BODY): $(RESTARTTEST_ELF)
	llvm-objcopy -O binary $(RESTARTTEST_ELF) $(RESTARTTEST_BODY)

$(RESTARTTEST_BIN): $(RESTARTTEST_BODY)
	printf 'FEXE' > $(RESTARTTEST_BIN)
	cat $(RESTARTTEST_BODY) >> $(RESTARTTEST_BIN)

$(RESTARTTEST_BLOB_C): $(RESTARTTEST_BIN)
	xxd -i -n restarttest_program_bin $(RESTARTTEST_BIN) > $(RESTARTTEST_BLOB_C)

$(RESTARTTEST_BLOB_OBJ): $(RESTARTTEST_BLOB_C)
	$(CC) $(CFLAGS) -c $(RESTARTTEST_BLOB_C) -o $(RESTARTTEST_BLOB_OBJ)

$(ALTSTACKTEST_RAW_OBJ): user/altstacktest.c user/lib.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c user/altstacktest.c -o $(ALTSTACKTEST_RAW_OBJ)

$(ALTSTACKTEST_ELF): $(ALTSTACKTEST_RAW_OBJ) user/user.ld
	$(LD) $(LDFLAGS) -T user/user.ld $(ALTSTACKTEST_RAW_OBJ) -o $(ALTSTACKTEST_ELF)

$(ALTSTACKTEST_BODY): $(ALTSTACKTEST_ELF)
	llvm-objcopy -O binary $(ALTSTACKTEST_ELF) $(ALTSTACKTEST_BODY)

$(ALTSTACKTEST_BIN): $(ALTSTACKTEST_BODY)
	printf 'FEXE' > $(ALTSTACKTEST_BIN)
	cat $(ALTSTACKTEST_BODY) >> $(ALTSTACKTEST_BIN)

$(ALTSTACKTEST_BLOB_C): $(ALTSTACKTEST_BIN)
	xxd -i -n altstacktest_program_bin $(ALTSTACKTEST_BIN) > $(ALTSTACKTEST_BLOB_C)

$(ALTSTACKTEST_BLOB_OBJ): $(ALTSTACKTEST_BLOB_C)
	$(CC) $(CFLAGS) -c $(ALTSTACKTEST_BLOB_C) -o $(ALTSTACKTEST_BLOB_OBJ)

$(STOPCONTTEST_RAW_OBJ): user/stopconttest.c user/lib.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c user/stopconttest.c -o $(STOPCONTTEST_RAW_OBJ)

$(STOPCONTTEST_ELF): $(STOPCONTTEST_RAW_OBJ) user/user.ld
	$(LD) $(LDFLAGS) -T user/user.ld $(STOPCONTTEST_RAW_OBJ) -o $(STOPCONTTEST_ELF)

$(STOPCONTTEST_BODY): $(STOPCONTTEST_ELF)
	llvm-objcopy -O binary $(STOPCONTTEST_ELF) $(STOPCONTTEST_BODY)

$(STOPCONTTEST_BIN): $(STOPCONTTEST_BODY)
	printf 'FEXE' > $(STOPCONTTEST_BIN)
	cat $(STOPCONTTEST_BODY) >> $(STOPCONTTEST_BIN)

$(STOPCONTTEST_BLOB_C): $(STOPCONTTEST_BIN)
	xxd -i -n stopconttest_program_bin $(STOPCONTTEST_BIN) > $(STOPCONTTEST_BLOB_C)

$(STOPCONTTEST_BLOB_OBJ): $(STOPCONTTEST_BLOB_C)
	$(CC) $(CFLAGS) -c $(STOPCONTTEST_BLOB_C) -o $(STOPCONTTEST_BLOB_OBJ)

$(PGRPTEST_RAW_OBJ): user/pgrptest.c user/lib.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c user/pgrptest.c -o $(PGRPTEST_RAW_OBJ)

$(PGRPTEST_ELF): $(PGRPTEST_RAW_OBJ) user/user.ld
	$(LD) $(LDFLAGS) -T user/user.ld $(PGRPTEST_RAW_OBJ) -o $(PGRPTEST_ELF)

$(PGRPTEST_BODY): $(PGRPTEST_ELF)
	llvm-objcopy -O binary $(PGRPTEST_ELF) $(PGRPTEST_BODY)

$(PGRPTEST_BIN): $(PGRPTEST_BODY)
	printf 'FEXE' > $(PGRPTEST_BIN)
	cat $(PGRPTEST_BODY) >> $(PGRPTEST_BIN)

$(PGRPTEST_BLOB_C): $(PGRPTEST_BIN)
	xxd -i -n pgrptest_program_bin $(PGRPTEST_BIN) > $(PGRPTEST_BLOB_C)

$(PGRPTEST_BLOB_OBJ): $(PGRPTEST_BLOB_C)
	$(CC) $(CFLAGS) -c $(PGRPTEST_BLOB_C) -o $(PGRPTEST_BLOB_OBJ)

$(UNLINKTEST_RAW_OBJ): user/unlinktest.c user/lib.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c user/unlinktest.c -o $(UNLINKTEST_RAW_OBJ)

$(UNLINKTEST_ELF): $(UNLINKTEST_RAW_OBJ) user/user.ld
	$(LD) $(LDFLAGS) -T user/user.ld $(UNLINKTEST_RAW_OBJ) -o $(UNLINKTEST_ELF)

$(UNLINKTEST_BODY): $(UNLINKTEST_ELF)
	llvm-objcopy -O binary $(UNLINKTEST_ELF) $(UNLINKTEST_BODY)

$(UNLINKTEST_BIN): $(UNLINKTEST_BODY)
	printf 'FEXE' > $(UNLINKTEST_BIN)
	cat $(UNLINKTEST_BODY) >> $(UNLINKTEST_BIN)

$(UNLINKTEST_BLOB_C): $(UNLINKTEST_BIN)
	xxd -i -n unlinktest_program_bin $(UNLINKTEST_BIN) > $(UNLINKTEST_BLOB_C)

$(UNLINKTEST_BLOB_OBJ): $(UNLINKTEST_BLOB_C)
	$(CC) $(CFLAGS) -c $(UNLINKTEST_BLOB_C) -o $(UNLINKTEST_BLOB_OBJ)

$(RENAMETEST_RAW_OBJ): user/renametest.c user/lib.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c user/renametest.c -o $(RENAMETEST_RAW_OBJ)

$(RENAMETEST_ELF): $(RENAMETEST_RAW_OBJ) user/user.ld
	$(LD) $(LDFLAGS) -T user/user.ld $(RENAMETEST_RAW_OBJ) -o $(RENAMETEST_ELF)

$(RENAMETEST_BODY): $(RENAMETEST_ELF)
	llvm-objcopy -O binary $(RENAMETEST_ELF) $(RENAMETEST_BODY)

$(RENAMETEST_BIN): $(RENAMETEST_BODY)
	printf 'FEXE' > $(RENAMETEST_BIN)
	cat $(RENAMETEST_BODY) >> $(RENAMETEST_BIN)

$(RENAMETEST_BLOB_C): $(RENAMETEST_BIN)
	xxd -i -n renametest_program_bin $(RENAMETEST_BIN) > $(RENAMETEST_BLOB_C)

$(RENAMETEST_BLOB_OBJ): $(RENAMETEST_BLOB_C)
	$(CC) $(CFLAGS) -c $(RENAMETEST_BLOB_C) -o $(RENAMETEST_BLOB_OBJ)

$(JOBCTLTEST_RAW_OBJ): user/jobctltest.c user/lib.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c user/jobctltest.c -o $(JOBCTLTEST_RAW_OBJ)

$(JOBCTLTEST_ELF): $(JOBCTLTEST_RAW_OBJ) user/user.ld
	$(LD) $(LDFLAGS) -T user/user.ld $(JOBCTLTEST_RAW_OBJ) -o $(JOBCTLTEST_ELF)

$(JOBCTLTEST_BODY): $(JOBCTLTEST_ELF)
	llvm-objcopy -O binary $(JOBCTLTEST_ELF) $(JOBCTLTEST_BODY)

$(JOBCTLTEST_BIN): $(JOBCTLTEST_BODY)
	printf 'FEXE' > $(JOBCTLTEST_BIN)
	cat $(JOBCTLTEST_BODY) >> $(JOBCTLTEST_BIN)

$(JOBCTLTEST_BLOB_C): $(JOBCTLTEST_BIN)
	xxd -i -n jobctltest_program_bin $(JOBCTLTEST_BIN) > $(JOBCTLTEST_BLOB_C)

$(JOBCTLTEST_BLOB_OBJ): $(JOBCTLTEST_BLOB_C)
	$(CC) $(CFLAGS) -c $(JOBCTLTEST_BLOB_C) -o $(JOBCTLTEST_BLOB_OBJ)

$(FAULTTEST_RAW_OBJ): user/faulttest.c user/lib.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c user/faulttest.c -o $(FAULTTEST_RAW_OBJ)

$(FAULTTEST_ELF): $(FAULTTEST_RAW_OBJ) user/user.ld
	$(LD) $(LDFLAGS) -T user/user.ld $(FAULTTEST_RAW_OBJ) -o $(FAULTTEST_ELF)

$(FAULTTEST_BODY): $(FAULTTEST_ELF)
	llvm-objcopy -O binary $(FAULTTEST_ELF) $(FAULTTEST_BODY)

$(FAULTTEST_BIN): $(FAULTTEST_BODY)
	printf 'FEXE' > $(FAULTTEST_BIN)
	cat $(FAULTTEST_BODY) >> $(FAULTTEST_BIN)

$(FAULTTEST_BLOB_C): $(FAULTTEST_BIN)
	xxd -i -n faulttest_program_bin $(FAULTTEST_BIN) > $(FAULTTEST_BLOB_C)

$(FAULTTEST_BLOB_OBJ): $(FAULTTEST_BLOB_C)
	$(CC) $(CFLAGS) -c $(FAULTTEST_BLOB_C) -o $(FAULTTEST_BLOB_OBJ)

$(TTICTEST_RAW_OBJ): user/ttictest.c user/lib.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c user/ttictest.c -o $(TTICTEST_RAW_OBJ)

$(TTICTEST_ELF): $(TTICTEST_RAW_OBJ) user/user.ld
	$(LD) $(LDFLAGS) -T user/user.ld $(TTICTEST_RAW_OBJ) -o $(TTICTEST_ELF)

$(TTICTEST_BODY): $(TTICTEST_ELF)
	llvm-objcopy -O binary $(TTICTEST_ELF) $(TTICTEST_BODY)

$(TTICTEST_BIN): $(TTICTEST_BODY)
	printf 'FEXE' > $(TTICTEST_BIN)
	cat $(TTICTEST_BODY) >> $(TTICTEST_BIN)

$(TTICTEST_BLOB_C): $(TTICTEST_BIN)
	xxd -i -n ttictest_program_bin $(TTICTEST_BIN) > $(TTICTEST_BLOB_C)

$(TTICTEST_BLOB_OBJ): $(TTICTEST_BLOB_C)
	$(CC) $(CFLAGS) -c $(TTICTEST_BLOB_C) -o $(TTICTEST_BLOB_OBJ)

$(WAITTEST_RAW_OBJ): user/waittest.c user/lib.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c user/waittest.c -o $(WAITTEST_RAW_OBJ)

$(WAITTEST_ELF): $(WAITTEST_RAW_OBJ) user/user.ld
	$(LD) $(LDFLAGS) -T user/user.ld $(WAITTEST_RAW_OBJ) -o $(WAITTEST_ELF)

$(WAITTEST_BODY): $(WAITTEST_ELF)
	llvm-objcopy -O binary $(WAITTEST_ELF) $(WAITTEST_BODY)

$(WAITTEST_BIN): $(WAITTEST_BODY)
	printf 'FEXE' > $(WAITTEST_BIN)
	cat $(WAITTEST_BODY) >> $(WAITTEST_BIN)

$(WAITTEST_BLOB_C): $(WAITTEST_BIN)
	xxd -i -n waittest_program_bin $(WAITTEST_BIN) > $(WAITTEST_BLOB_C)

$(WAITTEST_BLOB_OBJ): $(WAITTEST_BLOB_C)
	$(CC) $(CFLAGS) -c $(WAITTEST_BLOB_C) -o $(WAITTEST_BLOB_OBJ)

$(PRIOTEST_RAW_OBJ): user/priotest.c user/lib.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c user/priotest.c -o $(PRIOTEST_RAW_OBJ)

$(PRIOTEST_ELF): $(PRIOTEST_RAW_OBJ) user/user.ld
	$(LD) $(LDFLAGS) -T user/user.ld $(PRIOTEST_RAW_OBJ) -o $(PRIOTEST_ELF)

$(PRIOTEST_BODY): $(PRIOTEST_ELF)
	llvm-objcopy -O binary $(PRIOTEST_ELF) $(PRIOTEST_BODY)

$(PRIOTEST_BIN): $(PRIOTEST_BODY)
	printf 'FEXE' > $(PRIOTEST_BIN)
	cat $(PRIOTEST_BODY) >> $(PRIOTEST_BIN)

$(PRIOTEST_BLOB_C): $(PRIOTEST_BIN)
	xxd -i -n priotest_program_bin $(PRIOTEST_BIN) > $(PRIOTEST_BLOB_C)

$(PRIOTEST_BLOB_OBJ): $(PRIOTEST_BLOB_C)
	$(CC) $(CFLAGS) -c $(PRIOTEST_BLOB_C) -o $(PRIOTEST_BLOB_OBJ)

$(PRIOEXP_RAW_OBJ): user/prioexp.c user/lib.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c user/prioexp.c -o $(PRIOEXP_RAW_OBJ)

$(PRIOEXP_ELF): $(PRIOEXP_RAW_OBJ) user/user.ld
	$(LD) $(LDFLAGS) -T user/user.ld $(PRIOEXP_RAW_OBJ) -o $(PRIOEXP_ELF)

$(PRIOEXP_BODY): $(PRIOEXP_ELF)
	llvm-objcopy -O binary $(PRIOEXP_ELF) $(PRIOEXP_BODY)

$(PRIOEXP_BIN): $(PRIOEXP_BODY)
	printf 'FEXE' > $(PRIOEXP_BIN)
	cat $(PRIOEXP_BODY) >> $(PRIOEXP_BIN)

$(PRIOEXP_BLOB_C): $(PRIOEXP_BIN)
	xxd -i -n prioexp_program_bin $(PRIOEXP_BIN) > $(PRIOEXP_BLOB_C)

$(PRIOEXP_BLOB_OBJ): $(PRIOEXP_BLOB_C)
	$(CC) $(CFLAGS) -c $(PRIOEXP_BLOB_C) -o $(PRIOEXP_BLOB_OBJ)

$(MIXEXP_RAW_OBJ): user/mixexp.c user/lib.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c user/mixexp.c -o $(MIXEXP_RAW_OBJ)

$(MIXEXP_ELF): $(MIXEXP_RAW_OBJ) user/user.ld
	$(LD) $(LDFLAGS) -T user/user.ld $(MIXEXP_RAW_OBJ) -o $(MIXEXP_ELF)

$(MIXEXP_BODY): $(MIXEXP_ELF)
	llvm-objcopy -O binary $(MIXEXP_ELF) $(MIXEXP_BODY)

$(MIXEXP_BIN): $(MIXEXP_BODY)
	printf 'FEXE' > $(MIXEXP_BIN)
	cat $(MIXEXP_BODY) >> $(MIXEXP_BIN)

$(MIXEXP_BLOB_C): $(MIXEXP_BIN)
	xxd -i -n mixexp_program_bin $(MIXEXP_BIN) > $(MIXEXP_BLOB_C)

$(MIXEXP_BLOB_OBJ): $(MIXEXP_BLOB_C)
	$(CC) $(CFLAGS) -c $(MIXEXP_BLOB_C) -o $(MIXEXP_BLOB_OBJ)

$(MAIN_OBJ): main.c block_cache.h drivers/plic.h drivers/uart.h drivers/virtio_blk.h drivers/virtio_net.h net/net.h ../common/motion/motion.h process.h fortunafs.h sched.h trap.h tty.h vm.h ramfs.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c main.c -o $(MAIN_OBJ)

$(BUILD)/geom_%.o: ../common/geometry/%.c | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/memoria_%.o: ../common/memoria/%.c | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(MEMORIA_TASK_OBJ): memoria_task.c memoria_task.h ../common/memoria/ring.h sched.h drivers/uart.h types.h | $(BUILD)
	$(CC) $(CFLAGS) -c memoria_task.c -o $(MEMORIA_TASK_OBJ)

$(MEMORIA_STUB_OBJ): memoria_stub.c | $(BUILD)
	$(CC) $(CFLAGS) -c memoria_stub.c -o $(MEMORIA_STUB_OBJ)

$(DIV64_OBJ): arch/riscv/div64.c | $(BUILD)
	$(CC) $(CFLAGS) -c arch/riscv/div64.c -o $(DIV64_OBJ)

$(KERNEL): $(START_OBJ) $(TRAP_OBJ) $(MAIN_OBJ) $(UART_OBJ) $(PLIC_OBJ) \
                $(PCI_OBJ) $(XHCI_OBJ) $(USB_HCI_OBJ) \
                $(VIRTIO_BLK_OBJ) $(VIRTIO_NET_OBJ) $(NET_OBJ) $(WAN_OBJ) $(VIRTIO_BT_OBJ) $(BT_OBJ) $(HFP_OBJ) $(A2DP_OBJ) $(NOTIFY_OBJ) $(BLOCK_CACHE_OBJ) \
                $(CONTROL_GOAL_OBJ) $(CONTROL_INTENT_OBJ) $(CONTROL_JOINT_OBJ) $(CONTROL_STATUS_OBJ) $(MOTION_OBJ) $(LIBC_OBJ) \
                $(SCHED_OBJ) $(SCHED_POLICY_OBJ) $(SIGNAL_OBJ) $(TABLE_OBJ) $(RT_LOOP_OBJ) $(RT_PLATFORM_OBJ) $(TRAP_C_OBJ) $(VM_OBJ) $(PROCESS_OBJ) $(SYSCALL_OBJ) \
                $(TTY_OBJ) $(VFS_OBJ) $(RAMFS_OBJ) $(FORTUNAFS_OBJ) $(USER_OBJ) \
                $(FD_OBJ) $(PIPE_OBJ) $(EXEC_BLOB_OBJ) $(SIGTEST_BLOB_OBJ) $(PIPETEST_BLOB_OBJ) $(SUSPENDTEST_BLOB_OBJ) $(SIGWAITTEST_BLOB_OBJ) $(RESTARTTEST_BLOB_OBJ) $(ALTSTACKTEST_BLOB_OBJ) $(STOPCONTTEST_BLOB_OBJ) $(PGRPTEST_BLOB_OBJ) $(UNLINKTEST_BLOB_OBJ) $(RENAMETEST_BLOB_OBJ) $(JOBCTLTEST_BLOB_OBJ) $(FAULTTEST_BLOB_OBJ) $(VMTEST_BLOB_OBJ) $(TTICTEST_BLOB_OBJ) $(WAITTEST_BLOB_OBJ) $(PRIOTEST_BLOB_OBJ) $(PRIOEXP_BLOB_OBJ) $(MIXEXP_BLOB_OBJ) $(GEOM_OBJS) $(MEMORIA_OBJS) $(MEMORIA_TASK_OBJ) $(MEMORIA_STUB_OBJ) $(SKILL_OBJS) $(DIV64_OBJ) arch/riscv/linker.ld
	$(LD) $(LDFLAGS) -T arch/riscv/linker.ld \
		$(START_OBJ) $(TRAP_OBJ) $(MAIN_OBJ) $(UART_OBJ) $(PLIC_OBJ) \
		$(PCI_OBJ) $(XHCI_OBJ) $(USB_HCI_OBJ) \
		$(VIRTIO_BLK_OBJ) $(VIRTIO_NET_OBJ) $(NET_OBJ) $(WAN_OBJ) $(VIRTIO_BT_OBJ) $(BT_OBJ) $(HFP_OBJ) $(A2DP_OBJ) $(NOTIFY_OBJ) $(BLOCK_CACHE_OBJ) \
		$(CONTROL_GOAL_OBJ) $(CONTROL_INTENT_OBJ) $(CONTROL_JOINT_OBJ) $(CONTROL_STATUS_OBJ) $(MOTION_OBJ) $(LIBC_OBJ) \
		$(SCHED_OBJ) $(SCHED_POLICY_OBJ) $(SIGNAL_OBJ) $(TABLE_OBJ) $(RT_LOOP_OBJ) $(RT_PLATFORM_OBJ) $(TRAP_C_OBJ) $(VM_OBJ) $(PROCESS_OBJ) $(SYSCALL_OBJ) \
		$(TTY_OBJ) $(VFS_OBJ) $(RAMFS_OBJ) $(FORTUNAFS_OBJ) $(USER_OBJ) \
		$(FD_OBJ) $(PIPE_OBJ) $(EXEC_BLOB_OBJ) $(SIGTEST_BLOB_OBJ) $(PIPETEST_BLOB_OBJ) $(SUSPENDTEST_BLOB_OBJ) $(SIGWAITTEST_BLOB_OBJ) $(RESTARTTEST_BLOB_OBJ) $(ALTSTACKTEST_BLOB_OBJ) $(STOPCONTTEST_BLOB_OBJ) $(PGRPTEST_BLOB_OBJ) $(UNLINKTEST_BLOB_OBJ) $(RENAMETEST_BLOB_OBJ) $(JOBCTLTEST_BLOB_OBJ) $(FAULTTEST_BLOB_OBJ) $(VMTEST_BLOB_OBJ) $(TTICTEST_BLOB_OBJ) $(WAITTEST_BLOB_OBJ) $(PRIOTEST_BLOB_OBJ) $(PRIOEXP_BLOB_OBJ) $(MIXEXP_BLOB_OBJ) $(GEOM_OBJS) $(MEMORIA_OBJS) $(MEMORIA_TASK_OBJ) $(MEMORIA_STUB_OBJ) $(SKILL_OBJS) $(DIV64_OBJ) -o $(KERNEL)

DISK ?= $(BUILD)/disk.img

$(MKFFS): mkffs.c | $(HOST_BUILD)
	$(HOSTCC) $(HOSTTOOL_CFLAGS) mkffs.c -o $(MKFFS)

disk: $(MKFFS) | $(BUILD)
	./$(MKFFS) $(DISK)

ifneq ($(BUILD),$(RENODE_BUILD))
$(RENODE_BUILD):
	mkdir -p $(RENODE_BUILD)
endif

$(RENODE_STUB_OBJ): arch/riscv/renode/fortuna-mmode.S | $(BUILD)
	$(CC) --target=riscv32-unknown-elf -march=rv32imac_zicsr -mabi=ilp32 \
		-c $< -o $@

$(RENODE_STUB): $(RENODE_STUB_OBJ)
	$(LD) -Ttext=0x80000000 --oformat=binary $< -o $@

renode:
	$(MAKE) RENODE=1 all
	$(MAKE) RENODE=1 $(RENODE_STUB)

run: $(KERNEL) $(A2DP_CLIP_BIN)
	qemu-system-riscv32 -machine virt -m 128M -nographic -monitor none -bios default \
		-kernel $(KERNEL) \
		-device loader,file=$(A2DP_CLIP_BIN),addr=$(CLIP_BASE),force-raw=on

run-disk: $(KERNEL) disk $(A2DP_CLIP_BIN)
	qemu-system-riscv32 -machine virt -m 128M -nographic -monitor none -bios default \
		-kernel $(KERNEL) \
		-device loader,file=$(A2DP_CLIP_BIN),addr=$(CLIP_BASE),force-raw=on \
		-drive file=$(DISK),if=none,format=raw,id=hd0 \
		-device virtio-blk-device,drive=hd0

$(HOST_TEST): process.c process.h fd.h pipe.c pipe.h types.h test_process.c ../common/proc/signal.c ../common/proc/table.c | $(HOST_BUILD)
	$(HOSTCC) $(HOSTCFLAGS) process.c pipe.c ../common/proc/signal.c ../common/proc/table.c test_process.c -o $(HOST_TEST)

$(PROC_CORE_TEST): ../common/proc/signal.c ../common/proc/table.c ../common/tests/proc/test_proc_core.c | $(HOST_BUILD)
	$(HOSTCC) $(HOSTCFLAGS) ../common/proc/signal.c ../common/proc/table.c ../common/tests/proc/test_proc_core.c -o $(PROC_CORE_TEST)

$(FD_TEST): fd.c fd.h pipe.c pipe.h test_fd.c tty.h vfs.h drivers/uart.h types.h | $(HOST_BUILD)
	$(HOSTCC) $(HOSTCFLAGS) fd.c pipe.c test_fd.c -o $(FD_TEST)

$(TTY_TEST): tty.c tty.h process.h sched.h drivers/uart.h types.h test_tty.c | $(HOST_BUILD)
	$(HOSTCC) $(HOSTCFLAGS) tty.c test_tty.c -o $(TTY_TEST)

$(VFS_TEST): vfs.c vfs.h test_vfs.c types.h | $(HOST_BUILD)
	$(HOSTCC) $(HOSTCFLAGS) vfs.c test_vfs.c -o $(VFS_TEST)

$(GEOM_TEST): ../common/geometry/fixed.c ../common/geometry/trig.c \
                     ../common/geometry/line.c ../common/geometry/arc.c \
                     ../common/geometry/path.c \
                     ../common/tests/geometry/test_geometry.c | $(HOST_BUILD)
	$(HOSTCC) $(HOSTCFLAGS) \
		../common/geometry/fixed.c ../common/geometry/trig.c \
		../common/geometry/line.c ../common/geometry/arc.c \
		../common/geometry/path.c \
		../common/tests/geometry/test_geometry.c \
		-o $(GEOM_TEST)

$(GOAL_TEST): ../common/control_proto/goal.c ../common/control_proto/goal.h \
                     ../common/tests/control/test_goal.c | $(HOST_BUILD)
	$(HOSTCC) $(HOSTCFLAGS) \
		../common/control_proto/goal.c \
		../common/tests/control/test_goal.c \
		-o $(GOAL_TEST)

$(INTENT_TEST): ../common/control_proto/intent.c ../common/control_proto/intent.h \
                        ../common/control_proto/joint.c ../common/control_proto/joint.h \
                        ../common/tests/control/test_intent.c | $(HOST_BUILD)
	$(HOSTCC) $(HOSTCFLAGS) \
		../common/control_proto/intent.c ../common/control_proto/joint.c \
		../common/tests/control/test_intent.c \
		-o $(INTENT_TEST)

$(MOTION_TEST): ../common/motion/motion.c ../common/motion/motion.h \
                        ../common/control_proto/goal.c ../common/control_proto/goal.h \
                        ../common/geometry/fixed.c ../common/geometry/trig.c \
                        ../common/geometry/line.c ../common/geometry/arc.c \
                        ../common/geometry/path.c \
                        ../common/tests/motion/test_motion.c | $(HOST_BUILD)
	$(HOSTCC) $(HOSTCFLAGS) \
		../common/motion/motion.c ../common/control_proto/goal.c \
		../common/geometry/fixed.c ../common/geometry/trig.c \
		../common/geometry/line.c ../common/geometry/arc.c \
		../common/geometry/path.c \
		../common/tests/motion/test_motion.c \
		-o $(MOTION_TEST)

$(LIBC_TEST): ../common/libc/libc.c ../common/libc/libc.h \
                     ../common/tests/libc/test_libc.c $(LIBC_HEADERS) | $(HOST_BUILD)
	$(HOSTCC) $(HOSTCFLAGS) -fno-builtin \
		../common/libc/libc.c \
		../common/tests/libc/test_libc.c \
		-o $(LIBC_TEST)

$(SCHED_POLICY_TEST): ../common/sched/sched_policy.c \
                                 ../common/sched/sched_policy.h \
                                 ../common/tests/sched/test_sched_policy.c | $(HOST_BUILD)
	$(HOSTCC) $(HOSTCFLAGS) \
		../common/sched/sched_policy.c \
		../common/tests/sched/test_sched_policy.c \
		-o $(SCHED_POLICY_TEST)

test: $(HOST_TEST) $(FD_TEST) $(TTY_TEST) $(VFS_TEST) $(GEOM_TEST) $(GOAL_TEST) $(INTENT_TEST) $(MOTION_TEST) $(LIBC_TEST) $(SCHED_POLICY_TEST) $(PROC_CORE_TEST)
	./$(HOST_TEST)
	./$(FD_TEST)
	./$(TTY_TEST)
	./$(VFS_TEST)
	./$(GEOM_TEST)
	./$(GOAL_TEST)
	./$(INTENT_TEST)
	./$(MOTION_TEST)
	./$(LIBC_TEST)
	./$(SCHED_POLICY_TEST)
	./$(PROC_CORE_TEST)

clean:
	rm -rf build


# ---- ESP32-S31 板级目标 ---------------------------------------------------
# 用法：make BOARD=esp32s31 s31
# 只编这一条线在真机上能跑的部件：M 模式入口、trap 向量表、rdcycle 时基、
# 串口、几何动作层。进程/分页/virtio/PCIe 在 main.c 里按板门控掉。
ifeq ($(BOARD),esp32s31)

S31_BUILD := build/esp32s31
S31_ARCH  := arch/riscv/esp32s31
S31_LOAD  ?= 0x2F000000
S31_STAMP := $(shell git rev-parse --short HEAD 2>/dev/null || echo unknown) $(shell date -u +%Y-%m-%dT%H:%M:%SZ)
S31_CFLAGS := --target=riscv32-unknown-elf -march=rv32imac -mabi=ilp32 \
              -mcmodel=medany -ffreestanding -fno-builtin -nostdlib -O2 \
              -Wall -Wextra -Werror -DBOARD_ESP32S31 \
              -MMD -MP \
              -I. -I$(S31_ARCH) -I../common/geometry -I../common/control_proto \
              -I../common/motion -I../common/memoria -I../common/skill \
              -DMEM_UNITS_MAX=2 -DMEM_HID_MAX=32 \
              -DFORTUNA_BUILD_STAMP='"$(S31_STAMP)"'

# 板上行为核：与主线同一份 ring.c，但不开 MEM_W_DYNAMIC —— 没有分片机，
# 权重体落 .bss（静态 462 KiB，512 KB SRAM 里放得下）；语言网与思考环
# 由 memoria_stub.c 答成 0，所以镜像里没有那两样。
S31_OBJS := $(S31_BUILD)/start.o $(S31_BUILD)/trap_m.o $(S31_BUILD)/time_s31.o \
            $(S31_BUILD)/wdt_s31.o $(S31_BUILD)/timg_s31.o \
            $(S31_BUILD)/uart.o $(S31_BUILD)/status.o $(S31_BUILD)/main.o \
            $(S31_BUILD)/path.o $(S31_BUILD)/line.o $(S31_BUILD)/arc.o \
            $(S31_BUILD)/fixed.o $(S31_BUILD)/trig.o \
            $(S31_BUILD)/motion.o $(S31_BUILD)/goal.o $(S31_BUILD)/joint.o \
            $(S31_BUILD)/gpio_s31.o $(S31_BUILD)/string_s31.o \
            $(S31_BUILD)/div64.o \
            $(S31_BUILD)/memoria_ring.o $(S31_BUILD)/memoria_project_math.o \
            $(S31_BUILD)/memoria_score_predict.o \
            $(S31_BUILD)/memoria_score_mood.o $(S31_BUILD)/memoria_stub.o \
            $(S31_BUILD)/rank_skill.o \
            $(S31_BUILD)/body_s31.o

S31_ELF := $(S31_BUILD)/fortuna-s31.elf
S31_BIN := $(S31_BUILD)/fortuna-s31.bin
S31_IMG := $(S31_BUILD)/fortuna-s31.img

# 头文件依赖由 -MMD 生成。少了这一行，改 time_s31.h 的常量不会触发重编，
# 目标文件会带着旧的除数继续跑——实测踩过：把 CPU 频率从 320 改到 80 MHz，
# 循环周期仍旧差 4 倍。
S31_DEPS := $(S31_OBJS:.o=.d)
-include $(S31_DEPS)

# 新增对象第一次编时 .d 还不存在，make 会顺着内建规则去"链式"造它（表现为
# clang: no input files）。给依赖文件本身一条空规则，把隐式规则链掐断。
$(S31_DEPS): ;

$(S31_BUILD):
	mkdir -p $@

$(S31_BUILD)/start.o: $(S31_ARCH)/start.S | $(S31_BUILD)
$(S31_BUILD)/trap_m.o: $(S31_ARCH)/trap_m.S | $(S31_BUILD)
$(S31_BUILD)/time_s31.o: $(S31_ARCH)/time_s31.c | $(S31_BUILD)
$(S31_BUILD)/wdt_s31.o: $(S31_ARCH)/wdt_s31.c | $(S31_BUILD)
$(S31_BUILD)/timg_s31.o: $(S31_ARCH)/timg_s31.c | $(S31_BUILD)
$(S31_BUILD)/uart.o: drivers/uart.c | $(S31_BUILD)
$(S31_BUILD)/status.o: ../common/control_proto/status.c | $(S31_BUILD)
$(S31_BUILD)/main.o: main.c | $(S31_BUILD)
$(S31_BUILD)/path.o: ../common/geometry/path.c | $(S31_BUILD)
$(S31_BUILD)/line.o: ../common/geometry/line.c | $(S31_BUILD)
$(S31_BUILD)/arc.o: ../common/geometry/arc.c | $(S31_BUILD)
$(S31_BUILD)/fixed.o: ../common/geometry/fixed.c | $(S31_BUILD)
$(S31_BUILD)/trig.o: ../common/geometry/trig.c | $(S31_BUILD)
$(S31_BUILD)/motion.o: ../common/motion/motion.c | $(S31_BUILD)
$(S31_BUILD)/goal.o: ../common/control_proto/goal.c | $(S31_BUILD)
$(S31_BUILD)/joint.o: ../common/control_proto/joint.c | $(S31_BUILD)
$(S31_BUILD)/gpio_s31.o: $(S31_ARCH)/gpio_s31.c | $(S31_BUILD)
$(S31_BUILD)/string_s31.o: $(S31_ARCH)/string_s31.c | $(S31_BUILD)
# 行为层（score_mood.c）里有一处按变量做 64 位除法，S31 没有 libgcc；
# 复用 rv32 主线那份移位减法的 __divdi3/__udivdi3/__moddi3/__umoddi3。
$(S31_BUILD)/div64.o: arch/riscv/div64.c | $(S31_BUILD)
$(S31_BUILD)/memoria_ring.o: ../common/memoria/ring.c | $(S31_BUILD)
$(S31_BUILD)/memoria_project_math.o: ../common/memoria/project_math.c | $(S31_BUILD)
$(S31_BUILD)/memoria_score_predict.o: ../common/memoria/score_predict.c | $(S31_BUILD)
$(S31_BUILD)/memoria_score_mood.o: ../common/memoria/score_mood.c | $(S31_BUILD)
$(S31_BUILD)/memoria_stub.o: memoria_stub.c | $(S31_BUILD)
$(S31_BUILD)/rank_skill.o: ../common/skill/rank/rank_skill.c | $(S31_BUILD)
# 随身权重：训练机那份 behavior.state 由 tools/gpu/s31pack.py 压到板核容量，
# 再 incbin 进 .rodata 与内核同一个镜像。
S31_BODY_BIN := $(S31_BUILD)/body_s31.bin
S31_BODY_SRC := ../../../dist/models/behavior.state
$(S31_BODY_BIN): $(S31_BODY_SRC) ../../../tools/gpu/s31pack.py | $(S31_BUILD)
	python3 ../../../tools/gpu/s31pack.py $(S31_BODY_SRC) $@
$(S31_BUILD)/body_s31.o: body_s31.S $(S31_BODY_BIN) | $(S31_BUILD)
	$(CC) $(S31_CFLAGS) -c $< -o $@

$(S31_BUILD)/%.o:
	$(CC) $(S31_CFLAGS) -c $< -o $@

$(S31_ELF): $(S31_OBJS) $(S31_ARCH)/linker.ld
	$(LD) -T $(S31_ARCH)/linker.ld -o $@ $(S31_OBJS)

$(S31_BIN): $(S31_ELF)
	llvm-objcopy -O binary $< $@

$(S31_IMG): $(S31_BIN) tools/mkimage_s31.py
	python3 tools/mkimage_s31.py $< $@ --load $(S31_LOAD) --entry $(S31_LOAD)

.PHONY: s31
s31: $(S31_IMG)
	@echo "image: $(S31_IMG)"
	@wc -c < $(S31_IMG)

endif
