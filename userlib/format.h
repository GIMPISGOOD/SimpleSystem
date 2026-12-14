/* format.h — 格式化核心的内部接口（printf 与 snprintf 共用）
 *
 * 核心是一段"只认回调"的代码：它不认识控制台，也不认识缓冲区，每产生一段
 * 字节就交给调用者。于是：
 *   printf/vfprintf 传一个"攒够 512 字节就 fwrite 给 FILE"的回调（流式，不截断；
 *                   写失败由回调自己记账，format_run 本身不报错）；
 *   snprintf        传一个"塞进定长数组"的回调（按 C 标准截断，返回值仍是本应写多少）。
 *
 * 这个文件是**纯的**（不 include syscall.h），所以能在主机上跑单元测试。
 */
#ifndef USERLIB_FORMAT_H
#define USERLIB_FORMAT_H

#include "userlib.h"

/* 每产生一段输出就调用一次。context 由调用者自己解释。 */
typedef void (*format_write_fn)(void *context, const char *data, size_t length);

/* 按 format 格式化，输出通过 write 送出去。返回本应写出的字节总数
 * （snprintf 的截断语义就靠这个返回值）。 */
size_t format_run(format_write_fn write, void *context,
                  const char *format, va_list args);

#endif /* USERLIB_FORMAT_H */
