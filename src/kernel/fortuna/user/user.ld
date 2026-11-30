OUTPUT_ARCH(riscv)
ENTRY(user_entry)

SECTIONS
{
    . = 0x81000004;

    .text : {
        KEEP(*(.user_entry))
        *(.text .text.*)
    }

    .rodata : {
        *(.rodata .rodata.*)
    }

    .data : {
        *(.data .data.*)
    }

    /DISCARD/ : {
        *(.comment)
        *(.note*)
        *(.eh_frame*)
        *(.riscv.attributes)
    }
}
