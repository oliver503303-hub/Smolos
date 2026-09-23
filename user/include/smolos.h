// SmolOS-specific extras for C programs (beyond the standard headers).
#ifndef _SMOLOS_H
#define _SMOLOS_H
#include <stddef.h>
// Console window used by stdin/stdout. Created on first use.
void console_set_title(const char *title);
int  console_open(void);                 // force it open now
void console_clear(void);
// Start another program from the app pack: returns its pid or -1.
int  smol_spawn(const char *exe, const char *arg);
int  smol_wait(int pid, int *status);
// Milliseconds since boot.
unsigned long smol_ticks_ms(void);
// v5.0 network: IPs and ports in host order.
typedef struct { unsigned ip, mask, gateway, dns; unsigned link_up, present; unsigned char mac[6]; } smol_netinfo_user_t;
int  smol_netinfo(smol_netinfo_user_t *out);
int  smol_resolve(const char *host, unsigned *ip);      // 0 ok
void smol_ip_str(unsigned ip, char *out, int cap);
// v5.1 background programs (network services). After smol_daemon() the
// program never opens a console window: stdout/stderr go to the serial
// log as "[tag] line" and stdin reads end of file at once.
void smol_daemon(const char *tag);
int  smol_is_daemon(void);
// Random bytes from the kernel CSPRNG (ChaCha20, see src/kernel/rand.c).
void smol_random(void *buf, size_t n);
#endif
