#ifndef _UNISTD_H
#define _UNISTD_H
#include <stddef.h>
unsigned sleep(unsigned seconds);
int usleep(unsigned long usec);
int getpid(void);
void _exit(int code) __attribute__((noreturn));
#endif
