#include "libc.h"

#include <errno.h>
#include <limits.h>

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
    default:
        return (char *)"unknown error";
    }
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

int abs(int value)
{
    return value < 0 ? -value : value;
}

long labs(long value)
{
    return value < 0 ? -value : value;
}

int isspace(int ch)
{
    return libc_space(ch);
}

int isdigit(int ch)
{
    return ch >= '0' && ch <= '9';
}

int isalpha(int ch)
{
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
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
};

static void out_char(struct libc_out *out, char ch)
{
    if (out->cap != 0 && out->len + 1u < out->cap)
        out->buf[out->len] = ch;
    out->len++;
}

static void out_repeat(struct libc_out *out, char ch, int count)
{
    while (count-- > 0)
        out_char(out, ch);
}

static void out_unsigned(struct libc_out *out, unsigned long value,
                         unsigned base, int upper, int width, int zero,
                         int left, int alt, int negative, int plus, int space)
{
    char digits[32];
    char head[4];
    int nd = 0;
    int nh = 0;
    int pad;
    int zeros = 0;
    size_t total;

    if (value == 0) {
        digits[nd++] = '0';
    } else {
        while (value != 0) {
            unsigned digit = (unsigned)(value % base);
            digits[nd++] = (char)(digit < 10 ? '0' + digit
                                             : (upper ? 'A' : 'a') + digit - 10);
            value /= base;
        }
    }

    if (negative)
        head[nh++] = '-';
    else if (plus)
        head[nh++] = '+';
    else if (space)
        head[nh++] = ' ';
    if (alt && base == 16) {
        head[nh++] = '0';
        head[nh++] = upper ? 'X' : 'x';
    }

    if (width > 1024)
        width = 1024;
    total = (size_t)nh + (size_t)nd;
    pad = width > (int)total ? width - (int)total : 0;
    if (zero && !left) {
        zeros = pad;
        pad = 0;
    }

    if (!left)
        out_repeat(out, ' ', pad);
    for (int i = 0; i < nh; i++)
        out_char(out, head[i]);
    out_repeat(out, '0', zeros);
    while (nd > 0)
        out_char(out, digits[--nd]);
    if (left)
        out_repeat(out, ' ', pad);
}

int vsnprintf(char *buf, size_t cap, const char *fmt, va_list args)
{
    struct libc_out out;

    out.buf = buf;
    out.cap = cap;
    out.len = 0;

    while (*fmt != '\0') {
        int left = 0;
        int zero = 0;
        int plus = 0;
        int space = 0;
        int alt = 0;
        int width = 0;
        int precision = -1;
        int long_count = 0;
        char spec;

        if (*fmt != '%') {
            out_char(&out, *fmt++);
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

        while (*fmt >= '0' && *fmt <= '9') {
            width = width * 10 + (*fmt - '0');
            fmt++;
        }

        if (*fmt == '.') {
            fmt++;
            precision = 0;
            while (*fmt >= '0' && *fmt <= '9') {
                precision = precision * 10 + (*fmt - '0');
                fmt++;
            }
        }

        while (*fmt == 'l') {
            long_count++;
            fmt++;
        }
        if (*fmt == 'h' || *fmt == 'z' || *fmt == 'j' || *fmt == 't')
            fmt++;

        spec = *fmt;
        if (*fmt != '\0')
            fmt++;

        if (spec == '%') {
            out_char(&out, '%');
        } else if (spec == 'c') {
            char ch = (char)va_arg(args, int);
            int pad = width > 1 ? width - 1 : 0;

            if (!left)
                out_repeat(&out, ' ', pad);
            out_char(&out, ch);
            if (left)
                out_repeat(&out, ' ', pad);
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
                    out_repeat(&out, ' ', pad);
                for (size_t i = 0; i < len; i++)
                    out_char(&out, text[i]);
                if (left)
                    out_repeat(&out, ' ', pad);
            }
        } else if (spec == 'd' || spec == 'i') {
            long value;
            int negative;
            unsigned long magnitude;

            if (long_count >= 2)
                value = (long)va_arg(args, long long);
            else if (long_count == 1)
                value = va_arg(args, long);
            else
                value = (long)va_arg(args, int);

            negative = value < 0;
            if (negative)
                magnitude = (unsigned long)(-(value + 1)) + 1ul;
            else
                magnitude = (unsigned long)value;
            out_unsigned(&out, magnitude, 10, 0, width, zero, left, 0,
                         negative, plus, space);
        } else if (spec == 'u' || spec == 'x' || spec == 'X') {
            unsigned long value;

            if (long_count >= 2)
                value = (unsigned long)va_arg(args, unsigned long long);
            else if (long_count == 1)
                value = va_arg(args, unsigned long);
            else
                value = (unsigned long)va_arg(args, unsigned int);

            out_unsigned(&out, value, spec == 'u' ? 10 : 16, spec == 'X',
                         width, zero, left, alt && value != 0, 0, 0, 0);
        } else if (spec == 'p') {
            void *ptr = va_arg(args, void *);
            out_unsigned(&out, (unsigned long)(size_t)ptr, 16, 0,
                         width, zero, left, 1, 0, 0, 0);
        } else if (spec != '\0') {
            out_char(&out, '%');
            out_char(&out, spec);
        } else {
            out_char(&out, '%');
        }
    }

    if (cap != 0) {
        size_t end = out.len < cap - 1u ? out.len : cap - 1u;

        buf[end] = '\0';
    }
    if (out.len > (size_t)INT_MAX)
        return INT_MAX;
    return (int)out.len;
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
