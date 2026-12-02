OUTPUT_ARCH(riscv)
ENTRY(_start)

MEMORY
{
    RAM (rwx) : ORIGIN = 0x80200000, LENGTH = 126M
}

SECTIONS
{
    .text : {
        *(.text.boot)
        *(.text .text.*)
    } > RAM

    .rodata : {
        *(.rodata .rodata.*)
    } > RAM

    .data : {
        *(.data .data.*)
    } > RAM

    .bss (NOLOAD) : {
        __bss_start = .;
        *(.bss .bss.*)
        *(.sbss .sbss.*)
        *(COMMON)
        . = ALIGN(16);
        . += 0x4000;
        stack_top = .;
        __bss_end = .;
    } > RAM

    .user 0x81000000 : {
        __user_start = .;
        *(.user.text .user.text.*)
        *(.user.rodata .user.rodata.*)
        *(.user.data .user.data.*)
        . = ALIGN(16);
        __user_end = .;
    } > RAM

    ASSERT(__user_end <= 0x81004000, "user code exceeds four 4 KiB pages")

    .user_guard 0x81004000 (NOLOAD) : {
        __user_guard_bottom = .;
        . += 0x1000;
        __user_guard_top = .;
    } > RAM

    .user_stack 0x81005000 (NOLOAD) : {
        __user_stack_bottom = .;
        . += 0x1000;
        __user_stack_top = .;
    } > RAM
}
