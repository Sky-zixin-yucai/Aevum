#include "libc.h"

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <locale.h>

int errno;

void *memcpy(void *dst, const void *src, size_t len)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    size_t i;

    for (i = 0; i < len; i++)
        d[i] = s[i];
    return dst;
}

void *memmove(void *dst, const void *src, size_t len)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;

    if (d == s || len == 0)
        return dst;
    if (d < s) {
        size_t i;
        for (i = 0; i < len; i++)
            d[i] = s[i];
    } else {
        while (len > 0) {
            len--;
            d[len] = s[len];
        }
    }
    return dst;
}

void *memset(void *dst, int value, size_t len)
{
    unsigned char *d = (unsigned char *)dst;
    size_t i;

    for (i = 0; i < len; i++)
        d[i] = (unsigned char)value;
    return dst;
}

int memcmp(const void *lhs, const void *rhs, size_t len)
{
    const unsigned char *a = (const unsigned char *)lhs;
    const unsigned char *b = (const unsigned char *)rhs;
    size_t i;

    for (i = 0; i < len; i++) {
        if (a[i] != b[i])
            return (int)a[i] - (int)b[i];
    }
    return 0;
}

void *memchr(const void *ptr, int value, size_t len)
{
    const unsigned char *p = (const unsigned char *)ptr;
    size_t i;

    for (i = 0; i < len; i++) {
        if (p[i] == (unsigned char)value)
            return (void *)(p + i);
    }
    return 0;
}

size_t strlen(const char *text)
{
    size_t len = 0;

    while (text[len] != '\0')
        len++;
    return len;
}

int strcmp(const char *lhs, const char *rhs)
{
    while (*lhs != '\0' && *lhs == *rhs) {
        lhs++;
        rhs++;
    }
    return (int)(unsigned char)*lhs - (int)(unsigned char)*rhs;
}

int strncmp(const char *lhs, const char *rhs, size_t len)
{
    size_t i;

    for (i = 0; i < len; i++) {
        unsigned char a = (unsigned char)lhs[i];
        unsigned char b = (unsigned char)rhs[i];

        if (a != b)
            return (int)a - (int)b;
        if (a == '\0')
            return 0;
    }
    return 0;
}

char *strcpy(char *dst, const char *src)
{
    char *out = dst;

    while ((*dst++ = *src++) != '\0')
        ;
    return out;
}

char *strncpy(char *dst, const char *src, size_t len)
{
    size_t i = 0;

    while (i < len && src[i] != '\0') {
        dst[i] = src[i];
        i++;
    }
    while (i < len) {
        dst[i] = '\0';
        i++;
    }
    return dst;
}

char *strcat(char *dst, const char *src)
{
    char *out = dst;

    while (*dst != '\0')
        dst++;
    while ((*dst++ = *src++) != '\0')
        ;
    return out;
}

char *strncat(char *dst, const char *src, size_t len)
{
    char *out = dst;

    while (*dst != '\0')
        dst++;
    while (len > 0 && *src != '\0') {
        *dst++ = *src++;
        len--;
    }
    *dst = '\0';
    return out;
}

int strcoll(const char *lhs, const char *rhs)
{
    return strcmp(lhs, rhs);
}

size_t strxfrm(char *dst, const char *src, size_t len)
{
    size_t i = 0;

    while (src[i] != '\0') {
        if (i + 1u < len && dst != 0)
            dst[i] = src[i];
        i++;
    }
    if (len != 0 && dst != 0)
        dst[i < len ? i : len - 1u] = '\0';
    return i;
}

char *strchr(const char *text, int ch)
{
    char target = (char)ch;

    for (;;) {
        if (*text == target)
            return (char *)text;
        if (*text == '\0')
            return 0;
        text++;
    }
}

char *strrchr(const char *text, int ch)
{
    const char *last = 0;
    char target = (char)ch;

    for (;;) {
        if (*text == target)
            last = text;
        if (*text == '\0')
            break;
        text++;
    }
    return (char *)last;
}

size_t strcspn(const char *text, const char *reject)
{
    size_t count = 0;

    while (text[count] != '\0') {
        if (strchr(reject, text[count]) != 0)
            break;
        count++;
    }
    return count;
}

char *strpbrk(const char *text, const char *accept)
{
    while (*text != '\0') {
        if (strchr(accept, *text) != 0)
            return (char *)text;
        text++;
    }
    return 0;
}

size_t strspn(const char *text, const char *accept)
{
    size_t count = 0;

    while (text[count] != '\0' && strchr(accept, text[count]) != 0)
        count++;
    return count;
}

char *strstr(const char *text, const char *needle)
{
    size_t nlen = strlen(needle);

    if (nlen == 0)
        return (char *)text;
    while (*text != '\0') {
        if (*text == *needle && strncmp(text, needle, nlen) == 0)
            return (char *)text;
        text++;
    }
    return 0;
}

char *strtok(char *text, const char *delim)
{
    static char *save;
    char *start;

    if (text != 0)
        save = text;
    if (save == 0)
        return 0;

    while (*save != '\0' && strchr(delim, *save) != 0)
        save++;
    if (*save == '\0') {
        save = 0;
        return 0;
    }

    start = save;
    while (*save != '\0' && strchr(delim, *save) == 0)
        save++;
    if (*save != '\0')
        *save++ = '\0';
    else
        save = 0;
    return start;
}

char *strerror(int errnum)
{
    switch (errnum) {
    case 0:
        return (char *)"no error";
    case EDOM:
        return (char *)"domain error";
    case EILSEQ:
        return (char *)"illegal byte sequence";
    case ERANGE:
        return (char *)"result out of range";
    case EINVAL:
        return (char *)"invalid argument";
    case ENOMEM:
        return (char *)"out of memory";
    case EAGAIN:
        return (char *)"try again";
    case ETIMEDOUT:
        return (char *)"timed out";
    case ECONNREFUSED:
        return (char *)"connection refused";
    case ENOTCONN:
        return (char *)"not connected";
    case EIO:
        return (char *)"I/O error";
    case EPERM:
        return (char *)"operation not permitted";
    case ENOENT:
        return (char *)"no such file or directory";
    case ESRCH:
        return (char *)"no such process";
    case EINTR:
        return (char *)"interrupted system call";
    case EEXIST:
        return (char *)"file exists";
    case ENODEV:
        return (char *)"no such device";
    case ENOTDIR:
        return (char *)"not a directory";
    case EISDIR:
        return (char *)"is a directory";
    case EBADF:
        return (char *)"bad file descriptor";
    case ECHILD:
        return (char *)"no child processes";
    case ENOSPC:
        return (char *)"no space left on device";
    case ESPIPE:
        return (char *)"illegal seek";
    case EROFS:
        return (char *)"read-only file system";
    case EPIPE:
        return (char *)"broken pipe";
    case ENAMETOOLONG:
        return (char *)"file name too long";
    case ENOSYS:
        return (char *)"function not implemented";
    case EOVERFLOW:
        return (char *)"value too large";
    case ENOBUFS:
        return (char *)"no buffer space available";
    case EADDRINUSE:
        return (char *)"address in use";
    case EADDRNOTAVAIL:
        return (char *)"address not available";
    case ECONNRESET:
        return (char *)"connection reset";
    case EHOSTUNREACH:
        return (char *)"host unreachable";
    case ENETUNREACH:
        return (char *)"network unreachable";
    case EACCES:
        return (char *)"permission denied";
    case EFAULT:
        return (char *)"bad address";
    case EBUSY:
        return (char *)"resource busy";
    case ENOTEMPTY:
        return (char *)"directory not empty";
    case EXDEV:
        return (char *)"cross-device link";
    case EMLINK:
        return (char *)"too many links";
    case ENFILE:
        return (char *)"file table overflow";
    case EMFILE:
        return (char *)"too many open files";
    case ENOTTY:
        return (char *)"not a terminal";
    case ENXIO:
        return (char *)"no such device or address";
    case E2BIG:
        return (char *)"argument list too long";
    case ENOEXEC:
        return (char *)"exec format error";
    case ENOTSUP:
        return (char *)"operation not supported";
    case EDEADLK:
        return (char *)"resource deadlock avoided";
    case ENOLCK:
        return (char *)"no locks available";
    case EDESTADDRREQ:
        return (char *)"destination address required";
    case EMSGSIZE:
        return (char *)"message too long";
    case EPROTONOSUPPORT:
        return (char *)"protocol not supported";
    case EPROTOTYPE:
        return (char *)"protocol wrong type";
    case ENOPROTOOPT:
        return (char *)"protocol option unavailable";
    case EAFNOSUPPORT:
        return (char *)"address family not supported";
    case ENOTSOCK:
        return (char *)"not a socket";
    default:
        return (char *)"unknown error";
    }
}

char *setlocale(int category, const char *locale)
{
    (void)category;
    if (locale == 0)
        return (char *)"C";
    if (locale[0] == '\0' || strcmp(locale, "C") == 0 ||
        strcmp(locale, "POSIX") == 0)
        return (char *)"C";
    return 0;
}

struct lconv *localeconv(void)
{
    static struct lconv c_locale = {
        (char *)".", (char *)"", (char *)"",
        (char *)"", (char *)"", (char *)"",
        (char *)"", (char *)"", (char *)"",
        (char *)"", 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0
    };

    return &c_locale;
}

static int libc_space(int ch)
{
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' ||
           ch == '\f' || ch == '\v';
}

static int libc_digit(int ch, int base)
{
    int value;

    if (ch >= '0' && ch <= '9')
        value = ch - '0';
    else if (ch >= 'a' && ch <= 'z')
        value = ch - 'a' + 10;
    else if (ch >= 'A' && ch <= 'Z')
        value = ch - 'A' + 10;
    else
        return -1;
    return value < base ? value : -1;
}

static unsigned long parse_magnitude(const char *text, char **end, int base,
                                     int *negative, int *overflow)
{
    const char *p = text;
    const char *first;
    unsigned long value = 0;
    int any = 0;
    int neg = 0;

    while (libc_space((unsigned char)*p))
        p++;
    if (*p == '+' || *p == '-') {
        neg = (*p == '-');
        p++;
    }

    if (base == 0) {
        if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
            base = 16;
            p += 2;
        } else if (p[0] == '0') {
            base = 8;
        } else {
            base = 10;
        }
    } else if (base == 16 && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        p += 2;
    }

    first = p;
    if (base >= 2 && base <= 36) {
        for (;;) {
            int digit = libc_digit((unsigned char)*p, base);

            if (digit < 0)
                break;
            any = 1;
            if (value > (ULONG_MAX - (unsigned long)digit) / (unsigned long)base) {
                *overflow = 1;
                value = ULONG_MAX;
            } else if (!*overflow) {
                value = value * (unsigned long)base + (unsigned long)digit;
            }
            p++;
        }
    }

    if (end != 0)
        *end = (char *)(any ? p : text);
    *negative = neg;
    (void)first;
    return value;
}

/*
 * 64 位整数只做移位、比较和 32 位分片运算，不生成 __udivdi3/__divdi3。
 * 这样同一份代码在 RV32 和 host 上都能链接。
 */
static int u64_mul_add_small(unsigned int hi, unsigned int lo,
                             unsigned int base, unsigned int digit,
                             unsigned int *out_hi, unsigned int *out_lo)
{
    unsigned int p0 = (lo & 0xffffu) * base;
    unsigned int p1 = (lo >> 16) * base;
    unsigned int low = (p0 & 0xffffu) + digit;
    unsigned int carry = low >> 16;
    unsigned int mid = (p0 >> 16) + (p1 & 0xffffu) + carry;
    unsigned int new_lo = (low & 0xffffu) | ((mid & 0xffffu) << 16);
    unsigned int lo_carry = (p1 >> 16) + (mid >> 16);
    unsigned int h0 = (hi & 0xffffu) * base;
    unsigned int h1 = (hi >> 16) * base;
    unsigned int hmid = (h0 >> 16) + (h1 & 0xffffu);
    unsigned int hlo = (h0 & 0xffffu) | ((hmid & 0xffffu) << 16);
    unsigned int hhi = (h1 >> 16) + (hmid >> 16);

    if (hhi != 0u || hlo > 0xffffffffu - lo_carry)
        return 1;
    *out_hi = hlo + lo_carry;
    *out_lo = new_lo;
    return 0;
}

static unsigned int u64_divmod_u32(unsigned int hi, unsigned int lo,
                                   unsigned int base,
                                   unsigned int *quot_hi,
                                   unsigned int *quot_lo)
{
    unsigned int qh = 0;
    unsigned int ql = 0;
    unsigned int rem = 0;
    int bit;

    for (bit = 63; bit >= 0; bit--) {
        unsigned int take = bit >= 32
                                ? (hi >> (unsigned int)(bit - 32)) & 1u
                                : (lo >> (unsigned int)bit) & 1u;

        rem = (rem << 1) | take;
        if (rem >= base) {
            rem -= base;
            if (bit >= 32)
                qh |= 1u << (unsigned int)(bit - 32);
            else
                ql |= 1u << (unsigned int)bit;
        }
    }
    *quot_hi = qh;
    *quot_lo = ql;
    return rem;
}

static unsigned long long parse_u64(const char *text, char **end, int base,
                                    int *negative, int *overflow)
{
    const char *p = text;
    unsigned int hi = 0;
    unsigned int lo = 0;
    int any = 0;
    int neg = 0;

    while (libc_space((unsigned char)*p))
        p++;
    if (*p == '+' || *p == '-') {
        neg = (*p == '-');
        p++;
    }

    if (base == 0) {
        if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
            base = 16;
            p += 2;
        } else if (p[0] == '0') {
            base = 8;
        } else {
            base = 10;
        }
    } else if (base == 16 && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        p += 2;
    }

    for (;;) {
        int digit = libc_digit((unsigned char)*p, base);

        if (digit < 0)
            break;
        any = 1;
        if (!*overflow) {
            if (u64_mul_add_small(hi, lo, (unsigned int)base,
                                  (unsigned int)digit, &hi, &lo)) {
                *overflow = 1;
                hi = 0xffffffffu;
                lo = 0xffffffffu;
            }
        }
        p++;
    }

    if (end != 0)
        *end = (char *)(any ? p : text);
    *negative = neg;
    return ((unsigned long long)hi << 32) | lo;
}

unsigned long long strtoull(const char *text, char **end, int base)
{
    int negative = 0;
    int overflow = 0;
    unsigned long long value;

    if (end != 0)
        *end = (char *)text;
    if (text == 0 || base == 1 || base < 0 || base > 36) {
        errno = EINVAL;
        return 0;
    }

    value = parse_u64(text, end, base, &negative, &overflow);
    if (overflow) {
        errno = ERANGE;
        return ~0ull;
    }
    if (negative)
        value = ~value + 1ull;
    return value;
}

long long strtoll(const char *text, char **end, int base)
{
    int negative = 0;
    int overflow = 0;
    unsigned long long value;
    unsigned int hi;
    unsigned int lo;

    if (end != 0)
        *end = (char *)text;
    if (text == 0 || base == 1 || base < 0 || base > 36) {
        errno = EINVAL;
        return 0;
    }

    value = parse_u64(text, end, base, &negative, &overflow);
    hi = (unsigned int)(value >> 32);
    lo = (unsigned int)value;
    if (overflow) {
        errno = ERANGE;
        return negative ? (-0x7fffffffffffffffLL - 1) : 0x7fffffffffffffffLL;
    }
    if (!negative) {
        if (hi > 0x7fffffffu || (hi == 0x7fffffffu && lo > 0xffffffffu)) {
            errno = ERANGE;
            return 0x7fffffffffffffffLL;
        }
        return (long long)value;
    }
    if (hi > 0x80000000u || (hi == 0x80000000u && lo > 0)) {
        errno = ERANGE;
        return -0x7fffffffffffffffLL - 1;
    }
    if (hi == 0x80000000u && lo == 0u)
        return -0x7fffffffffffffffLL - 1;
    return -(long long)value;
}

unsigned long strtoul(const char *text, char **end, int base)
{
    int negative = 0;
    int overflow = 0;
    unsigned long value;

    if (end != 0)
        *end = (char *)text;
    if (text == 0 || base == 1 || base < 0 || base > 36) {
        errno = EINVAL;
        return 0;
    }

    value = parse_magnitude(text, end, base, &negative, &overflow);
    if (overflow)
        errno = ERANGE;
    if (negative)
        value = 0ul - value;
    return value;
}

long strtol(const char *text, char **end, int base)
{
    int negative = 0;
    int overflow = 0;
    unsigned long value;

    if (end != 0)
        *end = (char *)text;
    if (text == 0 || base == 1 || base < 0 || base > 36) {
        errno = EINVAL;
        return 0;
    }

    value = parse_magnitude(text, end, base, &negative, &overflow);
    if (overflow)
        errno = ERANGE;
    if (negative) {
        if (overflow || value > (unsigned long)LONG_MAX + 1ul)
            return LONG_MIN;
        if (value == (unsigned long)LONG_MAX + 1ul)
            return LONG_MIN;
        return -(long)value;
    }
    if (overflow || value > (unsigned long)LONG_MAX)
        return LONG_MAX;
    return (long)value;
}

int atoi(const char *text)
{
    return (int)strtol(text, 0, 10);
}

long atol(const char *text)
{
    return strtol(text, 0, 10);
}

long long atoll(const char *text)
{
    return strtoll(text, 0, 10);
}

int abs(int value)
{
    return value < 0 ? -value : value;
}

long labs(long value)
{
    return value < 0 ? -value : value;
}

long long llabs(long long value)
{
    return value < 0 ? -value : value;
}

#define LIBC_HEAP_SIZE (128u * 1024u)
#define LIBC_PREFIX_SIZE 16u
#define LIBC_BLOCK_MAGIC 0x4c494243u
#define LIBC_PREFIX_MAGIC 0x5041594cu

struct block {
    size_t size;
    struct block *prev;
    struct block *next;
    struct block *free_next;
    struct block *free_prev;
    unsigned int is_free;
    unsigned int magic;
} __attribute__((aligned(16)));

struct mem_prefix {
    struct block *block;
    unsigned int magic;
    unsigned int pad;
};

static unsigned char libc_heap[LIBC_HEAP_SIZE] __attribute__((aligned(16)));
static struct block *libc_free_head;
static int libc_heap_ready;

static size_t align_up(size_t value, size_t alignment)
{
    return (value + alignment - 1u) & ~(alignment - 1u);
}

static void heap_init(void)
{
    struct block *first = (struct block *)libc_heap;

    first->size = LIBC_HEAP_SIZE;
    first->prev = 0;
    first->next = 0;
    first->free_next = 0;
    first->free_prev = 0;
    first->is_free = 1;
    first->magic = LIBC_BLOCK_MAGIC;
    libc_free_head = first;
    libc_heap_ready = 1;
}

static void insert_free(struct block *block)
{
    block->free_prev = 0;
    block->free_next = libc_free_head;
    if (libc_free_head != 0)
        libc_free_head->free_prev = block;
    libc_free_head = block;
    block->is_free = 1;
}

static void remove_free(struct block *block)
{
    if (block->free_prev != 0)
        block->free_prev->free_next = block->free_next;
    else
        libc_free_head = block->free_next;
    if (block->free_next != 0)
        block->free_next->free_prev = block->free_prev;
    block->free_prev = 0;
    block->free_next = 0;
}

static void split_block(struct block *block, size_t need)
{
    struct block *rest = (struct block *)((char *)block + need);

    rest->size = block->size - need;
    rest->prev = block;
    rest->next = block->next;
    rest->free_next = 0;
    rest->free_prev = 0;
    rest->is_free = 1;
    rest->magic = LIBC_BLOCK_MAGIC;
    if (rest->next != 0)
        rest->next->prev = rest;
    block->next = rest;
    block->size = need;
    insert_free(rest);
}

void *malloc(size_t size)
{
    struct block *block;
    size_t need;

    if (!libc_heap_ready)
        heap_init();
    if (size == 0)
        size = 1;
    if (size > (size_t)-1 - sizeof(struct block) - LIBC_PREFIX_SIZE)
        return 0;
    need = align_up(sizeof(struct block) + LIBC_PREFIX_SIZE + size, 16u);

    for (block = libc_free_head; block != 0; block = block->free_next) {
        if (block->size >= need) {
            if (block->size - need >=
                sizeof(struct block) + LIBC_PREFIX_SIZE + 16u)
                split_block(block, need);
            remove_free(block);
            block->is_free = 0;
            {
                struct mem_prefix *prefix =
                    (struct mem_prefix *)((char *)(block + 1));
                prefix->block = block;
                prefix->magic = LIBC_PREFIX_MAGIC;
                prefix->pad = 0;
                return (char *)(block + 1) + LIBC_PREFIX_SIZE;
            }
        }
    }
    return 0;
}

void free(void *ptr)
{
    struct mem_prefix *prefix;
    struct block *block;

    if (ptr == 0)
        return;
    prefix = (struct mem_prefix *)((char *)ptr - LIBC_PREFIX_SIZE);
    if (prefix->magic != LIBC_PREFIX_MAGIC)
        return;
    block = prefix->block;
    if (block == 0 || block->magic != LIBC_BLOCK_MAGIC || block->is_free)
        return;

    prefix->magic = 0;
    block->is_free = 1;

    if (block->prev != 0 && block->prev->is_free) {
        struct block *prev = block->prev;

        remove_free(prev);
        prev->size += block->size;
        prev->next = block->next;
        if (prev->next != 0)
            prev->next->prev = prev;
        block = prev;
    }
    if (block->next != 0 && block->next->is_free) {
        struct block *next = block->next;

        remove_free(next);
        block->size += next->size;
        block->next = next->next;
        if (block->next != 0)
            block->next->prev = block;
    }
    insert_free(block);
}

void *calloc(size_t count, size_t size)
{
    size_t total;
    void *ptr;

    if (count != 0 && size > (size_t)-1 / count) {
        errno = ENOMEM;
        return 0;
    }
    total = count * size;
    ptr = malloc(total);
    if (ptr != 0)
        memset(ptr, 0, total);
    return ptr;
}

void *realloc(void *ptr, size_t size)
{
    struct mem_prefix *prefix;
    struct block *block;
    size_t available;
    void *next;

    if (ptr == 0)
        return malloc(size);
    if (size == 0) {
        free(ptr);
        return 0;
    }
    prefix = (struct mem_prefix *)((char *)ptr - LIBC_PREFIX_SIZE);
    if (prefix->magic != LIBC_PREFIX_MAGIC)
        return 0;
    block = prefix->block;
    available = (size_t)(((char *)block + block->size) - (char *)ptr);
    if (size <= available)
        return ptr;

    next = malloc(size);
    if (next == 0)
        return 0;
    memcpy(next, ptr, available);
    free(ptr);
    return next;
}

void *aligned_alloc(size_t alignment, size_t size)
{
    struct block *block;
    struct mem_prefix *prefix;
    char *user;
    size_t need;

    if (alignment < LIBC_PREFIX_SIZE)
        alignment = LIBC_PREFIX_SIZE;
    if ((alignment & (alignment - 1u)) != 0) {
        errno = EINVAL;
        return 0;
    }
    if (!libc_heap_ready)
        heap_init();
    if (size == 0)
        size = 1;
    if (alignment > LIBC_HEAP_SIZE ||
        size > (size_t)-1 - sizeof(struct block) - LIBC_PREFIX_SIZE - alignment)
        return 0;
    need = align_up(sizeof(struct block) + LIBC_PREFIX_SIZE + size +
                        alignment - 1u,
                    16u);

    for (block = libc_free_head; block != 0; block = block->free_next) {
        if (block->size >= need) {
            if (block->size - need >=
                sizeof(struct block) + LIBC_PREFIX_SIZE + 16u)
                split_block(block, need);
            remove_free(block);
            block->is_free = 0;
            user = (char *)(block + 1) + LIBC_PREFIX_SIZE;
            user = (char *)(((size_t)user + alignment - 1u) &
                            ~(alignment - 1u));
            prefix = (struct mem_prefix *)(user - LIBC_PREFIX_SIZE);
            prefix->block = block;
            prefix->magic = LIBC_PREFIX_MAGIC;
            prefix->pad = 0;
            return user;
        }
    }
    return 0;
}

static void swap_bytes(char *lhs, char *rhs, size_t size)
{
    size_t i;

    for (i = 0; i < size; i++) {
        char tmp = lhs[i];
        lhs[i] = rhs[i];
        rhs[i] = tmp;
    }
}

static void qsort_range(char *base, size_t count, size_t size,
                        int (*compare)(const void *, const void *))
{
    while (count > 16u) {
        char *mid = base + (count / 2u) * size;
        char *last = base + (count - 1u) * size;
        size_t store = 0;
        size_t i;

        if (compare(base, mid) > 0)
            swap_bytes(base, mid, size);
        if (compare(base, last) > 0)
            swap_bytes(base, last, size);
        if (compare(mid, last) > 0)
            swap_bytes(mid, last, size);
        swap_bytes(mid, last, size);

        for (i = 0; i < count - 1u; i++) {
            if (compare(base + i * size, last) <= 0) {
                swap_bytes(base + store * size, base + i * size, size);
                store++;
            }
        }
        swap_bytes(base + store * size, last, size);

        if (store < count - store - 1u) {
            qsort_range(base, store, size, compare);
            base += (store + 1u) * size;
            count -= store + 1u;
        } else {
            qsort_range(base + (store + 1u) * size, count - store - 1u,
                        size, compare);
            count = store;
        }
    }

    for (size_t i = 1; i < count; i++) {
        size_t j = i;

        while (j > 0 &&
               compare(base + (j - 1u) * size, base + j * size) > 0) {
            swap_bytes(base + (j - 1u) * size, base + j * size, size);
            j--;
        }
    }
}

void qsort(void *base, size_t count, size_t size,
           int (*compare)(const void *, const void *))
{
    if (base == 0 || compare == 0 || size == 0 || count < 2u)
        return;
    qsort_range((char *)base, count, size, compare);
}

void *bsearch(const void *key, const void *base, size_t count, size_t size,
              int (*compare)(const void *, const void *))
{
    const char *bytes = (const char *)base;
    size_t low = 0;
    size_t high = count;

    while (low < high) {
        size_t mid = low + (high - low) / 2u;
        int order = compare(key, bytes + mid * size);

        if (order < 0)
            high = mid;
        else if (order > 0)
            low = mid + 1u;
        else
            return (void *)(bytes + mid * size);
    }
    return 0;
}

static unsigned int libc_rand_state = 1u;

void srand(unsigned int seed)
{
    libc_rand_state = seed;
}

int rand(void)
{
    libc_rand_state = libc_rand_state * 1103515245u + 12345u;
    return (int)((libc_rand_state >> 1) & 0x7fffffffu);
}

div_t div(int numerator, int denominator)
{
    div_t result;

    result.quot = numerator / denominator;
    result.rem = numerator % denominator;
    return result;
}

ldiv_t ldiv(long numerator, long denominator)
{
    ldiv_t result;

    result.quot = numerator / denominator;
    result.rem = numerator % denominator;
    return result;
}

struct u64_pair {
    unsigned int hi;
    unsigned int lo;
};

static int u64_compare(struct u64_pair lhs, struct u64_pair rhs)
{
    if (lhs.hi != rhs.hi)
        return lhs.hi > rhs.hi ? 1 : -1;
    if (lhs.lo != rhs.lo)
        return lhs.lo > rhs.lo ? 1 : -1;
    return 0;
}

static void u64_divmod64(struct u64_pair numerator, struct u64_pair denominator,
                         struct u64_pair *quotient, struct u64_pair *remainder)
{
    struct u64_pair quotient_value = { 0, 0 };
    struct u64_pair remainder_value = { 0, 0 };
    unsigned int top = 0;
    int bit;

    for (bit = 63; bit >= 0; bit--) {
        unsigned int take = bit >= 32
                                ? (numerator.hi >> (unsigned int)(bit - 32)) & 1u
                                : (numerator.lo >> (unsigned int)bit) & 1u;

        top = (remainder_value.hi >> 31) & 1u;
        remainder_value.hi = (remainder_value.hi << 1) |
                             (remainder_value.lo >> 31);
        remainder_value.lo = (remainder_value.lo << 1) | take;

        if (top != 0 ||
            u64_compare(remainder_value, denominator) >= 0) {
            unsigned int borrow = remainder_value.lo < denominator.lo;
            unsigned int old_hi = remainder_value.hi;

            remainder_value.lo -= denominator.lo;
            remainder_value.hi = old_hi - denominator.hi;
            if (old_hi < denominator.hi)
                borrow = 1;
            remainder_value.hi -= borrow;
            top = 0;
            if (bit >= 32)
                quotient_value.hi |= 1u << (unsigned int)(bit - 32);
            else
                quotient_value.lo |= 1u << (unsigned int)bit;
        }
    }
    *quotient = quotient_value;
    *remainder = remainder_value;
}

lldiv_t lldiv(long long numerator, long long denominator)
{
    lldiv_t result;
    struct u64_pair num;
    struct u64_pair den;
    struct u64_pair quotient;
    struct u64_pair remainder;
    int num_negative = numerator < 0;
    int den_negative = denominator < 0;
    unsigned long long num_mag;
    unsigned long long den_mag;

    num_mag = num_negative
                  ? (unsigned long long)(-(numerator + 1)) + 1ull
                  : (unsigned long long)numerator;
    den_mag = den_negative
                  ? (unsigned long long)(-(denominator + 1)) + 1ull
                  : (unsigned long long)denominator;
    num.hi = (unsigned int)(num_mag >> 32);
    num.lo = (unsigned int)num_mag;
    den.hi = (unsigned int)(den_mag >> 32);
    den.lo = (unsigned int)den_mag;
    u64_divmod64(num, den, &quotient, &remainder);

    result.quot = (long long)(((unsigned long long)quotient.hi << 32) |
                              quotient.lo);
    result.rem = (long long)(((unsigned long long)remainder.hi << 32) |
                             remainder.lo);
    if (num_negative != den_negative)
        result.quot = -result.quot;
    if (num_negative)
        result.rem = -result.rem;
    return result;
}

intmax_t imaxabs(intmax_t value)
{
    return value < 0 ? -value : value;
}

imaxdiv_t imaxdiv(intmax_t numerator, intmax_t denominator)
{
    lldiv_t value = lldiv((long long)numerator, (long long)denominator);
    imaxdiv_t result;

    result.quot = (intmax_t)value.quot;
    result.rem = (intmax_t)value.rem;
    return result;
}

intmax_t strtoimax(const char *text, char **end, int base)
{
    return (intmax_t)strtoll(text, end, base);
}

uintmax_t strtoumax(const char *text, char **end, int base)
{
    return (uintmax_t)strtoull(text, end, base);
}

#define LIBC_ATEXIT_MAX 32u
static void (*libc_atexit_handlers[LIBC_ATEXIT_MAX])(void);
static size_t libc_atexit_count;

int atexit(void (*function)(void))
{
    if (function == 0 || libc_atexit_count >= LIBC_ATEXIT_MAX)
        return -1;
    libc_atexit_handlers[libc_atexit_count++] = function;
    return 0;
}

__attribute__((weak)) void libc_exit(int status)
{
    (void)status;
    for (;;)
        ;
}

void exit(int status)
{
    while (libc_atexit_count != 0) {
        void (*function)(void) = libc_atexit_handlers[--libc_atexit_count];

        function();
    }
    libc_exit(status);
}

void _Exit(int status)
{
    libc_exit(status);
}

void abort(void)
{
    exit(EXIT_FAILURE);
}

int mblen(const char *text, size_t len)
{
    if (text == 0)
        return 0;
    if (len == 0)
        return -1;
    return *text == '\0' ? 0 : 1;
}

int mbtowc(wchar_t *out, const char *text, size_t len)
{
    if (text == 0)
        return 0;
    if (len == 0)
        return -1;
    if (*text == '\0') {
        if (out != 0)
            *out = 0;
        return 0;
    }
    if (out != 0)
        *out = (wchar_t)(unsigned char)*text;
    return 1;
}

int wctomb(char *out, wchar_t value)
{
    if (out == 0)
        return 0;
    if (value < 0 || value > 255)
        return -1;
    *out = (char)value;
    return 1;
}

size_t mbstowcs(wchar_t *out, const char *text, size_t len)
{
    size_t count = 0;

    while (text[count] != '\0') {
        if (out != 0 && count < len)
            out[count] = (wchar_t)(unsigned char)text[count];
        count++;
    }
    if (out != 0 && count < len)
        out[count] = 0;
    return count;
}

size_t wcstombs(char *out, const wchar_t *text, size_t len)
{
    size_t count = 0;

    while (text[count] != 0) {
        if (text[count] < 0 || text[count] > 255)
            return (size_t)-1;
        if (out != 0 && count < len)
            out[count] = (char)text[count];
        count++;
    }
    if (out != 0 && count < len)
        out[count] = '\0';
    return count;
}

int isspace(int ch)
{
    return libc_space(ch);
}

int isblank(int ch)
{
    return ch == ' ' || ch == '\t';
}

int iscntrl(int ch)
{
    return (ch >= 0 && ch < 0x20) || ch == 0x7f;
}

int isdigit(int ch)
{
    return ch >= '0' && ch <= '9';
}

int isgraph(int ch)
{
    return ch > 0x20 && ch < 0x7f;
}

int islower(int ch)
{
    return ch >= 'a' && ch <= 'z';
}

int isprint(int ch)
{
    return ch >= 0x20 && ch < 0x7f;
}

int ispunct(int ch)
{
    return isgraph(ch) && !isalnum(ch);
}

int isupper(int ch)
{
    return ch >= 'A' && ch <= 'Z';
}

int isxdigit(int ch)
{
    return isdigit(ch) || (ch >= 'a' && ch <= 'f') ||
           (ch >= 'A' && ch <= 'F');
}

int isalpha(int ch)
{
    return islower(ch) || isupper(ch);
}

int isalnum(int ch)
{
    return isalpha(ch) || isdigit(ch);
}

int tolower(int ch)
{
    return (ch >= 'A' && ch <= 'Z') ? ch + ('a' - 'A') : ch;
}

int toupper(int ch)
{
    return (ch >= 'a' && ch <= 'z') ? ch - ('a' - 'A') : ch;
}

struct libc_out {
    char *buf;
    size_t cap;
    size_t len;
    void (*put)(void *ctx, char ch);
    void *ctx;
    int error;
};

static void out_char(struct libc_out *out, char ch)
{
    if (out->put != 0)
        out->put(out->ctx, ch);
    else if (out->cap != 0 && out->buf != 0 && out->len + 1u < out->cap)
        out->buf[out->len] = ch;
    out->len++;
}

static void out_repeat(struct libc_out *out, char ch, int count)
{
    while (count-- > 0)
        out_char(out, ch);
}

static void emit_number(struct libc_out *out, const char *digits, int nd,
                        unsigned base, int upper, int width, int zero,
                        int left, int alt, int precision, int negative,
                        int plus, int space)
{
    char head[4];
    int nh = 0;
    int zeros = 0;
    int pad;
    size_t total;

    if (precision == 0 && nd == 1 && digits[0] == '0')
        nd = 0;
    if (negative)
        head[nh++] = '-';
    else if (plus)
        head[nh++] = '+';
    else if (space)
        head[nh++] = ' ';

    if (alt && base == 16 && !(nd == 1 && digits[0] == '0')) {
        head[nh++] = '0';
        head[nh++] = upper ? 'X' : 'x';
    } else if (alt && base == 8 && (nd == 0 || digits[0] != '0')) {
        head[nh++] = '0';
    }

    if (precision > nd)
        zeros = precision - nd;
    total = (size_t)nh + (size_t)zeros + (size_t)nd;
    pad = width > (int)total ? width - (int)total : 0;
    if (zero && !left && precision < 0) {
        zeros += pad;
        pad = 0;
        total = (size_t)nh + (size_t)zeros + (size_t)nd;
    }

    if (!left)
        out_repeat(out, ' ', pad);
    for (int i = 0; i < nh; i++)
        out_char(out, head[i]);
    out_repeat(out, '0', zeros);
    for (int i = 0; i < nd; i++)
        out_char(out, digits[i]);
    if (left)
        out_repeat(out, ' ', pad);
}

static void out_u64(struct libc_out *out, unsigned int hi, unsigned int lo,
                    unsigned base, int upper, int width, int zero, int left,
                    int alt, int precision, int negative, int plus, int space)
{
    char reverse[32];
    char digits[32];
    int nr = 0;
    int nd;

    if (hi == 0 && lo == 0) {
        reverse[nr++] = '0';
    } else {
        while (hi != 0 || lo != 0) {
            unsigned int rem = u64_divmod_u32(hi, lo, base, &hi, &lo);
            reverse[nr++] = (char)(rem < 10 ? '0' + rem
                                           : (upper ? 'A' : 'a') + rem - 10);
        }
    }
    for (nd = 0; nd < nr; nd++)
        digits[nd] = reverse[nr - 1 - nd];
    emit_number(out, digits, nd, base, upper, width, zero, left, alt,
                precision, negative, plus, space);
}

static int libc_vformat(struct libc_out *out, const char *fmt, va_list args)
{
    while (*fmt != '\0') {
        int left = 0;
        int zero = 0;
        int plus = 0;
        int space = 0;
        int alt = 0;
        int width = 0;
        int precision = -1;
        int length = 0;
        char spec;

        if (*fmt != '%') {
            out_char(out, *fmt++);
            continue;
        }
        fmt++;

        for (;;) {
            if (*fmt == '-')
                left = 1;
            else if (*fmt == '0')
                zero = 1;
            else if (*fmt == '+')
                plus = 1;
            else if (*fmt == ' ')
                space = 1;
            else if (*fmt == '#')
                alt = 1;
            else
                break;
            fmt++;
        }

        if (*fmt == '*') {
            width = va_arg(args, int);
            if (width < 0) {
                left = 1;
                width = -width;
            }
            fmt++;
        } else {
            while (*fmt >= '0' && *fmt <= '9') {
                width = width * 10 + (*fmt - '0');
                fmt++;
            }
        }
        if (width > 1024)
            width = 1024;

        if (*fmt == '.') {
            fmt++;
            if (*fmt == '*') {
                precision = va_arg(args, int);
                if (precision < 0)
                    precision = -1;
                fmt++;
            } else {
                precision = 0;
                while (*fmt >= '0' && *fmt <= '9') {
                    precision = precision * 10 + (*fmt - '0');
                    fmt++;
                }
            }
            if (precision > 1024)
                precision = 1024;
        }

        if (*fmt == 'h') {
            fmt++;
            if (*fmt == 'h') {
                length = 1;
                fmt++;
            } else {
                length = 2;
            }
        } else if (*fmt == 'l') {
            fmt++;
            if (*fmt == 'l') {
                length = 4;
                fmt++;
            } else {
                length = 3;
            }
        } else if (*fmt == 'j') {
            length = 5;
            fmt++;
        } else if (*fmt == 'z') {
            length = 6;
            fmt++;
        } else if (*fmt == 't') {
            length = 7;
            fmt++;
        } else if (*fmt == 'L') {
            length = 8;
            fmt++;
        }

        spec = *fmt;
        if (*fmt != '\0')
            fmt++;

        if (spec == '%') {
            out_char(out, '%');
        } else if (spec == 'c') {
            char ch = (char)va_arg(args, int);
            int pad = width > 1 ? width - 1 : 0;

            if (!left)
                out_repeat(out, ' ', pad);
            out_char(out, ch);
            if (left)
                out_repeat(out, ' ', pad);
        } else if (spec == 's') {
            const char *text = va_arg(args, const char *);
            size_t len;

            if (text == 0)
                text = "(null)";
            len = strlen(text);
            if (precision >= 0 && (size_t)precision < len)
                len = (size_t)precision;
            {
                int pad = width > (int)len ? width - (int)len : 0;

                if (!left)
                    out_repeat(out, ' ', pad);
                for (size_t i = 0; i < len; i++)
                    out_char(out, text[i]);
                if (left)
                    out_repeat(out, ' ', pad);
            }
        } else if (spec == 'd' || spec == 'i') {
            long long value;
            int negative;
            unsigned long long magnitude;

            if (length == 1)
                value = (signed char)va_arg(args, int);
            else if (length == 2)
                value = (short)va_arg(args, int);
            else if (length == 3)
                value = va_arg(args, long);
            else if (length == 4)
                value = va_arg(args, long long);
            else if (length == 5)
                value = va_arg(args, intmax_t);
            else if (length == 6)
                value = va_arg(args, long);
            else if (length == 7)
                value = va_arg(args, ptrdiff_t);
            else
                value = va_arg(args, int);

            negative = value < 0;
            magnitude = negative
                            ? (unsigned long long)(-(value + 1)) + 1ull
                            : (unsigned long long)value;
            out_u64(out, (unsigned int)(magnitude >> 32),
                    (unsigned int)magnitude, 10, 0, width, zero, left, 0,
                    precision, negative, plus, space);
        } else if (spec == 'u' || spec == 'o' || spec == 'x' || spec == 'X') {
            unsigned long long value;

            if (length == 1)
                value = (unsigned char)va_arg(args, unsigned int);
            else if (length == 2)
                value = (unsigned short)va_arg(args, unsigned int);
            else if (length == 3)
                value = va_arg(args, unsigned long);
            else if (length == 4)
                value = va_arg(args, unsigned long long);
            else if (length == 5)
                value = va_arg(args, uintmax_t);
            else if (length == 6)
                value = va_arg(args, size_t);
            else if (length == 7)
                value = (size_t)va_arg(args, ptrdiff_t);
            else
                value = va_arg(args, unsigned int);

            out_u64(out, (unsigned int)(value >> 32), (unsigned int)value,
                    spec == 'u' ? 10u : (spec == 'o' ? 8u : 16u),
                    spec == 'X', width, zero, left, alt, precision, 0, 0, 0);
        } else if (spec == 'p') {
            void *ptr = va_arg(args, void *);
            unsigned long long value = (unsigned long long)(size_t)ptr;

            out_u64(out, (unsigned int)(value >> 32), (unsigned int)value,
                    16, 0, width, zero, left, value != 0, precision, 0, 0, 0);
        } else if (spec == 'n') {
            if (length == 1)
                *va_arg(args, signed char *) = (signed char)out->len;
            else if (length == 2)
                *va_arg(args, short *) = (short)out->len;
            else if (length == 3)
                *va_arg(args, long *) = (long)out->len;
            else if (length == 4)
                *va_arg(args, long long *) = (long long)out->len;
            else if (length == 5)
                *va_arg(args, intmax_t *) = (intmax_t)out->len;
            else if (length == 6)
                *va_arg(args, long *) = (long)out->len;
            else if (length == 7)
                *va_arg(args, ptrdiff_t *) = (ptrdiff_t)out->len;
            else
                *va_arg(args, int *) = (int)out->len;
        } else if (spec == 'f' || spec == 'F' || spec == 'e' ||
                   spec == 'E' || spec == 'g' || spec == 'G' ||
                   spec == 'a' || spec == 'A') {
            out->error = 1;
        } else if (spec != '\0') {
            out_char(out, '%');
            out_char(out, spec);
        } else {
            out_char(out, '%');
        }
    }
    return out->error ? -1 : (out->len > (size_t)INT_MAX ? INT_MAX
                                                         : (int)out->len);
}

int vsnprintf(char *buf, size_t cap, const char *fmt, va_list args)
{
    struct libc_out out;

    out.buf = buf;
    out.cap = cap;
    out.len = 0;
    out.put = 0;
    out.ctx = 0;
    out.error = 0;

    {
        int result = libc_vformat(&out, fmt, args);

        if (cap != 0 && buf != 0) {
            size_t end = out.len < cap - 1u ? out.len : cap - 1u;

            buf[end] = '\0';
        }
        return result;
    }
}

int snprintf(char *buf, size_t cap, const char *fmt, ...)
{
    va_list args;
    int result;

    va_start(args, fmt);
    result = vsnprintf(buf, cap, fmt, args);
    va_end(args);
    return result;
}

int vsprintf(char *buf, const char *fmt, va_list args)
{
    return vsnprintf(buf, (size_t)-1, fmt, args);
}

int sprintf(char *buf, const char *fmt, ...)
{
    va_list args;
    int result;

    va_start(args, fmt);
    result = vsprintf(buf, fmt, args);
    va_end(args);
    return result;
}

__attribute__((weak)) void libc_console_write(const char *text, size_t len)
{
    (void)text;
    (void)len;
}

struct console_sink {
    char buf[128];
    size_t len;
};

static void console_flush(struct console_sink *sink)
{
    if (sink->len != 0) {
        libc_console_write(sink->buf, sink->len);
        sink->len = 0;
    }
}

static void console_put(void *ctx, char ch)
{
    struct console_sink *sink = (struct console_sink *)ctx;

    if (sink->len == sizeof(sink->buf))
        console_flush(sink);
    sink->buf[sink->len++] = ch;
}

int vprintf(const char *fmt, va_list args)
{
    struct console_sink sink;
    struct libc_out out;
    int result;

    sink.len = 0;
    out.buf = 0;
    out.cap = 0;
    out.len = 0;
    out.put = console_put;
    out.ctx = &sink;
    out.error = 0;
    result = libc_vformat(&out, fmt, args);
    console_flush(&sink);
    return result;
}

int printf(const char *fmt, ...)
{
    va_list args;
    int result;

    va_start(args, fmt);
    result = vprintf(fmt, args);
    va_end(args);
    return result;
}

int putchar(int ch)
{
    char value = (char)ch;

    libc_console_write(&value, 1);
    return (unsigned char)value;
}

int puts(const char *text)
{
    size_t len = strlen(text);

    libc_console_write(text, len);
    libc_console_write("\n", 1);
    return (int)(len + 1u > (size_t)INT_MAX ? INT_MAX : len + 1u);
}

static void scan_skip_space(const char **text)
{
    while (libc_space((unsigned char)**text))
        (*text)++;
}

static int scan_set_contains(const unsigned char *set, int ch)
{
    return set[(unsigned char)ch] != 0;
}

int vsscanf(const char *input, const char *fmt, va_list args)
{
    const char *p = input;
    int assigned = 0;
    int input_failure = 0;

    while (*fmt != '\0') {
        if (libc_space((unsigned char)*fmt)) {
            while (libc_space((unsigned char)*fmt))
                fmt++;
            scan_skip_space(&p);
            continue;
        }
        if (*fmt != '%') {
            if (*p != *fmt)
                break;
            p++;
            fmt++;
            continue;
        }

        fmt++;
        {
            int suppress = 0;
            int width = -1;
            int length = 0;
            char spec;

            if (*fmt == '*') {
                suppress = 1;
                fmt++;
            }
            if (*fmt >= '0' && *fmt <= '9') {
                width = 0;
                while (*fmt >= '0' && *fmt <= '9') {
                    width = width * 10 + (*fmt - '0');
                    fmt++;
                }
            }
            if (*fmt == 'h') {
                fmt++;
                if (*fmt == 'h') {
                    length = 1;
                    fmt++;
                } else {
                    length = 2;
                }
            } else if (*fmt == 'l') {
                fmt++;
                if (*fmt == 'l') {
                    length = 4;
                    fmt++;
                } else {
                    length = 3;
                }
            } else if (*fmt == 'j') {
                length = 5;
                fmt++;
            } else if (*fmt == 'z') {
                length = 6;
                fmt++;
            } else if (*fmt == 't') {
                length = 7;
                fmt++;
            } else if (*fmt == 'L') {
                length = 8;
                fmt++;
            }
            spec = *fmt;
            if (*fmt != '\0')
                fmt++;

            if (spec == '%') {
                if (*p != '%')
                    break;
                p++;
                continue;
            }
            if (spec == 'n') {
                if (!suppress) {
                    int count = (int)(p - input);

                    if (length == 1)
                        *va_arg(args, signed char *) = (signed char)count;
                    else if (length == 2)
                        *va_arg(args, short *) = (short)count;
                    else if (length == 3)
                        *va_arg(args, long *) = (long)count;
                    else if (length == 4)
                        *va_arg(args, long long *) = (long long)count;
                    else if (length == 5)
                        *va_arg(args, intmax_t *) = (intmax_t)count;
                    else if (length == 6)
                        *va_arg(args, long *) = (long)count;
                    else if (length == 7)
                        *va_arg(args, ptrdiff_t *) = (ptrdiff_t)count;
                    else
                        *va_arg(args, int *) = count;
                }
                continue;
            }

            if (spec == 'c') {
                int take = width < 0 ? 1 : width;
                char *out = suppress ? 0 : va_arg(args, char *);

                if (*p == '\0') {
                    input_failure = 1;
                    break;
                }
                while (take-- > 0 && *p != '\0') {
                    if (out != 0)
                        *out++ = *p;
                    p++;
                }
                if (!suppress)
                    assigned++;
                continue;
            }

            if (spec == 's' || spec == '[') {
                unsigned char set[256];
                int negate = 0;
                int have_set = 0;
                int take;
                char *out;

                scan_skip_space(&p);
                if (spec == '[') {
                    if (*fmt == '^') {
                        negate = 1;
                        fmt++;
                    }
                    memset(set, negate ? 1 : 0, sizeof(set));
                    if (*fmt == ']') {
                        set[(unsigned char)']'] = negate ? 0 : 1;
                        fmt++;
                    }
                    while (*fmt != '\0' && *fmt != ']') {
                        set[(unsigned char)*fmt] = negate ? 0 : 1;
                        fmt++;
                    }
                    if (*fmt == ']')
                        fmt++;
                    have_set = 1;
                } else {
                    memset(set, 0, sizeof(set));
                    for (int i = 0; i < 256; i++)
                        set[i] = !libc_space(i);
                    have_set = 1;
                }
                (void)have_set;
                out = suppress ? 0 : va_arg(args, char *);
                take = width < 0 ? 0x7fffffff : width;
                {
                    int copied = 0;

                    while (take-- > 0 && *p != '\0' &&
                           scan_set_contains(set, *p)) {
                        if (out != 0)
                            *out++ = *p;
                        p++;
                        copied++;
                    }
                    if (copied == 0)
                        break;
                    if (out != 0)
                        *out = '\0';
                    if (!suppress)
                        assigned++;
                }
                continue;
            }

            if (spec == 'd' || spec == 'i' || spec == 'o' || spec == 'u' ||
                spec == 'x' || spec == 'X' || spec == 'p') {
                char temp[128];
                int base = spec == 'd' || spec == 'u' ? 10
                           : spec == 'o' ? 8
                           : spec == 'i' ? 0
                                         : 16;
                int limit = width < 0 ? 127 : width;
                size_t count = 0;
                char *end;
                int is_unsigned = spec != 'd' && spec != 'i';

                scan_skip_space(&p);
                if (*p == '\0') {
                    input_failure = 1;
                    break;
                }
                if (limit > 127)
                    limit = 127;
                while ((int)count < limit && p[count] != '\0' &&
                       !libc_space((unsigned char)p[count])) {
                    temp[count] = p[count];
                    count++;
                }
                temp[count] = '\0';
                if (is_unsigned) {
                    unsigned long long value =
                        strtoull(temp, &end, base);

                    if (end == temp)
                        break;
                    p += (size_t)(end - temp);
                    if (!suppress) {
                        if (spec == 'p') {
                            *va_arg(args, void **) = (void *)(size_t)value;
                        } else if (length == 1) {
                            *va_arg(args, unsigned char *) =
                                (unsigned char)value;
                        } else if (length == 2) {
                            *va_arg(args, unsigned short *) =
                                (unsigned short)value;
                        } else if (length == 3) {
                            *va_arg(args, unsigned long *) =
                                (unsigned long)value;
                        } else if (length == 4) {
                            *va_arg(args, unsigned long long *) =
                                (unsigned long long)value;
                        } else if (length == 5) {
                            *va_arg(args, uintmax_t *) = (uintmax_t)value;
                        } else if (length == 6 || length == 7) {
                            *va_arg(args, size_t *) = (size_t)value;
                        } else {
                            *va_arg(args, unsigned int *) =
                                (unsigned int)value;
                        }
                        assigned++;
                    }
                } else {
                    long long value = strtoll(temp, &end, base);

                    if (end == temp)
                        break;
                    p += (size_t)(end - temp);
                    if (!suppress) {
                        if (length == 1) {
                            *va_arg(args, signed char *) =
                                (signed char)value;
                        } else if (length == 2) {
                            *va_arg(args, short *) = (short)value;
                        } else if (length == 3) {
                            *va_arg(args, long *) = (long)value;
                        } else if (length == 4) {
                            *va_arg(args, long long *) =
                                (long long)value;
                        } else if (length == 5) {
                            *va_arg(args, intmax_t *) = (intmax_t)value;
                        } else if (length == 6) {
                            *va_arg(args, long *) = (long)value;
                        } else if (length == 7) {
                            *va_arg(args, ptrdiff_t *) = (ptrdiff_t)value;
                        } else {
                            *va_arg(args, int *) = (int)value;
                        }
                        assigned++;
                    }
                }
                continue;
            }

            break;
        }
    }
    return assigned != 0 ? assigned : (input_failure ? -1 : 0);
}

int sscanf(const char *input, const char *fmt, ...)
{
    va_list args;
    int result;

    va_start(args, fmt);
    result = vsscanf(input, fmt, args);
    va_end(args);
    return result;
}

void __libc_assert_fail(const char *expression, const char *file, int line,
                        const char *function)
{
    char message[192];
    int len = snprintf(message, sizeof(message), "%s:%d: %s: assertion failed: %s\n",
                       file != 0 ? file : "?", line,
                       function != 0 ? function : "?",
                       expression != 0 ? expression : "?");

    if (len > 0)
        libc_console_write(message, (size_t)len);
    abort();
}
