#ifndef AEVUM_LIBC_ERRNO_H
#define AEVUM_LIBC_ERRNO_H

extern int errno;

#define EDOM 1
#define EILSEQ 2
#define ERANGE 3
#define EINVAL 4
#define ENOMEM 5
#define EAGAIN 6
#define ETIMEDOUT 7
#define ECONNREFUSED 8
#define ENOTCONN 9
#define EIO 10
#define EPERM 11
#define ENOENT 12
#define ESRCH 13
#define EINTR 14
#define EEXIST 15
#define ENODEV 16
#define ENOTDIR 17
#define EISDIR 18
#define EBADF 19
#define ECHILD 20
#define ENOSPC 21
#define ESPIPE 22
#define EROFS 23
#define EPIPE 24
#define ENAMETOOLONG 25
#define ENOSYS 26
#define EOVERFLOW 27
#define ENOBUFS 28
#define EADDRINUSE 29
#define EADDRNOTAVAIL 30
#define ECONNRESET 31
#define EHOSTUNREACH 32
#define ENETUNREACH 33
#define EACCES 34
#define EFAULT 35
#define EBUSY 36
#define ENOTEMPTY 37
#define EXDEV 38
#define EMLINK 39
#define ENFILE 40
#define EMFILE 41
#define ENOTTY 42
#define ENXIO 43
#define E2BIG 44
#define ENOEXEC 45
#define ENOTSUP 46
#define EOPNOTSUPP ENOTSUP
#define EWOULDBLOCK EAGAIN
#define EDEADLK 47
#define ENOLCK 48
#define EDESTADDRREQ 49
#define EMSGSIZE 50
#define EPROTONOSUPPORT 51
#define EPROTOTYPE 52
#define ENOPROTOOPT 53
#define EAFNOSUPPORT 54
#define ENOTSOCK 55

#endif
