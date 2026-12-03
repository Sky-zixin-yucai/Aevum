#ifndef AEVUM_COMMON_LIBC_H
#define AEVUM_COMMON_LIBC_H

#include <stddef.h>
#include <stdarg.h>

void *memcpy(void *dst, const void *src, size_t len);
void *memmove(void *dst, const void *src, size_t len);
void *memset(void *dst, int value, size_t len);
int memcmp(const void *lhs, const void *rhs, size_t len);
void *memchr(const void *ptr, int value, size_t len);

size_t strlen(const char *text);
int strcmp(const char *lhs, const char *rhs);
int strncmp(const char *lhs, const char *rhs, size_t len);
char *strcpy(char *dst, const char *src);
char *strncpy(char *dst, const char *src, size_t len);
char *strchr(const char *text, int ch);
char *strstr(const char *text, const char *needle);

long strtol(const char *text, char **end, int base);
unsigned long strtoul(const char *text, char **end, int base);
int atoi(const char *text);
int abs(int value);
long labs(long value);

int isspace(int ch);
int isdigit(int ch);
int isalpha(int ch);
int isalnum(int ch);
int tolower(int ch);
int toupper(int ch);

int vsnprintf(char *buf, size_t cap, const char *fmt, va_list args);
int snprintf(char *buf, size_t cap, const char *fmt, ...);

#endif
