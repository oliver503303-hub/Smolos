// SmolOS libc — <unistd.h> / <fcntl.h> / <sys/stat.h> / <dirent.h> over
// the v5.0 file syscalls. Paths are "C:\\dir\\file", "\\dir\\file",
// "/dir/file" or relative to the process's working directory.
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <stdarg.h>
#include "syscall.h"

static int ret(int64_t r) { if (r < 0) { errno = (int)-r; return -1; } return (int)r; }

int open(const char *path, int flags, ...) { return ret(sys_open(path, flags)); }
int creat(const char *path, unsigned mode) { (void)mode; return ret(sys_open(path, O_WRONLY | O_CREAT | O_TRUNC)); }
int close(int fd) { return ret(sys_close(fd)); }
ssize_t read(int fd, void *buf, size_t n) {
    if (fd == 0) { extern int console_getc(void); int c = console_getc(); if (c < 0) return 0; *(char *)buf = (char)c; return 1; }
    int64_t r = sys_pread(fd, buf, n); if (r < 0) { errno = (int)-r; return -1; } return (ssize_t)r;
}
ssize_t write(int fd, const void *buf, size_t n) {
    if (fd == 1) { extern void console_write(const char *s, size_t n); console_write((const char *)buf, n); return (ssize_t)n; }
    int64_t r = sys_pwrite(fd, buf, n); if (r < 0) { errno = (int)-r; return -1; } return (ssize_t)r;
}
off_t lseek(int fd, off_t off, int whence) { int64_t r = sys_lseek(fd, off, whence); if (r < 0) { errno = (int)-r; return -1; } return (off_t)r; }
int ftruncate(int fd, off_t size) { return ret(sys_ftruncate(fd, (uint64_t)size)); }
int unlink(const char *path) { return ret(sys_unlink(path)); }
int rmdir(const char *path) { return ret(sys_rmdir(path)); }
int chdir(const char *path) { return ret(sys_chdir(path)); }
char *getcwd(char *buf, size_t cap) { return sys_getcwd(buf, cap) < 0 ? 0 : buf; }
int mkdir(const char *path, unsigned mode) { (void)mode; return ret(sys_mkdir(path)); }

static void stat_fill(struct stat *st, const smol_stat_t *s) {
    st->st_size = s->size; st->st_mtime = (time_t)s->mtime; st->st_readonly = s->readonly;
    st->st_mode = (s->is_dir ? S_IFDIR : S_IFREG) | (s->readonly ? 0444 : 0666);
}
int stat(const char *path, struct stat *st) { smol_stat_t s; int r = sys_stat(path, &s); if (r < 0) { errno = -r; return -1; } stat_fill(st, &s); return 0; }
int fstat(int fd, struct stat *st) { smol_stat_t s; int r = sys_fstat(fd, &s); if (r < 0) { errno = -r; return -1; } stat_fill(st, &s); return 0; }

struct _DIR { char path[260]; unsigned idx; struct dirent ent; };
DIR *opendir(const char *path) {
    smol_stat_t s;
    int r = sys_stat(path, &s);
    if (r < 0) { errno = -r; return 0; }
    if (!s.is_dir) { errno = ENOTDIR; return 0; }
    DIR *d = (DIR *)calloc(1, sizeof(DIR));
    if (!d) return 0;
    strncpy(d->path, path, sizeof(d->path) - 1);
    return d;
}
struct dirent *readdir(DIR *d) {
    if (!d) return 0;
    smol_dirent_t e;
    int r = sys_readdir(d->path, d->idx, &e);
    if (r != 0) { if (r < 0) errno = -r; return 0; }
    d->idx++;
    memset(&d->ent, 0, sizeof(d->ent));
    strncpy(d->ent.d_name, e.name, 255);
    d->ent.d_type = e.is_dir ? DT_DIR : DT_REG;
    d->ent.d_size = ((unsigned long)e.size_hi << 32) | e.size_lo;
    d->ent.d_mtime = e.mtime;
    return &d->ent;
}
void rewinddir(DIR *d) { if (d) d->idx = 0; }
int closedir(DIR *d) { free(d); return 0; }
