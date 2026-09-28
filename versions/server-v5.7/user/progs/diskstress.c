// diskstress — writes a 64 KiB file and reads it back, over and over,
// checking every byte (v5.1). Used by tools/qemu_account.txt to end a
// program with 'kill' while it is inside a file-system call: the kill
// must wait for the call, and the file system must keep working.
// v5.6: every 5 rounds and at the end it prints "R rounds in T ms", its
// own time since it started (tools/bench_srv.py).
//   run diskstress [rounds]
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "smolos.h"

static unsigned char buf[65536], back[65536];

int main(int argc, char **argv) {
    int rounds = argc > 1 ? atoi(argv[1]) : 1000000;
    unsigned long t0 = smol_ticks_ms();
    for (int r = 0; r < rounds; r++) {
        for (size_t i = 0; i < sizeof(buf); i++) buf[i] = (unsigned char)(i * 7 + (size_t)r);
        FILE *f = fopen("/stress.bin", "wb");
        if (!f) { printf("cannot create /stress.bin\n"); return 1; }
        size_t w = fwrite(buf, 1, sizeof(buf), f);
        fclose(f);
        f = fopen("/stress.bin", "rb");
        if (!f) { printf("cannot open /stress.bin\n"); return 1; }
        size_t n = fread(back, 1, sizeof(back), f);
        fclose(f);
        if (w != sizeof(buf) || n != sizeof(back) || memcmp(buf, back, sizeof(buf))) { printf("MISMATCH in round %d\n", r); return 1; }
        if ((r + 1) % 5 == 0 && r + 1 < rounds) printf("%d rounds in %lu ms\n", r + 1, smol_ticks_ms() - t0);
    }
    printf("%d rounds in %lu ms\n", rounds, smol_ticks_ms() - t0);
    printf("done\n");
    return 0;
}
