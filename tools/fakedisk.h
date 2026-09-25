// SmolOS — a disk in memory for host tests of the kernel's disk code
// (tools/fakedisk.c, v5.6 Phase 6).
//
// It stands in for src/kernel/ata.c: a test compiles fat32.c (and, in
// later steps, the block cache) on the host against it. Every command is
// logged as the IDE disk would see it: reads, writes (with a copy of the
// data) and flushes, each with its LBA and sector count. A test can cut the
// power at any command (a write then reaches the disk only in part: its
// first sectors, "torn"), and make commands fail. Nothing here is
// thread-safe; the kernel calls the disk from one core only.
//
// Commands are numbered from 0 in the order they reach the disk (the log
// index). ata_write_sectors is two commands, a write and then a flush, as
// ata.c sends them (the flush only if the write worked).
#ifndef SMOLOS_FAKEDISK_H
#define SMOLOS_FAKEDISK_H
#include <stdint.h>
#include <stddef.h>

enum { FD_READ = 1, FD_WRITE = 2, FD_FLUSH = 3 };

typedef struct {
    int      kind;          // FD_READ, FD_WRITE, FD_FLUSH
    uint32_t lba, count;    // sectors (0, 0 for a flush)
    int      result;        // what the command gave: count (0 for a flush), or -1
    uint32_t done;          // sectors that reached the disk (a write) or the caller (a read)
    size_t   data;          // a write's data in the log (fd_data), when kept
} fd_cmd_t;

// ---- the disk
void     fd_init(uint32_t sectors);                     // a new, zeroed disk; the log, cut and errors cleared
void     fd_load(const void *image, uint32_t sectors);  // the same, with these contents
uint8_t *fd_media(void);                                // what the disk holds now (sectors * 512 bytes)
uint32_t fd_sectors(void);
void     fd_free(void);                                 // give the memory back

// ---- the log
long            fd_count(void);                         // commands so far (the next one's number)
const fd_cmd_t *fd_cmd(long n);                         // command n, 0 if there is none
const uint8_t  *fd_data(const fd_cmd_t *c);             // the data a write carried (count * 512 bytes), 0 if not kept
void            fd_log_clear(void);                     // forget the log (numbers start at 0 again)
void            fd_keep_data(int on);                   // keep a copy of every write's data (on by default)
uint64_t        fd_trace_hash(void);                    // FNV-1a over every write and flush in order (kind, lba, count, data)
long            fd_count_kind(int kind);                // commands of that kind so far
long            fd_sectors_kind(int kind);              // their sectors
void            fd_on_command(void (*fn)(long n, const fd_cmd_t *c));   // called after each command (0: none)

// ---- power cuts. At command n the power goes: a write reaches the disk
// with only its first `tear` sectors (0: none of it; count or more: all of
// it), a read or a flush does nothing. Then fn() is called, which normally
// longjmps back into the test; if there is none, or it returns, that
// command and every later one fail (-1) and change nothing.
void fd_cut_at(long n, uint32_t tear, void (*fn)(void));
void fd_cut_off(void);                                  // no cut planned; a cut that happened is forgotten
int  fd_cut_done(void);                                 // 1 once the power went

// ---- errors (the disk keeps working after them)
void fd_fail_at(long n, uint32_t done);                 // command n fails; its first `done` sectors still move
int  fd_fail_lba(uint32_t lba);                         // a bad sector: every command over it fails there (at most 64); 0 ok
void fd_fail_random(int kinds, uint32_t one_in, uint64_t seed);   // commands of these kinds (bits 1 << FD_READ...) fail, 1 in one_in
void fd_fail_off(void);                                 // no more errors
long fd_failures(void);                                 // commands failed so far (a cut not counted)

// ---- what ata.c offers (kernel.h), on this disk
int      ata_present(void);
uint32_t ata_total_sectors(void);
int      ata_read_sectors(uint32_t lba, uint32_t count, void *buf);
int      ata_write_sectors(uint32_t lba, uint32_t count, const void *buf);           // write, then flush
int      ata_write_sectors_noflush(uint32_t lba, uint32_t count, const void *buf);   // a write alone (Phase 6 step 2)
int      ata_flush(void);                                                          // a flush alone (Phase 6 step 2)

#endif
