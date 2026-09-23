// SmolOS — the command interpreter shared by the Terminal and SSH (v5.1).
#ifndef SMOLOS_CMDSHELL_H
#define SMOLOS_CMDSHELL_H
#include "vfs.h"

typedef struct cmd_ctx cmd_ctx_t;
struct cmd_ctx {
    void (*line)(cmd_ctx_t *c, const char *text);   // one output line, no newline
    char  cwd[VFS_PATH_MAX];                         // canonical "/a/b"
    int   remote;                                    // 1 = network session: no desktop commands
    int   clear;                                     // set by "clear"
    void *user;
};

void cmd_run(cmd_ctx_t *c, char *line);              // modifies line
void cmd_out(cmd_ctx_t *c, const char *text);        // splits on newlines
#endif
