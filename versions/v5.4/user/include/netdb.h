#ifndef _NETDB_H
#define _NETDB_H
#include <netinet/in.h>
struct hostent {
    char  *h_name;
    char **h_aliases;
    int    h_addrtype;
    int    h_length;
    char **h_addr_list;
};
#define h_addr h_addr_list[0]
struct hostent *gethostbyname(const char *name);
extern int h_errno;
#define HOST_NOT_FOUND 1
#define TRY_AGAIN      2
// SmolOS extras (smolos.h has the raw forms)
#endif
