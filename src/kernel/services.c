// SmolOS — network services switches (v5.0). See services.h.
//
// v5.1: SSH and file sharing are user processes from the app pack
// (sshd, smbd). Switching one on starts its program; switching it off
// ends the process (proc_kill waits for a safe point, so a daemon in the
// middle of a disk write finishes that write first). A restart after a
// settings change is a stop plus a start: the new process retries its
// listen() for a few seconds while the old one is being reaped.
#include "kernel.h"
#include "vfs.h"
#include "services.h"
#include "httpd.h"
#include "users.h"

#define CFG_PATH "/system/services.cfg"

// v5.5: webadmin (the Server edition's web admin, user/daemons/webadmind)
// is the one service that starts on: without it a new server cannot be
// set up. The Desktop Edition does not include it.
#ifdef SERVER_BUILD
#define WEBADMIN_DEFAULT 1
#else
#define WEBADMIN_DEFAULT 0
#endif
// v5.5: serial (the serial console's sign-in) and qga (the QEMU guest
// agent) are switched here too, both on by default
static struct { int http, ntp, icmp, smb, ssh, https, webadmin; char ntp_server[64]; int loaded; int serial, qga; } g = { 0, 0, 1, 0, 0, 0, WEBADMIN_DEFAULT, "pool.ntp.org", 0, 1, 1 };

extern void ntp_set_enabled(int on);
extern void ntp_set_tz(int minutes);
extern int  ntp_tz(void);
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
                else if (!strcmp(line, "https")) g.https = v[0] == '1';
                else if (!strcmp(line, "webadmin")) g.webadmin = v[0] == '1';
                else if (!strcmp(line, "serial")) g.serial = v[0] == '1';
                else if (!strcmp(line, "qga")) g.qga = v[0] == '1';
                else if (!strcmp(line, "tz")) {                    // v5.5: minutes east of UTC
                    int neg = v[0] == '-', m = 0;
                    for (const char *q = v + (v[0] == '-' || v[0] == '+'); *q >= '0' && *q <= '9' && m < 100000; q++) m = m * 10 + (*q - '0');
                    if (m <= 14 * 60) ntp_set_tz(neg ? -m : m);
                }
                else if (!strcmp(line, "ntp_server") && v[0]) { strncpy(g.ntp_server, v, sizeof(g.ntp_server) - 1); g.ntp_server[sizeof(g.ntp_server) - 1] = 0; }
            }
            n = 0;
            if (*p == 0) break;
        } else if (n < (int)sizeof(line) - 1) line[n++] = *p;
    }
}

int services_save(void) {
    char buf[360];
    ksnprintf(buf, sizeof(buf), "# SmolOS network services (1 = on)\nicmp=%d\nhttp=%d\nhttps=%d\nntp=%d\nntp_server=%s\nsmb=%d\nssh=%d\nwebadmin=%d\ntz=%d\nserial=%d\nqga=%d\n",
              g.icmp, g.http, g.https, g.ntp, g.ntp_server, g.smb, g.ssh, g.webadmin, ntp_tz(), g.serial, g.qga);
    uint32_t old = cred_enter_system();              // v5.4: the kernel's own file
    vfs_mkdir_p("/system");
    int r = vfs_write_file(CFG_PATH, buf, strlen(buf)) < 0 ? -1 : 0;
    cred_leave(old);
    return r;
}

typedef struct { const char *svc, *exe; int pid; } daemon_t;
// v5.2: https (the secure web server, user/daemons/httpsd)
#define NDAEMONS 4
static daemon_t g_daemons[NDAEMONS] = { { "ssh", "sshd", 0 }, { "smb", "smbd", 0 }, { "https", "httpsd", 0 }, { "webadmin", "webadmind", 0 } };

static daemon_t *daemon_of(const char *svc) {
    for (int i = 0; i < NDAEMONS; i++) if (!strcmp(g_daemons[i].svc, svc)) return &g_daemons[i];
    return 0;
}
static int daemon_present(const daemon_t *d) {
    const uint8_t *img; uint32_t size;
    return pak_find(d->exe, &img, &size) == 0;
}
static int daemon_running(daemon_t *d) {
    if (d->pid && !proc_alive(d->pid)) d->pid = 0;
    return d->pid != 0;
}
static void daemon_apply(daemon_t *d, int on) {
    if (on && !daemon_running(d)) {
        if (!daemon_present(d)) { kprintf("[services] %s: '%s' is not in the app pack\n", d->svc, d->exe); return; }
        d->pid = proc_spawn_as(d->exe, "", 0, ACC_UID_SYSTEM, "/");   // v5.4: services run as SYSTEM
        if (d->pid < 0) d->pid = 0;
        kprintf("[services] %s: started %s (pid %d)\n", d->svc, d->exe, d->pid);
    } else if (!on && daemon_running(d)) {
        kprintf("[services] %s: stopping %s (pid %d)\n", d->svc, d->exe, d->pid);
        proc_kill(d->pid);
        d->pid = 0;
    }
}

static void apply(void) {
    httpd_set_enabled(g.http);
    ntp_set_enabled(g.ntp);
    daemon_apply(daemon_of("ssh"), g.ssh);
    daemon_apply(daemon_of("smb"), g.smb);
    daemon_apply(daemon_of("https"), g.https);
    daemon_apply(daemon_of("webadmin"), g.webadmin);
}

// v5.1: settings of a daemon changed (Control Panel): start it again so
// it reads them. Does nothing while the service is switched off.
void services_restart(const char *name) {
    daemon_t *d = daemon_of(name);
    if (!d || services_get(name) != 1 || !users_caller_is_admin()) return;
    int old = d->pid;
    daemon_apply(d, 0);
    // v5.5: the old program's sockets close when it is reaped: reap it
    // here, so the new one gets its port at once (else it retries its
    // listen() until the reaper came by). Not when a program restarts
    // itself: it ends only when this system call returns.
    if (old > 0 && old != proc_current_pid())
        for (int i = 0; i < 30 && proc_exists(old); i++) { proc_reap(); if (proc_exists(old)) task_sleep_ms(100); }
    daemon_apply(d, 1);
}

// v5.5: stop every network service program (a clean shutdown).
void services_stop_all(void) {
    for (int i = 0; i < NDAEMONS; i++) daemon_apply(&g_daemons[i], 0);
}

void services_init(void) {
    web_ensure_files();                // C:\www with README.txt, site.cfg, 404.html (v5.1)
    char buf[512];
    uint32_t old = cred_enter_system();
    int64_t n = vfs_read_file(CFG_PATH, buf, sizeof(buf) - 1);
    cred_leave(old);
    if (n > 0) { buf[n] = 0; parse(buf); g.loaded = 1; }
    kprintf("[services] icmp=%d http=%d https=%d ntp=%d (server %s) smb=%d ssh=%d webadmin=%d%s\n",
            g.icmp, g.http, g.https, g.ntp, g.ntp_server, g.smb, g.ssh, g.webadmin, n > 0 ? "" : " [defaults: no services.cfg]");
    apply();
}

int services_get(const char *name) {
    if (!strcmp(name, "http")) return g.http;
    if (!strcmp(name, "ntp")) return g.ntp;
    if (!strcmp(name, "icmp")) return g.icmp;
    if (!strcmp(name, "smb")) return g.smb;
    if (!strcmp(name, "ssh")) return g.ssh;
    if (!strcmp(name, "https")) return g.https;
    if (!strcmp(name, "webadmin")) return g.webadmin;
    if (!strcmp(name, "serial")) return g.serial;
    if (!strcmp(name, "qga")) return g.qga;
    return -1;
}
int services_available(const char *name) {
    daemon_t *d = daemon_of(name);
    return d ? daemon_present(d) : services_get(name) >= 0;
}
// v5.4: switching services is for Administrators (SERVICES_EDENIED).
int services_set(const char *name, int on) {
    on = on ? 1 : 0;
    if (services_get(name) < 0) return -1;
    if (!users_caller_is_admin()) return SERVICES_EDENIED;
    if (!strcmp(name, "http")) g.http = on;
    else if (!strcmp(name, "ntp")) g.ntp = on;
    else if (!strcmp(name, "icmp")) g.icmp = on;
    else if (!strcmp(name, "serial")) g.serial = on;
    else if (!strcmp(name, "qga")) g.qga = on;
    else if (!strcmp(name, "smb") || !strcmp(name, "ssh") || !strcmp(name, "https") || !strcmp(name, "webadmin")) {
        if (!services_available(name)) return -2;       // program missing from the app pack
        if (!strcmp(name, "smb")) g.smb = on; else if (!strcmp(name, "ssh")) g.ssh = on;
        else if (!strcmp(name, "https")) g.https = on; else g.webadmin = on;
    }
    else return -1;
    apply();
    return services_save();
}
const char *services_ntp_server(void) { return g.ntp_server; }
int services_set_ntp_server(const char *s) {
    if (!users_caller_is_admin()) return SERVICES_EDENIED;
    if (!s || !*s || strlen(s) >= sizeof(g.ntp_server)) return -1;
    strcpy(g.ntp_server, s);
    return services_save();
}
int services_icmp_enabled(void) { return g.icmp; }
// v5.5: the time zone, minutes east of UTC (-12:00 .. +14:00)
int services_set_tz(int minutes) {
    if (!users_caller_is_admin()) return SERVICES_EDENIED;
    if (minutes < -12 * 60 || minutes > 14 * 60) return -1;
    ntp_set_tz(minutes);
    return services_save();
}
int services_tz(void) { return ntp_tz(); }
const char *services_status(const char *name) {
    if (!strcmp(name, "http")) return httpd_status();
    if (!strcmp(name, "ntp")) return ntp_status();
    if (!strcmp(name, "icmp")) return g.icmp ? "answering ping (visible on LAN scans)" : "ignoring ping";
    if (!strcmp(name, "serial")) return g.serial ? "on: Administrators can sign in on the serial port" : "off";
    if (!strcmp(name, "qga")) return g.qga ? "on: answering the hypervisor's guest agent" : "off";
    daemon_t *d = daemon_of(name);
    if (!d) return "unknown service";
    if (!daemon_present(d)) return "not included in this build";
    static char buf[NDAEMONS][160];
    char *b = buf[d - g_daemons];
    if (services_get(name) != 1) return daemon_running(d) ? "off (stopping)" : "off";
    if (!daemon_running(d)) { ksnprintf(b, 160, "not running: %s stopped (see the serial log)", d->exe); return b; }
    char st[96];
    if (proc_status(d->pid, st, sizeof(st)) < 0 || !st[0]) strcpy(st, "starting");
    ksnprintf(b, 160, "on: %s", st);
    return b;
}
