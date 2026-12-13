/* init.c — freestanding 下 MinGW 需要的一个空桩
 *
 * PE 目标的 GCC 会在 main 的序言里插一条 `call __main`（那是 MinGW 运行时用来
 * 跑 C++ 全局构造/atexit 注册的入口）。我们不链接任何运行时，所以自己给一个空
 * 实现——不这么做的话，链接会停在 "undefined reference to `__main'"。
 *
 * 这也是"用 MinGW 写 freestanding 程序"和"用 Linux 交叉工具链"的一处小差别，
 * 在这里记一笔省得下次再查。
 */
void __main(void)
{
}
