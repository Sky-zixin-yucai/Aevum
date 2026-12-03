#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void)
{
    char buf[32];
    char moved[8] = "abcdefg";
    char copy[8];
    char *end;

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
    assert(isdigit('7') && isalpha('A') && isalnum('9'));
    assert(tolower('Q') == 'q' && toupper('q') == 'Q');
    assert(abs(-9) == 9 && labs(-9L) == 9L);

    return 0;
}
