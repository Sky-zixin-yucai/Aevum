#ifndef FORTUNA_FD_H
#define FORTUNA_FD_H

#include "types.h"

#define FD_MAX 8u

#define FD_RDONLY 0u
#define FD_WRONLY 1u
#define FD_RDWR 2u

void fd_init(void);
int fd_open(const char *path, u32 flags);
int fd_close(int fd);
int fd_read(int fd, void *buf, u32 len);
int fd_write(int fd, const void *buf, u32 len);
int fd_seek(int fd, u32 offset);

#endif
