; exec_io.asm：P11.3 阻塞 I/O 用户镜像，固定运行在 0x400000。
; 独立镜像避开 ring3 的 4KB code VMA，验证：
;   1) 空 pipe + 活写端，read_block(2 tick) 超时返回 -2；
;   2) 子进程 sleep(20) 后写 4B，父 read_block(500 tick) 被唤醒并读回 IORD；
;   3) 父把 64B pipe 填满后 write_block(1B,500 tick) 阻塞，子 sleep(100) 后读 1B 唤醒；
;   4) P11.7：sleep/read_block/write_block/wait_timeout/thread_join 在阻塞中被
;      SIGCHLD 打断，必须返回 -3，且条件恢复后仍能完成 wait/join。
; 全部成功写 "IO13"/exit(0)，否则输出 "IOBAD\n" 并带失败码退出。
[bits 32]
section .text
global user_io_exec_start
global user_io_exec_end

; data 0x401000: pipe1[read,write]
; 0x40100C read n, 0x401010 buffer, 0x401018 read child, 0x40101C status,
; 0x401020 wait ret, 0x401024 pipe2[read,write], 0x40102C fill count.

user_io_exec_start:
    push byte 14
    pop eax
    mov ebx, 0x401000
    int 0x80
    test eax, eax
    jnz .bad1

    ; 空 pipe，写端仍活着：2 tick 必须超时 -2。
    push byte 28
    pop eax
    mov ebx, [0x401000]
    mov ecx, 0x401010
    push byte 4
    pop edx
    push byte 2
    pop esi
    int 0x80
    cmp eax, -2
    jne .bad2

    push byte 17
    pop eax
    mov ebx, [0x401000]
    int 0x80
    push byte 17
    pop eax
    mov ebx, [0x401004]
    int 0x80

    ; 读阻塞 + 子写端唤醒。
    push byte 14
    pop eax
    mov ebx, 0x401000
    int 0x80
    test eax, eax
    jnz .bad3

    mov dword [0x401010], 0x44524F49   ; "IORD" payload
    push byte 6
    pop eax
    int 0x80
    test eax, eax
    jz .read_child

    mov [0x401018], eax
    push byte 17
    pop eax
    mov ebx, [0x401004]
    int 0x80

    push byte 28
    pop eax
    mov ebx, [0x401000]
    mov ecx, 0x401010
    push byte 4
    pop edx
    mov esi, 500
    int 0x80
    cmp eax, 4
    jne .bad4
    cmp dword [0x401010], 0x44524F49   ; "IORD"
    jne .bad5

    push byte 4
    pop eax
    mov ebx, [0x401018]
    mov ecx, 0x40101C
    int 0x80
    cmp dword [0x40101C], 0
    jne .bad6
    push byte 17
    pop eax
    mov ebx, [0x401000]
    int 0x80

    ; 写阻塞 + 子读端唤醒：先把 64B 填满。
    push byte 14
    pop eax
    mov ebx, 0x401024
    int 0x80
    test eax, eax
    jnz .bad7
    push byte 6
    pop eax
    int 0x80
    test eax, eax
    jz .write_child

    mov [0x401034], eax

    mov dword [0x4010F0], 0x44434241   ; "ABCD"
    mov dword [0x4010F4], 0x48474645   ; "EFGH"
    push byte 8
    pop eax
    mov [0x40102C], eax
.fill:
    push byte 16
    pop eax
    mov ebx, [0x401028]
    mov ecx, 0x4010F0
    push byte 8
    pop edx
    int 0x80
    cmp eax, 8
    jne .bad8
    dec dword [0x40102C]
    jnz .fill

    push byte 29
    pop eax
    mov ebx, [0x401028]
    mov ecx, 0x401010
    push byte 1
    pop edx
    mov esi, 500
    int 0x80
    cmp eax, 1
    jne .bad9

    push byte 4
    pop eax
    mov ebx, [0x401034]
    mov ecx, 0x401038
    int 0x80
    cmp dword [0x401038], 0
    jne .bad10
    push byte 17
    pop eax
    mov ebx, [0x401028]
    int 0x80

    ; P11.6：三个读者按 20/40/60 tick 依次阻塞在同一 pipe 读端。
    ; 父每 50 tick 写一个 token；FIFO 正确时子进程按 1/2/3 回写结果。
    push byte 14
    pop eax
    mov ebx, 0x401100
    int 0x80
    test eax, eax
    jnz .bad13
    push byte 14
    pop eax
    mov ebx, 0x401108
    int 0x80
    test eax, eax
    jnz .bad14

    ; 子进程 1：20 tick 后阻塞，持有 id '1'。
    mov dword [0x40111C], 20
    mov dword [0x401120], 0x31
    push byte 6
    pop eax
    int 0x80
    test eax, eax
    js .bad14
    jz .fifo_child
    mov [0x401110], eax

    ; 子进程 2：40 tick 后阻塞，持有 id '2'。
    mov dword [0x40111C], 40
    mov dword [0x401120], 0x32
    push byte 6
    pop eax
    int 0x80
    test eax, eax
    js .bad14
    jz .fifo_child
    mov [0x401114], eax

    ; 子进程 3：60 tick 后阻塞，持有 id '3'。
    mov dword [0x40111C], 60
    mov dword [0x401120], 0x33
    push byte 6
    pop eax
    int 0x80
    test eax, eax
    js .bad14
    jz .fifo_child
    mov [0x401118], eax

    ; 父只保留 data 写端和 result 读端，避免自己持有对端。
    push byte 17
    pop eax
    mov ebx, [0x401100]
    int 0x80
    push byte 17
    pop eax
    mov ebx, [0x40110C]
    int 0x80

    ; 先收三个 'R'，确认每个子进程都已走到阻塞入口附近。
    mov dword [0x40112C], 0
.fifo_ready_loop:
    mov eax, [0x40112C]
    mov ecx, 0x401124
    add ecx, eax
    mov edx, 3
    sub edx, eax
    push byte 28
    pop eax
    mov ebx, [0x401108]
    mov esi, 500
    int 0x80
    cmp eax, 1
    jl .bad15
    add [0x40112C], eax
    cmp dword [0x40112C], 3
    jb .fifo_ready_loop
    cmp byte [0x401124], 0x52
    jne .bad15
    cmp byte [0x401125], 0x52
    jne .bad15
    cmp byte [0x401126], 0x52
    jne .bad15

    push byte 24
    pop eax
    push byte 30
    pop ebx
    int 0x80

    ; 每 50 tick 写一个 A/B/C，只允许队首读者被唤醒并取走。
    mov dword [0x40112C], 0
.fifo_token_loop:
    mov al, 0x41
    add al, byte [0x40112C]
    mov [0x401130], al
    push byte 16
    pop eax
    mov ebx, [0x401104]
    mov ecx, 0x401130
    push byte 1
    pop edx
    int 0x80
    cmp eax, 1
    jne .bad16
    push byte 24
    pop eax
    push byte 50
    pop ebx
    int 0x80
    inc dword [0x40112C]
    cmp dword [0x40112C], 3
    jb .fifo_token_loop

    ; 读三个回写 id，顺序必须是 1/2/3。
    mov dword [0x40112C], 0
.fifo_order_loop:
    mov eax, [0x40112C]
    mov ecx, 0x401128
    add ecx, eax
    mov edx, 3
    sub edx, eax
    push byte 28
    pop eax
    mov ebx, [0x401108]
    mov esi, 500
    int 0x80
    cmp eax, 1
    jl .bad17
    add [0x40112C], eax
    cmp dword [0x40112C], 3
    jb .fifo_order_loop
    cmp byte [0x401128], 0x31
    jne .bad18
    cmp byte [0x401129], 0x32
    jne .bad18
    cmp byte [0x40112A], 0x33
    jne .bad18

    ; 三个子进程都必须正常退出。
    mov dword [0x40112C], 0
.fifo_wait_loop:
    mov ecx, [0x40112C]
    mov ebx, [0x401110 + ecx*4]
    push byte 4
    pop eax
    mov ecx, 0x401138
    int 0x80
    cmp eax, 0
    jle .bad19
    cmp dword [0x401138], 0
    jne .bad19
    inc dword [0x40112C]
    cmp dword [0x40112C], 3
    jb .fifo_wait_loop

    push byte 17
    pop eax
    mov ebx, [0x401104]
    int 0x80
    push byte 17
    pop eax
    mov ebx, [0x401108]
    int 0x80

    ; P11.7：用 SIGCHLD 逐个打断五类阻塞点。子进程退出既置 pending SIGCHLD，
    ; 又通过 task_wake_process 唤醒父进程；条件不满足时阻塞点返回 -3。
    ; data: 0x401140/148 两个 pipe，0x401150/154 子 PID，0x401158 status，
    ;       0x40115C TID；线程栈顶 0x401F00（同一 data 页）。
    ; (1) sleep 被 SIGCHLD 打断。
    push byte 6
    pop eax
    int 0x80
    test eax, eax
    js .bad20
    jnz .sleep_parent
    push byte 24
    pop eax
    push byte 20
    pop ebx
    int 0x80
    push byte 3
    pop eax
    xor ebx, ebx
    int 0x80
    jmp $
.sleep_parent:
    mov [0x401150], eax
    push byte 24
    pop eax
    mov ebx, 200
    int 0x80
    cmp eax, -3
    jne .bad20
    push byte 4
    pop eax
    mov ebx, [0x401150]
    mov ecx, 0x401158
    int 0x80
    cmp eax, [0x401150]
    jne .bad21
    cmp dword [0x401158], 0
    jne .bad21

    ; (2) 空 pipe read_block：父进程保留写端，子进程只保留写端并退出；
    ; 子退出后 pipe 仍非 EOF，条件不满足，SIGCHLD 触发 EINTR。
    push byte 14
    pop eax
    mov ebx, 0x401140
    int 0x80
    test eax, eax
    jnz .bad21
    push byte 6
    pop eax
    int 0x80
    test eax, eax
    js .bad21
    jnz .read_parent
    push byte 17
    pop eax
    mov ebx, [0x401140]
    int 0x80
    push byte 24
    pop eax
    push byte 20
    pop ebx
    int 0x80
    push byte 3
    pop eax
    xor ebx, ebx
    int 0x80
    jmp $
.read_parent:
    mov [0x401150], eax
    push byte 28
    pop eax
    mov ebx, [0x401140]
    mov ecx, 0x401160
    push byte 1
    pop edx
    mov esi, 500
    int 0x80
    cmp eax, -3
    jne .bad22
    push byte 17
    pop eax
    mov ebx, [0x401140]
    int 0x80
    push byte 17
    pop eax
    mov ebx, [0x401144]
    int 0x80
    push byte 4
    pop eax
    mov ebx, [0x401150]
    mov ecx, 0x401158
    int 0x80
    cmp eax, [0x401150]
    jne .bad22
    cmp dword [0x401158], 0
    jne .bad22

    ; (3) 满 pipe write_block：父保留读端并填满 64B，子只保留读端后退出；
    ; 读者仍在，写条件不满足，SIGCHLD 触发 EINTR。
    push byte 14
    pop eax
    mov ebx, 0x401148
    int 0x80
    test eax, eax
    jnz .bad22
    push byte 6
    pop eax
    int 0x80
    test eax, eax
    js .bad22
    jnz .write_parent
    push byte 17
    pop eax
    mov ebx, [0x40114C]
    int 0x80
    push byte 24
    pop eax
    push byte 20
    pop ebx
    int 0x80
    push byte 3
    pop eax
    xor ebx, ebx
    int 0x80
    jmp $
.write_parent:
    mov [0x401154], eax
    push byte 8
    pop eax
    mov [0x40102C], eax
.fill2:
    push byte 16
    pop eax
    mov ebx, [0x40114C]
    mov ecx, 0x4010F0
    push byte 8
    pop edx
    int 0x80
    cmp eax, 8
    jne .bad23
    dec dword [0x40102C]
    jnz .fill2
    push byte 29
    pop eax
    mov ebx, [0x40114C]
    mov ecx, 0x401160
    push byte 1
    pop edx
    mov esi, 500
    int 0x80
    cmp eax, -3
    jne .bad23
    push byte 17
    pop eax
    mov ebx, [0x401148]
    int 0x80
    push byte 17
    pop eax
    mov ebx, [0x40114C]
    int 0x80
    push byte 4
    pop eax
    mov ebx, [0x401154]
    mov ecx, 0x401158
    int 0x80
    cmp eax, [0x401154]
    jne .bad23
    cmp dword [0x401158], 0
    jne .bad23

    ; (4) wait_timeout 等长子进程时，次子退出触发 EINTR。
    push byte 6
    pop eax
    int 0x80
    test eax, eax
    js .bad24
    jnz .waita_parent
    push byte 24
    pop eax
    mov ebx, 200
    int 0x80
    push byte 3
    pop eax
    xor ebx, ebx
    int 0x80
    jmp $
.waita_parent:
    mov [0x401150], eax
    push byte 6
    pop eax
    int 0x80
    test eax, eax
    js .bad24
    jnz .waitb_parent
    push byte 24
    pop eax
    push byte 20
    pop ebx
    int 0x80
    push byte 3
    pop eax
    push byte 7
    pop ebx
    int 0x80
    jmp $
.waitb_parent:
    mov [0x401154], eax
    push byte 25
    pop eax
    mov ebx, [0x401150]
    mov ecx, 0x401158
    mov edx, 200
    int 0x80
    cmp eax, -3
    jne .bad24
    push byte 4
    pop eax
    mov ebx, [0x401154]
    mov ecx, 0x401158
    int 0x80
    cmp eax, [0x401154]
    jne .bad24
    cmp dword [0x401158], 7
    jne .bad24
    push byte 4
    pop eax
    mov ebx, [0x401150]
    mov ecx, 0x401158
    int 0x80
    cmp eax, [0x401150]
    jne .bad24
    cmp dword [0x401158], 0
    jne .bad24

    ; (5) thread_join 等待 worker 时，另一个子进程退出触发 EINTR；
    ; 再 wait 子进程，最后 join worker 成功。
    push byte 6
    pop eax
    int 0x80
    test eax, eax
    js .bad25
    jnz .join_parent
    push byte 24
    pop eax
    push byte 20
    pop ebx
    int 0x80
    push byte 3
    pop eax
    xor ebx, ebx
    int 0x80
    jmp $
.join_parent:
    mov [0x401150], eax
    push byte 19
    pop eax
    mov ebx, intr_thread - user_io_exec_start + 0x400000
    mov ecx, 0x401F00
    mov edx, 0x10D00
    xor esi, esi
    int 0x80
    test eax, eax
    jle .bad25
    mov [0x40115C], eax
    push byte 22
    pop eax
    mov ebx, [0x40115C]
    mov ecx, 0x401158
    int 0x80
    cmp eax, -3
    jne .bad33
    push byte 4
    pop eax
    mov ebx, [0x401150]
    mov ecx, 0x401158
    int 0x80
    cmp eax, [0x401150]
    jne .bad34
    cmp dword [0x401158], 0
    jne .bad35
    push byte 22
    pop eax
    mov ebx, [0x40115C]
    mov ecx, 0x401158
    int 0x80
    test eax, eax
    jne .bad36
    cmp dword [0x401158], 0
    jne .bad37

    ; P11.8 (6)：kill(pid,SIGINT) 打断子进程 sleep；子进程 handler 必须执行一次，
    ; sleep 返回 -3，handler 返回后子进程正常 exit(0)。
    push byte 6
    pop eax
    int 0x80
    test eax, eax
    js .bad26
    jnz .kill_eintr_parent
    push byte 31
    pop eax
    push byte 2
    pop ebx
    mov ecx, sig_handler - user_io_exec_start + 0x400000
    xor edx, edx
    xor esi, esi
    int 0x80
    cmp eax, 0
    jne .child_bad40
    mov dword [0x401050], 0
    push byte 24
    pop eax
    mov ebx, 200
    int 0x80
    cmp eax, -3
    jne .child_bad41
    cmp dword [0x401050], 1
    jne .child_bad42
    push byte 3
    pop eax
    xor ebx, ebx
    int 0x80
    jmp $
.kill_eintr_parent:
    mov [0x401164], eax
    push byte 24
    pop eax
    push byte 20
    pop ebx
    int 0x80
    ; sig=0 只做存在性检查，必须成功。
    push byte 30
    pop eax
    mov ebx, [0x401164]
    xor ecx, ecx
    int 0x80
    cmp eax, 0
    jne .bad26
    push byte 30
    pop eax
    mov ebx, [0x401164]
    push byte 2
    pop ecx
    int 0x80
    cmp eax, 0
    jne .bad26
    push byte 4
    pop eax
    mov ebx, [0x401164]
    mov ecx, 0x401158
    int 0x80
    cmp eax, [0x401164]
    jne .bad26
    cmp dword [0x401158], 0
    jne .bad26

    ; P11.8 (7)：SIGINT handler 带 SA_RESTART；sleep 被打断后应重启并最终正常返回 0，
    ; handler 仍执行一次。
    push byte 6
    pop eax
    int 0x80
    test eax, eax
    js .bad27
    jnz .restart_parent
    push byte 31
    pop eax
    push byte 2
    pop ebx
    mov ecx, sig_handler - user_io_exec_start + 0x400000
    xor edx, edx
    mov esi, 0x10000000
    int 0x80
    cmp eax, 0
    jne .child_bad27
    mov dword [0x401050], 0
    push byte 24
    pop eax
    mov ebx, 200
    int 0x80
    cmp eax, 0
    jne .child_bad27
    cmp dword [0x401050], 1
    jne .child_bad27
    push byte 3
    pop eax
    xor ebx, ebx
    int 0x80
    jmp $
.restart_parent:
    mov [0x401164], eax
    push byte 24
    pop eax
    push byte 20
    pop ebx
    int 0x80
    push byte 30
    pop eax
    mov ebx, [0x401164]
    push byte 2
    pop ecx
    int 0x80
    cmp eax, 0
    jne .bad27
    push byte 4
    pop eax
    mov ebx, [0x401164]
    mov ecx, 0x401158
    int 0x80
    cmp eax, [0x401164]
    jne .bad27
    cmp dword [0x401158], 0
    jne .bad27

    ; P11.8 (8)：子进程没有 handler，kill(SIGTERM) 必须在返回用户态前按 DFL 终止；
    ; 父 wait 看到信号终止 status = 0x8000000F。
    push byte 6
    pop eax
    int 0x80
    test eax, eax
    js .bad28
    jnz .term_parent
    push byte 24
    pop eax
    mov ebx, 200
    int 0x80
    push byte 3
    pop eax
    xor ebx, ebx
    int 0x80
    jmp $
.term_parent:
    mov [0x401164], eax
    push byte 24
    pop eax
    push byte 20
    pop ebx
    int 0x80
    push byte 30
    pop eax
    mov ebx, [0x401164]
    push byte 15
    pop ecx
    int 0x80
    cmp eax, 0
    jne .bad28
    push byte 4
    pop eax
    mov ebx, [0x401164]
    mov ecx, 0x401158
    int 0x80
    cmp eax, [0x401164]
    jne .bad28
    cmp dword [0x401158], 0x8000000F
    jne .bad28

    ; P11.8 (9)：子进程纯用户态计数循环，不发系统调用；父 kill(SIGINT) 后，
    ; 异步投递在 PIT 返回用户态时执行 handler，子进程最后 exit(90) 证明 handler 跑过。
    push byte 6
    pop eax
    int 0x80
    test eax, eax
    js .bad29
    jnz .async_parent
    push byte 31
    pop eax
    push byte 2
    pop ebx
    mov ecx, sig_handler - user_io_exec_start + 0x400000
    xor edx, edx
    xor esi, esi
    int 0x80
    cmp eax, 0
    jne .child_bad29
    mov dword [0x401050], 0
    mov ecx, 100000
.async_outer:
    mov edx, 1000
.async_inner:
    dec edx
    jnz .async_inner
    cmp dword [0x401050], 1
    je .async_done
    dec ecx
    jnz .async_outer
    jmp .child_bad29
.async_done:
    push byte 3
    pop eax
    push byte 90
    pop ebx
    int 0x80
    jmp $
.async_parent:
    mov [0x401164], eax
    push byte 24
    pop eax
    push byte 20
    pop ebx
    int 0x80
    push byte 30
    pop eax
    mov ebx, [0x401164]
    push byte 2
    pop ecx
    int 0x80
    cmp eax, 0
    jne .bad29
    push byte 4
    pop eax
    mov ebx, [0x401164]
    mov ecx, 0x401158
    int 0x80
    cmp eax, [0x401164]
    jne .bad29
    cmp dword [0x401158], 90
    jne .bad29

    mov dword [0x401040], 0x33314F49  ; "IO13"
    push byte 16
    pop eax
    push byte 1
    pop ebx
    mov ecx, io_ok - user_io_exec_start + 0x400000
    push byte 12
    pop edx
    int 0x80
    push byte 16
    pop eax
    push byte 1
    pop ebx
    mov ecx, wq_ok - user_io_exec_start + 0x400000
    push byte 12
    pop edx
    int 0x80
    push byte 16
    pop eax
    push byte 1
    pop ebx
    mov ecx, eintr_ok - user_io_exec_start + 0x400000
    push byte 15
    pop edx
    int 0x80
    push byte 16
    pop eax
    push byte 1
    pop ebx
    mov ecx, kill_ok - user_io_exec_start + 0x400000
    push byte 14
    pop edx
    int 0x80

    ; P12.1 前清掉 image3 残留的 fd，保证 image4 的 open 从 fd 2 开始。
    mov ebx, 2
.p121_fd_clean:
    push byte 17
    pop eax
    int 0x80
    inc ebx
    cmp ebx, 8
    jb .p121_fd_clean

    ; P12.1：image3 末尾拉起 image4 做只读 ramfs 验收；image4 非 0 则 image3 失败 30。
    push byte 18
    pop eax
    push byte 4
    pop ebx
    xor ecx, ecx
    xor edx, edx
    int 0x80
    cmp eax, -1
    je .bad30
    mov [0x401170], eax
    push byte 4
    pop eax
    mov ebx, [0x401170]
    mov ecx, 0x401174
    int 0x80
    cmp eax, [0x401170]
    jne .bad30
    cmp dword [0x401174], 0
    jne .bad30

    push byte 3
    pop eax
    xor ebx, ebx
    int 0x80
    jmp $

.read_child:
    push byte 17
    pop eax
    mov ebx, [0x401000]
    int 0x80
    push byte 24
    pop eax
    push byte 20
    pop ebx
    int 0x80
    push byte 16
    pop eax
    mov ebx, [0x401004]
    mov ecx, 0x401010
    push byte 4
    pop edx
    int 0x80
    cmp eax, 4
    jne .child_bad1
    push byte 3
    pop eax
    xor ebx, ebx
    int 0x80
    jmp $

.write_child:
    push byte 17
    pop eax
    mov ebx, [0x401028]
    int 0x80
    push byte 24
    pop eax
    push byte 100
    pop ebx
    int 0x80
    push byte 15
    pop eax
    mov ebx, [0x401024]
    mov ecx, 0x401010
    push byte 1
    pop edx
    int 0x80
    cmp eax, 1
    jne .child_bad2
    push byte 3
    pop eax
    xor ebx, ebx
    int 0x80
    jmp $

; P11.6 FIFO 子进程：延迟到确定的先后顺序后阻塞在同一读端，读到一个 token
; 就把自己的 id 写回 result pipe；读失败写 'X' 并 exit(1)。
.fifo_child:
    push byte 17
    pop eax
    mov ebx, [0x401104]
    int 0x80
    push byte 17
    pop eax
    mov ebx, [0x401108]
    int 0x80

    mov ebx, [0x40111C]
    push byte 24
    pop eax
    int 0x80

    mov byte [0x401130], 0x52   ; "R"：已到达阻塞入口
    push byte 16
    pop eax
    mov ebx, [0x40110C]
    mov ecx, 0x401130
    push byte 1
    pop edx
    int 0x80
    cmp eax, 1
    jne .fifo_child_fail

    push byte 28
    pop eax
    mov ebx, [0x401100]
    mov ecx, 0x401134
    push byte 1
    pop edx
    mov esi, 500
    int 0x80
    cmp eax, 1
    jne .fifo_child_badread

    mov al, [0x401120]
    mov [0x401130], al
    push byte 16
    pop eax
    mov ebx, [0x40110C]
    mov ecx, 0x401130
    push byte 1
    pop edx
    int 0x80
    cmp eax, 1
    jne .fifo_child_fail

    push byte 17
    pop eax
    mov ebx, [0x401100]
    int 0x80
    push byte 17
    pop eax
    mov ebx, [0x40110C]
    int 0x80
    push byte 3
    pop eax
    xor ebx, ebx
    int 0x80
    jmp $

.fifo_child_badread:
    mov byte [0x401130], 0x58   ; "X"：超时或读失败
    push byte 16
    pop eax
    mov ebx, [0x40110C]
    mov ecx, 0x401130
    push byte 1
    pop edx
    int 0x80
.fifo_child_fail:
    push byte 3
    pop eax
    push byte 1
    pop ebx
    int 0x80
    jmp $

.child_bad1:
    push byte 11
    pop ebx
    jmp .fail
.child_bad2:
    push byte 12
    pop ebx
    jmp .fail
.bad1:
    push byte 1
    pop ebx
    jmp .fail
.bad2:
    push byte 2
    pop ebx
    jmp .fail
.bad3:
    push byte 3
    pop ebx
    jmp .fail
.bad4:
    push byte 4
    pop ebx
    jmp .fail
.bad5:
    push byte 5
    pop ebx
    jmp .fail
.bad6:
    push byte 6
    pop ebx
    jmp .fail
.bad7:
    push byte 7
    pop ebx
    jmp .fail
.bad8:
    push byte 8
    pop ebx
    jmp .fail
.bad9:
    push byte 9
    pop ebx
    jmp .fail
.bad10:
    mov ebx, 10
    jmp .fail
.bad13:
    mov ebx, 13
    jmp .fail
.bad14:
    mov ebx, 14
    jmp .fail
.bad15:
    mov ebx, 15
    jmp .fail
.bad16:
    mov ebx, 16
    jmp .fail
.bad17:
    mov ebx, 17
    jmp .fail
.bad18:
    mov ebx, 18
    jmp .fail
.bad19:
    mov ebx, 19
    jmp .fail
.bad20:
    mov ebx, 20
    jmp .fail
.bad21:
    mov ebx, 21
    jmp .fail
.bad22:
    mov ebx, 22
    jmp .fail
.bad23:
    mov ebx, 23
    jmp .fail
.bad24:
    mov ebx, 24
    jmp .fail
.bad25:
    mov ebx, 25
    jmp .fail
.bad33:
    mov ebx, 33
    jmp .fail
.bad34:
    mov ebx, 34
    jmp .fail
.bad35:
    mov ebx, 35
    jmp .fail
.bad36:
    mov ebx, 36
    jmp .fail
.bad37:
    mov ebx, 37
    jmp .fail
.bad26:
    mov ebx, 26
    jmp .fail
.bad27:
    mov ebx, 27
    jmp .fail
.bad28:
    mov ebx, 28
    jmp .fail
.bad29:
    mov ebx, 29
    jmp .fail
.child_bad26:
    mov ebx, 26
    jmp .fail
.child_bad40:
    mov ebx, 40
    jmp .fail
.child_bad41:
    mov ebx, 41
    jmp .fail
.child_bad42:
    mov ebx, 42
    jmp .fail
.child_bad27:
    mov ebx, 27
    jmp .fail
.child_bad29:
    mov ebx, 29
    jmp .fail
.bad30:
    mov ebx, 30
    jmp .fail
.fail:
    push ebx
    push byte 16
    pop eax
    push byte 1
    pop ebx
    mov ecx, io_bad - user_io_exec_start + 0x400000
    push byte 6
    pop edx
    int 0x80
    push byte 3
    pop eax
    pop ebx
    int 0x80
    jmp $

; P11.7 thread_join 的 worker：必须保持 RUNNING/READY，不能用 sleep，
; 否则 SIGCHLD 会把 worker 的 sleep 也打断并抢走同一个进程 pending 位。
; 用足够长的用户态计数循环保证第一次 join 先阻塞在 SIGCHLD 上。
intr_thread:
    mov ecx, 100
.intr_outer:
    mov edx, 2000000
.intr_inner:
    dec edx
    jnz .intr_inner
    dec ecx
    jnz .intr_outer
    push byte 20
    pop eax
    xor ebx, ebx
    int 0x80
    jmp $

io_word:
    db 'I', 'O', 'R', 'D'
io_fill:
    db 'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H'

; P11.8 用户态 SIGINT handler：只记录一次执行，然后 sigreturn 回原上下文。
sig_handler:
    mov dword [0x401050], 1
    add esp, 4
    push byte 12
    pop eax
    int 0x80
    jmp $

io_ok:
    db 'P11.3 IO OK', 10
wq_ok:
    db 'P11.6 WQ OK', 10
eintr_ok:
    db 'P11.7 EINTR OK', 10
kill_ok:
    db 'P11.8 KILL OK', 10
io_bad:
    db 'IOBAD', 10

user_io_exec_end:
