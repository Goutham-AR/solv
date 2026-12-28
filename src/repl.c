#include "repl.h"
#include "input.h"
#include "memory.h"
#include "tasks.h"
#include <stdio.h>
#include <string.h>

/*
 * Reads a line of any length into `text` without its end. Returns false at the end of the input.
 * The tasks that a line started run while this waits.
 */
static bool read_line(VM* vm, char** text, int* capacity) {
    tasks_wait_for_line(vm);
    const char* line;
    size_t      length;
    if (!input_take_line(&line, &length)) return false;
    if (length > 0 && line[length - 1] == '\n') length--;
    if ((size_t)*capacity < length + 1) {
        int old   = *capacity;
        *capacity = (int)length + 1;
        *text     = GROW_ARRAY(&vm->heap, char, *text, old, *capacity);
    }
    memcpy(*text, line, length);
    (*text)[length] = '\0';
    return true;
}

void repl(VM* vm) {
    char* line     = NULL;
    int   capacity = 0;
    while (true) {
        printf(">>> ");
        if (!read_line(vm, &line, &capacity)) {
            printf("\n");
            break;
        }
        interpret(vm, line);
    }
    FREE_ARRAY(&vm->heap, char, line, capacity);
    tasks_end(vm, RESULT_OK); /* runs the tasks that are left, and prints what went wrong in them */
}
