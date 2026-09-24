#ifndef _SYS_STAT_H
#define _SYS_STAT_H
#include <stddef.h>
#include <time.h>
#define S_IFMT   0170000
#define S_IFDIR  0040000
#define S_IFREG  0100000
#define S_ISDIR(m) (((m) & S_IFMT) == S_IFDIR)
#define S_ISREG(m) (((m) & S_IFMT) == S_IFREG)
struct stat {
    unsigned long st_size;
    unsigned int  st_mode;
    time_t        st_mtime;
    unsigned int  st_readonly;
};
int stat(const char *path, struct stat *st);
int fstat(int fd, struct stat *st);
int mkdir(const char *path, unsigned mode);
#endif
