// primes — sieve of Eratosthenes on a malloc'd array; shows heap use and
// a long-running loop that still repaints its console window.
//   run primes            (up to 1000)
//   run primes 200000
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "smolos.h"

int main(int argc, char **argv) {
    long limit = argc > 1 ? atol(argv[1]) : 1000;
    if (limit < 2) limit = 2;
    if (limit > 50000000L) limit = 50000000L;
    unsigned long t0 = smol_ticks_ms();
    unsigned char *comp = calloc((size_t)limit + 1, 1);
    if (!comp) { fprintf(stderr, "primes: out of memory for %ld\n", limit); return 1; }
    for (long i = 2; i * i <= limit; i++)
        if (!comp[i]) for (long j = i * i; j <= limit; j += i) comp[j] = 1;
    long count = 0, last = 0, shown = 0;
    for (long i = 2; i <= limit; i++) {
        if (comp[i]) continue;
        count++; last = i;
        if (shown < 100) { printf("%ld%c", i, ++shown % 10 ? ' ' : '\n'); }
    }
    if (shown % 10) putchar('\n');
    if (count > shown) printf("... (%ld more)\n", count - shown);
    printf("%ld primes up to %ld, largest %ld, %lu ms, heap block %ld KiB\n",
           count, limit, last, smol_ticks_ms() - t0, (limit + 1) / 1024);
    fprintf(stderr, "[primes] %ld primes up to %ld in %lu ms\n", count, limit, smol_ticks_ms() - t0);
    free(comp);
    return 0;
}
