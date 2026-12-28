#include "library_parts.h"
#include <string.h>

/* ── std.lists, whose other functions are written in Solv ── */

/* Finds a position in a list, from 0 to `last`. Returns false after an error. */
static bool position_in(VM* vm, const char* function, const ObjList* list, Value value, int last, int* position) {
    if (!need_number(vm, function, value)) return false;
    double number = AS_NUMBER(value);
    if (!need_whole(vm, function, "the position", number)) return false;
    if (number < 0 || number > last) {
        char text[NUMBER_TEXT_SIZE];
        format_number(number, text);
        return vm_error(vm, "%s: there is no position %s in a list of length %d", function, text, list->items.count);
    }
    *position = (int)number;
    return true;
}

static bool lists_pop(VM* vm, const Value* args, Value* result) {
    if (!need_list(vm, "lists.pop", args[0])) return false;
    ValueArray* items = &AS_LIST(args[0])->items;
    *result = items->count == 0 ? NIL_VAL : items->values[--items->count];
    return true;
}

static bool lists_insert(VM* vm, const Value* args, Value* result) {
    if (!need_list(vm, "lists.insert", args[0])) return false;
    ObjList* list = AS_LIST(args[0]);
    int      position;
    /* After the last one is a place, too. */
    if (!position_in(vm, "lists.insert", list, args[1], list->items.count, &position)) return false;
    ValueArray* items = &list->items;
    value_array_write(&vm->heap, items, args[2]);
    memmove(&items->values[position + 1], &items->values[position], sizeof(Value) * (size_t)(items->count - 1 - position));
    items->values[position] = args[2];
    *result                 = NIL_VAL;
    return true;
}

static bool lists_remove(VM* vm, const Value* args, Value* result) {
    if (!need_list(vm, "lists.remove", args[0])) return false;
    ObjList* list = AS_LIST(args[0]);
    int      position;
    if (!position_in(vm, "lists.remove", list, args[1], list->items.count - 1, &position)) return false;
    ValueArray* items = &list->items;
    *result           = items->values[position];
    items->count--;
    memmove(&items->values[position], &items->values[position + 1], sizeof(Value) * (size_t)(items->count - position));
    return true;
}

/* For the code in Solv: stops the program with this message. */
static bool lists_fail(VM* vm, const Value* args, Value* result) {
    (void)result;
    if (!need_string(vm, "lists.fail", args[0])) return false;
    return vm_error(vm, "%s", AS_CSTRING(args[0]));
}

const LibraryFunction lists_functions[] = {
    {"pop", lists_pop}, {"insert", lists_insert}, {"remove", lists_remove}, {"fail", lists_fail}, {NULL, NULL},
};
