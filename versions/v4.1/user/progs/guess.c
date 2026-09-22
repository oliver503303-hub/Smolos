// guess — a number guessing game: scanf, rand, loops, stdin.
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

int main(void) {
    srand((unsigned)time(NULL));
    int secret = rand() % 100 + 1, tries = 0, g;
    printf("I am thinking of a number between 1 and 100.\n");
    for (;;) {
        printf("Your guess: ");
        if (scanf("%d", &g) != 1) { printf("Numbers only, please.\n"); int c; while ((c = getchar()) != '\n' && c != EOF) {} continue; }
        tries++;
        if (g < secret) printf("Too low.\n");
        else if (g > secret) printf("Too high.\n");
        else break;
    }
    printf("Correct! You needed %d %s.\n", tries, tries == 1 ? "try" : "tries");
    return 0;
}
