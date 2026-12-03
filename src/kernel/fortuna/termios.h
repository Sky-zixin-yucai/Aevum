#ifndef FORTUNA_TERMIOS_H
#define FORTUNA_TERMIOS_H

/*
 * Linux asm-generic 的 termios ABI。字段顺序和常量值固定，用户态与内核
 * 共用同一份头文件；不要在这里引入 u32 之类的内核别名。
 */

#define NCCS 19u

typedef unsigned int tcflag_t;
typedef unsigned char cc_t;
typedef unsigned int speed_t;

struct termios {
    tcflag_t c_iflag;
    tcflag_t c_oflag;
    tcflag_t c_cflag;
    tcflag_t c_lflag;
    cc_t c_line;
    cc_t c_cc[NCCS];
};

struct winsize {
    unsigned short ws_row;
    unsigned short ws_col;
    unsigned short ws_xpixel;
    unsigned short ws_ypixel;
};

/* c_iflag */
#define IGNBRK 0x00000001u
#define BRKINT 0x00000002u
#define IGNPAR 0x00000004u
#define PARMRK 0x00000008u
#define INPCK 0x00000010u
#define ISTRIP 0x00000020u
#define INLCR 0x00000040u
#define IGNCR 0x00000080u
#define ICRNL 0x00000100u
#define IUCLC 0x00000200u
#define IXON 0x00000400u
#define IXANY 0x00000800u
#define IXOFF 0x00001000u
#define IMAXBEL 0x00002000u
#define IUTF8 0x00004000u

/* c_oflag */
#define OPOST 0x00000001u
#define OLCUC 0x00000002u
#define ONLCR 0x00000004u
#define OCRNL 0x00000008u
#define ONOCR 0x00000010u
#define ONLRET 0x00000020u
#define OFILL 0x00000040u
#define OFDEL 0x00000080u

/* c_cflag；串口参数只做保存，UART 固定 8N1。 */
#define CSIZE 0x00000060u
#define CS5 0x00000000u
#define CS6 0x00000020u
#define CS7 0x00000040u
#define CS8 0x00000060u
#define CSTOPB 0x00000100u
#define CREAD 0x00000200u
#define PARENB 0x00000400u
#define PARODD 0x00000800u
#define HUPCL 0x00001000u
#define CLOCAL 0x00002000u

/* c_lflag */
#define ISIG 0x00000001u
#define ICANON 0x00000002u
#define XCASE 0x00000004u
#define ECHO 0x00000010u
#define ECHOE 0x00000020u
#define ECHOK 0x00000040u
#define ECHONL 0x00000080u
#define NOFLSH 0x00000100u
#define TOSTOP 0x00000200u
#define ECHOCTL 0x00000400u
#define ECHOPRT 0x00000800u
#define ECHOKE 0x00001000u
#define FLUSHO 0x00002000u
#define PENDIN 0x00004000u
#define IEXTEN 0x00008000u

/* c_cc 下标 */
#define VINTR 0u
#define VQUIT 1u
#define VERASE 2u
#define VKILL 3u
#define VEOF 4u
#define VTIME 5u
#define VMIN 6u
#define VSWTC 7u
#define VSTART 8u
#define VSTOP 9u
#define VSUSP 10u
#define VEOL 11u
#define VREPRINT 12u
#define VDISCARD 13u
#define VWERASE 14u
#define VLNEXT 15u
#define VEOL2 16u

/* ioctl */
#define TCGETS 0x5401u
#define TCSETS 0x5402u
#define TCSETSW 0x5403u
#define TCSETSF 0x5404u
#define TCSBRK 0x5409u
#define TCXONC 0x540Au
#define TCFLSH 0x540Bu
#define TIOCEXCL 0x540Cu
#define TIOCNXCL 0x540Du
#define TIOCSCTTY 0x540Eu
#define TIOCGPGRP 0x540Fu
#define TIOCSPGRP 0x5410u
#define TIOCOUTQ 0x5411u
#define TIOCSTI 0x5412u
#define TIOCGWINSZ 0x5413u
#define TIOCSWINSZ 0x5414u

/* TCFLSH 的参数 */
#define TCIFLUSH 0
#define TCOFLUSH 1
#define TCIOFLUSH 2

/* TCXONC 的参数 */
#define TCOOFF 0
#define TCOON 1
#define TCIOFF 2
#define TCION 3

#endif
