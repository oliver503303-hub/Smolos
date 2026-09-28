// hello_c — the smallest SmolOS C program: main(), printf, argv.
// Run it from the Terminal:   run hello_c one two "three four"
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv) {
    printf("Hello from a C program on SmolOS!\n");
    printf("pid %d, %d argument%s\n", getpid(), argc - 1, argc == 2 ? "" : "s");
    for (int i = 0; i < argc; i++) printf("  argv[%d] = \"%s\" (%zu chars)\n", i, argv[i], strlen(argv[i]));
    printf("\nType your name and press Enter: ");
    char name[64];
    if (fgets(name, sizeof(name), stdin)) {
        name[strcspn(name, "\n")] = 0;
        printf("Nice to meet you, %s.\n", name[0] ? name : "stranger");
    }
    return 0;
}
