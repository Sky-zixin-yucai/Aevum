OUTPUT_ARCH(riscv)
ENTRY(_start)

/*
 * ESP32-S31：HP SRAM 512 KB，起始 0x2F000000。
 * 与 QEMU 的 arch/riscv/linker.ld 相比，这里没有 .user / .user_guard /
 * .user_stack：这颗芯片没有 S/U 模式，用户态这一层不存在。
 *
 * 镜像由工厂 bootloader 装到 0x2F000000 后跳进来，所以 .text.boot 必须排最前，
 * 保证 _start 正好落在 0x2F000000。
 */

MEMORY
{
    RAM (rwx) : ORIGIN = 0x2F000000, LENGTH = 0x00080000
}

SECTIONS
{
    .text : {
        *(.text.boot)
        *(.text .text.*)
    } > RAM

    .rodata : {
        *(.rodata .rodata.*)
        *(.srodata .srodata.*)
    } > RAM

    .data : {
        *(.data .data.*)
        *(.sdata .sdata.*)
    } > RAM

    .bss (NOLOAD) : {
        __bss_start = .;
        *(.bss .bss.*)
        *(.sbss .sbss.*)
        *(COMMON)
        . = ALIGN(16);
        . += 0x8000;            /* 32 KB 内核栈，顶在 .bss 末尾 */
        stack_top = .;
        __bss_end = .;
    } > RAM

    /*
     * trap 里的寄存器保存区，不进镜像。
     * 128 字节：中断要能返回，必须存下 x1/x5..x31（t0 由 mscratch 交换，
     * 不占槽位），28 个寄存器 112 字节，留 16 字节余量。
     */
    .trap_area (NOLOAD) : {
        . = ALIGN(16);
        m_trap_area = .;
        . += 128;
    } > RAM

    /DISCARD/ : {
        *(.comment)
        *(.riscv.attributes)
        *(.note*)
        *(.eh_frame*)
    }
}
