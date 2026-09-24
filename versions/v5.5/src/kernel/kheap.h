// SmolOS — kernel heap API (see kheap.c). Included by kernel.h; also
// usable standalone by the host test.
#ifndef SMOLOS_KHEAP_H
#define SMOLOS_KHEAP_H

#include <stdint.h>
#include <stddef.h>

#define KHEAP_NCLS 16

typedef struct {
    uint32_t cap;          // payload capacity of the class (trailer included)
    uint32_t live;         // blocks currently allocated
    uint32_t peak;         // high-water mark of `live`
    uint32_t total;        // blocks carved so far (live + free)
    uint64_t live_bytes;   // requested bytes currently allocated
} kheap_cls_stats_t;

typedef struct {
    uint64_t total_bytes;        // memory held: arenas + live large blocks
    uint64_t used_bytes;         // footprint of live blocks (stride / frames)
    uint64_t peak_used_bytes;
    uint64_t live_blocks;
    uint64_t live_payload_bytes; // sum of requested sizes
    uint64_t alloc_calls, free_calls, oom_count;
    uint64_t arenas, arena_bytes;
    uint64_t large_blocks, large_bytes;
    uint64_t leaked_blocks;      // overflowed blocks kept out of circulation
    uint64_t checks;             // kheap_check() runs
    uint64_t faults;             // all categories below
    uint64_t faults_bad_ptr, faults_double_free, faults_overflow,
             faults_freelist, faults_check;
    kheap_cls_stats_t cls[KHEAP_NCLS];
} kheap_stats_t;

#define KHEAP_DUMP_SUMMARY 1
#define KHEAP_DUMP_CLASSES 2
#define KHEAP_DUMP_SITES   4
#define KHEAP_DUMP_ALL     7

void     kheap_init(void);
void    *kmalloc(size_t n);            // zero-filled, 16-byte aligned
void    *kzalloc(size_t n);            // same as kmalloc
void    *krealloc(void *p, size_t n);
void     kfree(void *p);
size_t   ksize(const void *p);         // requested size of a live block, 0 if not ours
uint64_t kheap_total_bytes(void);
uint64_t kheap_used_bytes(void);
uint64_t kheap_fault_count(void);
void     kheap_get_stats(kheap_stats_t *out);
int      kheap_check(int deep);        // walk the heap; returns faults found
void     kheap_dump(void (*out)(const char *line), int what);

#endif
