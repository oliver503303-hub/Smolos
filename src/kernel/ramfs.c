// SmolOS — ramfs (v5.0): the C: volume when no disk is present (CD boot,
// QEMU without -drive). A plain tree of kmalloc'd nodes, capped so a
// runaway program cannot eat the kernel heap.
#include "kernel.h"
#include "ramfs.h"

#define RFS_LIMIT (16u << 20)
static rfs_node_t g_root;
static uint64_t g_used;

void rfs_init(void) {
    memset(&g_root, 0, sizeof(g_root));
    strcpy(g_root.name, "/"); g_root.is_dir = 1; g_root.mtime = (uint32_t)rtc_unix_now();
    g_used = 0;
}

static int name_eq(const char *a, const char *b) {
    for (; *a && *b; a++, b++) {
        int x = *a, y = *b;
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y) return 0;
    }
    return *a == 0 && *b == 0;
}

static rfs_node_t *child(rfs_node_t *d, const char *name) {
    for (rfs_node_t *c = d->children; c; c = c->next) if (name_eq(c->name, name)) return c;
    return 0;
}

// Walk canon; if last is given, stop before the last component and
// return the parent (copying the component into last).
static rfs_node_t *walk(const char *canon, char *last) {
    rfs_node_t *cur = &g_root;
    const char *p = canon;
    for (;;) {
        while (*p == '/') p++;
        if (!*p) { if (last) last[0] = 0; return cur; }
        int n = 0; while (p[n] && p[n] != '/') n++;
        const char *rest = p + n; while (*rest == '/') rest++;
        if (last && !*rest) { memcpy(last, p, (size_t)n); last[n] = 0; return cur; }
        char nm[256]; if (n > 255) return 0; memcpy(nm, p, (size_t)n); nm[n] = 0;
        rfs_node_t *c = child(cur, nm);
        if (!c) return 0;
        if (!c->is_dir && *rest) return 0;
        cur = c; p = rest;
    }
}

rfs_node_t *rfs_lookup(const char *canon) {
    char last[256];
    rfs_node_t *parent = walk(canon, last);
    if (!parent) return 0;
    if (!last[0]) return parent;
    return child(parent, last);
}

rfs_node_t *rfs_create(const char *canon, int is_dir) {
    char last[256];
    rfs_node_t *parent = walk(canon, last);
    if (!parent || !last[0] || !parent->is_dir) return 0;
    if (child(parent, last)) return 0;
    if (g_used + sizeof(rfs_node_t) > RFS_LIMIT) return 0;
    rfs_node_t *n = (rfs_node_t *)kzalloc(sizeof(*n));
    if (!n) return 0;
    strncpy(n->name, last, 255);
    n->is_dir = (uint8_t)is_dir; n->mtime = (uint32_t)rtc_unix_now(); n->parent = parent;
    // append (keeps directory order stable for readdir)
    if (!parent->children) parent->children = n;
    else { rfs_node_t *t = parent->children; while (t->next) t = t->next; t->next = n; }
    g_used += sizeof(*n);
    return n;
}

static void unlink_from_parent(rfs_node_t *n) {
    rfs_node_t **pp = &n->parent->children;
    while (*pp && *pp != n) pp = &(*pp)->next;
    if (*pp) *pp = n->next;
    n->next = 0;
}

int rfs_remove(const char *canon) {
    rfs_node_t *n = rfs_lookup(canon);
    if (!n || n == &g_root) return -1;
    if (n->is_dir && n->children) return -1;
    unlink_from_parent(n);
    if (n->data) { kfree(n->data); g_used -= n->cap; }
    g_used -= sizeof(*n);
    kfree(n);
    return 0;
}

int rfs_rename(const char *from, const char *to) {
    rfs_node_t *n = rfs_lookup(from);
    if (!n || n == &g_root) return -1;
    char last[256];
    rfs_node_t *np = walk(to, last);
    if (!np || !last[0] || !np->is_dir || child(np, last)) return -1;
    for (rfs_node_t *t = np; t; t = t->parent) if (t == n) return -1;   // into itself
    unlink_from_parent(n);
    strncpy(n->name, last, 255); n->name[255] = 0;
    n->parent = np;
    if (!np->children) np->children = n;
    else { rfs_node_t *t = np->children; while (t->next) t = t->next; t->next = n; }
    return 0;
}

int64_t rfs_read(rfs_node_t *n, uint64_t off, void *buf, uint64_t len) {
    if (!n || n->is_dir) return -1;
    if (off >= n->size) return 0;
    if (off + len > n->size) len = n->size - off;
    memcpy(buf, n->data + off, (size_t)len);
    return (int64_t)len;
}

int64_t rfs_write(rfs_node_t *n, uint64_t off, const void *buf, uint64_t len) {
    if (!n || n->is_dir) return -1;
    if (off > RFS_LIMIT || len > RFS_LIMIT || off + len > RFS_LIMIT) return -1;   // also keeps the doubling below from wrapping to 0
    uint64_t need = off + len;
    if (need > n->cap) {
        uint64_t nc = n->cap ? n->cap : 4096;
        while (nc < need) nc *= 2;
        if (g_used + (nc - n->cap) > RFS_LIMIT) return -1;
        uint8_t *nd = (uint8_t *)krealloc(n->data, (size_t)nc);
        if (!nd) return -1;
        g_used += nc - n->cap;
        n->data = nd; n->cap = nc;
    }
    if (off > n->size) memset(n->data + n->size, 0, (size_t)(off - n->size));
    memcpy(n->data + off, buf, (size_t)len);
    if (need > n->size) n->size = need;
    n->mtime = (uint32_t)rtc_unix_now();
    return (int64_t)len;
}

int rfs_truncate(rfs_node_t *n, uint64_t size) {
    if (!n || n->is_dir) return -1;
    if (size < n->size) n->size = size;
    else if (size > n->size) { uint8_t z = 0; if (rfs_write(n, size - 1, &z, 1) < 0) return -1; }
    n->mtime = (uint32_t)rtc_unix_now();
    return 0;
}

uint64_t rfs_total_bytes(void) { return RFS_LIMIT; }
uint64_t rfs_free_bytes(void)  { return RFS_LIMIT - g_used; }
