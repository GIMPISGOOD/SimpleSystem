SYSTEM - a small x86-32 hobby kernel
====================================

This disk is a real FAT32 volume with an MBR partition table, not a
blob compiled into the kernel. The kernel mounts it through an ATA
PIO driver and exposes it in the shell.

Programs live in the read-only directory /BIN. Type the name (PATH
searches /BIN) or use run with a path:

    hello                 run /BIN/HELLO.EXE (bare name = PATH lookup)
    hello alpha beta      programs get argv; they are plain C main()
    run /BIN/hello.exe    run by path
    more.exe DOCS/NOTES.TXT | grep identity
                          pipe: output of the first goes to the second

    ls [path]             list a directory (20 entries per page)
    cd [dir] / pwd        change / print the current directory
    cat <file>            print a file (22 lines per page)
    write <file> [text]   create or overwrite a file
    ed <file>             line editor (a/i/d/s/l/w/q; h for help)
    cls                   clear the screen
    mkdir <dir>           create a directory
    rmdir <dir>           remove an empty directory
    mv <old> <new>        rename a file (same volume, no data copied)
    rm <file>             delete a file
    df                    show filesystem usage
    path [dir;dir...]     show or set the program search path (default /BIN)
    spawn spin.exe        run a program in the background
    ps / kill <pid>       list processes / terminate one
    reap                  collect exited processes

Keys: Up/Down recall the last commands, PageUp/PageDown scroll back
the last 256 lines. Output no longer jumps the view; the status line
shows how many new lines arrived. Any key returns to the live view.

    info                  disk and filesystem details
    paging                page tables and 26 self checks
    font [rom|custom]     switch the 8x16 VGA font
    fstest big|names|many filesystem self-tests
    fsck                  read-only volume consistency check

Everything shipped on this disk is marked read-only: rm and write
answer "read-only file" for them. The directory /BIN itself is
read-only too: write, mkdir, mv and rm inside it answer "directory is
read-only". Root holds only DOCS/ and BIN/. Those files are generated
by tools/mkdisk.py from fsroot/ and programs/ at build time, so
change them there and rebuild.

Names may be long (up to 255 characters, spaces allowed if you
quote them) and are case insensitive:

    cat "DOCS/a long file name.txt"
    cat docs/A_LONG~1.TXT

The programs are PE32 images linked at 0x400000, built from
programs/: hello.exe prints, more.exe reads this file, grep.exe and
wc.exe stream stdin, ed.exe edits text files, libctest.exe checks the C library, and
crash/fault/guard/spin deliberately misbehave. In every case only the
program dies, the kernel keeps running.

Programs link a small C library in userlib/: string, ctype, stdlib
(malloc/calloc/realloc, rand, atexit, getenv, system), stdio (FILE,
stdin/stdout/stderr, fseek, ungetc, tmpfile, remove, rename), time
(UTC, 32-bit), math (x87), signal (raise only), standard headers,
setjmp/longjmp, assert and positive errno codes.
There are no threads, fork/exec, sockets or asynchronous signals.

Memory is paged per process: the kernel owns the first 4 MiB (1-4
MiB is the low frame pool), each program gets its own 512 KiB window
at 0x400000, a 64 KiB stack under 0x800000 and a heap from 0x480000
(malloc uses SYS_BRK). Pages of the stack and heap are faulted in on
demand; the image is mapped for its real size. Nothing else is
mapped, so a bad pointer is a page fault, not slow corruption.

See DOCS/NOTES.TXT for the design notes.
