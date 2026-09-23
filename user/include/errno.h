#ifndef _ERRNO_H
#define _ERRNO_H
extern int errno;
#define EPERM   1
#define ENOENT  2
#define EIO     5
#define EBADF   9
#define ENOMEM  12
#define EACCES  13
#define EBUSY   16
#define EEXIST  17
#define EINVAL  22
#define ENFILE  23
#define EMFILE  24
#define ENOSPC  28
#define ERANGE  34
#define ENOSYS  38
#define ENOTDIR 20
#define EISDIR 21
#define ENOTEMPTY 39
#define ENAMETOOLONG 36
#define EAGAIN 11
#define EWOULDBLOCK 11
#define EADDRINUSE 98
#define ENETDOWN 100
#define ECONNRESET 104
#define ENOTCONN 107
#define ETIMEDOUT 110
#define ECONNREFUSED 111
#define EHOSTUNREACH 113
#endif
