// SmolOS — tiny in-memory ramfs.
//
// 32 fixed-size files (4 KiB each). Names up to 31 chars. Stored at boot
// with a couple of seed entries so users have something to look at.

#include "kernel.h"

static fs_file_t g_files[FS_MAX_FILES];

static fs_file_t *find_slot(const char *name) {
    for (int i = 0; i < FS_MAX_FILES; i++) {
        if (g_files[i].used && !strcmp(g_files[i].name, name))
            return &g_files[i];
    }
    return 0;
}

static fs_file_t *find_free(void) {
    for (int i = 0; i < FS_MAX_FILES; i++) {
        if (!g_files[i].used) return &g_files[i];
    }
    return 0;
}

static void seed(const char *name, const char *content) {
    fs_file_t *f = fs_create(name);
    if (!f) return;
    int n = 0;
    while (content[n] && n < FS_MAX_SIZE) { f->data[n] = (uint8_t)content[n]; n++; }
    f->size = (uint32_t)n;
}

void fs_init(void) {
    for (int i = 0; i < FS_MAX_FILES; i++) g_files[i].used = 0;

    seed("readme.txt",
        "Welcome to SmolOS!\n"
        "This is a tiny in-memory filesystem (ramfs).\n"
        "Try: ls / cat readme.txt / write hello.txt hi there\n"
        "Files are limited to 4 KiB each, 32 entries total.\n");
    seed("motd",
        "Have a nice day on SmolOS.\n");
    seed("license",
        "MIT License -- do whatever you want with it.\n");

    int n = 0;
    for (int i = 0; i < FS_MAX_FILES; i++) if (g_files[i].used) n++;
    kprintf("[fs] ramfs ready, %d files\n", n);
}

fs_file_t *fs_find(const char *name) { return find_slot(name); }

fs_file_t *fs_create(const char *name) {
    fs_file_t *f = find_slot(name);
    if (f) { f->size = 0; return f; }
    f = find_free();
    if (!f) return 0;
    int n = 0;
    while (name[n] && n < FS_MAX_NAME - 1) { f->name[n] = name[n]; n++; }
    f->name[n] = 0;
    f->size = 0;
    f->used = 1;
    return f;
}

int fs_write(const char *name, const void *data, uint32_t size) {
    fs_file_t *f = fs_create(name);
    if (!f) return -1;
    if (size > FS_MAX_SIZE) size = FS_MAX_SIZE;
    const uint8_t *src = (const uint8_t *)data;
    for (uint32_t i = 0; i < size; i++) f->data[i] = src[i];
    f->size = size;
    return (int)size;
}

int fs_read(const char *name, void *out, uint32_t cap) {
    fs_file_t *f = find_slot(name);
    if (!f) return -1;
    uint32_t n = f->size < cap ? f->size : cap;
    uint8_t *dst = (uint8_t *)out;
    for (uint32_t i = 0; i < n; i++) dst[i] = f->data[i];
    return (int)n;
}

int fs_unlink(const char *name) {
    fs_file_t *f = find_slot(name);
    if (!f) return -1;
    f->used = 0;
    f->size = 0;
    return 0;
}

int fs_list(fs_file_t **out, int max) {
    int n = 0;
    for (int i = 0; i < FS_MAX_FILES && n < max; i++) {
        if (g_files[i].used) out[n++] = &g_files[i];
    }
    return n;
}
