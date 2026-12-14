/* ctype.c — 字符分类与大小写转换
 *
 * 故意不带 <ctype.h>：内核里没有 libc，用户侧也只有这一份实现。
 * 全部是纯函数（不碰系统调用），所以能在主机上跑单元测试。
 *
 * 注意参数类型是 int 而不是 char：调用方传进来的是"已经提升成 int 的字节"
 * （或者 EOF = -1），传 0xFF 这种字节时不能让它变成负数索引。
 */
#include "userlib.h"

int isdigit(int ch)
{
    return (ch >= '0' && ch <= '9');
}

int isxdigit(int ch)
{
    return isdigit(ch) || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
}

int isspace(int ch)
{
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\v' || ch == '\f' || ch == '\r';
}

int isalpha(int ch)
{
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
}

int isalnum(int ch)
{
    return isalpha(ch) || isdigit(ch);
}

int isupper(int ch)
{
    return ch >= 'A' && ch <= 'Z';
}

int islower(int ch)
{
    return ch >= 'a' && ch <= 'z';
}

int isprint(int ch)
{
    return ch >= 0x20 && ch <= 0x7E;
}

int ispunct(int ch)
{
    return isprint(ch) && !isalnum(ch) && ch != ' ';
}

int iscntrl(int ch)
{
    return (ch >= 0x00 && ch <= 0x1F) || ch == 0x7F;
}

int isgraph(int ch)
{
    return ch >= 0x21 && ch <= 0x7E;
}

int isblank(int ch)
{
    return ch == ' ' || ch == '\t';
}

int isascii(int ch)
{
    return ch >= 0 && ch <= 0x7F;
}

int toascii(int ch)
{
    return ch & 0x7F;
}

int toupper(int ch)
{
    return islower(ch) ? (ch - 'a' + 'A') : ch;
}

int tolower(int ch)
{
    return isupper(ch) ? (ch - 'A' + 'a') : ch;
}
