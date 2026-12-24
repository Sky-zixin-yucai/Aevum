/* kernel.ld 链接脚本
 * 内核链接在 0x100000（1 MiB）。boot 仍把 240 个扇区读到 0x80000，开分页后
 * 在 32 位下搬到 0x100000 再跳，低端 0x80000 让出来。
 * BSS 由 loader 清零；页目录/页表仍在 0x10000/0x11000；片池在 8 MiB。
 */
ENTRY(start);

SECTIONS {
    . = 0x100000; /* 1 MiB 起：BSS 到 0x200000 之前都有空间，不再压 EBDA/VGA */

    .text : {
        *(.boot)
        *(.text)
        *(.text.*)
    }

    .rodata : {
        *(.rodata)
        *(.rodata.*)
    }

    .eh_frame : {
        *(.eh_frame)
    }

    .data : {
        *(.data)
        *(.data.*)
    }

    .bss : {
        . = ALIGN(4);
        __bss_start = .;
        *(COMMON)
        *(.bss)
        *(.bss.*)
        . = ALIGN(4);
        __bss_end = .;
    }
}
