// SmolOS Server — the web admin's settings (Control Panel), accounts
// (User & Group) and the settings file (Update & Restore).
//
// Every change runs as the signed-in Administrator: system settings go
// through the Terminal's commands (hostname, net, services, timezone,
// date, desktop, ntp) — the same code the desktop, SSH and the serial
// console use — and the programs' own settings files (sshd.cfg, smb.cfg,
// site.cfg) are written the way Control Panel on the desktop writes them,
// then the program is restarted to read them.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "wa.h"
#include "smolos/version.h"

#define SSH_CFG  "/system/ssh/sshd.cfg"
#define SMB_CFG  "/system/smb/smb.cfg"
#define SITE_CFG "/www/site.cfg"
#define SSH_FP   "/system/ssh/fingerprint.txt"
#define CERT_AUTO "/system/webadmin/auto.txt"

int cert_init(void);
void wa_close_tls_all(void);
extern int g_https_ok;

static long sh(session_t *s, const char *line, char *out, size_t cap) {
    char cwd[260] = "/";
    uint32_t old = plat_become(s->uid);
    long n = plat_shell(line, out, cap, cwd);
    plat_become(old);
    if (n < 0) n = 0;
    if ((size_t)n >= cap) n = (long)cap - 1;
    out[n] = 0;
    while (n && (out[n - 1] == '\n' || out[n - 1] == '\r')) out[--n] = 0;
    return n;
}
// the answer of a command, first line (for messages)
static void first_line(const char *s, char *out, size_t cap) {
    size_t n = 0;
    while (s[n] && s[n] != '\n' && n + 1 < cap) { out[n] = s[n]; n++; }
    out[n] = 0;
}
static int denied(const char *out) { return strstr(out, "Access is denied") != 0; }

// key=value file -> JSON members (only the keys in `keys`, "" if missing)
static void cfg_json(session_t *s, bb_t *b, const char *path, const char *const *keys) {
    char buf[4096];
    uint32_t old = plat_become(s->uid);
    long n = plat_read_file(path, buf, sizeof(buf) - 1);
    plat_become(old);
    if (n < 0) n = 0;
    buf[n] = 0;
    for (int i = 0; keys[i]; i++) {
        char val[256] = "";
        size_t kl = strlen(keys[i]);
        for (char *ln = buf; ln && *ln; ) {
            char *nl = strchr(ln, '\n');
            size_t len = nl ? (size_t)(nl - ln) : strlen(ln);
            while (len && (ln[len - 1] == '\r' || ln[len - 1] == ' ')) len--;
            if (ln[0] != '#' && len > kl && !strncmp(ln, keys[i], kl) && ln[kl] == '=') {
                size_t vl = len - kl - 1;
                if (vl >= sizeof(val)) vl = sizeof(val) - 1;
                memcpy(val, ln + kl + 1, vl);
                val[vl] = 0;
            }
            ln = nl ? nl + 1 : 0;
        }
        bb_json_kv(b, keys[i], val);
    }
}
static void cmd_json(session_t *s, bb_t *b, const char *cmd) {
    static char out[8192];
    sh(s, cmd, out, sizeof(out));
    const char *p = out;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        const char *eq = memchr(p, '=', len);
        if (eq && eq > p && eq - p < 48 && len < 400) {
            char k[48], v[400];
            memcpy(k, p, (size_t)(eq - p)); k[eq - p] = 0;
            size_t vl = len - (size_t)(eq - p) - 1;
            memcpy(v, eq + 1, vl); v[vl] = 0;
            bb_json_kv(b, k, v);
        }
        if (!nl) break;
        p = nl + 1;
    }
}

// v5.7: one line of `volume list` as an object: its key=value pairs after
// the first word; label= and model= (names with spaces) run to the line's end
static void line_obj(bb_t *b, const char *p, size_t len) {
    const char *e = p + len, *q = memchr(p, ' ', len);
    bb_str(b, "{");
    while (q && ++q < e) {
        const char *eq = memchr(q, '=', (size_t)(e - q));
        if (!eq || eq - q >= 32) break;
        char k[32], v[200];
        memcpy(k, q, (size_t)(eq - q)); k[eq - q] = 0;
        const char *vs = eq + 1, *ve = (!strcmp(k, "label") || !strcmp(k, "model")) ? e : memchr(vs, ' ', (size_t)(e - vs));
        if (!ve) ve = e;
        size_t vl = (size_t)(ve - vs) < sizeof(v) ? (size_t)(ve - vs) : sizeof(v) - 1;
        memcpy(v, vs, vl); v[vl] = 0;
        bb_json_kv(b, k, v);
        q = ve < e ? ve : 0;
    }
    bb_json_end(b, '}');
}
// v5.7: Storage Manager's volumes and disks: {"volumes":[...],"disks":[...]}
static void vol_json(session_t *s, bb_t *b) {
    static char out[8192];
    sh(s, "volume list", out, sizeof(out));
    for (int pass = 0; pass < 2; pass++) {
        bb_str(b, pass ? ",\"disks\":[" : "{\"volumes\":[");
        for (const char *p = out; *p; ) {
            const char *nl = strchr(p, '\n');
            size_t len = nl ? (size_t)(nl - p) : strlen(p);
            if (len && p[len - 1] == '\r') len--;
            if (pass ? !strncmp(p, "disk ", 5) : (!strncmp(p, "vol", 3) && p[3] >= '0' && p[3] <= '9')) { line_obj(b, p, len); bb_str(b, ","); }
            if (!nl) break;
            p = nl + 1;
        }
        bb_json_end(b, ']');
    }
    bb_str(b, "}");
}

// ---------------------------------------------------------------- GET /webapi/settings
void api_settings_get(conn_t *c, session_t *s) {
    static const char *const ssh_keys[] = { "port", "password_login", "max_sessions", 0 };
    static const char *const smb_keys[] = { "share", "read_only", "signing", "max_connections", 0 };
    static const char *const web_keys[] = { "name", "port", "https_port", "home", "not_found", "listing", "log", 0 };
    plat_identity_t id;
    plat_identity(&id);
    char tbuf[32], fp[200] = "", out[512];
    plat_time_str(tbuf, sizeof(tbuf));
    bb_t b = { 0 };
    bb_str(&b, "{");
    bb_json_kv(&b, "name", id.computer);
    bb_json_kv(&b, "time", tbuf);
    bb_str(&b, "\"net\":{"); cmd_json(s, &b, "net config"); bb_json_end(&b, '}'); bb_str(&b, ",");
    bb_str(&b, "\"services\":{"); cmd_json(s, &b, "services config"); bb_json_end(&b, '}'); bb_str(&b, ",");
    bb_str(&b, "\"disk\":{"); cmd_json(s, &b, "disk"); bb_json_end(&b, '}'); bb_str(&b, ",");   // v5.5: Storage Manager
    bb_str(&b, "\"vol\":"); vol_json(s, &b); bb_str(&b, ",");                                   // v5.7: the volumes and disks
    bb_str(&b, "\"cache\":{"); cmd_json(s, &b, "cache config"); bb_json_end(&b, '}'); bb_str(&b, ",");   // v5.7: the write cache
    bb_str(&b, "\"cpu\":{"); cmd_json(s, &b, "cpu config"); bb_json_end(&b, '}'); bb_str(&b, ",");   // v5.6 Phase 5: Processor
    bb_str(&b, "\"ssh\":{"); cfg_json(s, &b, SSH_CFG, ssh_keys); bb_json_end(&b, '}'); bb_str(&b, ",");
    bb_str(&b, "\"smb\":{"); cfg_json(s, &b, SMB_CFG, smb_keys); bb_json_end(&b, '}'); bb_str(&b, ",");
    bb_str(&b, "\"web\":{"); cfg_json(s, &b, SITE_CFG, web_keys); bb_json_end(&b, '}'); bb_str(&b, ",");
    bb_str(&b, "\"portal\":{");
    bb_json_ki(&b, "http_port", g_cfg.http_port);
    bb_json_ki(&b, "https_port", g_cfg.https_port);
    bb_json_ki(&b, "redirect", g_cfg.redirect);
    bb_json_ki(&b, "timeout", g_cfg.timeout_min);
    bb_json_ki(&b, "attempts", g_cfg.attempts);
    bb_json_ki(&b, "pause", g_cfg.pause_min);
    bb_json_kv(&b, "hosts", g_cfg.hosts);
    bb_json_end(&b, '}'); bb_str(&b, ",");
    uint32_t old = plat_become(s->uid);
    long n = plat_read_file(SSH_FP, fp, sizeof(fp) - 1);
    plat_stat_t st;
    int auto_cert = plat_stat(CERT_AUTO, &st) == 0;
    plat_become(old);
    if (n < 0) n = 0;
    fp[n] = 0;
    char fp1[200]; first_line(fp, fp1, sizeof(fp1));
    bb_json_kv(&b, "ssh_fingerprint", fp1);
    bb_json_kv(&b, "cert_fingerprint", g_cert_fp);
    bb_json_ki(&b, "cert_auto", auto_cert);
    sh(s, "ntp", out, sizeof(out));
    bb_json_kv(&b, "ntp_status", out);
    bb_json_end(&b, '}');
    resp_json(c, 200, &b);
}

// ---------------------------------------------------------------- writing the programs' files
static int write_as(session_t *s, const char *path, const char *text) {
    uint32_t old = plat_become(s->uid);
    int r = plat_write_file(path, text, strlen(text));
    plat_become(old);
    return r;
}
static int read_as(session_t *s, const char *path, char *buf, size_t cap) {
    uint32_t old = plat_become(s->uid);
    long n = plat_read_file(path, buf, cap - 1);
    plat_become(old);
    if (n < 0) n = 0;
    buf[n] = 0;
    return (int)n;
}
static void cfg_value(const char *buf, const char *key, char *out, size_t cap, const char *def) {
    snprintf(out, cap, "%s", def);
    size_t kl = strlen(key);
    for (const char *ln = buf; ln && *ln; ) {
        const char *nl = strchr(ln, '\n');
        size_t len = nl ? (size_t)(nl - ln) : strlen(ln);
        while (len && (ln[len - 1] == '\r' || ln[len - 1] == ' ')) len--;
        if (ln[0] != '#' && len > kl && !strncmp(ln, key, kl) && ln[kl] == '=') {
            size_t vl = len - kl - 1;
            if (vl >= cap) vl = cap - 1;
            memcpy(out, ln + kl + 1, vl);
            out[vl] = 0;
        }
        ln = nl ? nl + 1 : 0;
    }
}
static int port_ok(long p) { return p > 0 && p < 65536; }
static int text_ok(const char *v, size_t max) {
    if (strlen(v) > max) return 0;
    for (const char *p = v; *p; p++) if ((unsigned char)*p < 0x20 || *p == '<' || *p == '>') return 0;
    return 1;
}
static int file_name_ok(const char *v) {
    for (const char *p = v; *p; p++) if (*p == '/' || *p == '\\' || *p == ':' || (unsigned char)*p < 0x20) return 0;
    return strcmp(v, ".") && strcmp(v, "..") && strlen(v) < 64;
}

// ---------------------------------------------------------------- POST /webapi/settings
// section=... and that section's fields. Answers {"ok":true,"message":...}
// or {"error":...}.
static void done(conn_t *c, const char *msg) {
    bb_t b = { 0 };
    bb_str(&b, "{\"ok\":true,\"message\":");
    bb_json_str(&b, msg);
    bb_str(&b, "}");
    resp_json(c, 200, &b);
}
void api_settings_set(conn_t *c, session_t *s) {
    const char *body = c->body.p ? c->body.p : "";
    char sec[24], v[300], out[2048], cmd[400];
    if (form_get(body, "section", sec, sizeof(sec)) != 1) { resp_err(c, 400, "no section"); return; }

    if (!strcmp(sec, "name")) {
        if (form_get(body, "name", v, sizeof(v)) != 1) { resp_err(c, 400, "no name"); return; }
        for (const char *p = v; *p; p++) if (*p == ' ' || *p == '"') { resp_err(c, 400, "Use 1 to 15 letters, digits or '-'."); return; }
        snprintf(cmd, sizeof(cmd), "hostname %s", v);
        sh(s, cmd, out, sizeof(out));
        if (!strstr(out, "saved")) { resp_err(c, denied(out) ? 403 : 400, out); return; }
        wa_log("'%s' renamed the server to '%s'", s->user, v);
        // the certificate names the server: a new one
        wa_close_tls_all();
        g_https_ok = cert_init() == 0;
        done(c, "The server name was changed.");
        return;
    }
    if (!strcmp(sec, "disk")) {
        // v5.5: Storage Manager's "Expand C:" (done at the next start: vfs_grow.c);
        // v5.7: "Convert C: to exFAT" (the same way)
        char op[16];
        if (form_get(body, "op", op, sizeof(op)) != 1 || (strcmp(op, "grow") && strcmp(op, "cancel") && strcmp(op, "convert") && strcmp(op, "unconvert"))) {
            resp_err(c, 400, "op: grow, cancel, convert or unconvert"); return;
        }
        int conv = !strcmp(op, "convert") || !strcmp(op, "unconvert");
        sh(s, !strcmp(op, "grow") ? "disk grow" : !strcmp(op, "cancel") ? "disk grow off" : !strcmp(op, "convert") ? "disk convert" : "disk convert off",
           out, sizeof(out));
        if (!strstr(out, "at the next restart") && !strstr(out, "will not be grown") && !strstr(out, "will not be converted")) {
            resp_err(c, denied(out) ? 403 : 409, out); return;
        }
        wa_log("'%s' %s", s->user, !strcmp(op, "grow") ? "asked to expand C: at the next restart" : !strcmp(op, "cancel") ? "cancelled expanding C:"
               : conv && op[0] == 'c' ? "asked to make C: exFAT at the next restart" : "cancelled making C: exFAT");
        done(c, out);
        return;
    }
    if (!strcmp(sec, "volume")) {
        // v5.7: Storage Manager's other disks and volumes (the volume command, srv_vol.c)
        char op[16], disk[16] = "", name[16] = "", nn[16] = "", fs[8] = "", rep[4] = "";
        form_get(body, "op", op, sizeof(op));
        form_get(body, "disk", disk, sizeof(disk));
        form_get(body, "name", name, sizeof(name));
        form_get(body, "new", nn, sizeof(nn));
        form_get(body, "fs", fs, sizeof(fs));
        form_get(body, "repair", rep, sizeof(rep));
        const char *fields[3] = { disk, !strcmp(name, "C:") ? "C" : name, nn };
        for (int i = 0; i < 3; i++)
            for (const char *p = fields[i]; *p; p++)
                if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '-' || *p == '_')) {
                    resp_err(c, 400, "A volume's name: 1 to 11 letters, digits, - or _."); return;
                }
        const char *good;
        if (!strcmp(op, "create") && disk[0] && name[0]) { snprintf(cmd, sizeof(cmd), "volume create %s %s %s", disk, name, strcmp(fs, "fat32") ? "exfat" : "fat32"); good = "made:"; }
        else if (!strcmp(op, "eject") && name[0]) { snprintf(cmd, sizeof(cmd), "volume eject %s", name); good = "ejected"; }
        else if (!strcmp(op, "mount") && disk[0]) { snprintf(cmd, sizeof(cmd), "volume mount %s", disk); good = "mounted"; }
        else if (!strcmp(op, "rename") && name[0] && nn[0]) { snprintf(cmd, sizeof(cmd), "volume rename %s %s", name, nn); good = "renamed"; }
        else if (!strcmp(op, "check") && name[0]) { snprintf(cmd, sizeof(cmd), "volume check %s%s", name, rep[0] == '1' ? " repair" : ""); good = ""; }
        else if (!strcmp(op, "erase") && disk[0]) { snprintf(cmd, sizeof(cmd), "volume erase %s", disk); good = "erased"; }
        else { resp_err(c, 400, "op: create (disk, name, fs), eject (name), mount (disk), rename (name, new), check (name), erase (disk)"); return; }
        sh(s, cmd, out, sizeof(out));
        if (strncmp(out, good, strlen(good)) || strstr(out, "access is denied")) { resp_err(c, strstr(out, "access is denied") ? 403 : 409, out); return; }
        wa_log("'%s' in Storage Manager: %s", s->user, cmd);
        done(c, out);
        return;
    }
    if (!strcmp(sec, "cache")) {
        // v5.7: the write cache on or off (the cache command, srv_mem.c)
        form_get(body, "write", v, sizeof(v));
        if (strcmp(v, "on") && strcmp(v, "off")) { resp_err(c, 400, "write: on or off"); return; }
        snprintf(cmd, sizeof(cmd), "cache write %s", v);
        sh(s, cmd, out, sizeof(out));
        if (strncmp(out, "write cache:", 12)) { resp_err(c, denied(out) ? 403 : 409, out); return; }
        wa_log("'%s' turned the write cache %s", s->user, v);
        done(c, out);
        return;
    }
    if (!strcmp(sec, "network")) {
        char mode[16], ip[40], gw[40], dns[40], fb[40];
        form_get(body, "mode", mode, sizeof(mode));
        if (!strcmp(mode, "fixed")) {
            if (form_get(body, "ip", ip, sizeof(ip)) != 1 || !ip[0]) { resp_err(c, 400, "Type the address as 192.168.1.20/24."); return; }
            if (form_get(body, "gateway", gw, sizeof(gw)) != 1) gw[0] = 0;
            if (form_get(body, "dns", dns, sizeof(dns)) != 1) dns[0] = 0;
            for (const char *p = ip; *p; p++) if (!((*p >= '0' && *p <= '9') || *p == '.' || *p == '/')) { resp_err(c, 400, "bad address"); return; }
            for (const char *p = gw; *p; p++) if (!((*p >= '0' && *p <= '9') || *p == '.')) { resp_err(c, 400, "bad gateway"); return; }
            for (const char *p = dns; *p; p++) if (!((*p >= '0' && *p <= '9') || *p == '.')) { resp_err(c, 400, "bad DNS server"); return; }
            if (dns[0] && !gw[0]) { resp_err(c, 400, "A DNS server needs a gateway too."); return; }
            snprintf(cmd, sizeof(cmd), "net fixed %s %s %s", ip, gw, dns);
        } else snprintf(cmd, sizeof(cmd), "net dhcp");
        // the fallback and mDNS first (they do not move the address)
        if (form_get(body, "fallback", fb, sizeof(fb)) == 1) {
            for (const char *p = fb; *p; p++) if (!((*p >= '0' && *p <= '9') || *p == '.' || *p == '/' || (*p >= 'a' && *p <= 'z'))) { resp_err(c, 400, "bad fallback address"); return; }
            char c2[80];
            snprintf(c2, sizeof(c2), "net fallback %s", fb[0] ? fb : "off");
            sh(s, c2, out, sizeof(out));
            if (!strstr(out, "saved") && !strstr(out, "applied")) { resp_err(c, 400, out); return; }
        }
        if (form_get(body, "mdns", v, sizeof(v)) == 1) {
            sh(s, v[0] == '1' ? "net mdns on" : "net mdns off", out, sizeof(out));
        }
        sh(s, cmd, out, sizeof(out));
        if (!strstr(out, "saved") && !strstr(out, "applied")) { resp_err(c, denied(out) ? 403 : 400, out); return; }
        wa_log("'%s' changed the network settings (%s)", s->user, cmd + 4);
        done(c, "The network settings were saved.");
        return;
    }
    if (!strcmp(sec, "cpu")) {
        // v5.6 Phase 5: Hardware & Power > Processor -> `cpu set` (all or
        // nothing: the kernel checks every value, Administrators only)
        static const char *const keys[] = { "cores", "reserve", "net", "ioapic", 0 };
        static const char *const pins[] = { "webadmind", "httpsd", "sshd", "smbd", 0 };
        int o = snprintf(cmd, sizeof(cmd), "cpu set");
        for (int i = 0; keys[i]; i++) {
            if (form_get(body, keys[i], v, sizeof(v)) != 1 || !v[0]) continue;
            for (const char *p = v; *p; p++) if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'z'))) { resp_err(c, 400, "bad value"); return; }
            o += snprintf(cmd + o, sizeof(cmd) - o, " %s=%s", keys[i], v);
        }
        for (int i = 0; pins[i]; i++) {
            char k[24];
            snprintf(k, sizeof(k), "pin_%s", pins[i]);
            if (form_get(body, k, v, sizeof(v)) != 1) continue;
            if (!v[0]) strcpy(v, "off");
            for (const char *p = v; *p; p++) if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'z'))) { resp_err(c, 400, "bad core"); return; }
            o += snprintf(cmd + o, sizeof(cmd) - o, " pin.%s=%s", pins[i], v);
        }
        if (!strcmp(cmd, "cpu set")) { resp_err(c, 400, "nothing to change"); return; }
        sh(s, cmd, out, sizeof(out));
        if (strncmp(out, "saved", 5)) { resp_err(c, denied(out) ? 403 : 400, out); return; }
        wa_log("'%s' changed the processor settings (%s)", s->user, cmd + 8);
        char msg[300];
        first_line(out, msg, sizeof(msg));
        done(c, strstr(msg, "next start") ? "Saved. The cores, the cores kept free, the network's core and the interrupts change at the next restart." : "Saved.");
        return;
    }
    if (!strcmp(sec, "services")) {
        static const char *const names[] = { "ssh", "smb", "http", "https", "icmp", "ntp", "serial", "qga", 0 };
        int changed = 0;
        for (int i = 0; names[i]; i++) {
            if (form_get(body, names[i], v, sizeof(v)) != 1) continue;
            snprintf(cmd, sizeof(cmd), "services %s %s", names[i], v[0] == '1' ? "on" : "off");
            sh(s, cmd, out, sizeof(out));
            if (!strstr(out, "saved")) { resp_err(c, denied(out) ? 403 : 400, out); return; }
            changed++;
        }
        if (changed) wa_log("'%s' switched services", s->user);
        done(c, "Saved.");
        return;
    }
    if (!strcmp(sec, "ssh")) {
        long port = form_int(body, "port", 22), pwl = form_int(body, "password_login", 1), max = form_int(body, "max_sessions", 4);
        if (!port_ok(port) || port == g_cfg.http_port || port == g_cfg.https_port) { resp_err(c, 400, "Choose a free port from 1 to 65535."); return; }
        if (max < 1 || max > 8) { resp_err(c, 400, "Sessions: 1 to 8."); return; }
        char text[800];
        snprintf(text, sizeof(text),
                 "# SmolOS SSH server settings (Control Panel > Remote Shell edits this file).\r\n"
                 "# port: TCP port to listen on (22 is the normal SSH port)\r\nport=%ld\r\n"
                 "# password_login: 1 = the account password works, 0 = only keys in authorized_keys\r\npassword_login=%d\r\n"
                 "# max_sessions: connections at the same time (1-8)\r\nmax_sessions=%ld\r\n", port, pwl ? 1 : 0, max);
        plat_mkdir("/system/ssh");
        if (write_as(s, SSH_CFG, text) < 0) { resp_err(c, 403, "C:\\system\\ssh\\sshd.cfg could not be written."); return; }
        sh(s, "services restart ssh", out, sizeof(out));
        wa_log("'%s' changed the SSH settings (port %ld)", s->user, port);
        done(c, "Saved. The remote shell was restarted if it was on.");
        return;
    }
    if (!strcmp(sec, "smb")) {
        char share[40], signing[16];
        if (form_get(body, "share", share, sizeof(share)) != 1 || !share[0] || strchr(share, '\\') || strchr(share, '/') || strchr(share, '$') || !text_ok(share, 32)) {
            resp_err(c, 400, "The share name cannot be empty or contain \\ / $."); return;
        }
        long ro = form_int(body, "read_only", 0);
        if (form_get(body, "signing", signing, sizeof(signing)) != 1 || (strcmp(signing, "required") && strcmp(signing, "enabled"))) snprintf(signing, sizeof(signing), "required");
        char text[900];
        snprintf(text, sizeof(text),
                 "# SmolOS file sharing (Control Panel > File Sharing edits this file).\r\n"
                 "# Every account with a sharing password can log on as itself.\r\n"
                 "share=%s\r\n# read_only: 1 = other computers can only read\r\nread_only=%d\r\n"
                 "# signing: required (recommended) or enabled\r\nsigning=%s\r\n", share, ro ? 1 : 0, signing);
        plat_mkdir("/system/smb");
        if (write_as(s, SMB_CFG, text) < 0) { resp_err(c, 403, "C:\\system\\smb\\smb.cfg could not be written."); return; }
        sh(s, "services restart smb", out, sizeof(out));
        wa_log("'%s' changed the file sharing settings (share %s)", s->user, share);
        done(c, "Saved. File sharing was restarted if it was on.");
        return;
    }
    if (!strcmp(sec, "web")) {
        char name[80], home[80], nf[80], cur[4096], def[16];
        read_as(s, SITE_CFG, cur, sizeof(cur));
        if (form_get(body, "name", name, sizeof(name)) != 1) cfg_value(cur, "name", name, sizeof(name), "My SmolOS site");
        if (form_get(body, "home", home, sizeof(home)) != 1) cfg_value(cur, "home", home, sizeof(home), "index.html");
        if (form_get(body, "not_found", nf, sizeof(nf)) != 1) cfg_value(cur, "not_found", nf, sizeof(nf), "404.html");
        cfg_value(cur, "port", def, sizeof(def), "80");
        long port = form_int(body, "port", atol(def));
        cfg_value(cur, "https_port", def, sizeof(def), "443");
        long hport = form_int(body, "https_port", atol(def));
        cfg_value(cur, "listing", def, sizeof(def), "0");
        long listing = form_int(body, "listing", atol(def));
        cfg_value(cur, "log", def, sizeof(def), "1");
        long log = form_int(body, "log", atol(def));
        if (!text_ok(name, 60) || !home[0] || !file_name_ok(home) || !file_name_ok(nf)) { resp_err(c, 400, "The site name or the page names cannot be used."); return; }
        if (!port_ok(port) || !port_ok(hport) || port == hport || port == g_cfg.http_port || port == g_cfg.https_port ||
            hport == g_cfg.http_port || hport == g_cfg.https_port) { resp_err(c, 400, "Choose two different free ports (not the web admin's)."); return; }
        char text[1600];
        snprintf(text, sizeof(text),
                 "# SmolOS web hosting settings (C:\\www\\site.cfg)\n"
                 "# This file is never sent to visitors.\n\n"
                 "# Name shown on the built-in error page and on folder listings\nname=%s\n\n"
                 "# TCP port to listen on. 80 is the normal web port\nport=%ld\n\n"
                 "# File sent for \"/\" and for every folder\nhome=%s\n\n"
                 "# Page sent when a file does not exist (empty = built-in page)\nnot_found=%s\n\n"
                 "# 1 = show a list of the files in folders that have no home page\nlisting=%d\n\n"
                 "# 1 = write every request to C:\\system\\web.log\nlog=%d\n\n"
                 "# Port of the secure web server (HTTPS). 443 is the normal secure web port.\nhttps_port=%ld\n",
                 name, port, home, nf, listing ? 1 : 0, log ? 1 : 0, hport);
        if (write_as(s, SITE_CFG, text) < 0) { resp_err(c, 403, "C:\\www\\site.cfg could not be written."); return; }
        sh(s, "web restart", out, sizeof(out));
        sh(s, "services restart https", out, sizeof(out));
        wa_log("'%s' changed the web hosting settings", s->user);
        done(c, "Saved. The web servers read the new settings.");
        return;
    }
    if (!strcmp(sec, "portal")) {
        wa_cfg_t n = g_cfg;
        n.http_port = (int)form_int(body, "http_port", g_cfg.http_port);
        n.https_port = (int)form_int(body, "https_port", g_cfg.https_port);
        n.redirect = form_int(body, "redirect", g_cfg.redirect) ? 1 : 0;
        n.timeout_min = (int)form_int(body, "timeout", g_cfg.timeout_min);
        n.attempts = (int)form_int(body, "attempts", g_cfg.attempts);
        n.pause_min = (int)form_int(body, "pause", g_cfg.pause_min);
        if (form_get(body, "hosts", v, sizeof(v)) == 1) {
            for (const char *p = v; *p; p++)
                if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '.' || *p == '-' || *p == ',' || *p == ' ')) {
                    resp_err(c, 400, "Host names: letters, digits, '.', '-', separated by commas."); return;
                }
            if (strlen(v) >= sizeof(n.hosts)) { resp_err(c, 400, "too many host names"); return; }
            snprintf(n.hosts, sizeof(n.hosts), "%s", v);
        }
        if (!port_ok(n.http_port) || !port_ok(n.https_port) || n.http_port == n.https_port) { resp_err(c, 400, "Choose two different ports from 1 to 65535."); return; }
        if (n.timeout_min < 1 || n.timeout_min > 1440 || n.attempts < 1 || n.attempts > 100 || n.pause_min < 1 || n.pause_min > 1440) { resp_err(c, 400, "A value is out of range."); return; }
        wa_cfg_t before = g_cfg;
        g_cfg = n;
        uint32_t old = plat_become(s->uid);
        int r = cfg_save();
        plat_become(old);
        if (r < 0) { g_cfg = before; resp_err(c, 403, "C:\\system\\webadmin\\webadmin.cfg could not be written."); return; }
        wa_log("'%s' changed the login portal (ports %d/%d)", s->user, n.http_port, n.https_port);
        done(c, before.https_port != n.https_port || before.http_port != n.http_port ? "Saved. The web admin now listens on the new ports: open it there." : "Saved.");
        return;
    }
    if (!strcmp(sec, "time")) {
        char tz[16], server[80], date[32];
        if (form_get(body, "tz", tz, sizeof(tz)) == 1) {
            for (const char *p = tz; *p; p++) if (!((*p >= '0' && *p <= '9') || *p == ':' || *p == '+' || *p == '-' || *p == 'U' || *p == 'T' || *p == 'C')) { resp_err(c, 400, "bad time zone"); return; }
            snprintf(cmd, sizeof(cmd), "timezone %s", tz);
            sh(s, cmd, out, sizeof(out));
            if (!strstr(out, "saved")) { resp_err(c, 400, out); return; }
        }
        if (form_get(body, "ntp_server", server, sizeof(server)) == 1 && server[0]) {
            for (const char *p = server; *p; p++) if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '.' || *p == '-' || *p == ':')) { resp_err(c, 400, "bad NTP server"); return; }
            snprintf(cmd, sizeof(cmd), "services ntpserver %s", server);
            sh(s, cmd, out, sizeof(out));
            if (!strstr(out, "saved")) { resp_err(c, 400, out); return; }
        }
        if (form_get(body, "ntp", v, sizeof(v)) == 1) {
            sh(s, v[0] == '1' ? "services ntp on" : "services ntp off", out, sizeof(out));
            if (v[0] == '1') sh(s, "ntp sync", out, sizeof(out));
        }
        if (form_get(body, "date", date, sizeof(date)) == 1 && date[0]) {
            // "YYYY-MM-DD HH:MM[:SS]"
            for (const char *p = date; *p; p++) if (!((*p >= '0' && *p <= '9') || *p == '-' || *p == ':' || *p == ' ')) { resp_err(c, 400, "bad date"); return; }
            snprintf(cmd, sizeof(cmd), "date set %s", date);
            sh(s, cmd, out, sizeof(out));
            if (!strstr(out, "clock set")) { resp_err(c, 400, out); return; }
            wa_log("'%s' set the clock to %s", s->user, date);
        }
        done(c, "Saved.");
        return;
    }
    if (!strcmp(sec, "desktop")) {
        long on = form_int(body, "on", 0);
        sh(s, on ? "desktop on" : "desktop off", out, sizeof(out));
        if (denied(out) || !(strstr(out, "saved") || strstr(out, "starting"))) { resp_err(c, 400, out); return; }
        wa_log("'%s' turned the desktop %s", s->user, on ? "on" : "off");
        char msg[200];
        first_line(out, msg, sizeof(msg));
        done(c, msg);
        return;
    }
    if (!strcmp(sec, "ntpsync")) {
        sh(s, "ntp sync", out, sizeof(out));
        done(c, out);
        return;
    }
    if (!strcmp(sec, "cert")) {
        // make a new self-signed certificate
        uint32_t old = plat_become(PLAT_UID_SYSTEM);
        plat_unlink("/system/webadmin/cert.pem");
        plat_unlink("/system/webadmin/key.pem");
        plat_become(old);
        wa_close_tls_all();
        int r = cert_init();
        g_https_ok = r == 0;
        wa_log("'%s' made a new certificate for the web admin", s->user);
        if (r < 0) { resp_err(c, 500, "A new certificate could not be made."); return; }
        done(c, "A new certificate was made. Your browser will warn once more.");
        return;
    }
    resp_err(c, 400, "unknown section");
}

// ---------------------------------------------------------------- User & Group
void api_users(conn_t *c, session_t *s) {
    if (!strcmp(c->rq.method, "GET")) {
        bb_t b = { 0 };
        bb_str(&b, "{\"users\":[");
        plat_user_t u;
        for (int i = 0; i < 64 && plat_user_at(i, &u) == 0; i++) {
            bb_str(&b, "{");
            bb_json_kv(&b, "name", u.name);
            bb_json_ki(&b, "uid", u.uid);
            bb_json_ki(&b, "admin", u.admin);
            bb_json_ki(&b, "password", u.has_password);
            bb_json_ki(&b, "sharing", u.has_share_password);
            bb_json_ki(&b, "me", u.uid == s->uid);
            bb_json_end(&b, '}');
            bb_str(&b, ",");
        }
        bb_json_end(&b, ']');
        static char all[4096];
        sh(s, "services config", all, sizeof(all));
        const char *w = strstr(all, "www_editors=");
        bb_fmt(&b, ",\"www_editors\":%d}", w ? w[12] == '1' : 0);
        resp_json(c, 200, &b);
        return;
    }
    const char *body = c->body.p ? c->body.p : "";
    char op[16], name[40], pw[132], old_pw[132];
    if (form_get(body, "op", op, sizeof(op)) != 1) { resp_err(c, 400, "no op"); return; }
    if (form_get(body, "name", name, sizeof(name)) != 1) name[0] = 0;
    long r;
    uint32_t prev = plat_become(s->uid);
    if (!strcmp(op, "add")) {
        if (form_get(body, "password", pw, sizeof(pw)) != 1) pw[0] = 0;
        if (strlen(pw) < 8) { plat_become(prev); resp_err(c, 400, "The password must have at least 8 characters."); return; }
        r = plat_account(1, name, pw, 0, form_int(body, "admin", 0) == 1);
        if (r >= 0) wa_log("'%s' added the account '%s' (%s)", s->user, name, form_int(body, "admin", 0) == 1 ? "Administrator" : "Standard user");
        if (r >= 0) r = 0;
    } else if (!strcmp(op, "remove")) {
        r = plat_account(2, name, 0, 0, form_int(body, "delete_files", 0) == 1);
        if (r == 0) wa_log("'%s' removed the account '%s'", s->user, name);
    } else if (!strcmp(op, "type")) {
        r = plat_account(3, name, 0, 0, form_int(body, "admin", 0) == 1);
        if (r == 0) wa_log("'%s' made '%s' %s", s->user, name, form_int(body, "admin", 0) == 1 ? "an Administrator" : "a Standard user");
    } else if (!strcmp(op, "password")) {
        if (form_get(body, "password", pw, sizeof(pw)) != 1) pw[0] = 0;
        if (form_get(body, "old", old_pw, sizeof(old_pw)) != 1) old_pw[0] = 0;
        if (strlen(pw) < 8) { plat_become(prev); resp_err(c, 400, "The password must have at least 8 characters."); return; }
        r = plat_account(4, name, old_pw, pw, 0);
        if (r == 0) wa_log("'%s' changed the password of '%s'", s->user, name);
    } else if (!strcmp(op, "sharepw")) {
        if (form_get(body, "password", pw, sizeof(pw)) != 1) pw[0] = 0;
        r = plat_account(5, name, pw, 0, 0);
        if (r == 0) wa_log("'%s' %s the sharing password of '%s'", s->user, pw[0] ? "set" : "removed", name);
    } else if (!strcmp(op, "www")) {
        r = plat_account(6, 0, 0, 0, form_int(body, "on", 0) == 1);
    } else r = -22;
    plat_become(prev);
    memset(pw, 0, sizeof(pw)); memset(old_pw, 0, sizeof(old_pw));
    if (r < 0) {
        static const char *const msg[] = { "", "The current password is incorrect.", "", "Only an Administrator can do that.",
            "That name or password cannot be used (names: 1-20 letters, digits, '.', '_' or '-'; sharing passwords: 8 or more characters).",
            "There is already an account with that name.", "There must always be at least one Administrator.",
            "The account list could not be saved.", "There are already 16 accounts.", "There is no such account.",
            "You cannot remove the account you are signed in with.", "The account list is damaged." };
        resp_err(c, 400, (-r >= 1 && -r <= 11) ? msg[-r] : "That cannot be done.");
        return;
    }
    resp_ok(c);
}

// ---------------------------------------------------------------- the settings file
// One text file with [sections]; accounts are not in it (their passwords
// stay on this server).
static void add_file(bb_t *b, session_t *s, const char *sec, const char *path) {
    static char buf[8192];
    read_as(s, path, buf, sizeof(buf));
    bb_fmt(b, "[%s]\n", sec);
    for (char *ln = buf; ln && *ln; ) {
        char *nl = strchr(ln, '\n');
        if (nl) *nl = 0;
        size_t l = strlen(ln);
        while (l && ln[l - 1] == '\r') ln[--l] = 0;
        if (ln[0] && ln[0] != '#' && strchr(ln, '=')) { bb_str(b, ln); bb_str(b, "\n"); }
        ln = nl ? nl + 1 : 0;
    }
    bb_str(b, "\n");
}
void api_export(conn_t *c, session_t *s) {
    plat_identity_t id;
    plat_identity(&id);
    char tbuf[32];
    plat_time_str(tbuf, sizeof(tbuf));
    bb_t b = { 0 };
    bb_fmt(&b, "# SmolOS Server settings, exported %s from %s (version %s).\n"
               "# Import it in Control Panel > Update & Restore. Accounts and passwords are not in this file.\n\n",
           tbuf, id.computer, SMOLOS_VERSION_STR);
    bb_fmt(&b, "[server]\nname=%s\n\n", id.computer);
    static char out[4096];
    sh(s, "net config", out, sizeof(out));
    bb_str(&b, "[network]\n");
    static const char *const nk[] = { "mode=", "cfg_ip=", "cfg_mask=", "cfg_gateway=", "cfg_dns=", "fallback=", "mdns=", 0 };
    for (char *ln = out; ln && *ln; ) {
        char *nl = strchr(ln, '\n');
        if (nl) *nl = 0;
        for (int i = 0; nk[i]; i++) if (!strncmp(ln, nk[i], strlen(nk[i]))) { bb_str(&b, ln); bb_str(&b, "\n"); }
        ln = nl ? nl + 1 : 0;
    }
    bb_str(&b, "\n");
    add_file(&b, s, "services", "/system/services.cfg");
    add_file(&b, s, "ssh", SSH_CFG);
    add_file(&b, s, "smb", SMB_CFG);
    add_file(&b, s, "web", SITE_CFG);
    add_file(&b, s, "webadmin", "/system/webadmin/webadmin.cfg");
    char name[80];
    snprintf(name, sizeof(name), "Content-Disposition: attachment; filename=\"%s-settings.txt\"\r\nCache-Control: no-store\r\n", id.computer);
    resp_begin(c, 200, "text/plain; charset=utf-8", b.n, name);
    bb_put(&c->out, b.p, b.n);
    bb_free(&b);
    wa_log("'%s' exported the settings", s->user);
}

// Apply a settings file (the form field "data").
void api_import(conn_t *c, session_t *s) {
    const char *body = c->body.p ? c->body.p : "";
    static char data[65536];
    if (form_get(body, "data", data, sizeof(data)) != 1 || !strstr(data, "[server]")) { resp_err(c, 400, "That is not a SmolOS Server settings file."); return; }
    char sec[24] = "", out[1024], cmd[400];
    bb_t files[4] = { { 0 } };                  // ssh, smb, web, webadmin
    static const char *const fsec[] = { "ssh", "smb", "web", "webadmin" };
    static const char *const fpath[] = { SSH_CFG, SMB_CFG, SITE_CFG, "/system/webadmin/webadmin.cfg" };
    char netmode[16] = "", ip[24] = "", mask[24] = "", gw[24] = "", dns[24] = "";
    int applied = 0, problems = 0;
    for (char *ln = data; ln && *ln; ) {
        char *nl = strchr(ln, '\n');
        if (nl) *nl = 0;
        size_t l = strlen(ln);
        while (l && (ln[l - 1] == '\r' || ln[l - 1] == ' ')) ln[--l] = 0;
        if (ln[0] == '[') { snprintf(sec, sizeof(sec), "%.*s", (int)(l > 2 ? l - 2 : 0), ln + 1); }
        else if (ln[0] && ln[0] != '#') {
            char *eq = strchr(ln, '=');
            if (eq) {
                *eq = 0;
                const char *k = ln, *v = eq + 1;
                int safe = 1;
                for (const char *p = k; *p; p++) if (!((*p >= 'a' && *p <= 'z') || *p == '_')) safe = 0;
                for (const char *p = v; *p; p++) if (*p == '"' || (unsigned char)*p < 0x20) safe = 0;
                if (!strcmp(sec, "network") || !strcmp(sec, "services") || !strcmp(sec, "server"))
                    for (const char *p = v; *p; p++)
                        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '.' || *p == ':' || *p == '/' || *p == '-' || *p == '_')) safe = 0;
                if (!safe || strlen(v) > 200) { problems++; }
                else if (!strcmp(sec, "server") && !strcmp(k, "name")) {
                    snprintf(cmd, sizeof(cmd), "hostname %s", v);
                    sh(s, cmd, out, sizeof(out)); if (strstr(out, "saved")) applied++; else problems++;
                } else if (!strcmp(sec, "network")) {
                    if (!strcmp(k, "mode")) snprintf(netmode, sizeof(netmode), "%s", v);
                    else if (!strcmp(k, "cfg_ip")) snprintf(ip, sizeof(ip), "%s", v);
                    else if (!strcmp(k, "cfg_mask")) snprintf(mask, sizeof(mask), "%s", v);
                    else if (!strcmp(k, "cfg_gateway")) snprintf(gw, sizeof(gw), "%s", v);
                    else if (!strcmp(k, "cfg_dns")) snprintf(dns, sizeof(dns), "%s", v);
                    else if (!strcmp(k, "fallback")) { snprintf(cmd, sizeof(cmd), "net fallback %s", v); sh(s, cmd, out, sizeof(out)); applied++; }
                    else if (!strcmp(k, "mdns")) { sh(s, v[0] == '1' ? "net mdns on" : "net mdns off", out, sizeof(out)); applied++; }
                } else if (!strcmp(sec, "services")) {
                    if (!strcmp(k, "ntp_server")) snprintf(cmd, sizeof(cmd), "services ntpserver %s", v);
                    else if (!strcmp(k, "tz")) { int m = atoi(v); snprintf(cmd, sizeof(cmd), "timezone %c%02d:%02d", m < 0 ? '-' : '+', abs(m) / 60, abs(m) % 60); }
                    else if (!strcmp(k, "webadmin")) cmd[0] = 0;              // never switch ourselves off
                    else snprintf(cmd, sizeof(cmd), "services %s %s", k, v[0] == '1' ? "on" : "off");
                    if (cmd[0]) { sh(s, cmd, out, sizeof(out)); applied++; }
                } else {
                    for (int i = 0; i < 4; i++) if (!strcmp(sec, fsec[i])) { bb_str(&files[i], k); bb_str(&files[i], "="); bb_str(&files[i], v); bb_str(&files[i], "\n"); }
                }
            }
        }
        ln = nl ? nl + 1 : 0;
    }
    for (int i = 0; i < 4; i++) {
        if (!files[i].n) continue;
        if (i == 3) {
            // the web admin's own settings: keep this session working (ports apply at once)
            uint32_t old = plat_become(s->uid);
            int r = plat_write_file(fpath[i], files[i].p, files[i].n);
            plat_become(old);
            if (r == 0) { cfg_load(); applied++; } else problems++;
        } else if (write_as(s, fpath[i], files[i].p) == 0) applied++;
        else problems++;
        bb_free(&files[i]);
    }
    sh(s, "services restart ssh", out, sizeof(out));
    sh(s, "services restart smb", out, sizeof(out));
    sh(s, "web restart", out, sizeof(out));
    sh(s, "services restart https", out, sizeof(out));
    if (!strcmp(netmode, "fixed") && ip[0] && mask[0]) {
        // mask -> prefix bits
        unsigned a, b2, c2, d;
        int bits = 0;
        if (sscanf(mask, "%u.%u.%u.%u", &a, &b2, &c2, &d) == 4) { uint32_t m = (a << 24) | (b2 << 16) | (c2 << 8) | d; while (bits < 32 && (m & (0x80000000u >> bits))) bits++; }
        snprintf(cmd, sizeof(cmd), "net fixed %s/%d %s %s", ip, bits, gw, dns);
        sh(s, cmd, out, sizeof(out));
        applied++;
    } else if (!strcmp(netmode, "dhcp")) { sh(s, "net dhcp", out, sizeof(out)); applied++; }
    wa_log("'%s' imported a settings file (%d applied, %d skipped)", s->user, applied, problems);
    bb_t b = { 0 };
    bb_fmt(&b, "{\"ok\":true,\"applied\":%d,\"skipped\":%d}", applied, problems);
    resp_json(c, 200, &b);
}
