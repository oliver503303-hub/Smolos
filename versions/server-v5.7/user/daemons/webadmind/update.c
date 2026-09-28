// SmolOS Server — the web admin's manual update (Control Panel > Update &
// Restore), v5.5.
//
//   POST /webapi/update          the update file as the request body; it
//                                goes to C:\system\update.sup (written as
//                                the signed-in Administrator), then the
//                                kernel's "update check" describes it
//   POST /webapi/update/apply    "update apply", then the server restarts
//                                once the answer went out
//   POST /webapi/update/discard  the Administrator said no: remove the file
//
// The checking and the writing are the kernel's (src/kernel/update.c,
// update_fmt.c): this file only carries the upload and the answers. A
// file that fails the check is removed at once.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "wa.h"

#define UPDATE_PATH "/system/update.sup"
// the largest update file (src/kernel/update_fmt.h: UPD_FILE_MAX)
#define UPDATE_MAX  (256u + 512u + 32u * 1024 + 574u * 1024 + 2u * 1024 * 1024)

// run an "update ..." command as the Administrator; key=value lines
static long run(uint32_t uid, const char *line, char *out, size_t cap) {
    char cwd[260] = "/";
    uint32_t old = plat_become(uid);
    long n = plat_shell(line, out, cap - 1, cwd);
    plat_become(old);
    if (n < 0) n = 0;
    out[n] = 0;
    return n;
}
// the value of "key=" in the command's output (to the end of its line)
static int value(const char *out, const char *key, char *v, size_t cap) {
    size_t kl = strlen(key);
    for (const char *p = out; p && *p; ) {
        const char *nl = strchr(p, '\n');
        size_t ll = nl ? (size_t)(nl - p) : strlen(p);
        if (ll > kl && !strncmp(p, key, kl) && p[kl] == '=') {
            size_t n = ll - kl - 1;
            if (n >= cap) n = cap - 1;
            memcpy(v, p + kl + 1, n);
            v[n] = 0;
            return 1;
        }
        p = nl ? nl + 1 : 0;
    }
    if (cap) v[0] = 0;
    return 0;
}

int api_update_plan(conn_t *c, session_t *s) {
    if (c->rq.clen < 256 || c->rq.clen > UPDATE_MAX) {
        c->keep = 0;
        resp_err(c, c->rq.clen > UPDATE_MAX ? 413 : 400, "This is not a SmolOS update file (its size is wrong).");
        return -1;
    }
    if ((uint64_t)c->rq.clen > plat_disk_free()) { resp_err(c, 507, "There is not enough free space on C: for the update file."); return -1; }
    uint32_t old = plat_become(s->uid);
    plat_unlink(UPDATE_PATH);
    int fd = plat_open(UPDATE_PATH, PLAT_O_WRONLY | PLAT_O_CREAT | PLAT_O_TRUNC);
    plat_become(old);
    if (fd < 0) { resp_err(c, fd == -PLAT_EACCES ? 403 : 500, "The update file could not be stored in C:\\system."); return -1; }
    c->body_mode = BM_FILE;
    c->body_fd = fd;
    c->body_off = 0;
    c->body_uid = s->uid;
    c->body_update = 1;
    snprintf(c->body_path, sizeof(c->body_path), "%s", UPDATE_PATH);
    return 0;
}

void api_update_done(conn_t *c) {
    session_t *s = c->sess;
    plat_fclose(c->body_fd);
    c->body_fd = -1;
    int mode = c->body_mode;
    c->body_mode = BM_NONE;
    if (mode != BM_FILE || c->body_err) {
        uint32_t old = plat_become(c->body_uid);
        plat_unlink(UPDATE_PATH);
        plat_become(old);
        resp_err(c, c->body_err == 507 ? 507 : 500, c->body_err == 507 ? "The disk is full." : "The update file could not be stored.");
        return;
    }
    static char out[4096];
    run(c->body_uid, "update check " UPDATE_PATH, out, sizeof(out));
    char ok[8], v[160];
    value(out, "ok", ok, sizeof(ok));
    if (strcmp(ok, "1")) {
        value(out, "error", v, sizeof(v));
        uint32_t old = plat_become(c->body_uid);
        plat_unlink(UPDATE_PATH);
        plat_become(old);
        wa_log("'%s' uploaded an update file that was refused: %s", s ? s->user : "?", v[0] ? v : "(no reason)");
        resp_err(c, 422, v[0] ? v : "The update file could not be checked.");
        return;
    }
    char ed[20], ver[20], build[40], kb[16], pb[16], inst[20];
    value(out, "edition", ed, sizeof(ed));
    value(out, "version", ver, sizeof(ver));
    value(out, "build", build, sizeof(build));
    value(out, "kernel", kb, sizeof(kb));
    value(out, "programs", pb, sizeof(pb));
    value(out, "installed", inst, sizeof(inst));
    wa_log("'%s' uploaded the update file for SmolOS %s %s (build %s)", s ? s->user : "?", ed, ver, build);
    bb_t b = { 0 };
    bb_str(&b, "{\"ok\":true,\"edition\":");  bb_json_str(&b, ed);
    bb_str(&b, ",\"version\":");               bb_json_str(&b, ver);
    bb_str(&b, ",\"build\":");                 bb_json_str(&b, build);
    bb_str(&b, ",\"installed\":");             bb_json_str(&b, inst);
    bb_fmt(&b, ",\"kernel\":%lu,\"programs\":%lu,\"size\":%lu}", strtoul(kb, 0, 10), strtoul(pb, 0, 10), (unsigned long)c->body_off);
    resp_json(c, 200, &b);
}

void api_update_apply(conn_t *c, session_t *s) {
    static char out[4096];
    run(s->uid, "update apply " UPDATE_PATH, out, sizeof(out));
    char ok[8], v[300];
    value(out, "ok", ok, sizeof(ok));
    if (strcmp(ok, "1")) {
        value(out, "error", v, sizeof(v));
        wa_log("'%s' could not install the update: %s", s->user, v[0] ? v : "(no reason)");
        resp_err(c, 422, v[0] ? v : "The update could not be installed.");
        return;
    }
    char ver[20];
    value(out, "version", ver, sizeof(ver));
    wa_log("'%s' installed the update to SmolOS Server %s: restarting", s->user, ver);
    bb_t b = { 0 };
    bb_str(&b, "{\"ok\":true,\"version\":");
    bb_json_str(&b, ver);
    bb_str(&b, "}");
    // restart once this answer is out (as Control Panel's Restart does)
    c->after = AFTER_RESTART;
    c->body_uid = s->uid;
    c->keep = 0;
    resp_json(c, 200, &b);
}

void api_update_discard(conn_t *c, session_t *s) {
    uint32_t old = plat_become(s->uid);
    plat_unlink(UPDATE_PATH);
    plat_become(old);
    resp_ok(c);
}
