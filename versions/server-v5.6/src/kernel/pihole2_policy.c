// SmolOS Pi-hole Edition v2.0 — group/client policy.
//
// Each group is a (name, client mask, bypass-blocklist flag, enabled)
// tuple. A query from `client_ip` is filtered through every enabled
// group whose `(client_ip & mask) == (group.client_ip & mask)`. If
// any matching group sets `bypass_blocklist`, the client gets the raw
// upstream answer; otherwise the blocklist applies normally.
//
// 16 groups. Linear scan — fine at this size.
//
// Persistence: groups are serialised to SmolFS file `policy.cfg` on
// every change (via the audit_task flush hook).

#include "kernel.h"
#include "pihole2.h"

#define GROUPS_N 16

static pihole2_policy_group_t g_groups[GROUPS_N];
static int                    g_count;

static int strcmp_(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return (uint8_t)*a - (uint8_t)*b;
}

void pihole2_policy_init(void) {
    g_count = 0;
    for (int i = 0; i < GROUPS_N; i++) {
        g_groups[i].name[0] = 0;
        g_groups[i].enabled = 0;
    }
}

int pihole2_policy_add(const pihole2_policy_group_t *g) {
    if (!g || !g->name[0]) return -1;
    // Replace existing.
    for (int i = 0; i < g_count; i++) {
        if (strcmp_(g_groups[i].name, g->name) == 0) {
            g_groups[i] = *g;
            pihole2_audit_log("admin", "policy_update", g->name);
            return 0;
        }
    }
    if (g_count >= GROUPS_N) return -1;
    g_groups[g_count++] = *g;
    pihole2_audit_log("admin", "policy_add", g->name);
    return 0;
}

int pihole2_policy_remove(const char *name) {
    for (int i = 0; i < g_count; i++) {
        if (strcmp_(g_groups[i].name, name) == 0) {
            for (int j = i; j < g_count - 1; j++) g_groups[j] = g_groups[j + 1];
            g_count--;
            pihole2_audit_log("admin", "policy_remove", name);
            return 0;
        }
    }
    return -1;
}

int pihole2_policy_count(void) { return g_count; }

int pihole2_policy_at(int idx, pihole2_policy_group_t *out) {
    if (idx < 0 || idx >= g_count || !out) return 0;
    *out = g_groups[idx];
    return 1;
}

int pihole2_policy_should_block(uint32_t client_ip, const char *qname) {
    (void)qname;
    // Default: blocklist applies. A bypass group flips it.
    int block = 1;
    for (int i = 0; i < g_count; i++) {
        const pihole2_policy_group_t *g = &g_groups[i];
        if (!g->enabled) continue;
        if (((client_ip ^ g->client_ip) & g->client_mask) == 0 &&
            g->bypass_blocklist) {
            block = 0;
        }
    }
    return block;
}
