// SmolOS Server — the web admin (webadmind): shared declarations.
#ifndef WA_H
#define WA_H
#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>
#include "plat.h"

// ---------------------------------------------------------------- buffers
typedef struct { char *p; size_t n, cap; int bad; } bb_t;
void bb_put(bb_t *b, const void *d, size_t n);
void bb_str(bb_t *b, const char *s);
void bb_fmt(bb_t *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void bb_free(bb_t *b);
void bb_json_str(bb_t *b, const char *s);          // "..." with JSON escapes (invalid UTF-8 -> U+FFFD)
void bb_json_kv(bb_t *b, const char *k, const char *v);   // "k":"v",
void bb_json_ki(bb_t *b, const char *k, long long v);     // "k":v,
void bb_json_end(bb_t *b, char close);             // drop a trailing ',' and add close
int  url_decode(const char *in, size_t n, char *out, size_t cap, int plus);   // -1 bad
int  form_get(const char *body, const char *key, char *out, size_t cap);      // 1 found, 0 no, -1 bad
long form_int(const char *body, const char *key, long def);
void ip_str(uint32_t ip, char *out, size_t cap);
int  parse_u64(const char *v, uint64_t *out);         // digits only: 0, or -1
int  ieq(const char *a, const char *b);
int  ct_eq(const char *a, const char *b);          // constant time for equal lengths
void rand_hex(char *out, int bytes);               // 2*bytes hex chars + NUL

// ---------------------------------------------------------------- settings
typedef struct {
    int http_port, https_port;
    int redirect;              // plain HTTP sends everyone to HTTPS once set up
    int timeout_min;           // sessions end after this many idle minutes
    int attempts;              // failed sign-ins from one address before a pause
    int pause_min;
    char hosts[256];           // extra host names allowed in Host: (comma separated)
} wa_cfg_t;
extern wa_cfg_t g_cfg;
void cfg_load(void);
int  cfg_save(void);

// ---------------------------------------------------------------- requests
#define HEAD_CAP 8192
typedef struct {
    char method[8];
    char path[512];            // decoded, without the query
    char query[1024];          // raw
    char host[128];            // Host: without the port
    int  host_port;            // 0 = none given (the scheme's own)
    char sid[8][80];           // every value of our cookie (g_sid_name)
    int  nsid;
    char csrf[80];             // X-CSRF-Token
    char origin[160];
    char ctype[96];
    char inm[64];              // If-None-Match
    char range[64];
    uint64_t clen;
    int has_clen, chunked, gzip_ok, keep;
} req_t;

typedef struct session session_t;

enum { BM_NONE, BM_MEM, BM_FILE, BM_DISCARD };
typedef struct conn {
    int fd, tls;
    uint32_t ip;
    uint64_t start, last;
    int requests, handshook, closing;
    struct tlsst *t;           // TLS engine (HTTPS connections)
    uint8_t pend[4096];        // plain: received, not taken yet
    size_t pend_n, pend_off;
    uint8_t tx[8192];          // plain: produced, not sent yet
    size_t tx_n, tx_off;
    int state;
    char head[HEAD_CAP + 1];
    size_t head_n;
    req_t rq;
    uint64_t body_left;
    int body_mode;
    bb_t body;                 // BM_MEM
    size_t body_max;
    int body_fd;               // BM_FILE: the file being written
    uint64_t body_off;
    int body_err;
    uint32_t body_uid;         // the user the upload writes as
    char body_path[300];       // where it goes (for the answer)
    int body_kind;             // what to do when it is complete
    int body_update;           // v5.5: the body is an update file (update.c)
    session_t *sess;
    // the response
    bb_t out;
    size_t out_off;
    const uint8_t *asset;
    size_t asset_left;
    int file;
    uint64_t file_off, file_left;
    int keep;
    int linger;                // the request was not read to its end: read (and drop) the rest before closing
    int after;                 // AFTER_* once the response went out
} conn_t;
enum { AFTER_NONE, AFTER_SHUTDOWN, AFTER_RESTART };

// response helpers (webadmind.c)
void resp_begin(conn_t *c, int status, const char *ctype, uint64_t len, const char *extra);
void resp_json(conn_t *c, int status, bb_t *body);        // takes body (frees it)
void resp_ok(conn_t *c);                                  // {"ok":true}
void resp_err(conn_t *c, int status, const char *msg);    // {"error":msg}
void resp_redirect(conn_t *c, const char *location);
void wa_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

// ---------------------------------------------------------------- sessions (api.c)
struct session {
    int used;
    char token[65], csrf[65];
    uint32_t uid;
    char user[32];
    uint32_t ip;
    uint64_t created, last;    // ms
};
session_t *session_find(conn_t *c);                       // the signed-in Administrator, or 0
extern char g_sid_name[24];                               // the cookie: smolos_sid_<8 hex, new at each start>

// ---------------------------------------------------------------- the API (api.c)
int  api_setup_done(void);                 // 1 accounts exist
void api_route(conn_t *c);                 // a complete request (body in c->body)
int  api_body_plan(conn_t *c);             // after the head: how to take the body; 0 ok, -1 answered
void api_body_done(conn_t *c);             // a streamed upload is complete
void api_tick(uint64_t now);               // once a second: samples, the log

// ---------------------------------------------------------------- updates (update.c)
int  api_update_plan(conn_t *c, session_t *s);   // POST /webapi/update: the file goes to C:\system\update.sup
void api_update_done(conn_t *c);                 // uploaded: check it, describe it
void api_update_apply(conn_t *c, session_t *s);  // POST /webapi/update/apply: install it, then restart
void api_update_discard(conn_t *c, session_t *s); // POST /webapi/update/discard: remove it
void api_init(void);
extern char g_my_name[32];

// ---------------------------------------------------------------- embedded UI (ui_assets.c)
typedef struct { const char *path, *type, *etag; const uint8_t *gz; size_t gz_len; } wa_asset_t;
extern const wa_asset_t wa_assets[];
extern const int wa_asset_count;

// ---------------------------------------------------------------- TLS (cert.c)
int  cert_init(void);                      // load or make C:\system\webadmin\cert.pem
int  tls_conn_new(conn_t *c);              // 0 ok
void tls_conn_free(conn_t *c);
extern char g_cert_fp[100];
#endif
