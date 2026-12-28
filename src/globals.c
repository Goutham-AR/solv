#include "globals.h"
#include <string.h>

static void mark_globals(Heap* heap, void* owner) {
    const Globals* globals = owner;
    heap_mark_table(heap, &globals->built_in);
    heap_mark_table(heap, &globals->current);
    heap_mark_table(heap, &globals->added);
    for (int i = 0; i < globals->module_count; i++) heap_mark_table(heap, &globals->modules[i]);
    heap_mark_object(heap, (Obj*)globals->path);
}

void globals_init(Globals* globals, Heap* heap) {
    *globals = (Globals){.heap = heap};
    table_init(&globals->built_in);
    table_init(&globals->current);
    table_init(&globals->added);
    globals->roots = (RootSource){.mark = mark_globals, .owner = globals};
    heap_add_roots(heap, &globals->roots);
}

void globals_free(Globals* globals) {
    heap_remove_roots(globals->heap, &globals->roots);
    globals_drop_modules(globals, 0);
    FREE_ARRAY(globals->heap, Table, globals->modules, globals->module_capacity);
    table_free(globals->heap, &globals->built_in);
    table_free(globals->heap, &globals->current);
    table_free(globals->heap, &globals->added);
}

static ObjGlobal* add(Globals* globals, Table* table, ObjString* name) {
    /* First without a value, so that the name stays while the variable is created. */
    table_set(globals->heap, table, name, NIL_VAL);
    ObjGlobal* global = new_global(globals->heap, name);
    table_set(globals->heap, table, name, OBJ_VAL(global));
    return global;
}

/* Adds the names of a `use`. */
static void add_use(Globals* globals, const Node* node) {
    int          module = node->as.use.module;
    const Token* name   = &node->as.use.name;
    if (module == NO_MODULE) return;
    if (node->as.use.names.count == 0) {
        ObjString* key = copy_string(globals->heap, name->start, name->length);
        table_set(globals->heap, &globals->added, key, NUMBER_VAL(module));
    }
    for (const Node* part = node->as.use.names.first; part != NULL; part = part->next) {
        name                  = &part->as.name;
        ObjGlobal* global     = globals_find_in(globals, module, name->start, name->length);
        table_set(globals->heap, &globals->added, global->name, OBJ_VAL(global));
    }
}

void globals_start(Globals* globals, const Node* program, const char* path) {
    table_free(globals->heap, &globals->added);
    globals->path = path != NULL ? copy_string(globals->heap, path, (int)strlen(path)) : NULL;
    for (const Node* node = program->as.parts.first; node != NULL; node = node->next) {
        if (node->type == NODE_USE) add_use(globals, node);
        if (!defines_name(node)) continue;
        Value      existing;
        ObjString* name = copy_string(globals->heap, node->as.name.start, node->as.name.length);
        if (!table_get(&globals->added, name, &existing)) add(globals, &globals->added, name);
    }
}

/* Moves the names of the last program to another table. */
static void accept(Globals* globals, Table* table) {
    for (int i = 0; i < globals->added.capacity; i++) {
        const Entry* entry = &globals->added.entries[i];
        if (entry->key != NULL) table_set(globals->heap, table, entry->key, entry->value);
    }
    table_free(globals->heap, &globals->added);
}

void globals_accept_built_in(Globals* globals) { accept(globals, &globals->built_in); }
void globals_accept(Globals* globals)          { accept(globals, &globals->current); }

int globals_add_module(Globals* globals) {
    if (globals->module_count == globals->module_capacity) {
        int old                  = globals->module_capacity;
        globals->module_capacity = GROW_CAPACITY(old);
        globals->modules         = GROW_ARRAY(globals->heap, Table, globals->modules, old, globals->module_capacity);
    }
    table_init(&globals->modules[globals->module_count]);
    return globals->module_count++;
}

void globals_accept_module(Globals* globals, int module) {
    table_free(globals->heap, &globals->modules[module]);
    accept(globals, &globals->modules[module]);
}

void globals_drop_modules(Globals* globals, int count) {
    while (globals->module_count > count) table_free(globals->heap, &globals->modules[--globals->module_count]);
}

/* Finds what a name stands for in the program that is being compiled. */
static bool find(Globals* globals, ObjString* name, Value* value) {
    if (table_get(&globals->added, name, value)) return true;
    if (globals->path == NULL && table_get(&globals->current, name, value)) return true;
    return table_get(&globals->built_in, name, value);
}

ObjGlobal* globals_find(Globals* globals, const char* chars, int length) {
    Value      value;
    ObjString* name = copy_string(globals->heap, chars, length);
    if (!find(globals, name, &value)) return add(globals, &globals->added, name);
    /* A module is no variable, and the checker accepts no program that uses one like that. */
    return IS_NUMBER(value) ? new_global(globals->heap, name) : AS_GLOBAL(value);
}

int globals_find_module(Globals* globals, const char* chars, int length) {
    Value value;
    if (globals->module_count == 0) return NO_MODULE;
    ObjString* name = copy_string(globals->heap, chars, length);
    return find(globals, name, &value) && IS_NUMBER(value) ? (int)AS_NUMBER(value) : NO_MODULE;
}

ObjGlobal* globals_find_in(Globals* globals, int module, const char* chars, int length) {
    Value      global;
    Table*     table = &globals->modules[module];
    ObjString* name  = copy_string(globals->heap, chars, length);
    if (table_get(table, name, &global) && IS_OBJ(global)) return AS_GLOBAL(global);
    return add(globals, table, name);
}
