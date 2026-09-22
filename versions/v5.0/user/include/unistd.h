#ifndef _UNISTD_H
#define _UNISTD_H
#include <stddef.h>
#include <stdint.h>
typedef long ssize_t;
typedef long off_t;
#define STDIN_FILENO  0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2
unsigned sleep(unsigned seconds);
int      usleep(unsigned long usec);
int      getpid(void);
void     _exit(int code) __attribute__((noreturn));
// v5.0 files
int      close(int fd);
ssize_t  read(int fd, void *buf, size_t n);
ssize_t  write(int fd, const void *buf, size_t n);
off_t    lseek(int fd, off_t off, int whence);
int      ftruncate(int fd, off_t size);
int      unlink(const char *path);
int      rmdir(const char *path);
int      chdir(const char *path);
char    *getcwd(char *buf, size_t cap);
#endif
