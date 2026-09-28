// SmolOS Server — the web admin's File Station: list, upload, download,
// new folder, rename, copy, move, delete. Everything runs as the
// signed-in Administrator (plat_become), so the kernel's rules apply
// (the account list and the private keys stay unreadable, other people's
// folders need an Administrator, ...). Paths are the kernel's: "/Users/x".
//
// Uploads stream into a hidden file next to the target
// (".<name>.upload") and are renamed into place when complete; a broken
// or failed upload leaves nothing behind.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "wa.h"

#define MAX_LIST   5000
#define MAX_DEPTH  24

static int path_ok(const char *p) {
    size_t n = strlen(p);
    if (n < 1 || n > 250 || p[0] != '/') return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)p[i];
        if (ch < 0x20 || ch == '\\' || ch == ':' || ch == '*' || ch == '?' || ch == '"' || ch == '<' || ch == '>' || ch == '|') return 0;
    }
    return 1;
}
static int name_ok(const char *s) {
    size_t n = strlen(s);
    if (n < 1 || n > 200 || !strcmp(s, ".") || !strcmp(s, "..") || s[n - 1] == '.' || s[n - 1] == ' ' || s[0] == ' ') return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (ch < 0x20 || ch == '/' || ch == '\\' || ch == ':' || ch == '*' || ch == '?' || ch == '"' || ch == '<' || ch == '>' || ch == '|') return 0;
    }
    return 1;
}
static void join(char *out, size_t cap, const char *dir, const char *name) {
    if (!strcmp(dir, "/")) snprintf(out, cap, "/%s", name);
    else snprintf(out, cap, "%s/%s", dir, name);
}
static const char *base_of(const char *p) { const char *b = strrchr(p, '/'); return b ? b + 1 : p; }
static const char *err_text(long e) {
    switch (-e) {
    case PLAT_ENOENT: return "It does not exist (any more).";
    case PLAT_EACCES: return "Access is denied.";
    case PLAT_EEXIST: return "Something with that name is already there.";
    case PLAT_ENOTDIR: return "That is not a folder.";
    case PLAT_EISDIR: return "That is a folder.";
    case PLAT_ENOSPC: return "The disk is full.";
    case PLAT_ENOTEMPTY: return "The folder is not empty.";
    }
    return "The file system refused it.";
}

// ---------------------------------------------------------------- listing
typedef struct { char name[256]; uint64_t size; uint32_t mtime; int dir; } ent_t;
static int ent_cmp(const void *a, const void *b) {
    const ent_t *x = a, *y = b;
    if (x->dir != y->dir) return y->dir - x->dir;
    const char *p = x->name, *q = y->name;
    for (; *p && *q; p++, q++) {
        int u = (*p >= 'A' && *p <= 'Z') ? *p + 32 : *p, v = (*q >= 'A' && *q <= 'Z') ? *q + 32 : *q;
        if (u != v) return u - v;
    }
    return (unsigned char)*p - (unsigned char)*q;
}
static void list(conn_t *c, session_t *s) {
    char path[300];
    if (form_get(c->rq.query, "path", path, sizeof(path)) != 1 || !path_ok(path)) { resp_err(c, 400, "bad path"); return; }
    ent_t *e = (ent_t *)malloc(sizeof(ent_t) * 512);
    int n = 0, cap = 512, more = 0;
    if (!e) { resp_err(c, 500, "out of memory"); return; }
    uint32_t old = plat_become(s->uid);
    plat_stat_t st;
    int r = plat_stat(path, &st);
    if (r == 0 && !st.is_dir) r = -PLAT_ENOTDIR;
    for (uint32_t i = 0; r == 0; i++) {
        plat_dirent_t d;
        int k = plat_readdir(path, i, &d);
        if (k == 1) break;
        if (k < 0) { if (i == 0) r = k; break; }
        if (n >= MAX_LIST) { more = 1; break; }
        if (n == cap) {
            ent_t *ne = (ent_t *)realloc(e, sizeof(ent_t) * (size_t)cap * 2);
            if (!ne) { more = 1; break; }
            e = ne; cap *= 2;
        }
        snprintf(e[n].name, sizeof(e[n].name), "%s", d.name);
        e[n].size = d.size; e[n].mtime = d.mtime; e[n].dir = d.is_dir;
        n++;
    }
    plat_become(old);
    if (r < 0) { free(e); resp_err(c, r == -PLAT_ENOENT ? 404 : r == -PLAT_EACCES ? 403 : 400, err_text(r)); return; }
    qsort(e, (size_t)n, sizeof(ent_t), ent_cmp);
    uint64_t tot_b, free_b;
    plat_vol_space(path, &tot_b, &free_b);                // v5.7: of the volume the folder is on (C:\Volumes)
    bb_t b = { 0 };
    bb_str(&b, "{\"path\":");
    bb_json_str(&b, path);
    bb_fmt(&b, ",\"more\":%d,\"free\":%lu,\"total\":%lu,\"entries\":[", more, (unsigned long)free_b, (unsigned long)tot_b);
    for (int i = 0; i < n; i++) {
        bb_str(&b, "[");
        bb_json_str(&b, e[i].name);
        bb_fmt(&b, ",%d,%lu,%u],", e[i].dir, (unsigned long)e[i].size, e[i].mtime);
    }
    free(e);
    bb_json_end(&b, ']');
    bb_str(&b, "}");
    resp_json(c, 200, &b);
}

// ---------------------------------------------------------------- recursive helpers (as the user)
static long rm_tree(const char *p, int depth) {
    plat_stat_t st;
    long r = plat_stat(p, &st);
    if (r < 0) return r;
    if (!st.is_dir) return plat_unlink(p);
    if (depth > MAX_DEPTH) return -PLAT_ENOTEMPTY;
    uint32_t i = 0;
    for (int guard = 0; guard < 100000; guard++) {
        plat_dirent_t d;
        int k = plat_readdir(p, i, &d);
        if (k != 0) break;
        char sub[300];
        join(sub, sizeof(sub), p, d.name);
        if (strlen(sub) >= 290) return -PLAT_ENOENT;
        long e = rm_tree(sub, depth + 1);
        if (e < 0) { r = e; i++; }                     // keep it, go on with the rest
    }
    long e = plat_rmdir(p);
    return r < 0 ? r : e;
}
#define WA_EXDEV 18                         // v5.7: a rename between two volumes (the kernel's VFS_EXDEV)
static long copy_file(const char *from, const char *to, int overwrite) {
    int in = plat_open(from, PLAT_O_RDONLY);
    if (in < 0) return in;
    int out = plat_open(to, PLAT_O_WRONLY | PLAT_O_CREAT | (overwrite ? PLAT_O_TRUNC : PLAT_O_EXCL));
    if (out < 0) { plat_fclose(in); return out; }
    static uint8_t buf[65536];
    uint64_t off = 0;
    long r = 0;
    for (;;) {
        long k = plat_pread(in, buf, sizeof(buf), off);
        if (k < 0) { r = k; break; }
        if (k == 0) break;
        long w = plat_pwrite(out, buf, (size_t)k, off);
        if (w != k) { r = w < 0 ? w : -PLAT_ENOSPC; break; }
        off += (uint64_t)k;
    }
    plat_fclose(in);
    plat_fclose(out);
    if (r < 0) plat_unlink(to);
    return r;
}
static long copy_tree(const char *from, const char *to, int overwrite, int depth) {
    plat_stat_t st;
    long r = plat_stat(from, &st);
    if (r < 0) return r;
    if (!st.is_dir) return copy_file(from, to, overwrite);
    if (depth > MAX_DEPTH) return -PLAT_ENOTEMPTY;
    // not into itself
    size_t fl = strlen(from);
    if (!strncmp(to, from, fl) && (to[fl] == '/' || !to[fl])) return -PLAT_EEXIST;
    r = plat_mkdir(to);
    if (r < 0 && r != -PLAT_EEXIST) return r;
    long worst = 0;
    for (uint32_t i = 0; i < 100000; i++) {
        plat_dirent_t d;
        int k = plat_readdir(from, i, &d);
        if (k != 0) break;
        char a[300], b[300];
        join(a, sizeof(a), from, d.name);
        join(b, sizeof(b), to, d.name);
        if (strlen(a) >= 290 || strlen(b) >= 290) { worst = -PLAT_ENOENT; continue; }
        long e = copy_tree(a, b, overwrite, depth + 1);
        if (e < 0) worst = e;
    }
    return worst;
}

// ---------------------------------------------------------------- changes
static void change(conn_t *c, session_t *s) {
    const char *body = c->body.p ? c->body.p : "";
    char op[16], path[300], name[256], to[300];
    if (form_get(body, "op", op, sizeof(op)) != 1) { resp_err(c, 400, "no op"); return; }
    uint32_t old = plat_become(s->uid);
    long r = 0;
    int done = 0, failed = 0;
    char first_err[120] = "";
    if (!strcmp(op, "mkdir")) {
        if (form_get(body, "path", path, sizeof(path)) != 1 || form_get(body, "name", name, sizeof(name)) != 1 || !path_ok(path) || !name_ok(name)) r = -1;
        else {
            char full[300];
            plat_stat_t st;
            join(full, sizeof(full), path, name);
            if (strlen(full) > 250) r = -1;
            else if (plat_stat(full, &st) == 0) r = -PLAT_EEXIST;
            else r = plat_mkdir(full);
        }
        if (r == 0) wa_log("'%s' made the folder %s/%s", s->user, strcmp(path, "/") ? path : "", name);
    } else if (!strcmp(op, "rename")) {
        if (form_get(body, "path", path, sizeof(path)) != 1 || form_get(body, "name", name, sizeof(name)) != 1 || !path_ok(path) || !name_ok(name) || !strcmp(path, "/")) r = -1;
        else {
            char dir[300], full[300];
            snprintf(dir, sizeof(dir), "%s", path);
            char *sl = strrchr(dir, '/');
            if (sl == dir) dir[1] = 0; else *sl = 0;
            join(full, sizeof(full), dir, name);
            r = strlen(full) > 250 ? -1 : plat_rename(path, full);
            if (r == 0) wa_log("'%s' renamed %s to %s", s->user, path, name);
        }
    } else if (!strcmp(op, "delete") || !strcmp(op, "copy") || !strcmp(op, "move")) {
        static char paths[16384];
        int overwrite = form_int(body, "overwrite", 0) == 1;
        if (form_get(body, "paths", paths, sizeof(paths)) != 1) r = -1;
        int need_to = strcmp(op, "delete") != 0;
        if (need_to && (form_get(body, "to", to, sizeof(to)) != 1 || !path_ok(to))) r = -1;
        for (char *it = r ? 0 : paths; it && *it; ) {
            char *nl = strchr(it, '\n');
            if (nl) *nl = 0;
            if (*it) {
                long e;
                if (!path_ok(it) || !strcmp(it, "/")) e = -PLAT_EACCES;
                else if (!strcmp(op, "delete")) e = rm_tree(it, 0);
                else {
                    char dst[300];
                    join(dst, sizeof(dst), to, base_of(it));
                    if (strlen(dst) > 250) e = -PLAT_ENOENT;
                    else if (!strcmp(op, "copy")) e = copy_tree(it, dst, overwrite, 0);
                    else {
                        plat_stat_t st;
                        if (overwrite && plat_stat(dst, &st) == 0 && !st.is_dir) plat_unlink(dst);
                        e = plat_rename(it, dst);
                        // v5.7: onto another volume (C:\Volumes\...) a move is a
                        // copy, and the original goes only when all of it arrived
                        if (e == -WA_EXDEV) {
                            e = copy_tree(it, dst, overwrite, 0);
                            if (e == 0) e = rm_tree(it, 0);
                        }
                    }
                }
                if (e < 0) { failed++; if (!first_err[0]) snprintf(first_err, sizeof(first_err), "%s: %s", base_of(it), err_text(e)); }
                else done++;
            }
            it = nl ? nl + 1 : 0;
        }
        if (done) wa_log("'%s': %s of %d item%s%s", s->user, op, done, done == 1 ? "" : "s", need_to ? "" : "");
    } else r = -1;
    plat_become(old);
    if (r == -1) { resp_err(c, 400, "Check the names: they cannot contain / \\ : * ? \" < > | and cannot end with a dot or a space."); return; }
    if (r < 0) { resp_err(c, r == -PLAT_EACCES ? 403 : 409, err_text(r)); return; }
    if (failed) { char m[200]; snprintf(m, sizeof(m), "%d done, %d failed. %s", done, failed, first_err); resp_err(c, 409, m); return; }
    resp_ok(c);
}

// ---------------------------------------------------------------- download
static void download(conn_t *c, session_t *s) {
    char path[300];
    if (form_get(c->rq.query, "path", path, sizeof(path)) != 1 || !path_ok(path)) { resp_err(c, 400, "bad path"); return; }
    uint32_t old = plat_become(s->uid);
    plat_stat_t st;
    int r = plat_stat(path, &st);
    int fd = r == 0 && !st.is_dir ? plat_open(path, PLAT_O_RDONLY) : (r < 0 ? r : -PLAT_EISDIR);
    plat_become(old);
    if (fd < 0) { resp_err(c, fd == -PLAT_EACCES ? 403 : 404, err_text(fd)); return; }
    // filename="ascii" plus filename*=UTF-8''percent-encoded
    const char *bn = base_of(path);
    bb_t h = { 0 };
    bb_str(&h, "Cache-Control: no-store\r\nContent-Disposition: attachment; filename=\"");
    for (const char *p = bn; *p; p++) { char ch = *p; if ((unsigned char)ch < 0x20 || (unsigned char)ch > 0x7E || ch == '"' || ch == '\\') ch = '_'; bb_put(&h, &ch, 1); }
    bb_str(&h, "\"; filename*=UTF-8''");
    static const char hx[] = "0123456789ABCDEF";
    for (const unsigned char *p = (const unsigned char *)bn; *p; p++) {
        if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '.' || *p == '-' || *p == '_') bb_put(&h, p, 1);
        else { char e[3] = { '%', hx[*p >> 4], hx[*p & 15] }; bb_put(&h, e, 3); }
    }
    bb_str(&h, "\r\n");
    resp_begin(c, 200, "application/octet-stream", st.size, h.p);
    bb_free(&h);
    if (!strcmp(c->rq.method, "HEAD")) { plat_fclose(fd); return; }
    c->file = fd; c->file_off = 0; c->file_left = st.size;
}

// ---------------------------------------------------------------- upload
int api_files_plan(conn_t *c, session_t *s) {
    char dir[300], name[256];
    if (form_get(c->rq.query, "dir", dir, sizeof(dir)) != 1 || form_get(c->rq.query, "name", name, sizeof(name)) != 1 ||
        !path_ok(dir) || !name_ok(name)) { c->keep = 0; resp_err(c, 400, "bad folder or file name"); return -1; }
    int overwrite = form_int(c->rq.query, "overwrite", 0) == 1;
    char full[300], tmp[300], tname[280];
    join(full, sizeof(full), dir, name);
    snprintf(tname, sizeof(tname), ".%s.upload", name);
    join(tmp, sizeof(tmp), dir, tname);
    if (strlen(full) > 250 || strlen(tmp) > 250) { c->keep = 0; resp_err(c, 400, "the name is too long"); return -1; }
    uint32_t old = plat_become(s->uid);
    plat_stat_t st;
    int exists = plat_stat(full, &st) == 0;
    if (exists && (st.is_dir || !overwrite)) { plat_become(old); resp_err(c, 409, st.is_dir ? "A folder with that name is already there." : "A file with that name is already there."); return -1; }
    // room for it?
    uint64_t tot_b, free_b;
    plat_vol_space(dir, &tot_b, &free_b);                 // v5.7: of the volume it goes to
    if (c->rq.clen > free_b) { plat_become(old); resp_err(c, 507, "There is not enough free space for this file."); return -1; }
    plat_unlink(tmp);
    int fd = plat_open(tmp, PLAT_O_WRONLY | PLAT_O_CREAT | PLAT_O_TRUNC);
    plat_become(old);
    if (fd < 0) { resp_err(c, fd == -PLAT_EACCES ? 403 : 409, err_text(fd)); return -1; }
    c->body_mode = BM_FILE;
    c->body_fd = fd;
    c->body_off = 0;
    c->body_uid = s->uid;
    snprintf(c->body_path, sizeof(c->body_path), "%s", tmp);
    c->body_kind = overwrite;
    return 0;
}
// the whole body is in the temporary file
void api_files_done(conn_t *c) {
    session_t *s = c->sess;
    plat_fclose(c->body_fd);
    c->body_fd = -1;
    int mode = c->body_mode;
    c->body_mode = BM_NONE;
    uint32_t old = plat_become(c->body_uid);
    if (mode != BM_FILE || c->body_err) {
        plat_unlink(c->body_path);
        plat_become(old);
        resp_err(c, c->body_err == 507 ? 507 : 500, c->body_err == 507 ? "The disk is full." : "The file could not be written.");
        return;
    }
    // the final name, from the query again
    char dir[300], name[256], full[300];
    form_get(c->rq.query, "dir", dir, sizeof(dir));
    form_get(c->rq.query, "name", name, sizeof(name));
    join(full, sizeof(full), dir, name);
    if (c->body_kind) plat_unlink(full);
    long r = plat_rename(c->body_path, full);
    if (r < 0) plat_unlink(c->body_path);
    plat_become(old);
    if (r < 0) { resp_err(c, 409, err_text(r)); return; }
    wa_log("'%s' uploaded %s (%lu bytes)", s ? s->user : "?", full, (unsigned long)c->body_off);
    bb_t b = { 0 };
    bb_fmt(&b, "{\"ok\":true,\"size\":%lu}", (unsigned long)c->body_off);
    resp_json(c, 200, &b);
}

void api_import(conn_t *c, session_t *s);
void api_files(conn_t *c, session_t *s, const char *what) {
    int get = !strcmp(c->rq.method, "GET");
    if (!strcmp(what, "files") && get) list(c, s);
    else if (!strcmp(what, "files") && !get) change(c, s);
    else if (!strcmp(what, "download") && get) download(c, s);
    else if (!strcmp(what, "import") && !get) api_import(c, s);
    else resp_err(c, 404, "no such function");
}
