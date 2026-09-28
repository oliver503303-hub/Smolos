// SmolOS network daemons (sshd, smbd) — the operating-system calls they use.
//
// plat_smol.c implements them with SmolOS system calls. tools/daemon_host.c
// implements the same functions with POSIX, so both daemons can also be
// built and tested on a Linux host against the real OpenSSH client and
// smbclient (and fuzzed there) before they run inside SmolOS.
#ifndef SMOL_PLAT_H
#define SMOL_PLAT_H
#include <stddef.h>
#include <stdint.h>

#define PLAT_EAGAIN 11

#define PLAT_IN  1
#define PLAT_OUT 4
#define PLAT_HUP 16
typedef struct { int fd; int events; int revents; } plat_poll_t;

typedef struct {
    char     computer[32];
    char     user[32];          // v5.4: the user the daemon acts as ("" = SYSTEM)
    int      has_password;
    uint32_t ip;                // host order
    int      entropy_ready;
} plat_identity_t;

void     plat_daemon(const char *tag);                  // no console; output to the serial log
int      plat_listen(uint16_t port);                    // listening fd, or negative
int      plat_accept(int lfd, uint32_t *ip, uint16_t *port);   // fd, -PLAT_EAGAIN, or negative
long     plat_recv(int fd, void *buf, size_t n);        // >0, 0 = peer closed, -PLAT_EAGAIN, <0 error
long     plat_send(int fd, const void *buf, size_t n);  // >0, -PLAT_EAGAIN, <0 error
void     plat_close(int fd);
int      plat_poll(plat_poll_t *p, int n, int timeout_ms);
uint64_t plat_ms(void);                                 // milliseconds since boot
void     plat_sleep_ms(unsigned ms);
void     plat_random(void *buf, size_t n);              // kernel CSPRNG
int      plat_auth(const char *user, const char *pw);   // v5.4: the account's uid (>= 1000), -1 wrong, -2 no password

// v5.4: accounts. The daemons run as SYSTEM; while they work for a
// logged-in client they act as that user (plat_become), and the kernel
// holds every file call to that user's rights.
#define PLAT_UID_SYSTEM 0u
#define PLAT_UID_NOBODY 1u
typedef struct {
    uint32_t uid;
    int      admin, has_password, has_share_password;
    char     name[32];
    char     home[64];          // "/Users/<name>" (canonical form, what the file calls take)
} plat_user_t;
uint32_t plat_become(uint32_t uid);                     // act as uid from now on; returns the previous one
int      plat_user(const char *name, plat_user_t *u);   // 0, or -1: no such account
int      plat_share_hash(const char *name, uint8_t hash[16]);   // uid, or -1 (no account / no sharing password)
#define PLAT_ACC_DELETE 8
#define PLAT_ACC_WRITE  4
int      plat_access(const char *path, int op);          // 0 if the user we act as may, else -PLAT_EACCES
long     plat_shell(const char *line, char *out, size_t cap, char *cwd);   // one shell command
void     plat_identity(plat_identity_t *id);
void     plat_status(const char *text);                 // one line for Network Services
void     plat_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void     plat_time_str(char *out, size_t cap);          // "2026-09-22 19:40:01" (local time)
uint32_t plat_unix_time(void);

// whole files and folders ("/system/ssh/sshd.cfg")
long     plat_read_file(const char *path, void *buf, size_t cap);   // bytes or negative
int      plat_write_file(const char *path, const void *buf, size_t n);
int      plat_append_file(const char *path, const char *text, size_t rotate_at);   // rotates to *.old
int      plat_mkdir(const char *path);

// file access for the file-sharing server (smbd); errors are negative
#define PLAT_O_RDONLY 0x0000
#define PLAT_O_WRONLY 0x0001
#define PLAT_O_RDWR   0x0002
#define PLAT_O_CREAT  0x0040
#define PLAT_O_EXCL   0x0080
#define PLAT_O_TRUNC  0x0200
#define PLAT_ENOENT  2
#define PLAT_EACCES  13
#define PLAT_EEXIST  17
#define PLAT_ENOTDIR 20
#define PLAT_EISDIR  21
#define PLAT_ENOSPC  28
#define PLAT_ENOTEMPTY 39
typedef struct { uint64_t size; uint32_t mtime; int is_dir; int readonly; } plat_stat_t;
typedef struct { char name[256]; uint64_t size; uint32_t mtime; int is_dir; } plat_dirent_t;
int      plat_open(const char *path, int flags);
int      plat_fclose(int fd);
long     plat_pread(int fd, void *buf, size_t n, uint64_t off);
long     plat_pwrite(int fd, const void *buf, size_t n, uint64_t off);
int      plat_ftruncate(int fd, uint64_t size);
int      plat_stat(const char *path, plat_stat_t *st);
int      plat_readdir(const char *path, uint32_t index, plat_dirent_t *d);   // 0 entry, 1 end, <0 error
int      plat_rmdir(const char *path);
int      plat_unlink(const char *path);
int      plat_rename(const char *from, const char *to);
uint64_t plat_disk_total(void);
uint64_t plat_disk_free(void);
// v5.7 (Server Edition): the size and free space of the volume `path` is on
// (C:, or a disk under C:\Volumes); C:'s when the kernel does not know it
void plat_vol_space(const char *path, uint64_t *total, uint64_t *free);

// v5.5: for the web admin (webadmind)
typedef struct {
    uint64_t ticks, idle_ticks;             // 100 Hz
    uint64_t net_rx_bytes, net_tx_bytes, net_rx_packets, net_tx_packets;
    uint64_t disk_read_sectors, disk_write_sectors, disk_reads, disk_writes;
    uint64_t mem_total, mem_free, heap_used, heap_total, vol_total, vol_free;
    uint32_t procs, tasks, tcp_conns, tcp_listen;
    uint32_t ip, mask, gateway, dns, addr_source, link_up, desktop, edition;
    uint32_t vol_on_disk;                   // 0: C: is a RAM disk (no IDE disk found)
    uint32_t cores;                         // v5.6: cores running
    uint64_t boot_unix;
    uint64_t core_busy[8], core_all[8];     // v5.6 Phase 5: each core's time since the start (busy, all)
    uint64_t mem_cache, mem_programs, swap_total, swap_used;   // v5.6 Phase 6 (bytes)
    char     cpu[48];
} plat_stats_t;
void     plat_stats(plat_stats_t *s);
long     plat_klog(uint64_t *pos, char *buf, size_t cap);   // whole log lines "ticks\ttext\n"; <0 error
// accounts: op and results as SYS_ACCOUNT (include/smolos/abi.h, SMOL_ACCT_*)
long     plat_account(int op, const char *a, const char *b, const char *c, long n);
int      plat_user_at(int i, plat_user_t *u);            // 0, or 1 past the end
#endif
