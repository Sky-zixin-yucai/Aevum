#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <locale.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int int_compare(const void *lhs, const void *rhs)
{
    int a = *(const int *)lhs;
    int b = *(const int *)rhs;

    return (a > b) - (a < b);
}

static char console_buf[256];
static size_t console_len;

void libc_console_write(const char *text, size_t len)
{
    size_t i;

    for (i = 0; i < len && console_len < sizeof(console_buf) - 1u; i++)
        console_buf[console_len++] = text[i];
    console_buf[console_len] = '\0';
}

int main(void)
{
    char buf[32];
    char moved[8] = "abcdefg";
    char copy[8];
    char *end;
    bool flag = true;

    assert(flag);
    assert(sizeof(int8_t) == 1 && sizeof(int16_t) == 2);
    assert(sizeof(int32_t) == 4 && sizeof(int64_t) == 8);
    assert(INT32_MAX == 2147483647 && UINT32_MAX == 4294967295u);
    assert(setlocale(LC_ALL, 0) != 0);
    assert(strcmp(setlocale(LC_ALL, "C"), "C") == 0);
    assert(localeconv()->decimal_point[0] == '.');

    assert(strlen("") == 0);
    assert(strlen("abc") == 3);
    assert(strcmp("abc", "abc") == 0);
    assert(strcmp("abc", "abd") < 0);
    assert(strncmp("abc", "abd", 2) == 0);
    assert(strchr("abc", 'b') != 0);
    assert(strrchr("abcb", 'b') != 0 && *strrchr("abcb", 'b') == 'b');
    assert(strstr("abcdef", "cde") != 0);
    assert(strstr("abcdef", "cdx") == 0);
    assert(strspn("aaabc", "a") == 3);
    assert(strcspn("abc:def", ":") == 3);
    assert(strpbrk("abc:def", ":") != 0 && *strpbrk("abc:def", ":") == ':');

    memset(copy, 0, sizeof(copy));
    strcpy(copy, "ab");
    strcat(copy, "cd");
    strncat(copy, "efg", 2);
    assert(strcmp(copy, "abcdef") == 0);
    assert(strcoll("abc", "abd") < 0);
    {
        char xf[8];
        assert(strxfrm(xf, "abc", sizeof(xf)) == 3);
        assert(strcmp(xf, "abc") == 0);
        assert(strxfrm(xf, "abcdef", 4) == 6);
        assert(strcmp(xf, "abc") == 0);
    }
    {
        char text[] = "a,b;;c";
        char *token = strtok(text, ",;");
        assert(token != 0 && strcmp(token, "a") == 0);
        token = strtok(0, ",;");
        assert(token != 0 && strcmp(token, "b") == 0);
        token = strtok(0, ",;");
        assert(token != 0 && strcmp(token, "c") == 0);
        assert(strtok(0, ",;") == 0);
    }
    assert(strcmp(strerror(ERANGE), "result out of range") == 0);
    errno = 0;
    (void)strtol("999999999999999999999999", &end, 10);
    assert(errno == ERANGE);

    assert(memcmp("abc", "abc", 3) == 0);
    assert(memcmp("abc", "abd", 3) < 0);
    assert(memchr("abc", 'c', 3) != 0);
    assert(memchr("abc", 'x', 3) == 0);

    memset(copy, 'x', sizeof(copy));
    assert(copy[0] == 'x' && copy[7] == 'x');
    memcpy(copy, "abc", 3);
    assert(copy[0] == 'a' && copy[2] == 'c');
    memmove(moved + 1, moved, 5);
    assert(memcmp(moved, "aabcde", 6) == 0);

    assert(atoi(" -42x") == -42);
    assert(strtol("0x2a", &end, 0) == 42 && *end == '\0');
    assert(strtol("-17", &end, 10) == -17 && *end == '\0');
    assert(strtoul("ff", &end, 16) == 255 && *end == '\0');
    assert(strtol("  +12rest", &end, 10) == 12 && *end == 'r');
    assert(strtol("xyz", &end, 10) == 0 && end[0] == 'x');

    assert(snprintf(buf, sizeof(buf), "%d %u %x", -12, 34u, 0xabu) == 9);
    assert(strcmp(buf, "-12 34 ab") == 0);
    assert(snprintf(buf, sizeof(buf), "%s:%c%%", "ok", '!') == 5);
    assert(strcmp(buf, "ok:!%") == 0);
    assert(snprintf(buf, 4, "abcdef") == 6);
    assert(strcmp(buf, "abc") == 0);
    assert(snprintf(buf, sizeof(buf), "%05d", 42) == 5);
    assert(strcmp(buf, "00042") == 0);

    assert(isspace(' ') && isspace('\n') && !isspace('x'));
    assert(isblank(' ') && isblank('\t') && !isblank('\n'));
    assert(iscntrl('\n') && iscntrl(0x7f) && !iscntrl('a'));
    assert(isdigit('7') && isalpha('A') && isalnum('9'));
    assert(isgraph('!') && isprint(' ') && !isprint('\n'));
    assert(islower('a') && isupper('A'));
    assert(ispunct('!') && !ispunct('a'));
    assert(isxdigit('f') && isxdigit('A') && !isxdigit('g'));
    assert(tolower('Q') == 'q' && toupper('q') == 'Q');
    assert(abs(-9) == 9 && labs(-9L) == 9L && llabs(-9LL) == 9LL);

    assert(strtoll("-9223372036854775808", &end, 10) == LLONG_MIN);
    assert(strtoll("9223372036854775807", &end, 10) == LLONG_MAX);
    assert(strtoull("18446744073709551615", &end, 10) == ULLONG_MAX);
    errno = 0;
    (void)strtoll("9223372036854775808", &end, 10);
    assert(errno == ERANGE);
    assert(atol("-42") == -42L && atoll("42") == 42LL);

    {
        int *values = (int *)malloc(4 * sizeof(int));
        int i;

        assert(values != 0);
        for (i = 0; i < 4; i++)
            values[i] = 4 - i;
        values = (int *)realloc(values, 8 * sizeof(int));
        assert(values != 0);
        for (i = 4; i < 8; i++)
            values[i] = 8 - i;
        free(values);

        values = (int *)calloc(8, sizeof(int));
        assert(values != 0);
        for (i = 0; i < 8; i++)
            assert(values[i] == 0);
        free(values);

        {
            unsigned char *raw =
                (unsigned char *)aligned_alloc(64, 100);
            assert(raw != 0);
            assert(((size_t)raw & 63u) == 0);
            free(raw);
        }
    }

    {
        int values[] = { 5, 1, 4, 2, 8, 3, 7, 6 };
        int key = 4;
        int *found;

        qsort(values, 8, sizeof(values[0]), int_compare);
        for (int i = 0; i < 8; i++)
            assert(values[i] == i + 1);
        found = (int *)bsearch(&key, values, 8, sizeof(values[0]),
                               int_compare);
        assert(found != 0 && *found == 4);
    }

    srand(1);
    assert(rand() == 551763795);
    for (int trial = 0; trial < 32; trial++) {
        int values[64];
        int count = rand() % 64;

        for (int i = 0; i < count; i++)
            values[i] = rand() % 101 - 50;
        qsort(values, (size_t)count, sizeof(values[0]), int_compare);
        for (int i = 1; i < count; i++)
            assert(values[i - 1] <= values[i]);
    }
    {
        div_t d = div(-7, 3);
        lldiv_t ld = lldiv(-7LL, 3LL);
        lldiv_t large = lldiv(1000000000000LL, 7LL);

        assert(d.quot == -2 && d.rem == -1);
        assert(ld.quot == -2 && ld.rem == -1);
        assert(large.quot == 142857142857LL && large.rem == 1);
    }

    assert(snprintf(buf, sizeof(buf), "%lld", -9223372036854775807LL) == 20);
    assert(strcmp(buf, "-9223372036854775807") == 0);
    assert(snprintf(buf, sizeof(buf), "%llu", 18446744073709551615ULL) == 20);
    assert(strcmp(buf, "18446744073709551615") == 0);
    assert(snprintf(buf, sizeof(buf), "%#x %#o", 0x2au, 010u) == 8);
    assert(strcmp(buf, "0x2a 010") == 0);
    assert(snprintf(buf, sizeof(buf), "%08d", 42) == 8);
    assert(strcmp(buf, "00000042") == 0);
    assert(snprintf(buf, sizeof(buf), "%.3d", 42) == 3);
    assert(strcmp(buf, "042") == 0);
    assert(snprintf(buf, sizeof(buf), "%*d", 5, 42) == 5);
    assert(strcmp(buf, "   42") == 0);
    assert(snprintf(buf, sizeof(buf), "%.*s", 2, "abcdef") == 2);
    assert(strcmp(buf, "ab") == 0);
    {
        int written = -1;

        assert(snprintf(buf, sizeof(buf), "abc%n", &written) == 3);
        assert(written == 3);
    }
    {
        int a = 0;
        unsigned int b = 0;
        char word[8];
        char ch = '\0';
        int consumed = 0;

        assert(sscanf(" -12 ff hello X", "%d %x %5s %c%n", &a, &b, word,
                      &ch, &consumed) == 4);
        assert(a == -12 && b == 255);
        assert(strcmp(word, "hello") == 0 && ch == 'X');
        assert(consumed == 15);
        assert(sscanf("a,b;c", "%[^,],%[^;];%s", word, copy, moved) == 3);
        assert(strcmp(word, "a") == 0 && strcmp(copy, "b") == 0);
        assert(strcmp(moved, "c") == 0);
    }
    {
        wchar_t wide[8];
        char narrow[8];

        assert(mblen("a", 1) == 1 && mblen("", 1) == 0);
        assert(mbtowc(wide, "A", 1) == 1 && wide[0] == L'A');
        assert(wctomb(narrow, L'B') == 1 && narrow[0] == 'B');
        assert(mbstowcs(wide, "abc", 8) == 3 && wide[3] == 0);
        assert(wcstombs(narrow, wide, 8) == 3);
        assert(strcmp(narrow, "abc") == 0);
    }
    console_len = 0;
    assert(printf("x=%d", 42) == 4);
    assert(strcmp(console_buf, "x=42") == 0);
    console_len = 0;
    assert(puts("ok") == 3);
    assert(strcmp(console_buf, "ok\n") == 0);

    return 0;
}
