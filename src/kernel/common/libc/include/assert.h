#ifndef AEVUM_LIBC_ASSERT_H
#define AEVUM_LIBC_ASSERT_H

#ifdef __cplusplus
extern "C" {
#endif

void __libc_assert_fail(const char *expression, const char *file, int line,
                        const char *function);

#ifdef __cplusplus
}
#endif

#ifdef NDEBUG
#define assert(expression) ((void)0)
#else
#define assert(expression)                                                   \
    ((expression) ? (void)0                                                  \
                  : __libc_assert_fail(#expression, __FILE__, __LINE__,      \
                                       __func__))
#endif

#endif
