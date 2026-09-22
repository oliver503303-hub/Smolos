// SmolOS - legacy flat file API (fs_*) over the VFS (v5.0).
//
// Before v5.0 the file system was a flat table of small files; the
// shell, the kernel apps and the ported user apps (through libsmol.c)
// still use that API: fs_read/fs_write/fs_unlink by name, fs_list for
// the root directory, fs_find for a small in-memory view of a file.
// Names may now be paths ("Documents\\notes.txt"); a bare name lives in
// the root of C:. fs_find serves the first FS_MAX_SIZE bytes from a
// small ring of slots and flags a truncated view as read-only.

#include "kernel.h"
#include "vfs.h"
#include "smolos/version.h"

static fs_file_t g_slots[4];      // fs_find results
static int       g_slot_next;
static fs_file_t g_list[FS_MAX_FILES];

static void copy_name(char *dst, const char *src) {
    int n = 0;
    while (src[n] && n < FS_MAX_NAME - 1) { dst[n] = src[n]; n++; }
    dst[n] = 0;
}

static void seed_ram(const char *name, const char *content) {
    vfs_write_file(name, content, strlen(content));
}

extern const struct { const char *name; const char *text; } setup_docs[] __attribute__((weak));
extern const int setup_docs_count __attribute__((weak));

void fs_init(void) {
    vfs_init();
    if (!vfs_uses_disk()) {
        // RAM disk: give it the starter set so the desktop has something
        // to show (the installed disk gets these from Setup).
        vfs_mkdir_p("/Documents");
        vfs_mkdir_p("/www");
        vfs_mkdir_p("/system");
        static const char readme[] =
            "SmolOS " SMOLOS_VERSION_TAG " - RAM disk\n"
            "No hard disk was found, so C: lives in memory and is lost at power off.\n"
            "Boot the installer CD with an empty IDE disk attached to install SmolOS.\n";
        seed_ram("readme.txt", readme);
        seed_ram("notes.txt", "Type here. Saved files live in the RAM disk until power off.\n");
        seed_ram("www/index.html", "<html><body><h1>SmolOS</h1><p>It works.</p></body></html>\n");
        if (&setup_docs_count)
            for (int i = 0; i < setup_docs_count; i++) seed_ram(setup_docs[i].name, setup_docs[i].text);
    }
}

int fs_uses_disk(void) { return vfs_uses_disk(); }

fs_file_t *fs_find(const char *name) {
    if (!name || !*name) return 0;
    vfs_stat_t st;
    char canon[VFS_PATH_MAX];
    if (vfs_normalize("/", name, canon, sizeof(canon)) < 0 || vfs_stat(canon, &st) < 0) return 0;
    fs_file_t *f = &g_slots[g_slot_next++ % 4];
    memset(f, 0, sizeof(*f));
    f->used = 1;
    copy_name(f->name, name);
    f->size = (uint32_t)(st.size > 0xFFFFFFFFull ? 0xFFFFFFFFu : st.size);
    f->is_dir = st.is_dir;
    if (!st.is_dir) {
        int64_t n = vfs_read_file(canon, f->data, FS_MAX_SIZE);
        if (n < 0) n = 0;
        f->readonly = st.size > FS_MAX_SIZE;      // the view is truncated
    }
    return f;
}

fs_file_t *fs_create(const char *name) {
    if (!name || !*name) return 0;
    fs_file_t *f = fs_find(name);
    if (f) return f;
    if (vfs_write_file(name, "", 0) < 0) return 0;
    return fs_find(name);
}

int fs_write(const char *name, const void *data, uint32_t size) {
    if (!name || !*name) return -1;
    return vfs_write_file(name, data, size) < 0 ? -1 : 0;
}

int fs_read(const char *name, void *out, uint32_t cap) {
    if (!name || !*name) return -1;
    int64_t n = vfs_read_file(name, out, cap);
    return n < 0 ? -1 : (int)n;
}

int fs_unlink(const char *name) {
    if (!name || !*name) return -1;
    char canon[VFS_PATH_MAX];
    if (vfs_normalize("/", name, canon, sizeof(canon)) < 0) return -1;
    int r = vfs_unlink(canon);
    if (r == -VFS_EISDIR) r = vfs_rmdir(canon);
    return r < 0 ? -1 : 0;
}

// Root directory listing (files and folders), names + sizes only.
int fs_list(fs_file_t **out, int max) {
    int n = 0;
    vfs_dirent_t d;
    for (uint32_t i = 0; n < max && n < FS_MAX_FILES; i++) {
        if (vfs_readdir("/", i, &d) != 0) break;
        fs_file_t *f = &g_list[n];
        memset(f->name, 0, sizeof(f->name));
        copy_name(f->name, d.name);
        f->used = 1; f->size = (uint32_t)d.size; f->is_dir = d.is_dir; f->readonly = 0;
        out[n++] = f;
    }
    return n;
}
