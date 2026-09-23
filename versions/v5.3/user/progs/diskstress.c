// diskstress — writes a 64 KiB file and reads it back, over and over,
// checking every byte (v5.1). Used by tools/qemu_account.txt to end a
// program with 'kill' while it is inside a file-system call: the kill
// must wait for the call, and the file system must keep working.
//   run diskstress [rounds]
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned char buf[65536], back[65536];

int main(int argc, char **argv) {
    int rounds = argc > 1 ? atoi(argv[1]) : 1000000;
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
        if (r % 5 == 0) printf("round %d ok\n", r);
    }
    printf("done\n");
    return 0;
}
