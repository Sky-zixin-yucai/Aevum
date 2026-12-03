#ifndef AEVUM_COMMON_LIBC_H
#define AEVUM_COMMON_LIBC_H

#include <stddef.h>
#include <stdarg.h>

typedef struct {
    int quot;
    int rem;
} div_t;

typedef struct {
    long quot;
    long rem;
} ldiv_t;

typedef struct {
    long long quot;
    long long rem;
} lldiv_t;

#define RAND_MAX 0x7fffffff
#define EXIT_SUCCESS 0
#define EXIT_FAILURE 1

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
char *strcat(char *dst, const char *src);
char *strncat(char *dst, const char *src, size_t len);
int strcoll(const char *lhs, const char *rhs);
size_t strxfrm(char *dst, const char *src, size_t len);
char *strchr(const char *text, int ch);
char *strrchr(const char *text, int ch);
size_t strcspn(const char *text, const char *reject);
char *strpbrk(const char *text, const char *accept);
size_t strspn(const char *text, const char *accept);
char *strstr(const char *text, const char *needle);
char *strtok(char *text, const char *delim);
char *strerror(int errnum);

long strtol(const char *text, char **end, int base);
unsigned long strtoul(const char *text, char **end, int base);
long long strtoll(const char *text, char **end, int base);
unsigned long long strtoull(const char *text, char **end, int base);
int atoi(const char *text);
long atol(const char *text);
long long atoll(const char *text);
int abs(int value);
long labs(long value);
long long llabs(long long value);

void *malloc(size_t size);
void *calloc(size_t count, size_t size);
void *realloc(void *ptr, size_t size);
void *aligned_alloc(size_t alignment, size_t size);
void free(void *ptr);
void qsort(void *base, size_t count, size_t size,
           int (*compare)(const void *, const void *));
void *bsearch(const void *key, const void *base, size_t count, size_t size,
              int (*compare)(const void *, const void *));
int rand(void);
void srand(unsigned int seed);
div_t div(int numerator, int denominator);
ldiv_t ldiv(long numerator, long denominator);
lldiv_t lldiv(long long numerator, long long denominator);
int atexit(void (*function)(void));
void exit(int status);
void _Exit(int status);
void abort(void);

int mblen(const char *text, size_t len);
int mbtowc(wchar_t *out, const char *text, size_t len);
int wctomb(char *out, wchar_t value);
size_t mbstowcs(wchar_t *out, const char *text, size_t len);
size_t wcstombs(char *out, const wchar_t *text, size_t len);

int isspace(int ch);
int isblank(int ch);
int iscntrl(int ch);
int isdigit(int ch);
int isgraph(int ch);
int islower(int ch);
int isprint(int ch);
int ispunct(int ch);
int isupper(int ch);
int isxdigit(int ch);
int isalpha(int ch);
int isalnum(int ch);
int tolower(int ch);
int toupper(int ch);

int vsnprintf(char *buf, size_t cap, const char *fmt, va_list args);
int snprintf(char *buf, size_t cap, const char *fmt, ...);
int vsprintf(char *buf, const char *fmt, va_list args);
int sprintf(char *buf, const char *fmt, ...);
int vprintf(const char *fmt, va_list args);
int printf(const char *fmt, ...);
int putchar(int ch);
int puts(const char *text);
int vsscanf(const char *input, const char *fmt, va_list args);
int sscanf(const char *input, const char *fmt, ...);

void libc_console_write(const char *text, size_t len);
void __libc_assert_fail(const char *expression, const char *file, int line,
                        const char *function);

#endif
