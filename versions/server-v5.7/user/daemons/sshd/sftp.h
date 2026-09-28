// SmolOS SSH server — file transfer over SSH: the SFTP subsystem
// (sftp.c, what "sftp" and modern "scp" use) and the classic scp
// protocol (scp.c, "scp -O" and old clients).
//
// Both are fed the bytes of their SSH channel and write their replies
// through xfer_io_t. The caller keeps them from overrunning its buffers:
// *_run() only works while `room` bytes of output space are free, and
// input is only accepted up to the channel window the caller gave out.
#ifndef SMOL_SFTP_H
#define SMOL_SFTP_H
#include <stddef.h>
#include <stdint.h>

typedef struct {
    void (*out)(void *ctx, const void *p, size_t n);   // channel data to the client
    void (*log)(void *ctx, const char *msg);           // one line for the server log
    void *ctx;
    const char *user;                                   // who logged in (for listings)
    const char *home;                                   // v5.4: their home folder ("/Users/<name>"): where relative paths start
} xfer_io_t;

// The largest reply one request can produce (a 32 KiB read plus headers,
// or one batch of directory entries). *_run() needs this much room.
#define XFER_MAX_REPLY  (40 * 1024)
// The most channel input either protocol buffers (the caller's window).
#define XFER_IN_MAX     (128 * 1024)

// Paths: "/" is C:\. Both protocols resolve what the client sends with
// xfer_path(): "\" or "/" separators, "." and ".." resolved by name
// (never above C:\), an optional "C:" in front; relative paths start in
// the user's home folder (v5.4). C:\system (passwords, keys, settings)
// is never reachable, as in file sharing. The kernel checks every file
// call against the logged-in user's rights as well.
#define XFER_EINVAL 22
int  xfer_path(const char *in, const char *cwd, char *out, size_t cap);   // 0, -PLAT_EACCES, -XFER_EINVAL
int  xfer_hidden(const char *path);                                       // inside C:\system?

typedef struct sftp sftp_t;
sftp_t *sftp_new(const xfer_io_t *io);
void    sftp_free(sftp_t *s);
int     sftp_input(sftp_t *s, const uint8_t *d, size_t n);   // 0, or -1: more than XFER_IN_MAX waiting
size_t  sftp_buffered(const sftp_t *s);
int     sftp_run(sftp_t *s, size_t room);                    // 0 ok, -1 protocol error (end the session)

typedef struct scp scp_t;
// cmd is the exec'd command line ("scp -t -- dir"); NULL if it is not a
// usable scp command (the reason is logged).
scp_t  *scp_new(const xfer_io_t *io, const char *cmd);
void    scp_free(scp_t *s);
int     scp_input(scp_t *s, const uint8_t *d, size_t n);
size_t  scp_buffered(const scp_t *s);
void    scp_eof(scp_t *s);                                   // the client sent EOF
int     scp_run(scp_t *s, size_t room);                      // 0 working, 1 finished
int     scp_exit_code(const scp_t *s);
#endif
