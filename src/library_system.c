#include "library_parts.h"
#include "input.h"
#include "tasks.h"
#include <stdlib.h>
#include <string.h>

/* ── std.system ── */

static int    argument_count;
static char** arguments;

void library_set_arguments(int count, char** given) {
    argument_count = count;
    arguments      = given;
}

/* The next line of standard input, which is there, or nil at its end. */
static bool take_answer(VM* vm, Value* result) {
    const char* line;
    size_t      length;
    if (!input_take_line(&line, &length)) {
        *result = NIL_VAL;
        return true;
    }
    if (length > 0 && line[length - 1] == '\n') length--;
    if (length > 0 && line[length - 1] == '\r') length--; /* of a line that ends as on Windows */
    if (length > STRING_LENGTH_MAX)
        return vm_error(vm, "system.ask: the line is too long, a string can hold less than 2 GB");
    *result = string_value(vm, line, (int)length);
    return true;
}

static bool system_ask(VM* vm, const Value* args, Value* result) {
    if (!need_string(vm, "system.ask", args[0])) return false;
    const ObjString* prompt = AS_STRING(args[0]);
    fwrite(prompt->chars, 1, (size_t)prompt->length, stdout);
    fflush(stdout);
    if (vm->tasks != NULL) return tasks_ask(vm, take_answer, result); /* the other tasks run meanwhile */
    while (!input_has_line()) input_read();
    return take_answer(vm, result);
}

static bool system_args(VM* vm, const Value* args, Value* result) {
    (void)args;
    ObjList* list = new_list(&vm->heap);
    if (!vm_keep(vm, OBJ_VAL(list))) return false;
    for (int i = 0; i < argument_count; i++) list_add(vm, list, string_value(vm, arguments[i], (int)strlen(arguments[i])));
    vm_let_go(vm, 1);
    *result = OBJ_VAL(list);
    return true;
}

static bool system_exit(VM* vm, const Value* args, Value* result) {
    (void)result;
    if (!need_number(vm, "system.exit", args[0])) return false;
    double code = AS_NUMBER(args[0]);
    if (!need_whole(vm, "system.exit", "the code", code)) return false;
    if (code < 0 || code > 255) {
        char text[NUMBER_TEXT_SIZE];
        format_number(code, text);
        return vm_error(vm, "system.exit: the code %s isn't one from 0 to 255", text);
    }
    fflush(stdout);
    exit((int)code);
}

const LibraryFunction system_functions[] = {
    {"ask", system_ask}, {"args", system_args}, {"exit", system_exit}, {NULL, NULL},
};
