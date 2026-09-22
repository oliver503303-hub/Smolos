// SmolOS — network services switches (v5.0). See services.h.
#include "kernel.h"
#include "vfs.h"
#include "services.h"

#define CFG_PATH "/system/services.cfg"

static struct { int http, ntp, icmp, smb, ssh; char ntp_server[64]; int loaded; } g = { 0, 0, 1, 0, 0, "pool.ntp.org", 0 };

extern void httpd_set_enabled(int on);
extern const char *httpd_status(void);
extern void ntp_set_enabled(int on);
extern const char *ntp_status(void);

static void parse(const char *text) {
    char line[96]; int n = 0;
    for (const char *p = text; ; p++) {
        if (*p == '\n' || *p == 0) {
            line[n] = 0;
            char *eq = strchr(line, '=');
            if (eq) {
                *eq = 0; const char *v = eq + 1;
                if (!strcmp(line, "http")) g.http = v[0] == '1';
                else if (!strcmp(line, "ntp")) g.ntp = v[0] == '1';
                else if (!strcmp(line, "icmp")) g.icmp = v[0] == '1';
                else if (!strcmp(line, "smb")) g.smb = v[0] == '1';
                else if (!strcmp(line, "ssh")) g.ssh = v[0] == '1';
                else if (!strcmp(line, "ntp_server") && v[0]) { strncpy(g.ntp_server, v, sizeof(g.ntp_server) - 1); g.ntp_server[sizeof(g.ntp_server) - 1] = 0; }
            }
            n = 0;
            if (*p == 0) break;
        } else if (n < (int)sizeof(line) - 1) line[n++] = *p;
    }
}

int services_save(void) {
    char buf[256];
    ksnprintf(buf, sizeof(buf), "# SmolOS network services (1 = on)\nicmp=%d\nhttp=%d\nntp=%d\nntp_server=%s\nsmb=%d\nssh=%d\n",
              g.icmp, g.http, g.ntp, g.ntp_server, g.smb, g.ssh);
    vfs_mkdir_p("/system");
    return vfs_write_file(CFG_PATH, buf, strlen(buf)) < 0 ? -1 : 0;
}

static void apply(void) {
    httpd_set_enabled(g.http);
    ntp_set_enabled(g.ntp);
}

void services_init(void) {
    char buf[512];
    int64_t n = vfs_read_file(CFG_PATH, buf, sizeof(buf) - 1);
    if (n > 0) { buf[n] = 0; parse(buf); g.loaded = 1; }
    kprintf("[services] icmp=%d http=%d ntp=%d (server %s) smb=%d ssh=%d%s\n",
            g.icmp, g.http, g.ntp, g.ntp_server, g.smb, g.ssh, n > 0 ? "" : " [defaults: no services.cfg]");
    apply();
}

int services_get(const char *name) {
    if (!strcmp(name, "http")) return g.http;
    if (!strcmp(name, "ntp")) return g.ntp;
    if (!strcmp(name, "icmp")) return g.icmp;
    if (!strcmp(name, "smb")) return g.smb;
    if (!strcmp(name, "ssh")) return g.ssh;
    return -1;
}
int services_available(const char *name) {
    return strcmp(name, "smb") && strcmp(name, "ssh");
}
int services_set(const char *name, int on) {
    on = on ? 1 : 0;
    if (!strcmp(name, "http")) g.http = on;
    else if (!strcmp(name, "ntp")) g.ntp = on;
    else if (!strcmp(name, "icmp")) g.icmp = on;
    else if (!strcmp(name, "smb") || !strcmp(name, "ssh")) return -2;    // not in this version
    else return -1;
    apply();
    return services_save();
}
const char *services_ntp_server(void) { return g.ntp_server; }
int services_set_ntp_server(const char *s) {
    if (!s || !*s || strlen(s) >= sizeof(g.ntp_server)) return -1;
    strcpy(g.ntp_server, s);
    return services_save();
}
int services_icmp_enabled(void) { return g.icmp; }
const char *services_status(const char *name) {
    if (!strcmp(name, "http")) return httpd_status();
    if (!strcmp(name, "ntp")) return ntp_status();
    if (!strcmp(name, "icmp")) return g.icmp ? "answering ping (visible on LAN scans)" : "ignoring ping";
    return "not included in this version";
}
