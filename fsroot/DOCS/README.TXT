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
wc.exe stream stdin, ed.exe edits text files, libctest.exe checks the C library,
mmaptest.exe exercises mmap/COW and large malloc, fdtest.exe exercises fd
dup/fcntl, stat, directory listing and the current directory, and
crash/fault/guard/spin deliberately misbehave. In every case only the program
dies, the kernel keeps running.

Programs link a small C library in userlib/: string, ctype, stdlib
(malloc/calloc/realloc, rand, atexit, getenv, system), stdio (FILE,
stdin/stdout/stderr, fseek, ungetc, tmpfile, remove, rename), time
(UTC, 32-bit), math (x87), signal (raise only), anonymous mmap/munmap/
mprotect (sys/mman.h), standard headers, setjmp/longjmp, assert and
positive errno codes. malloc uses the SYS_BRK heap for small blocks and
anonymous mmap for blocks of 128 KiB and up.
There are no threads, fork/exec, file-backed/shared mappings, sockets or
asynchronous signals.

Memory is paged per process: the kernel owns the first 4 MiB (1-4
MiB is the low frame pool), each program gets its own 512 KiB image
window at 0x400000, a 64 KiB stack at 0x7FFF0000 under 0x80000000, and
the rest of 0x400000-0x80000000 is available to a heap from 0x480000
(SYS_BRK) and anonymous mmap (VMA-tracked, allocated top-down below the
stack guard). Pages are faulted in on demand; the image is mapped for
its real size. COW pages are shared with per-frame reference counts.
Anything outside a VMA (including the guard page) is unmapped, so a bad
pointer is a page fault, not slow corruption.

See DOCS/NOTES.TXT for the design notes.
