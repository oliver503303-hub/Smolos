// wc — count lines, words and bytes of files (or of stdin until an empty line).
#include <stdio.h>
#include <ctype.h>
#include <string.h>

static void count(FILE *f, const char *name, long tot[3]) {
    long l = 0, w = 0, b = 0; int inword = 0, c;
    while ((c = fgetc(f)) != EOF) {
        b++;
        if (c == '\n') l++;
        if (isspace(c)) inword = 0; else if (!inword) { inword = 1; w++; }
    }
    printf("%7ld %7ld %7ld %s\n", l, w, b, name);
    tot[0] += l; tot[1] += w; tot[2] += b;
}

int main(int argc, char **argv) {
    long tot[3] = {0, 0, 0};
    if (argc < 2) {
        printf("Type text; an empty line ends it.\n");
        long l = 0, w = 0, b = 0; char line[256];
        while (fgets(line, sizeof(line), stdin) && line[0] != '\n') {
            l++; b += (long)strlen(line);
            int inword = 0;
            for (char *p = line; *p; p++) { if (isspace((unsigned char)*p)) inword = 0; else if (!inword) { inword = 1; w++; } }
        }
        printf("%7ld %7ld %7ld\n", l, w, b);
        return 0;
    }
    int n = 0;
    for (int i = 1; i < argc; i++) {
        FILE *f = fopen(argv[i], "r");
        if (!f) { perror(argv[i]); continue; }
        count(f, argv[i], tot); fclose(f); n++;
    }
    if (n > 1) printf("%7ld %7ld %7ld total\n", tot[0], tot[1], tot[2]);
    return 0;
}
