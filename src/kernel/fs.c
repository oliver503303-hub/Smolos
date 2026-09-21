// SmolOS - file system facade.
//
// The historical fs_* API exposes 32 fixed-size files (4 KiB each).
// This module keeps that surface identical for callers, but the
// underlying storage is now SmolFS on the primary IDE disk when one is
// present. We keep an in-memory mirror so reads stay branchless and
// fast; writes hit both the mirror and the disk so reboots see the
// same state.
//
// If no disk is present (or SmolFS won't mount), the mirror itself IS
// the filesystem, just like the old ramfs.

#include "kernel.h"
#include "smolos/version.h"

static fs_file_t g_files[FS_MAX_FILES];
static int       g_using_disk = 0;

static int name_ok(const char *name) {
    if (!name) return 0;
    // Reject names that don't fit in fs_file_t::name. strncmp on a
    // longer name would also miss a real match, so it's a correctness
    // check as well as a defensive bound.
    for (int i = 0; i < FS_MAX_NAME; i++) {
        if (name[i] == 0) return 1;
    }
    return 0;
}

static fs_file_t *find_slot(const char *name) {
    if (!name_ok(name)) return 0;
    for (int i = 0; i < FS_MAX_FILES; i++)
        if (g_files[i].used && !strcmp(g_files[i].name, name))
            return &g_files[i];
    return 0;
}

static fs_file_t *find_free(void) {
    for (int i = 0; i < FS_MAX_FILES; i++)
        if (!g_files[i].used) return &g_files[i];
    return 0;
}

static void copy_name(char *dst, const char *src) {
    int n = 0;
    while (src[n] && n < FS_MAX_NAME - 1) { dst[n] = src[n]; n++; }
    dst[n] = 0;
}

// Repopulate the mirror from disk after mount.
static void load_mirror_from_disk(void) {
    for (int i = 0; i < FS_MAX_FILES; i++) g_files[i].used = 0;

    int n = (int)sfs_used_inodes();
    int loaded = 0;
    for (int i = 0; i < n && loaded < FS_MAX_FILES; i++) {
        sfs_stat_t st;
        if (sfs_stat_at(i, &st) < 0) break;
        fs_file_t *f = &g_files[loaded++];
        copy_name(f->name, st.name);
        f->used = 1;
        // Files bigger than the mirror can hold are shown truncated and
        // become read-only: writing the 4 KiB mirror back would silently
        // destroy the tail on disk.
        f->readonly = st.size > FS_MAX_SIZE;
        f->size = st.size > FS_MAX_SIZE ? FS_MAX_SIZE : st.size;
        sfs_read(st.name, f->data, FS_MAX_SIZE);
    }
}

static void seed_ram(const char *name, const char *content) {
    fs_file_t *f = fs_create(name);
    if (!f) return;
    int n = 0;
    while (content[n] && n < FS_MAX_SIZE) { f->data[n] = (uint8_t)content[n]; n++; }
    f->size = (uint32_t)n;
    if (g_using_disk) sfs_write(name, content, (uint32_t)n);
}

void fs_init(void) {
    for (int i = 0; i < FS_MAX_FILES; i++) g_files[i].used = 0;

    if (sfs_mount() == 0) {
        g_using_disk = 1;
        load_mirror_from_disk();

        int present = 0;
        for (int i = 0; i < FS_MAX_FILES; i++) if (g_files[i].used) present++;

        if (present == 0) {
            // Brand-new disk: drop seed files so users see something on
            // first boot. Seed text is per-flavour so the strings table
            // of one binary never references another flavour's chrome.
            char readme[512];
#ifdef PIHOLE_BUILD
            ksnprintf(readme, sizeof(readme),
                "SmolOS %s %s -- SmolFS notes.\n"
                "The headless DNS sinkhole doesn't expose this FS via\n"
                "a UI, but the syscalls remain so future blocklist\n"
                "overrides can be loaded from disk.\n",
                SMOLOS_EDITION_PIHOLE, SMOLOS_VERSION_TAG);
            seed_ram("readme.txt", readme);
            seed_ram("motd", "SmolOS Pi-hole Edition is up.\n");
            seed_ram("license", "MIT License -- do whatever you want with it.\n");
#else
            ksnprintf(readme, sizeof(readme),
                "Welcome to SmolOS %s %s!\n"
                "This is SmolFS, a persistent on-disk filesystem with\n"
                "128 inodes / 8 MiB of file data.\n"
                "Files survive reboots when you keep the same disk image.\n"
                "Try: ls / cat readme.txt / write hello.txt hi there\n",
                SMOLOS_EDITION_DESKTOP, SMOLOS_VERSION_TAG);
            seed_ram("readme.txt", readme);
            seed_ram("motd", "Have a nice day on SmolOS.\n");
            seed_ram("license", "MIT License -- do whatever you want with it.\n");
            seed_ram("notes.txt",
                "Notes:\n"
                "  - 1 GiB RAM minimum spec.\n"
                "  - Blue + green chrome = classic-XP-inspired theme.\n");
#endif
            present = 0;
            for (int i = 0; i < FS_MAX_FILES; i++) if (g_files[i].used) present++;
        }

        kprintf("[fs] SmolFS on IDE disk, %d files, mount #%u\n",
                present, sfs_mount_count());
    } else {
        g_using_disk = 0;
        char readme[512];
#ifdef PIHOLE_BUILD
        ksnprintf(readme, sizeof(readme),
            "SmolOS %s %s -- SmolFS ramfs fallback.\n"
            "No disk detected; the sinkhole still serves DNS fine.\n",
            SMOLOS_EDITION_PIHOLE, SMOLOS_VERSION_TAG);
        seed_ram("readme.txt", readme);
        seed_ram("motd", "SmolOS Pi-hole Edition is up.\n");
#else
        ksnprintf(readme, sizeof(readme),
            "Welcome to SmolOS %s %s!\n"
            "No disk detected -- running on volatile in-RAM fallback.\n"
            "Files will be lost on reboot until you boot with a disk.\n",
            SMOLOS_EDITION_DESKTOP, SMOLOS_VERSION_TAG);
        seed_ram("readme.txt", readme);
        seed_ram("motd", "Have a nice day on SmolOS.\n");
#endif
        seed_ram("license", "MIT License -- do whatever you want with it.\n");
        kprintf("[fs] ramfs (volatile, no disk)\n");
    }
}

int fs_uses_disk(void) { return g_using_disk; }

fs_file_t *fs_find(const char *name) { return find_slot(name); }

fs_file_t *fs_create(const char *name) {
    if (!name_ok(name)) return 0;
    fs_file_t *f = find_slot(name);
    if (f) { f->size = 0; return f; }
    f = find_free();
    if (!f) return 0;
    copy_name(f->name, name);
    f->size = 0;
    f->used = 1;
    return f;
}

int fs_write(const char *name, const void *data, uint32_t size) {
    fs_file_t *existing = find_slot(name);
    if (existing && existing->readonly) {
        kprintf("[fs] refusing to write '%s': larger than the 4 KiB mirror\n", name);
        return -1;
    }
    if (size > FS_MAX_SIZE) size = FS_MAX_SIZE;
    // Commit to disk FIRST so a full disk / I/O error leaves the mirror
    // consistent with what is actually persisted (the old order reported
    // success and then lost the file on reboot).
    if (g_using_disk && sfs_write(name, data, size) < 0) {
        kprintf("[fs] disk write of '%s' failed (disk full or I/O error)\n", name);
        return -1;
    }
    fs_file_t *f = fs_create(name);
    if (!f) return -1;
    const uint8_t *src = (const uint8_t *)data;
    for (uint32_t i = 0; i < size; i++) f->data[i] = src[i];
    f->size = size;
    f->readonly = 0;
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
    if (g_using_disk && sfs_unlink(name) < 0) {
        kprintf("[fs] disk unlink of '%s' failed\n", name);
        return -1;
    }
    f->used = 0;
    f->size = 0;
    f->readonly = 0;
    return 0;
}

int fs_list(fs_file_t **out, int max) {
    int n = 0;
    for (int i = 0; i < FS_MAX_FILES && n < max; i++)
        if (g_files[i].used) out[n++] = &g_files[i];
    return n;
}
