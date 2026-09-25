// SmolOS — network settings and the mDNS responder (v5.5).
#ifndef SMOLOS_NETCFG_H
#define SMOLOS_NETCFG_H
#include "cmdshell.h"

void netcfg_init(void);                    // after fs_init and net_proto_init
void netcfg_command(cmd_ctx_t *c, int argc, char **argv);   // the Terminal's `net`
int  netcfg_mdns(void);

void mdns_set_enabled(int on);             // answers <computer name>.local on the LAN
const char *mdns_name(void);               // "smolos.local"
void mdns_name_changed(void);              // the computer name changed: probe and announce again
#endif
