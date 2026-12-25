; chain16.asm — 交棒用 16 位跳板
; 装载在 0x0800，org 也是 0x0800，选择子是 0x80。
;
; 为什么是 0x80 而不是 0x08：清 CR0.PE 的那一瞬间，CPU 会把 CS 的 base
; 重算成 selector<<4。0x08<<4 = 0x80，而跳板在 0x800，一下就错开 0x80，
; 跑进 0x880 附近的垃圾里（实测 EIP=0x451、CS base=0x80 就是这么来的）。
; 让 selector 等于 0x80，base 重算结果正好是 0x800，与 org 一致，
; 清 PE 前后物理地址连贯，不需要任何补救跳转。
;
; 代价：GDT 必须有第 17 项（index 16），所以 C 侧填 limit=0x87。
;
; 三条踩过的坑（都在真盘上复现过，别再拆）：
;   1. 保护模式里不要动段寄存器 —— 0x80 是代码段描述符，mov ss 直接 #GP。
;   2. 回实模式必须 lidt/lgdt 降回 0 —— 内核留在 IDTR 里的是 0x12000 的
;      32 位 IDT、GDTR 是 6 项内核 GDT。BIOS 的 int handler 内部会切保护
;      模式，那边一出异常就拿我们的表处理，跳进内核 handler 跑飞
;      （表现为 CS=0x08、IP 每次不同、屏幕冻在 handoff 那行）。
;   3. 栈不能放 0x7000 —— SeaBIOS 的 ExtraStack 就在那附近，撞了之后
;      iret 会弹出栈上的旧数据。0x7C00 向下生长是 bootloader 的常规做法。
;
; 另外把 8259A/PIT 恢复成 BIOS 默认（0x08-0x0F / 0x70-0x77、18.2 Hz），
; 内核把它们 remap 到 0x20/0x28 并改成 100 Hz，不还原的话 BIOS 的磁盘
; 服务等不到它期待的中断。
[bits 16]
[org 0x0800]

start:
    cli
    mov eax, cr0
    and eax, 0xFFFFFFFE        ; 清 PE；CS.base 重算为 0x80<<4 = 0x800，与装载地址一致
    mov cr0, eax
    jmp 0x0000:real16          ; CS 重载为段 0，物理 = real16 标签值

real16:
    cld                        ; 内核可能留下 DF=1，后面的 lodsb/cmpsb 都默认正向
    lidt [idtr_real]           ; 把 IDTR/GDTR 降回实模式默认，见文件头第 2 条
    lgdt [gdtr_real]

    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7C00             ; 见文件头第 3 条

    ; 8259A 回 BIOS 默认矢量并全部解除屏蔽
    mov al, 0x11
    out 0x20, al
    out 0xA0, al
    mov al, 0x08
    out 0x21, al
    mov al, 0x70
    out 0xA1, al
    mov al, 0x04
    out 0x21, al
    mov al, 0x02
    out 0xA1, al
    mov al, 0x01
    out 0x21, al
    out 0xA1, al
    xor al, al
    out 0x21, al
    out 0xA1, al

    ; PIT 回 18.2 Hz（除数 0 即 65536）
    mov al, 0x36
    out 0x43, al
    xor al, al
    out 0x40, al
    out 0x40, al

    ; 目标盘号：virtio 盘在 SeaBIOS 里的盘号由枚举决定，不是 0x80+channel*2+slave。
    ; 内核已经把它的 0 扇区拷到 0x6000 并置 [0x0610]=1，这里按内容认盘：
    ; 0x80..0x8F 逐个读 0 扇区到 0x6200，和 0x6000 逐字节比，一致的就是它。
    ; 用内容比而不是 int13 AH=48 的容量，是因为 AH=02 读扇区已经验证过可用，
    ; 而 AH=48 在 virtio 盘上的行为依赖 SeaBIOS 版本。
    cmp byte [0x0610], 0
    jne .probe
    jmp .have_dl
.probe:
    ; 设备刚被内核 reset + 还队列，先给它一点时间再敲 int13。
    ; 下面这段是纯 I/O 端口读延时（0x80 是惯例的空端口），不依赖 BIOS 定时器。
    mov cx, 0xFFFF
.delay1:
    in al, 0x80
    loop .delay1
    mov cx, 0xFFFF
.delay2:
    in al, 0x80
    loop .delay2

    mov al, 0x80
    mov [0x0620], al
.try:
    mov dl, [0x0620]
    xor ah, ah                 ; AH=00 复位，USB 盘首读常需
    int 0x13
    mov ax, 0x0201             ; AH=02 读扇区，AL=1
    mov ch, 0                  ; 柱面 0
    mov cl, 1                  ; 扇区 1（LBA 0 的 CHS 就是 0/0/1）
    mov dh, 0                  ; 磁头 0
    mov dl, [0x0620]
    mov bx, 0x6200
    int 0x13
    jc .next
    push es
    mov si, 0x6000
    mov di, 0x6200
    mov cx, 512
    repe cmpsb
    pop es
    je .found
.next:
    mov al, [0x0620]
    inc al
    mov [0x0620], al
    cmp al, 0x90
    jb .try
    mov si, msg_no
    jmp .print
.found:
    mov al, [0x0620]
    mov [0x0600], al
.have_dl:
    mov si, dap
    mov dl, [0x0600]           ; 内核写入的目标 BIOS 盘号
    mov ah, 0x42
    int 0x13
    jc .fail

    mov dl, [0x0600]           ; int13 可能改 DL，跳转前重设
    xor ax, ax
    jmp 0x0000:0x7C00

.fail:
    mov si, msg
.print:
    mov ah, 0x0E
    mov bx, 0x0007
.next_ch:
    lodsb
    test al, al
    jz .hang
    int 0x10
    jmp .next_ch
.hang:
    cli
    hlt
    jmp .hang


align 4
dap:
    db 0x10, 0
    dw 1
    dw 0x7C00
    dw 0x0000
    dq 0

msg: db "AEVUM chainload: BIOS int13 read failed", 0
msg_no: db "AEVUM chainload: no BIOS drive matches the selected disk", 0

align 4
idtr_real: dw 0x03FF           ; 实模式 IVT：base 0、limit 0x3FF
           dd 0
gdtr_real: dw 0xFFFF           ; 实模式无 GDT：base 0、limit 0xFFFF
           dd 0

; GDT 固定落在 0x0A00（bin 偏移 0x200）。前 16 项留空，第 17 项是 code16。
times 0x200 - ($ - $$) db 0
gdt16:
    times 16 dq 0
    dw 0xFFFF                  ; limit 0xFFFF
    dw 0x0800                  ; base low  = 0x0800
    db 0x00                    ; base mid  = 0 -> base = 0x00000800
    db 0x9A                    ; 存在/ring0/代码/可读
    db 0x00                    ; D=0(16 位) G=0 limit 高 4 位=0
    db 0x00                    ; base high
gdt16_end:
