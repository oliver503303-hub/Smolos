// SmolOS libc — BSD sockets over the v5.0 socket syscalls.
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include "smolos.h"
#include "syscall.h"

int h_errno;
static int ret(int64_t r) { if (r < 0) { errno = (int)-r; return -1; } return (int)r; }

int socket(int domain, int type, int protocol) {
    (void)protocol;
    if (domain != AF_INET || (type != SOCK_STREAM && type != SOCK_DGRAM)) { errno = EINVAL; return -1; }
    return ret(sys_socket(type));
}
static int addr_in(const struct sockaddr *a, socklen_t len, uint32_t *ip, uint16_t *port) {
    if (!a || len < sizeof(struct sockaddr_in)) { errno = EINVAL; return -1; }
    const struct sockaddr_in *in = (const struct sockaddr_in *)a;
    *ip = ntohl(in->sin_addr.s_addr); *port = ntohs(in->sin_port);
    return 0;
}
static void addr_out(struct sockaddr *a, socklen_t *len, uint32_t ip, uint16_t port) {
    if (!a || !len || *len < sizeof(struct sockaddr_in)) return;
    struct sockaddr_in *in = (struct sockaddr_in *)a;
    memset(in, 0, sizeof(*in));
    in->sin_family = AF_INET; in->sin_port = htons(port); in->sin_addr.s_addr = htonl(ip);
    *len = sizeof(*in);
}
int bind(int fd, const struct sockaddr *addr, socklen_t len) {
    uint32_t ip; uint16_t port;
    if (addr_in(addr, len, &ip, &port) < 0) return -1;
    return ret(sys_bind(fd, port));
}
int listen(int fd, int backlog) { return ret(sys_listen(fd, backlog)); }
int accept(int fd, struct sockaddr *addr, socklen_t *len) {
    smol_sockaddr_t p;
    int r = sys_accept(fd, &p, 0);
    if (r < 0) { errno = -r; return -1; }
    addr_out(addr, len, p.ip, p.port);
    return r;
}
int connect(int fd, const struct sockaddr *addr, socklen_t len) {
    uint32_t ip; uint16_t port;
    if (addr_in(addr, len, &ip, &port) < 0) return -1;
    return ret(sys_connect(fd, ip, port));
}
ssize_t send(int fd, const void *buf, size_t n, int flags) { int64_t r = sys_send(fd, buf, n, flags); if (r < 0) { errno = (int)-r; return -1; } return (ssize_t)r; }
ssize_t recv(int fd, void *buf, size_t n, int flags) { int64_t r = sys_recv(fd, buf, n, flags); if (r < 0) { errno = (int)-r; return -1; } return (ssize_t)r; }
ssize_t sendto(int fd, const void *buf, size_t n, int flags, const struct sockaddr *to, socklen_t tolen) {
    (void)flags;
    if (!to) return send(fd, buf, n, flags);
    uint32_t ip; uint16_t port;
    if (addr_in(to, tolen, &ip, &port) < 0) return -1;
    smol_sockaddr_t a = { ip, port, 0 };
    int64_t r = sys_sendto(fd, buf, n, &a);
    if (r < 0) { errno = (int)-r; return -1; }
    return (ssize_t)r;
}
ssize_t recvfrom(int fd, void *buf, size_t n, int flags, struct sockaddr *from, socklen_t *fromlen) {
    smol_sockaddr_t a;
    int64_t r = sys_recvfrom(fd, buf, n, &a, flags);
    if (r < 0) { errno = (int)-r; return -1; }
    addr_out(from, fromlen, a.ip, a.port);
    return (ssize_t)r;
}
int shutdown(int fd, int how) { (void)fd; (void)how; return 0; }
int getpeername(int fd, struct sockaddr *addr, socklen_t *len) { (void)fd; (void)addr; (void)len; errno = ENOSYS; return -1; }

// ---- inet ----
int inet_aton(const char *s, struct in_addr *out) {
    unsigned parts[4] = {0, 0, 0, 0}; int n = 0;
    const char *p = s;
    for (;;) {
        if (*p < '0' || *p > '9') return 0;
        unsigned v = 0;
        while (*p >= '0' && *p <= '9') { v = v * 10 + (unsigned)(*p - '0'); if (v > 255) return 0; p++; }
        parts[n++] = v;
        if (*p == '.' && n < 4) { p++; continue; }
        break;
    }
    if (*p || n != 4) return 0;
    out->s_addr = htonl((parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3]);
    return 1;
}
in_addr_t inet_addr(const char *s) { struct in_addr a; return inet_aton(s, &a) ? a.s_addr : INADDR_NONE; }
char *inet_ntoa(struct in_addr in) {
    static char buf[20];
    uint32_t ip = ntohl(in.s_addr);
    snprintf(buf, sizeof(buf), "%u.%u.%u.%u", (ip >> 24) & 255, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
    return buf;
}
void smol_ip_str(unsigned ip, char *out, int cap) { snprintf(out, (size_t)cap, "%u.%u.%u.%u", (ip >> 24) & 255, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255); }

// ---- netdb ----
struct hostent *gethostbyname(const char *name) {
    static struct hostent he; static struct in_addr addr; static char *list[2]; static char hname[128];
    uint32_t ip = 0;
    struct in_addr lit;
    if (inet_aton(name, &lit)) ip = ntohl(lit.s_addr);
    else {
        int r = sys_resolve(name, &ip);
        if (r < 0) { h_errno = r == -2 ? HOST_NOT_FOUND : TRY_AGAIN; return 0; }
    }
    addr.s_addr = htonl(ip);
    list[0] = (char *)&addr; list[1] = 0;
    strncpy(hname, name, sizeof(hname) - 1);
    he.h_name = hname; he.h_aliases = list + 1; he.h_addrtype = AF_INET; he.h_length = 4; he.h_addr_list = list;
    return &he;
}
int smol_resolve(const char *host, unsigned *ip) { struct hostent *h = gethostbyname(host); if (!h) return -1; *ip = ntohl(((struct in_addr *)h->h_addr)->s_addr); return 0; }
int smol_netinfo(smol_netinfo_user_t *out) {
    smol_netinfo_t ni;
    if (sys_netinfo(&ni) < 0) return -1;
    out->ip = ni.ip; out->mask = ni.mask; out->gateway = ni.gateway; out->dns = ni.dns;
    out->link_up = ni.link_up; out->present = ni.present; memcpy(out->mac, ni.mac, 6);
    return 0;
}
