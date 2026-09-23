// SmolOS — in-memory file tree used as C: when there is no disk.
#ifndef SMOLOS_RAMFS_H
#define SMOLOS_RAMFS_H
#include <stdint.h>
typedef struct rfs_node {
    char     name[256];
    uint8_t  is_dir;
    uint32_t mtime;
    uint64_t size, cap;
    uint8_t *data;
    struct rfs_node *parent, *children, *next;
} rfs_node_t;

void        rfs_init(void);
rfs_node_t *rfs_lookup(const char *canon);
rfs_node_t *rfs_create(const char *canon, int is_dir);     // parent must exist
int         rfs_remove(const char *canon);                 // file or empty dir
int         rfs_rename(const char *from, const char *to);
int64_t     rfs_read(rfs_node_t *n, uint64_t off, void *buf, uint64_t len);
int64_t     rfs_write(rfs_node_t *n, uint64_t off, const void *buf, uint64_t len);
int         rfs_truncate(rfs_node_t *n, uint64_t size);
uint64_t    rfs_total_bytes(void);
uint64_t    rfs_free_bytes(void);
#endif
