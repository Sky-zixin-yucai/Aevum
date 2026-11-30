    .section .user.text, "ax", @progbits
    .globl user_entry

user_entry:
    la a0, user_msg
    li a1, 11
    li a7, 1
    ecall

    li a0, 0
    li a7, 2
    ecall

1:
    j 1b

    .section .user.rodata, "a", @progbits
user_msg:
    .asciz "user hello\n"
