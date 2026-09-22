#ifndef _NETINET_IN_H
#define _NETINET_IN_H
#include <stdint.h>
typedef uint16_t in_port_t;
typedef uint32_t in_addr_t;
struct in_addr { in_addr_t s_addr; };              // network byte order
struct sockaddr_in {
    uint16_t       sin_family;
    in_port_t      sin_port;                       // network byte order
    struct in_addr sin_addr;
    uint8_t        sin_zero[8];
};
#define INADDR_ANY       0u
#define INADDR_LOOPBACK  0x7F000001u
#define INADDR_NONE      0xFFFFFFFFu
#define IPPROTO_TCP 6
#define IPPROTO_UDP 17
static inline uint16_t htons(uint16_t v) { return (uint16_t)((v >> 8) | (v << 8)); }
static inline uint16_t ntohs(uint16_t v) { return htons(v); }
static inline uint32_t htonl(uint32_t v) { return ((v >> 24) & 0xFF) | ((v >> 8) & 0xFF00) | ((v << 8) & 0xFF0000) | (v << 24); }
static inline uint32_t ntohl(uint32_t v) { return htonl(v); }
#endif
