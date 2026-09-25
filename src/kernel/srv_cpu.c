// SmolOS Server v5.6 Phase 5: what each core does, and its settings.
//
// Every running core has a mode:
//   kernel    core 0 (disk, files, processes, the screen), and the
//             network's core (core 1, Phase 4)
//   shared    the other cores: programs and services, by role below
//   reserved  the last `reserve` cores of C:\system\cpu.cfg, kept free
//             for virtual machines: they run nothing but their idle task
//             (they still answer inter-core interrupts)
// and roles from the plan's table (docs/SERVER_V56_PLAN.md, Phase 5), by
// the number of usable cores U (running minus reserved):
//   U=1  0 everything
//   U=2  0 disk, files, processes, screen · 1 network, services,
//        background work, programs
//   U=3  0 · 1 network and the network services · 2 background work, programs
//   U=4  0 · 1 network · 2 web admin, HTTPS hosting · 3 SSH, file sharing,
//        background work, programs
//   U=5  as 4, background work and programs on 4
//   U=6  0 · 1 network · 2 web admin · 3 HTTPS hosting · 4 SSH, file
//        sharing · 5 background work, programs
//   U=7  as 6, file sharing on 5, background work and programs on 6
//   U=8  0 · 1 network · 2 web admin · 3 HTTPS hosting · 4 SSH · 5 file
//        sharing · 6 background work · 7 programs (later: VMs)
// "Background work" is what task_offload_begin moves off core 0 (password
// hashes, update checks). A program gets its home core once, when it
// starts (proc.c): a pin from cpu.cfg first (pin.NAME=K), else its role
// (webadmind, httpsd, sshd, smbd), else the programs core. Homes do not
// drift: an idle core may borrow a waiting program (task.c), which goes
// home again at its next system call. Without a network core of its own
// (net=0, no card), the network's role joins core 0's and core 1 is
// shared. With one core everything is core 0's, as v5.5.
//
// C:\system\cpu.cfg is read leniently (a line it cannot read is left
// out: the file can never stop a start) and written by `cpu set` only,
// all or nothing, with values left at their default left out.
#include "kernel.h"
#include "vfs.h"
#include "cmdshell.h"
#include "users.h"

#define CFG_PATH  "/system/cpu.cfg"
#define PIN_MAX   8
#define PIN_NAME  16

typedef struct {
    int cores;                              // 0 = all, else at most this many run
    int reserve;                            // the last cores kept free for VMs
    int net;                                // 1: the network on its own core
    int ioapic;                             // 1: device interrupts through the I/O APIC
    int npins;
    struct { char name[PIN_NAME]; int core; } pin[PIN_MAX];
} cpucfg_t;

enum { R_NET, R_WEB, R_HTTPS, R_SSH, R_SMB, R_BG, R_PROG, R_COUNT };
static const char *const k_role_name[R_COUNT] = {
    "network", "web admin", "HTTPS hosting", "SSH", "file sharing", "background work", "programs"
};
// the programs each service role belongs to
static const char *const k_role_prog[R_COUNT] = { 0, "webadmind", "httpsd", "sshd", "smbd", 0, 0 };
// the plan's table: role -> core, by usable cores (1..8), the network on core 1
static const int8_t k_table[9][R_COUNT] = {
    //  net web https ssh smb  bg prog
    {   0,  0,  0,  0,  0,  0,  0 },        // (0: not used)
    {   0,  0,  0,  0,  0,  0,  0 },        // U=1
    {   1,  1,  1,  1,  1,  1,  1 },        // U=2
    {   1,  1,  1,  1,  1,  2,  2 },        // U=3
    {   1,  2,  2,  3,  3,  3,  3 },        // U=4
    {   1,  2,  2,  3,  3,  4,  4 },        // U=5
    {   1,  2,  3,  4,  4,  5,  5 },        // U=6
    {   1,  2,  3,  4,  5,  6,  6 },        // U=7
    {   1,  2,  3,  4,  5,  6,  7 },        // U=8
};

static cpucfg_t g_cfg;                      // as read at boot (the running layout)
static int g_running = 1, g_usable = 1, g_reserved, g_netc;
static int g_role[R_COUNT];                 // role -> core, as running
static int g_mode[SMP_MAX];                 // 0 kernel, 1 shared, 2 reserved, -1 not running

// ---------------------------------------------------------------- cpu.cfg
static void cfg_defaults(cpucfg_t *c) { memset(c, 0, sizeof(*c)); c->net = 1; c->ioapic = 1; }

static int name_ok(const char *s, int n) {
    if (n < 1 || n >= PIN_NAME) return 0;
    for (int i = 0; i < n; i++) {
        char ch = s[i];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-')) return 0;
    }
    return 1;
}
// a small non-negative number (-1 if it is not one)
static int num(const char *s, int n) {
    int v = 0;
    if (n < 1 || n > 3) return -1;
    for (int i = 0; i < n; i++) { if (s[i] < '0' || s[i] > '9') return -1; v = v * 10 + (s[i] - '0'); }
    return v;
}
static int set_pin(cpucfg_t *c, const char *name, int nl, int core) {
    for (int i = 0; i < c->npins; i++)
        if ((int)strlen(c->pin[i].name) == nl && !strncmp(c->pin[i].name, name, nl)) {
            if (core < 0) { c->pin[i] = c->pin[--c->npins]; return 0; }
            c->pin[i].core = core; return 0;
        }
    if (core < 0) return 0;
    if (c->npins >= PIN_MAX) return -1;
    memcpy(c->pin[c->npins].name, name, nl);
    c->pin[c->npins].name[nl] = 0;
    c->pin[c->npins++].core = core;
    return 0;
}
// what a setting may be, in words (a refusal says it)
static const char *allowed(const char *tok) {
    if (!strncmp(tok, "cores=", 6)) return "cores is 1 to 8, or all";
    if (!strncmp(tok, "reserve=", 8)) return "reserve is 0 to 6";
    if (!strncmp(tok, "net=", 4)) return "net is on or off";
    if (!strncmp(tok, "ioapic=", 7)) return "ioapic is on or off";
    if (!strncmp(tok, "pin.", 4)) return "a pin is a program's name and a core from 1 to 7, or off";
    return "the settings are cores, reserve, net, ioapic and pin.NAME";
}
// one "key=value" (strict: -1 and nothing changed if it cannot be used)
static int apply_token(cpucfg_t *c, const char *t, int n) {
    const char *eq = 0;
    for (int i = 0; i < n && !eq; i++) if (t[i] == '=') eq = t + i;
    if (!eq) return -1;
    int kl = (int)(eq - t), vl = n - kl - 1;
    const char *v = eq + 1;
    int on = vl == 2 && !strncmp(v, "on", 2), off = vl == 3 && !strncmp(v, "off", 3);
    int one = vl == 1 && v[0] == '1', zero = vl == 1 && v[0] == '0';
    if (kl == 5 && !strncmp(t, "cores", 5)) {
        if (vl == 3 && !strncmp(v, "all", 3)) { c->cores = 0; return 0; }
        int k = num(v, vl);
        if (k < 1 || k > SMP_MAX) return -1;
        c->cores = k; return 0;
    }
    if (kl == 7 && !strncmp(t, "reserve", 7)) {
        int k = num(v, vl);
        if (k < 0 || k > SMP_MAX - 2) return -1;
        c->reserve = k; return 0;
    }
    if (kl == 3 && !strncmp(t, "net", 3)) { if (on || one) c->net = 1; else if (off || zero) c->net = 0; else return -1; return 0; }
    if (kl == 6 && !strncmp(t, "ioapic", 6)) { if (on || one) c->ioapic = 1; else if (off || zero) c->ioapic = 0; else return -1; return 0; }
    if (kl > 4 && !strncmp(t, "pin.", 4)) {
        if (!name_ok(t + 4, kl - 4)) return -1;
        if (off) return set_pin(c, t + 4, kl - 4, -1);
        int k = num(v, vl);
        if (k < 1 || k >= SMP_MAX) return -1;       // core 0 is the kernel's
        return set_pin(c, t + 4, kl - 4, k);
    }
    return -1;
}
// the file, leniently: a line that cannot be used is left out
static void cfg_read(cpucfg_t *c) {
    cfg_defaults(c);
    char buf[512];
    uint32_t old = cred_enter_system();
    int64_t n = vfs_read_file(CFG_PATH, buf, sizeof(buf) - 1);
    cred_leave(old);
    if (n <= 0) return;
    buf[n] = 0;
    for (char *p = buf; *p; ) {
        char *e = p;
        while (*e && *e != '\n') e++;
        int len = (int)(e - p);
        while (len && (p[len - 1] == '\r' || p[len - 1] == ' ')) len--;
        if (len && p[0] != '#') {
            cpucfg_t t = *c;
            if (apply_token(&t, p, len) == 0) *c = t;
        }
        p = *e ? e + 1 : e;
    }
}
// the file as it is written: values left at their default are left out
static int cfg_write(const cpucfg_t *c) {
    char out[512];
    int o = ksnprintf(out, sizeof(out), "# SmolOS Server: the cores (written by the Terminal's cpu command and\n"
                                        "# the web admin's Control Panel > Hardware & Power > Processor)\n");
    if (c->cores) o += ksnprintf(out + o, sizeof(out) - o, "cores=%d\n", c->cores);
    if (c->reserve) o += ksnprintf(out + o, sizeof(out) - o, "reserve=%d\n", c->reserve);
    if (!c->net) o += ksnprintf(out + o, sizeof(out) - o, "net=0\n");
    if (!c->ioapic) o += ksnprintf(out + o, sizeof(out) - o, "ioapic=off\n");
    for (int i = 0; i < c->npins; i++) o += ksnprintf(out + o, sizeof(out) - o, "pin.%s=%d\n", c->pin[i].name, c->pin[i].core);
    uint32_t old = cred_enter_system();
    int r = vfs_write_file(CFG_PATH, out, (uint32_t)o);
    cred_leave(old);
    return r < 0 ? -1 : 0;
}

// srv_smp.c at boot: how many cores, the network's own core, the I/O APIC
void cpucfg_boot(int *cores, int *net, int *ioapic) {
    cfg_read(&g_cfg);
    *cores = g_cfg.cores; *net = g_cfg.net; *ioapic = g_cfg.ioapic;
}

// ---------------------------------------------------------------- the layout
// srv_smp.c, at the end of smp_init: `running` cores up, the network on
// core `net_core` (0: with core 0)
void cpu_layout_init(int running, int net_core) {
    g_running = running < 1 ? 1 : running;
    g_netc = net_core;
    int maxres = g_running - 2 > 0 ? g_running - 2 : 0;
    g_reserved = g_cfg.reserve < maxres ? g_cfg.reserve : maxres;
    g_usable = g_running - g_reserved;
    int u = g_usable > 8 ? 8 : g_usable;
    for (int r = 0; r < R_COUNT; r++) g_role[r] = k_table[u][r];
    if (!g_netc && u >= 2) {
        // the network stays on core 0: core 1 is shared and keeps the
        // roles the table gives it; from 4 usable cores on it has none
        // (it helps the busy cores)
        g_role[R_NET] = 0;
    }
    for (int c = 0; c < SMP_MAX; c++)
        g_mode[c] = c >= g_running ? -1 : c >= g_usable ? 2 : (c == 0 || (g_netc && c == g_netc)) ? 0 : 1;
    if (g_reserved) kprintf("[cpu] %d core%s kept free for virtual machines (cores %d-%d)\n",
                            g_reserved, g_reserved == 1 ? "" : "s", g_usable, g_running - 1);
    if (g_running > 1)
        kprintf("[cpu] homes: web admin core %d, HTTPS hosting %d, SSH %d, file sharing %d, background work %d, programs %d\n",
                g_role[R_WEB], g_role[R_HTTPS], g_role[R_SSH], g_role[R_SMB], g_role[R_BG], g_role[R_PROG]);
}

int cpu_mode(int core) { return core >= 0 && core < SMP_MAX ? g_mode[core] : -1; }
int cpu_usable(void) { return g_usable; }
int cpu_reserved(void) { return g_reserved; }

// (task.c) programs may run on this core: a shared core, or the
// network's core when it is the only one besides core 0
int cpu_takes_programs(int core) {
    if (core <= 0 || core >= SMP_MAX || g_mode[core] < 0 || g_mode[core] == 2) return 0;
    if (g_mode[core] == 1) return 1;
    return core == g_netc && g_usable == 2;
}

// the home core of a new program by its name (proc.c)
int cpu_home_for(const char *name) {
    if (g_running <= 1) return 0;
    for (int i = 0; i < g_cfg.npins; i++)
        if (!strcmp(g_cfg.pin[i].name, name) && cpu_takes_programs(g_cfg.pin[i].core)) return g_cfg.pin[i].core;
    for (int r = 0; r < R_COUNT; r++)
        if (k_role_prog[r] && !strcmp(k_role_prog[r], name)) return g_role[r];
    return g_role[R_PROG];
}
int cpu_offload_home(void) { return g_running > 1 ? g_role[R_BG] : -1; }
// a pin in cpu.cfg names this program (and its core runs programs)
int cpu_is_pinned(const char *name) {
    for (int i = 0; i < g_cfg.npins; i++)
        if (!strcmp(g_cfg.pin[i].name, name) && cpu_takes_programs(g_cfg.pin[i].core)) return 1;
    return 0;
}

// the roles of a core, in words ("" if none)
static void roles_text(int core, char *out, int cap) {
    int o = 0;
    out[0] = 0;
    if (core == 0 && g_running == 1) { ksnprintf(out, cap, "everything"); return; }
    if (core == 0) o += ksnprintf(out + o, cap - o, "disk, files, processes, screen");
    for (int r = 0; r < R_COUNT && o < cap - 2; r++)
        if (g_role[r] == core) o += ksnprintf(out + o, cap - o, "%s%s", o ? ", " : "", k_role_name[r]);
}
void cpu_core_text(int core, char *out, int cap) {
    char roles[120];
    roles_text(core, roles, sizeof(roles));
    int m = cpu_mode(core);
    if (m == 2) ksnprintf(out, cap, "reserved: kept free for virtual machines");
    else if (m == 1 && !roles[0]) ksnprintf(out, cap, "shared: helps the busy cores");
    else ksnprintf(out, cap, "%s: %s", m == 0 ? "kernel" : "shared", roles);
}

// ---------------------------------------------------------------- the command
extern int proc_rehome_by_name(const char *name, int core, int pinned);   // proc.c: pins at once

static void out_cfg_diff(cmd_ctx_t *c, const cpucfg_t *now) {
    int restart = now->cores != g_cfg.cores || now->reserve != g_cfg.reserve || now->net != g_cfg.net || now->ioapic != g_cfg.ioapic;
    cmd_out(c, restart ? "saved: the cores, the cores kept free, the network's core and the interrupts change at the next start"
                       : "saved");
}

static void show_config(cmd_ctx_t *c) {
    char b[200], t[160];
    cpucfg_t now;
    cfg_read(&now);
    extern int smp_machine_cores(void);
    ksnprintf(b, sizeof(b), "machine=%d", smp_machine_cores()); cmd_out(c, b);
    ksnprintf(b, sizeof(b), "running=%d", g_running); cmd_out(c, b);
    ksnprintf(b, sizeof(b), "usable=%d", g_usable); cmd_out(c, b);
    ksnprintf(b, sizeof(b), "reserved=%d", g_reserved); cmd_out(c, b);
    ksnprintf(b, sizeof(b), "net_core=%d", g_netc); cmd_out(c, b);
    extern volatile int g_ioapic_on;
    ksnprintf(b, sizeof(b), "ioapic=%d", g_ioapic_on ? 1 : 0); cmd_out(c, b);
    ksnprintf(b, sizeof(b), now.cores ? "cfg_cores=%d" : "cfg_cores=all", now.cores); cmd_out(c, b);
    ksnprintf(b, sizeof(b), "cfg_reserve=%d", now.reserve); cmd_out(c, b);
    ksnprintf(b, sizeof(b), "cfg_net=%d", now.net); cmd_out(c, b);
    ksnprintf(b, sizeof(b), "cfg_ioapic=%s", now.ioapic ? "on" : "off"); cmd_out(c, b);
    int o = ksnprintf(b, sizeof(b), "pins=");
    for (int i = 0; i < now.npins; i++) o += ksnprintf(b + o, sizeof(b) - o, "%s%s:%d", i ? "," : "", now.pin[i].name, now.pin[i].core);
    cmd_out(c, b);
    int restart = now.cores != g_cfg.cores || now.reserve != g_cfg.reserve || now.net != g_cfg.net || now.ioapic != g_cfg.ioapic;
    ksnprintf(b, sizeof(b), "restart_needed=%d", restart); cmd_out(c, b);
    static const char *const mode_name[] = { "kernel", "shared", "reserved" };
    for (int k = 0; k < g_running; k++) {
        ksnprintf(b, sizeof(b), "core%d_mode=%s", k, mode_name[g_mode[k]]); cmd_out(c, b);
        roles_text(k, t, sizeof(t));
        ksnprintf(b, sizeof(b), "core%d_roles=%s", k, t); cmd_out(c, b);
    }
    static const char *const key[R_COUNT] = { "network", "webadmind", "httpsd", "sshd", "smbd", "background", "programs" };
    for (int r = 0; r < R_COUNT; r++) { ksnprintf(b, sizeof(b), "role_%s=%d", key[r], g_role[r]); cmd_out(c, b); }
}

// `cpu set`, `cpu reserve`, `cpu pin`, `cpu net`, `cpu ioapic`, `cpu cores`,
// `cpu defaults`, `cpu config`: 1 if it was one of them
int cpu_subcmd(cmd_ctx_t *c, int argc, char **argv) {
    if (argc < 2) return 0;
    const char *w = argv[1];
    if (!strcmp(w, "config")) { show_config(c); return 1; }
    if (!strcmp(w, "programs")) {
        extern int proc_homes(int *pids, const char **names, int *homes, int max);
        int pids[16], homes[16]; const char *names[16];
        int n = proc_homes(pids, names, homes, 16);
        char b[120];
        cmd_out(c, "  pid  program          home core");
        for (int i = 0; i < n; i++) { ksnprintf(b, sizeof(b), "  %-4d %-16s %d", pids[i], names[i], homes[i]); cmd_out(c, b); }
        return 1;
    }
    if (!strcmp(w, "help")) {
        cmd_out(c, "cpu                      the cores: what each does, how busy, what it runs now");
        cmd_out(c, "cpu config               the same as key=value lines");
        cmd_out(c, "cpu cores 1..8|all       how many cores start (1: one core, as SmolOS 5.5)");
        cmd_out(c, "cpu reserve N            keep the last N cores free for virtual machines");
        cmd_out(c, "cpu net on|off           the network on its own core (core 1)");
        cmd_out(c, "cpu ioapic on|off        device interrupts through the I/O APIC");
        cmd_out(c, "cpu pin NAME K|off       a program's home core (at once)");
        cmd_out(c, "cpu set KEY=VALUE ...    several at once (cores, reserve, net, ioapic, pin.NAME)");
        cmd_out(c, "cpu defaults             every setting back to its default");
        cmd_out(c, "cpu ping, cpu selftest   tests (Administrators)");
        cmd_out(c, "Only Administrators change settings; cores, reserve, net and ioapic from the next start.");
        return 1;
    }
    char tok[8][48];
    int nt = 0;
    if (!strcmp(w, "set")) {
        for (int i = 2; i < argc && nt < 8; i++) { strncpy(tok[nt], argv[i], 47); tok[nt][47] = 0; nt++; }
        if (!nt) { cmd_out(c, "usage: cpu set KEY=VALUE ...  (cores=1..8|all reserve=N net=on|off ioapic=on|off pin.NAME=K|off)"); return 1; }
    } else if (!strcmp(w, "cores") || !strcmp(w, "reserve") || !strcmp(w, "net") || !strcmp(w, "ioapic")) {
        if (argc < 3) { ksnprintf(tok[0], 48, "usage: cpu %s ...  (cpu help)", w); cmd_out(c, tok[0]); return 1; }
        ksnprintf(tok[0], 48, "%s=%s", w, argv[2]);
        nt = 1;
    } else if (!strcmp(w, "pin")) {
        if (argc < 4) { cmd_out(c, "usage: cpu pin NAME K|off  (K: a core other than 0)"); return 1; }
        ksnprintf(tok[0], 48, "pin.%s=%s", argv[2], argv[3]);
        nt = 1;
    } else if (!strcmp(w, "defaults")) {
        nt = 0;
    } else return 0;
    if (!users_caller_is_admin()) { cmd_out(c, "Access is denied: only an Administrator can do that."); return 1; }
    cpucfg_t now;
    if (!strcmp(w, "defaults")) cfg_defaults(&now);
    else {
        cfg_read(&now);
        cpucfg_t t = now;
        for (int i = 0; i < nt; i++)
            if (apply_token(&t, tok[i], (int)strlen(tok[i])) < 0) {
                char b[160];
                ksnprintf(b, sizeof(b), "Nothing was changed: '%s' cannot be used: %s (cpu help)", tok[i], allowed(tok[i]));
                cmd_out(c, b);
                return 1;
            }
        // a pin must name a core that takes programs now
        for (int i = 0; i < t.npins; i++)
            if (!cpu_takes_programs(t.pin[i].core) && g_running > 1) {
                int was = 0;
                for (int k = 0; k < now.npins; k++) if (!strcmp(now.pin[k].name, t.pin[i].name) && now.pin[k].core == t.pin[i].core) was = 1;
                if (!was) {
                    char b[140];
                    ksnprintf(b, sizeof(b), "Nothing was changed: core %d takes no programs (the kernel's, the network's, kept free, or not running)", t.pin[i].core);
                    cmd_out(c, b);
                    return 1;
                }
            }
        now = t;
    }
    if (cfg_write(&now) < 0) { cmd_out(c, "could not save C:\\system\\cpu.cfg"); return 1; }
    kprintf("[cpu] cpu.cfg changed\n");
    // pins at once: the running programs of that name go to their new home
    cpucfg_t before = g_cfg;
    g_cfg.npins = now.npins;
    memcpy(g_cfg.pin, now.pin, sizeof(now.pin));
    for (int i = 0; i < before.npins; i++) proc_rehome_by_name(before.pin[i].name, cpu_home_for(before.pin[i].name), cpu_is_pinned(before.pin[i].name));
    for (int i = 0; i < now.npins; i++) proc_rehome_by_name(now.pin[i].name, cpu_home_for(now.pin[i].name), cpu_is_pinned(now.pin[i].name));
    out_cfg_diff(c, &now);
    return 1;
}
