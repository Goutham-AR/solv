#include "globals.h"

static void mark_globals(Heap* heap, void* owner) {
    const Globals* globals = owner;
    heap_mark_table(heap, &globals->current);
    heap_mark_table(heap, &globals->added);
}

void globals_init(Globals* globals, Heap* heap) {
    globals->heap = heap;
    table_init(&globals->current);
    table_init(&globals->added);
    globals->roots = (RootSource){.mark = mark_globals, .owner = globals};
    heap_add_roots(heap, &globals->roots);
}

void globals_free(Globals* globals) {
    heap_remove_roots(globals->heap, &globals->roots);
    table_free(globals->heap, &globals->current);
    table_free(globals->heap, &globals->added);
}

static ObjGlobal* add(Globals* globals, ObjString* name) {
    /* First without a value, so that the name stays while the variable is created. */
    table_set(globals->heap, &globals->added, name, NIL_VAL);
    ObjGlobal* global = new_global(globals->heap, name);
    table_set(globals->heap, &globals->added, name, OBJ_VAL(global));
    return global;
}

void globals_start(Globals* globals, const Node* program) {
    table_free(globals->heap, &globals->added);
    for (const Node* node = program->as.parts.first; node != NULL; node = node->next) {
        if (!defines_name(node)) continue;
        Value      existing;
        ObjString* name = copy_string(globals->heap, node->as.name.start, node->as.name.length);
        if (!table_get(&globals->added, name, &existing)) add(globals, name);
    }
}

void globals_accept(Globals* globals) {
    for (int i = 0; i < globals->added.capacity; i++) {
        const Entry* entry = &globals->added.entries[i];
        if (entry->key != NULL) table_set(globals->heap, &globals->current, entry->key, entry->value);
    }
    table_free(globals->heap, &globals->added);
}

ObjGlobal* globals_find(Globals* globals, const char* chars, int length) {
    Value      global;
    ObjString* name = copy_string(globals->heap, chars, length);
    if (table_get(&globals->added, name, &global) || table_get(&globals->current, name, &global)) return AS_GLOBAL(global);
    return add(globals, name);
}
