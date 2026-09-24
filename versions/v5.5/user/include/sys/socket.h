#ifndef _SYS_SOCKET_H
#define _SYS_SOCKET_H
#include <stddef.h>
#include <stdint.h>
#include <unistd.h>
typedef unsigned socklen_t;
typedef uint16_t sa_family_t;
struct sockaddr { sa_family_t sa_family; char sa_data[14]; };
#define AF_INET     2
#define PF_INET     AF_INET
#define SOCK_STREAM 1
#define SOCK_DGRAM  2
#define MSG_DONTWAIT 0x40
#define MSG_PEEK     0x02
#define SHUT_RD 0
#define SHUT_WR 1
#define SHUT_RDWR 2
int     socket(int domain, int type, int protocol);
int     bind(int fd, const struct sockaddr *addr, socklen_t len);
int     listen(int fd, int backlog);
int     accept(int fd, struct sockaddr *addr, socklen_t *len);
int     connect(int fd, const struct sockaddr *addr, socklen_t len);
ssize_t send(int fd, const void *buf, size_t n, int flags);
ssize_t recv(int fd, void *buf, size_t n, int flags);
ssize_t sendto(int fd, const void *buf, size_t n, int flags, const struct sockaddr *to, socklen_t tolen);
ssize_t recvfrom(int fd, void *buf, size_t n, int flags, struct sockaddr *from, socklen_t *fromlen);
int     shutdown(int fd, int how);
int     getpeername(int fd, struct sockaddr *addr, socklen_t *len);
#endif
