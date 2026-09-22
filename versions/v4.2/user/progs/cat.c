// cat — print files from the SmolOS drive, with line numbers on -n.
//   run cat readme.txt
//   run cat -n setup.cfg
#include <stdio.h>
#include <string.h>
#include <errno.h>

int main(int argc, char **argv) {
    int number = 0, files = 0, rc = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-n")) { number = 1; continue; }
        files++;
        FILE *f = fopen(argv[i], "r");
        if (!f) { fprintf(stderr, "cat: %s: %s\n", argv[i], strerror(errno)); rc = 1; continue; }
        char line[512]; int n = 1;
        while (fgets(line, sizeof(line), f)) {
            if (number) printf("%4d  ", n++);
            fputs(line, stdout);
        }
        if (line[0] && line[strlen(line) - 1] != '\n') putchar('\n');
        fclose(f);
    }
    if (!files) { fputs("usage: cat [-n] file...\n", stderr); return 2; }
    return rc;
}
