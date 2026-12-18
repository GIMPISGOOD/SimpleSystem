/* assert.h — 标准断言宏（阶段 26）
 *
 * 失败时由 assert.c 的 __assert_fail() 打印文件/行号/表达式，然后 abort()。
 * 定义 NDEBUG 时宏展开为空（不求值表达式）。
 */
#ifndef USERLIB_ASSERT_H
#define USERLIB_ASSERT_H

#if defined(__GNUC__)
void __assert_fail(const char *expression, const char *file, int line,
                   const char *function) __attribute__((noreturn));
#else
void __assert_fail(const char *expression, const char *file, int line,
                   const char *function);
#endif

#ifdef NDEBUG
#define assert(expression) ((void)0)
#else
#define assert(expression)                                                     \
    ((expression) ? (void)0                                                    \
                  : __assert_fail(#expression, __FILE__, __LINE__, __func__))
#endif

#endif /* USERLIB_ASSERT_H */
