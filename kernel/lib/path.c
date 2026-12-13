/* path.c — 相对路径折叠（纯函数，无全局状态）
 *
 * 规则与 shell 的历史行为一致：'/' 开头就用绝对路径，否则拼在 cwd 后面；
 * 多余的 '/' 折叠掉；"." 忽略，".." 退一级（已经在根就停在根）。
 *
 * 这段代码没有副作用，所以能在主机上跑单元测试——见 tools/unit_test.c。
 */
#include "path.h"
#include "string.h"

#define PATH_SEPARATOR '/'

int path_join(const char *cwd, const char *input, char *out, size_t capacity)
{
    char work[512];
    size_t length;

    if (input == NULL || input[0] == '\0') {
        return PATH_ERR_BAD;
    }
    if (capacity < 2) {
        return PATH_ERR_BAD;
    }

    if (input[0] == PATH_SEPARATOR) {
        length = strlen(input);
        if (length >= sizeof(work)) {
            return PATH_ERR_BAD;
        }
        memcpy(work, input, length + 1);
    } else {
        size_t cwd_length = (cwd != NULL) ? strlen(cwd) : 1;
        int separator = !(cwd_length == 1 && (cwd == NULL || cwd[0] == PATH_SEPARATOR));

        length = cwd_length + (size_t)separator + strlen(input);
        if (length >= sizeof(work)) {
            return PATH_ERR_BAD;
        }
        if (cwd != NULL) {
            memcpy(work, cwd, cwd_length);
        } else {
            work[0] = PATH_SEPARATOR;
            cwd_length = 1;
        }
        size_t at = cwd_length;
        if (separator) {
            work[at++] = PATH_SEPARATOR;
        }
        memcpy(work + at, input, strlen(input) + 1);
    }

    int result = 0;
    out[0] = '\0';
    char *cursor = work;
    while (*cursor != '\0') {
        while (*cursor == PATH_SEPARATOR) {
            cursor++;
        }
        if (*cursor == '\0') {
            break;
        }
        char *segment = cursor;
        while (*cursor != '\0' && *cursor != PATH_SEPARATOR) {
            cursor++;
        }
        size_t segment_length = (size_t)(cursor - segment);

        if (segment_length == 1 && segment[0] == '.') {
            continue;
        }
        if (segment_length == 2 && segment[0] == '.' && segment[1] == '.') {
            while (result > 0 && out[result - 1] != PATH_SEPARATOR) {
                result--;
            }
            if (result > 0) {
                result--;                       /* 去掉分隔符 */
            }
            out[result] = '\0';
            continue;
        }
        if ((size_t)result + segment_length + 2 > capacity) {
            return PATH_ERR_BAD;
        }
        out[result++] = PATH_SEPARATOR;
        memcpy(out + result, segment, segment_length);
        result += (int)segment_length;
        out[result] = '\0';
    }

    if (result == 0) {
        out[0] = PATH_SEPARATOR;
        out[1] = '\0';
    }
    return 0;
}
