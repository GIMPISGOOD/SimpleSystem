/* assert.c — assert 失败时的打印与终止（阶段 26） */
#include "assert.h"
#include "userlib.h"

void __assert_fail(const char *expression, const char *file, int line,
                   const char *function)
{
    printf("%s:%d: %s: assertion failed: %s\n", file, line, function, expression);
    abort();
}
