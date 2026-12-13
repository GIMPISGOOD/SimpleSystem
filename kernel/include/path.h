/* path.h — 相对路径 -> 绝对路径的纯函数
 *
 * 抽出来的理由很实际：这是 shell 里最容易写错、也最值得单元测试的一段代码
 * （'.'/'..' 折叠、重复斜杠、容量检查），而它原本是 shell.c 里的 static 函数，
 * 只能靠 QEMU 端到端测。现在它不依赖任何全局状态，cwd 是参数，
 * tools/unit_test.c 可以直接喂它几百个用例。
 */
#ifndef KERNEL_PATH_H
#define KERNEL_PATH_H

#include "types.h"

/* 把 input 拼在 cwd 后面并折叠 '.'/'..'，结果总是以 '/' 开头、不以 '/' 结尾
 * （根目录就是 "/"）。cwd 必须已经是绝对路径。
 * 返回 0 = 成功；FS_ERR_BAD_NAME(-5) = 空路径或超出 capacity。 */
#define PATH_ERR_BAD (-5)
int path_join(const char *cwd, const char *input, char *out, size_t capacity);

#endif /* KERNEL_PATH_H */
