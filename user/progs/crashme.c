// crashme — one classic bug per run, without a window (v5.6): the tests
// on the Server Edition use it where the desktop's Crash Test app has
// buttons. The program dies; SmolOS does not (the kernel logs why).
//   run crashme null      write to address 0
//   run crashme div0      divide by zero
//   run crashme stack     overflow the stack
//   run crashme kernel    jump into the kernel
//   run crashme priv      a privileged instruction (hlt)
//   run crashme ud        an invalid instruction
//   run crashme badptr    hand a system call a kernel pointer (refused; the
//                         program goes on and exits 0)
//   run crashme loop      loop forever (end it with 'kill <pid>')
//   run crashme exit N    exit with code N
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "syscall.h"

static int deep(int n) {
    volatile char pad[512];
    pad[0] = (char)n;
    return n <= 0 ? pad[0] : deep(n - 1) + pad[0];
}

int main(int argc, char **argv) {
    const char *m = argc > 1 ? argv[1] : "";
    volatile int zero = 0;
    printf("crashme: %s\n", *m ? m : "(no mode: see the source)");
    if (!strcmp(m, "null")) *(volatile int *)0 = 1;
    else if (!strcmp(m, "div0")) printf("%d\n", 100 / zero);
    else if (!strcmp(m, "stack")) printf("%d\n", deep(1 << 20));
    else if (!strcmp(m, "kernel")) ((void (*)(void))0x100000)();
    else if (!strcmp(m, "priv")) __asm__ volatile("hlt");
    else if (!strcmp(m, "ud")) __asm__ volatile("ud2");
    else if (!strcmp(m, "badptr")) {
        long r = (long)sys_write(1, (const void *)0x100000, 100);
        printf("crashme: the kernel refused the pointer (%ld), still running\n", r);
        return 0;
    } else if (!strcmp(m, "loop")) {
        for (volatile unsigned long i = 0;; i++) { }
    } else if (!strcmp(m, "exit")) {
        return argc > 2 ? atoi(argv[2]) : 0;
    } else {
        printf("crashme: modes null div0 stack kernel priv ud badptr loop exit\n");
        return 2;
    }
    printf("crashme: still alive after '%s' (a bug)\n", m);
    return 1;
}
