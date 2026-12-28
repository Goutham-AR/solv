#include "library_parts.h"

/* ── std.maps ── */

static bool maps_remove(VM* vm, const Value* args, Value* result) {
    if (!need_map(vm, "maps.remove", args[0])) return false;
    Value key = args[1];
    if (!map_is_key(key)) {
        return IS_NUMBER(key) ? vm_error(vm, "maps.remove: the result of 0 / 0 can't be a map key, because it equals nothing")
                              : vm_error(vm, "maps.remove: a map key must be a string, a number or a boolean");
    }
    if (!map_remove(&AS_MAP(args[0])->map, key, result)) *result = NIL_VAL;
    return true;
}

const LibraryFunction maps_functions[] = {{"remove", maps_remove}, {NULL, NULL}};
