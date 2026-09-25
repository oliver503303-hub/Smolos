// SmolOS SSH server — the classic scp protocol ("scp -O", and scp
// clients older than OpenSSH 9.0, which run "scp -t" / "scp -f" on the
// server instead of using SFTP).
//
//   scp -t [-r] [-p] [-d] [--] TARGET    the client sends files to us
//   scp -f [-r] [-p] [--] PATH...        we send files to the client
//
// The protocol (OpenSSH's scp.c is the only definition): control lines
// "C<mode> <size> <name>\n" (a file follows), "D<mode> 0 <name>\n" (enter
// a folder), "E\n" (leave it), "T<mtime> 0 <atime> 0\n" (times for the
// next item); every step is answered with one byte, 0 = ok, 1 = error
// (a message line follows, the transfer goes on), 2 = fatal. Paths go
// through xfer_path() like SFTP's, so C:\system stays out of reach and
// names coming from the client cannot contain folders or "..".
// A "*" or "?" in the last part of a -f path matches names in its folder
// (the job a shell does for scp on Unix).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "plat.h"
#include "sftp.h"

#define LINE_MAX_   1100
#define MAX_DEPTH   16
#define CHUNK       16384
#define PATH_CAP    260
#define MAX_ARGS    16

enum { M_SINK, M_SOURCE };
enum {
    // sink
    K_LINE, K_DATA, K_DATA_END,
    // source
    S_WAIT_START, S_NEXT, S_WAIT_ACK, S_SEND_DATA,
    X_DONE,
};
enum { AFTER_TIME_FILE, AFTER_TIME_DIR, AFTER_HDR_FILE, AFTER_DATA, AFTER_DIR, AFTER_END };

typedef struct { char path[PATH_CAP]; uint32_t idx; } level_t;

struct scp {
    xfer_io_t io;
    int       mode, recursive, preserve, target_dir;
    int       state, errors, eof, exit_code;
    uint8_t  *in; size_t in_n;
    char      line[LINE_MAX_]; size_t line_n;
    // sink
    char      target[PATH_CAP];
    level_t   lv[MAX_DEPTH]; int depth, base;   // folders entered with D (lv[0] = target folder)
    int       fd; uint64_t left, size; int write_err; char cur[PATH_CAP];
    // source
    char     *args[MAX_ARGS]; int nargs, argi;
    // pattern expansion of args[argi]
    int       glob_on; char glob_dir[PATH_CAP], glob_pat[PATH_CAP]; uint32_t glob_idx;
    int       after;                            // what the awaited ack is for
    char      pend_item[PATH_CAP]; int pend_is_dir;   // item whose header follows its T line
    uint64_t  sent;
    uint64_t  files, bytes;
};
// v5.4: relative paths start in the user's home folder
#define HOME(s) ((s)->io.home && (s)->io.home[0] ? (s)->io.home : "/")


static void out(scp_t *s, const void *p, size_t n) { s->io.out(s->io.ctx, p, n); }
static void ok(scp_t *s) { uint8_t z = 0; out(s, &z, 1); }
static void logm(scp_t *s, const char *fmt, const char *a, const char *b) {
    char m[PATH_CAP * 2 + 64];
    snprintf(m, sizeof(m), fmt, a, b ? b : "");
    s->io.log(s->io.ctx, m);
}
// "\1scp: <what>: <why>\n": the client prints it and goes on
static void warn(scp_t *s, const char *what, const char *why) {
    char m[PATH_CAP + 96];
    int n = snprintf(m, sizeof(m), "\001scp: %s: %s\n", what, why);
    if (n > (int)sizeof(m) - 1) { n = (int)sizeof(m) - 1; m[n - 1] = '\n'; }
    out(s, m, (size_t)n);
    s->errors++;
}
static const char *why(int err) {
    switch (-err) {
        case PLAT_ENOENT: return "No such file or directory";
        case PLAT_EACCES: return "Permission denied";
        case PLAT_EEXIST: return "File exists";
        case PLAT_ENOTDIR: return "Not a directory";
        case PLAT_EISDIR: return "Is a directory";
        case PLAT_ENOSPC: return "No space left on device";
        case XFER_EINVAL: return "Not a valid file name on SmolOS";
        default: return "Failure";
    }
}
static void join(char *out_, size_t cap, const char *dir, const char *name) {
    snprintf(out_, cap, "%s/%s", strcmp(dir, "/") ? dir : "", name);
}
static int ieqc(char a, char b) {
    if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
    if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
    return a == b;
}
// "*" and "?" (case does not matter, as on FAT). v5.4: iterative, going
// back only to the last "*": time grows with length x length, never
// exponentially ("*a*a*a*a*b" against a long name froze the server).
static int match(const char *p, const char *n) {
    const char *star = 0, *resume = 0;
    while (*n) {
        if (*p == '*') { star = p++; resume = n; continue; }
        if (*p && (*p == '?' || ieqc(*p, *n))) { p++; n++; continue; }
        if (!star) return 0;
        p = star + 1; n = ++resume;
    }
    while (*p == '*') p++;
    return !*p;
}

// ------------------------------------------------------------------ command line
// Splits at spaces; '...' and "..." group (backslashes stay: they are
// folder separators on SmolOS).
static int split(char *s, char **argv, int max) {
    int n = 0;
    char *o = s;
    while (*s) {
        while (*s == ' ' || *s == '\t') s++;
        if (!*s) break;
        if (n == max) return -1;
        argv[n++] = o;
        while (*s && *s != ' ' && *s != '\t') {
            if (*s == '\'' || *s == '"') {
                char q = *s++;
                while (*s && *s != q) *o++ = *s++;
                if (*s != q) return -1;
                s++;
            } else *o++ = *s++;
        }
        if (*s) s++;
        *o++ = 0;
    }
    return n;
}

scp_t *scp_new(const xfer_io_t *io, const char *cmd) {
    scp_t *s = (scp_t *)calloc(1, sizeof(*s));
    if (!s) return 0;
    s->io = *io;
    s->fd = -1;
    char *copy = strdup(cmd);
    char *argv[MAX_ARGS + 4];
    int argc = copy ? split(copy, argv, MAX_ARGS + 4) : -1;
    int dir_t = -1, i = 1;
    if (argc < 2 || strcmp(argv[0], "scp")) goto bad;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "--")) { i++; break; }
        for (const char *f = argv[i] + 1; *f; f++) {
            if (*f == 't') dir_t = M_SINK;
            else if (*f == 'f') dir_t = M_SOURCE;
            else if (*f == 'r') s->recursive = 1;
            else if (*f == 'p') s->preserve = 1;
            else if (*f == 'd') s->target_dir = 1;
            else if (*f == 'v' || *f == 'q' || *f == 'T') {}
            else goto bad;
        }
    }
    if (dir_t < 0 || i >= argc) goto bad;
    s->mode = dir_t;
    s->in = (uint8_t *)malloc(XFER_IN_MAX);
    if (!s->in) goto bad;
    if (s->mode == M_SINK) {
        if (argc - i != 1) goto bad;
        int e = xfer_path(argv[i], HOME(s), s->target, sizeof(s->target));
        if (e < 0) { s->state = X_DONE; s->exit_code = 1; warn(s, argv[i], why(e)); s->io.log(s->io.ctx, "scp: refused a copy to C:\\system or a bad name"); }
        else {
            plat_stat_t st;
            int isdir = plat_stat(s->target, &st) == 0 && st.is_dir;
            if (s->target_dir && !isdir) { s->state = X_DONE; s->exit_code = 1; warn(s, argv[i], "Not a directory"); }
            else {
                s->state = K_LINE;
                s->depth = s->base = isdir ? 1 : 0;
                if (isdir) { snprintf(s->lv[0].path, PATH_CAP, "%s", s->target); }
                ok(s);                              // ready
                logm(s, "scp: receiving into %s%s", s->target, "");
            }
        }
    } else {
        for (; i < argc && s->nargs < MAX_ARGS; i++) s->args[s->nargs++] = strdup(argv[i]);
        s->state = S_WAIT_START;
    }
    free(copy);
    return s;
bad:
    free(copy);
    if (s) { free(s->in); free(s); }
    io->log(io->ctx, "scp: not a command this server understands");
    return 0;
}

void scp_free(scp_t *s) {
    if (!s) return;
    if (s->fd >= 0) plat_fclose(s->fd);
    for (int i = 0; i < s->nargs; i++) free(s->args[i]);
    free(s->in);
    free(s);
}

int scp_input(scp_t *s, const uint8_t *d, size_t n) {
    if (n > XFER_IN_MAX - s->in_n) return -1;
    memcpy(s->in + s->in_n, d, n);
    s->in_n += n;
    return 0;
}
size_t scp_buffered(const scp_t *s) { return s->in_n; }
void scp_eof(scp_t *s) { s->eof = 1; }
int scp_exit_code(const scp_t *s) { return s->exit_code; }

static void consume(scp_t *s, size_t n) { memmove(s->in, s->in + n, s->in_n - n); s->in_n -= n; }

static void finish(scp_t *s) {
    if (s->fd >= 0) { plat_fclose(s->fd); s->fd = -1; }
    if (s->state != X_DONE) {
        char m[96];
        snprintf(m, sizeof(m), "scp: %llu file%s, %llu bytes%s", (unsigned long long)s->files, s->files == 1 ? "" : "s",
                 (unsigned long long)s->bytes, s->errors ? " (with errors)" : "");
        s->io.log(s->io.ctx, m);
    }
    s->state = X_DONE;
    s->exit_code = s->errors ? 1 : 0;
}

// Read the client's one-byte answer (and the message after 1 / 2).
// 1 = got it (*code set), 0 = need more input.
static int read_ack(scp_t *s, int *code) {
    if (s->in_n == 0) return 0;
    if (s->in[0] == 0) { consume(s, 1); *code = 0; return 1; }
    uint8_t *nl = (uint8_t *)memchr(s->in, '\n', s->in_n);
    if (!nl) { if (s->in_n > LINE_MAX_) { *code = 2; s->in_n = 0; return 1; } return 0; }
    *code = s->in[0] == 1 ? 1 : 2;
    consume(s, (size_t)(nl - s->in) + 1);
    return 1;
}

// ------------------------------------------------------------------ sink (-t)
static const char *cur_dir(scp_t *s) { return s->depth ? s->lv[s->depth - 1].path : 0; }

static int sink_name_ok(const char *n) {
    return *n && strcmp(n, ".") && strcmp(n, "..") && !strchr(n, '/') && !strchr(n, '\\');
}

static void sink_line(scp_t *s) {
    char *l = s->line;
    char kind = l[0];
    if (kind == 1 || kind == 2) {                        // the client reports an error
        logm(s, "scp: client error: %s%s", l + 1, "");
        s->errors++;
        if (kind == 2) finish(s);
        return;
    }
    if (kind == 'E') {
        if (s->depth <= s->base || l[1]) { out(s, "\002scp: unexpected E\n", 19); s->errors++; finish(s); return; }
        s->depth--;
        ok(s);
        return;
    }
    if (kind == 'T') { ok(s); return; }                  // times: accepted, not kept
    if (kind != 'C' && kind != 'D') { out(s, "\002scp: protocol error\n", 21); s->errors++; finish(s); return; }
    // "C0644 1234 name"
    char *p = l + 1;
    for (int k = 0; k < 4; k++, p++) if (*p < '0' || *p > '7') { out(s, "\002scp: bad mode\n", 15); s->errors++; finish(s); return; }
    if (*p++ != ' ') { out(s, "\002scp: protocol error\n", 21); s->errors++; finish(s); return; }
    uint64_t size = 0; int digits = 0;
    while (*p >= '0' && *p <= '9') { if (size > 0x0FFFFFFFFFFFull) break; size = size * 10 + (uint64_t)(*p++ - '0'); digits++; }
    if (!digits || *p++ != ' ') { out(s, "\002scp: bad size\n", 15); s->errors++; finish(s); return; }
    const char *name = p;
    if (!sink_name_ok(name)) { out(s, "\002scp: unexpected file name\n", 27); s->errors++; finish(s); return; }
    // where it goes: into the current folder, or the target itself
    char dest[PATH_CAP];
    int e = 0;
    if (cur_dir(s)) {
        char tmp[PATH_CAP * 2];
        join(tmp, sizeof(tmp), cur_dir(s), name);
        e = xfer_path(tmp, HOME(s), dest, sizeof(dest));
    } else snprintf(dest, sizeof(dest), "%s", s->target);
    if (kind == 'D') {
        if (!s->recursive) { warn(s, name, "Is a directory (use -r)"); finish(s); return; }
        if (e == 0) {
            plat_stat_t st;
            if (plat_stat(dest, &st) == 0) { if (!st.is_dir) e = -PLAT_ENOTDIR; }
            else { e = plat_mkdir(dest); if (e == 0) logm(s, "scp: made folder %s%s", dest, ""); }
        }
        if (e < 0 || s->depth >= MAX_DEPTH) {
            // the client would send the folder's contents next: give up
            char m[PATH_CAP + 64];
            int n = snprintf(m, sizeof(m), "\002scp: %s: %s\n", name, e < 0 ? why(e) : "Folders nested too deeply");
            out(s, m, (size_t)(n < (int)sizeof(m) ? n : (int)sizeof(m) - 1));
            s->errors++; finish(s); return;
        }
        snprintf(s->lv[s->depth].path, PATH_CAP, "%s", dest);
        s->depth++;
        ok(s);
        return;
    }
    // a file
    if (size > 0xFFFFFFFFull) e = -PLAT_ENOSPC;
    plat_stat_t st;
    if (e == 0 && plat_stat(dest, &st) == 0 && (st.is_dir || st.readonly)) e = st.is_dir ? -PLAT_EISDIR : -PLAT_EACCES;
    int fd = e < 0 ? e : plat_open(dest, PLAT_O_WRONLY | PLAT_O_CREAT | PLAT_O_TRUNC);
    if (fd < 0) { warn(s, name, why(fd)); return; }      // the client skips this file's data
    s->fd = fd; s->left = s->size = size; s->write_err = 0;
    snprintf(s->cur, sizeof(s->cur), "%s", dest);
    s->state = K_DATA;
    ok(s);
}

static void sink_step(scp_t *s) {
    for (;;) {
        if (s->state == K_LINE) {
            uint8_t *nl = (uint8_t *)memchr(s->in, '\n', s->in_n);
            if (!nl) {
                if (s->in_n >= LINE_MAX_) { out(s, "\002scp: line too long\n", 20); s->errors++; finish(s); }
                else if (s->eof) finish(s);
                return;
            }
            size_t l = (size_t)(nl - s->in);
            if (l >= LINE_MAX_ || memchr(s->in, 0, l)) { out(s, "\002scp: protocol error\n", 21); s->errors++; finish(s); return; }
            memcpy(s->line, s->in, l); s->line[l] = 0;
            consume(s, l + 1);
            sink_line(s);
            if (s->state == X_DONE) return;
        } else if (s->state == K_DATA) {
            if (s->left == 0) { s->state = K_DATA_END; continue; }
            if (s->in_n == 0) { if (s->eof) { s->errors++; finish(s); } return; }
            size_t k = s->in_n < s->left ? s->in_n : (size_t)s->left;
            for (size_t done = 0; !s->write_err && done < k;) {
                long w = plat_pwrite(s->fd, s->in + done, k - done, s->size - s->left + done);
                if (w <= 0) s->write_err = w < 0 ? (int)w : -PLAT_ENOSPC;
                else done += (size_t)w;
            }
            consume(s, k);
            s->left -= k;
        } else if (s->state == K_DATA_END) {
            // the client ends each file with a status: 0, or 1 / 2 and a message
            int b;
            if (!read_ack(s, &b)) { if (s->eof) { s->errors++; finish(s); } return; }
            plat_fclose(s->fd); s->fd = -1;
            s->state = K_LINE;
            if (b == 2) { s->errors++; plat_unlink(s->cur); finish(s); return; }
            if (b == 1) {
                // the client could not read its file: drop ours, then answer as usual
                s->errors++;
                logm(s, "scp: the client gave up on %s%s", s->cur, "");
                plat_unlink(s->cur);
                ok(s);
                continue;
            }
            if (s->write_err) { const char *n = strrchr(s->cur, '/'); warn(s, n ? n + 1 : s->cur, why(s->write_err)); continue; }
            s->files++; s->bytes += s->size;
            logm(s, "scp: received %s%s", s->cur, "");
            ok(s);
        } else return;
    }
}

// ------------------------------------------------------------------ source (-f)
static void send_header(scp_t *s, const char *path, int is_dir, uint64_t size) {
    const char *name = strrchr(path, '/');
    name = name && name[1] ? name + 1 : "C";
    char h[PATH_CAP + 48];
    int n = is_dir ? snprintf(h, sizeof(h), "D0755 0 %s\n", name)
                   : snprintf(h, sizeof(h), "C0644 %llu %s\n", (unsigned long long)size, name);
    out(s, h, (size_t)n);
}

// Start sending one item (file or folder). 1 = something was sent.
static int start_item(scp_t *s, const char *path) {
    plat_stat_t st;
    int e = plat_stat(path, &st);
    const char *shown = !strcmp(path, "/") ? "C:\\" : path;
    if (e < 0) { warn(s, shown, why(e)); return 1; }
    if (st.is_dir && !s->recursive) { warn(s, shown, "not a regular file"); return 1; }
    if (st.is_dir && s->depth >= MAX_DEPTH) { warn(s, shown, "Folders nested too deeply"); return 1; }
    snprintf(s->pend_item, sizeof(s->pend_item), "%s", path);
    s->pend_is_dir = st.is_dir;
    if (s->preserve) {
        char t[64];
        int n = snprintf(t, sizeof(t), "T%u 0 %u 0\n", st.mtime, st.mtime);
        out(s, t, (size_t)n);
        s->after = st.is_dir ? AFTER_TIME_DIR : AFTER_TIME_FILE;
        s->state = S_WAIT_ACK;
        return 1;
    }
    if (st.is_dir) {
        send_header(s, path, 1, 0);
        s->after = AFTER_DIR;
    } else {
        s->size = st.size;
        send_header(s, path, 0, st.size);
        s->after = AFTER_HDR_FILE;
    }
    s->state = S_WAIT_ACK;
    return 1;
}

// the next thing to send, in order: folder contents, then the next argument
static void source_next(scp_t *s) {
    while (s->state == S_NEXT) {
        if (s->depth > 0) {
            level_t *L = &s->lv[s->depth - 1];
            plat_dirent_t de;
            int e = plat_readdir(L->path, L->idx, &de);
            if (e != 0) {                                   // end of this folder
                s->depth--;
                out(s, "E\n", 2);
                s->after = AFTER_END;
                s->state = S_WAIT_ACK;
                return;
            }
            L->idx++;
            if (!strcmp(de.name, ".") || !strcmp(de.name, "..")) continue;
            char p[PATH_CAP * 2];
            join(p, sizeof(p), L->path, de.name);
            if (strlen(p) >= PATH_CAP || xfer_hidden(p)) continue;
            start_item(s, p);
            return;
        }
        if (s->glob_on) {
            plat_dirent_t de;
            int e = plat_readdir(s->glob_dir, s->glob_idx, &de);
            if (e != 0) { s->glob_on = 0; s->argi++; continue; }
            s->glob_idx++;
            if (!match(s->glob_pat, de.name) || !strcmp(de.name, ".") || !strcmp(de.name, "..")) continue;
            char p[PATH_CAP * 2];
            join(p, sizeof(p), s->glob_dir, de.name);
            if (strlen(p) >= PATH_CAP || xfer_hidden(p)) continue;
            start_item(s, p);
            return;
        }
        if (s->argi >= s->nargs) { finish(s); return; }
        const char *a = s->args[s->argi];
        char path[PATH_CAP];
        const char *last = a + strlen(a);
        while (last > a && last[-1] != '/' && last[-1] != '\\') last--;
        if (strchr(last, '*') || strchr(last, '?')) {
            char dir[PATH_CAP * 2];
            snprintf(dir, sizeof(dir), "%.*s", (int)(last - a), a);
            int e = xfer_path(*dir ? dir : ".", HOME(s), s->glob_dir, sizeof(s->glob_dir));
            if (e < 0 || strlen(last) >= sizeof(s->glob_pat)) { warn(s, a, why(e < 0 ? e : -XFER_EINVAL)); s->argi++; continue; }
            snprintf(s->glob_pat, sizeof(s->glob_pat), "%s", last);
            s->glob_on = 1; s->glob_idx = 0;
            // nothing matched at all -> say so (a shell would too)
            int any = 0;
            plat_dirent_t de;
            for (uint32_t k = 0; plat_readdir(s->glob_dir, k, &de) == 0; k++) {
                if (strcmp(de.name, ".") && strcmp(de.name, "..") && match(s->glob_pat, de.name)) {
                    char p[PATH_CAP * 2]; join(p, sizeof(p), s->glob_dir, de.name);
                    if (!xfer_hidden(p)) { any = 1; break; }
                }
            }
            if (!any) { warn(s, a, "No such file or directory"); s->glob_on = 0; s->argi++; return; }
            continue;
        }
        int e = xfer_path(a, HOME(s), path, sizeof(path));
        s->argi++;
        if (e < 0) { warn(s, a, why(e == -XFER_EINVAL ? -PLAT_ENOENT : e)); return; }
        start_item(s, path);
        return;
    }
}

static void source_step(scp_t *s, size_t room) {
    for (;;) {
        if (s->state == S_WAIT_START) {
            int code;
            if (!read_ack(s, &code)) { if (s->eof) finish(s); return; }
            if (code) { s->errors++; finish(s); return; }
            s->state = S_NEXT;
        } else if (s->state == S_NEXT) {
            if (room < 1024) return;
            source_next(s);
            room = room > 1024 ? room - 1024 : 0;
        } else if (s->state == S_WAIT_ACK) {
            int code;
            if (!read_ack(s, &code)) { if (s->eof) { s->errors++; finish(s); } return; }
            if (code == 2) { s->errors++; finish(s); return; }
            int after = s->after;
            if (code == 1) {                              // the client could not take it: skip
                s->errors++;
                if (s->fd >= 0) { plat_fclose(s->fd); s->fd = -1; }
                s->state = S_NEXT;
                continue;
            }
            if (after == AFTER_TIME_FILE || after == AFTER_TIME_DIR) {
                if (after == AFTER_TIME_DIR) { send_header(s, s->pend_item, 1, 0); s->after = AFTER_DIR; }
                else {
                    plat_stat_t st;
                    if (plat_stat(s->pend_item, &st) < 0) { out(s, "\001scp: file vanished\n", 20); s->errors++; s->state = S_NEXT; continue; }
                    s->size = st.size;
                    send_header(s, s->pend_item, 0, st.size);
                    s->after = AFTER_HDR_FILE;
                }
            } else if (after == AFTER_HDR_FILE) {
                s->fd = plat_open(s->pend_item, PLAT_O_RDONLY);
                s->sent = 0;
                if (s->fd < 0) {
                    // the header promised data: send zeros and then report the error
                    s->errors++;
                }
                s->state = S_SEND_DATA;
            } else if (after == AFTER_DIR) {
                snprintf(s->lv[s->depth].path, PATH_CAP, "%s", s->pend_item);
                s->lv[s->depth].idx = 0;
                s->depth++;
                s->state = S_NEXT;
            } else if (after == AFTER_DATA) {
                s->files++; s->bytes += s->size;
                logm(s, "scp: sent %s%s", s->pend_item, "");
                s->state = S_NEXT;
            } else {                                      // AFTER_END
                s->state = S_NEXT;
            }
        } else if (s->state == S_SEND_DATA) {
            while (s->sent < s->size) {
                if (room < CHUNK + 64) return;
                uint8_t buf[CHUNK];
                size_t k = s->size - s->sent < CHUNK ? (size_t)(s->size - s->sent) : CHUNK;
                long r = s->fd >= 0 ? plat_pread(s->fd, buf, k, s->sent) : -1;
                if (r <= 0) {
                    // read error or the file shrank: keep the stream in step with zeros
                    if (s->fd >= 0) { plat_fclose(s->fd); s->fd = -1; s->errors++; }
                    memset(buf, 0, k);
                    r = (long)k;
                }
                out(s, buf, (size_t)r);
                s->sent += (uint64_t)r;
                room -= (size_t)r;
            }
            int failed = s->fd < 0;
            if (s->fd >= 0) { plat_fclose(s->fd); s->fd = -1; }
            if (failed) { out(s, "\001scp: read error\n", 17); }
            else ok(s);
            s->after = AFTER_DATA;
            s->state = S_WAIT_ACK;
            if (failed) { s->state = S_WAIT_ACK; s->after = AFTER_END; }
        } else return;
    }
}

int scp_run(scp_t *s, size_t room) {
    if (s->state == X_DONE) return 1;
    if (room < XFER_MAX_REPLY) return 0;
    if (s->mode == M_SINK) sink_step(s);
    else source_step(s, room);
    return s->state == X_DONE;
}
