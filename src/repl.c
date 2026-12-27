#include "repl.h"
#include "memory.h"
#include <stdio.h>
#include <string.h>

/* Reads a line of any length into `text` without its end. Returns false at the end of the input. */
static bool read_line(Heap* heap, char** text, int* capacity) {
    int length = 0;
    while (true) {
        if (*capacity - length < 2) {
            int old   = *capacity;
            *capacity = GROW_CAPACITY(old);
            *text     = GROW_ARRAY(heap, char, *text, old, *capacity);
        }
        if (!fgets(*text + length, *capacity - length, stdin)) return length > 0;
        length += (int)strcspn(*text + length, "\n");
        if ((*text)[length] == '\n') {
            (*text)[length] = '\0';
            return true;
        }
    }
}

void repl(VM* vm) {
    char* line     = NULL;
    int   capacity = 0;
    while (true) {
        printf(">>> ");
        if (!read_line(&vm->heap, &line, &capacity)) {
            printf("\n");
            break;
        }
        interpret(vm, line);
    }
    FREE_ARRAY(&vm->heap, char, line, capacity);
}
