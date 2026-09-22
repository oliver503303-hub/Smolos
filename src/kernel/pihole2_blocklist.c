// SmolOS Pi-hole Edition v2.0 — runtime-mutable blocklist.
//
// The compile-time blocklist (~30 007 entries from StevenBlack) lives
// in pihole_blocklist.h and is read-only. v2.0 adds a *runtime* layer
// on top: 256 admin-managed extra suffixes, with the same case-insensitive
// suffix-match semantics as the v1 walker.
//
// Add/remove are persisted to SmolFS file `blocklist.cfg` (one suffix
// per line). Boot rebuilds the runtime list from disk, then layers
// any subsequent additions. Removes append a `!suffix` line so a
// single-pass replay reproduces the live state.

#include "kernel.h"
#include "pihole2.h"

#define MAX_RUNTIME 256
#define MAX_LEN     63

static char g_entries[MAX_RUNTIME][MAX_LEN + 1];
static int  g_count;
static int  g_inited;

static int strcmp_(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return (uint8_t)*a - (uint8_t)*b;
}

static char tolower_(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static int strlen_(const char *s) { int n = 0; while (s[n]) n++; return n; }

static int suffix_match_(const char *name, const char *suffix) {
    int nl = strlen_(name), sl = strlen_(suffix);
    if (sl == 0 || nl < sl) return 0;
    int off = nl - sl;
    if (off > 0 && name[off - 1] != '.') return 0;
    for (int i = 0; i < sl; i++)
        if (tolower_(name[off + i]) != tolower_(suffix[i])) return 0;
    return 1;
}

uint32_t pihole2_blocklist_runtime_size(void) { return (uint32_t)g_count; }

int pihole2_blocklist_runtime_match(const char *name) {
    if (!g_inited || !name) return 0;
    for (int i = 0; i < g_count; i++) {
        if (g_entries[i][0] == 0) continue;
        if (suffix_match_(name, g_entries[i])) return 1;
    }
    return 0;
}

static int find_idx(const char *suffix) {
    for (int i = 0; i < g_count; i++)
        if (strcmp_(g_entries[i], suffix) == 0) return i;
    return -1;
}

int pihole2_blocklist_runtime_add(const char *suffix) {
    if (!g_inited || !suffix) return -1;
    int sl = strlen_(suffix);
    if (sl == 0 || sl > MAX_LEN) return -1;
    if (find_idx(suffix) >= 0) return 0;     // already present
    if (g_count >= MAX_RUNTIME) return -1;
    for (int i = 0; i < sl; i++) g_entries[g_count][i] = tolower_(suffix[i]);
    g_entries[g_count][sl] = 0;
    g_count++;
    pihole2_audit_log("admin", "blocklist_runtime_add", suffix);
    return 0;
}

int pihole2_blocklist_runtime_remove(const char *suffix) {
    if (!g_inited || !suffix) return -1;
    int idx = find_idx(suffix);
    if (idx < 0) return -1;
    for (int i = idx; i < g_count - 1; i++)
        for (int k = 0; k < MAX_LEN + 1; k++)
            g_entries[i][k] = g_entries[i + 1][k];
    g_count--;
    pihole2_audit_log("admin", "blocklist_runtime_remove", suffix);
    return 0;
}

// Replay `blocklist.cfg` if it exists on SmolFS. Lines starting `!`
// remove rather than add; everything else adds.
int pihole2_blocklist_runtime_init(void) {
    g_count  = 0;
    g_inited = 1;
    if (!fs_uses_disk()) return 0;

    char buf[8192];
    int n = fs_read("blocklist.cfg", buf, sizeof(buf) - 1);
    if (n <= 0) return 0;
    buf[n] = 0;

    int line_start = 0;
    for (int i = 0; i <= n; i++) {
        if (i == n || buf[i] == '\n' || buf[i] == '\r') {
            int len = i - line_start;
            if (len > 0) {
                char tmp[MAX_LEN + 2];
                int copy = len < (int)sizeof(tmp) - 1 ? len : (int)sizeof(tmp) - 1;
                for (int k = 0; k < copy; k++) tmp[k] = buf[line_start + k];
                tmp[copy] = 0;
                if (tmp[0] == '!') {
                    pihole2_blocklist_runtime_remove(tmp + 1);
                } else if (tmp[0] != '#' && tmp[0] != 0) {
                    pihole2_blocklist_runtime_add(tmp);
                }
            }
            line_start = i + 1;
        }
    }
    kprintf("[pihole2/blocklist] runtime list seeded from blocklist.cfg: %d entries\n",
            g_count);
    return g_count;
}
