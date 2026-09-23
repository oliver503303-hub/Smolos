// SmolOS libc — program start for main()-style programs.
//
// crt0.S calls runtime_main(arg, exe). The kernel passes the program's
// argument as one string; we split it on spaces (quotes group words)
// into argv, with argv[0] = the program name, and call main().

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "smolos.h"

void app_runtime_init(const char *arg, const char *exe);   // uwm.c

int main(int argc, char **argv);

int runtime_main(const char *arg, const char *exe) {
    app_runtime_init(arg, exe);
    static char args[256];
    static char *argv[32];
    int argc = 0;
    argv[argc++] = (char *)(exe && *exe ? exe : "program");
    console_set_title(argv[0]);
    strncpy(args, arg ? arg : "", sizeof(args) - 1);
    char *p = args;
    while (*p && argc < 31) {
        while (*p == ' ') p++;
        if (!*p) break;
        if (*p == '"') {
            argv[argc++] = ++p;
            while (*p && *p != '"') p++;
        } else {
            argv[argc++] = p;
            while (*p && *p != ' ') p++;
        }
        if (*p) *p++ = 0;
    }
    argv[argc] = 0;
    int code = main(argc, argv);
    exit(code);
}
