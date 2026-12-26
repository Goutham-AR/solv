#include "object.h"
#include "table.h"
#include "memory.h"
#include <stdio.h>
#include <string.h>

size_t closure_size(int upvalue_count) {
    return sizeof(ObjClosure) + sizeof(ObjUpvalue*) * (size_t)upvalue_count;
}

static ObjString* allocate_string(Heap* heap, char* chars, int length, u32 hash) {
    ObjString* string = (ObjString*)heap_allocate_object(heap, sizeof(ObjString), OBJ_STRING);
    string->length    = length;
    string->chars     = chars;
    string->hash      = hash;
    table_set(heap, &heap->strings, string, NIL_VAL);
    return string;
}

u32 hash_string(const char* key, int length) {
    u32 hash = 2166136261u;
    for (int i = 0; i < length; i++) {
        hash ^= (u8)key[i];
        hash *= 16777619u;
    }
    return hash;
}

ObjString* copy_string(Heap* heap, const char* chars, int length) {
    u32        hash     = hash_string(chars, length);
    ObjString* interned = table_find_string(&heap->strings, chars, length, hash);
    if (interned != NULL) return interned;

    char* copy = ALLOCATE(heap, char, length + 1);
    memcpy(copy, chars, (size_t)length);
    copy[length] = '\0';
    return allocate_string(heap, copy, length, hash);
}

ObjString* take_string(Heap* heap, char* chars, int length) {
    u32        hash     = hash_string(chars, length);
    ObjString* interned = table_find_string(&heap->strings, chars, length, hash);
    if (interned != NULL) {
        FREE_ARRAY(heap, char, chars, length + 1);
        return interned;
    }
    return allocate_string(heap, chars, length, hash);
}

ObjFunction* new_function(Heap* heap) {
    ObjFunction* function   = (ObjFunction*)heap_allocate_object(heap, sizeof(ObjFunction), OBJ_FUNCTION);
    function->arity         = 0;
    function->upvalue_count = 0;
    function->name          = NULL;
    bytecode_init(&function->bytecode);
    return function;
}

ObjNative* new_native(Heap* heap, ObjString* name, int arity, NativeFn function) {
    ObjNative* native = (ObjNative*)heap_allocate_object(heap, sizeof(ObjNative), OBJ_NATIVE);
    native->arity     = arity;
    native->name      = name;
    native->function  = function;
    return native;
}

ObjClosure* new_closure(Heap* heap, ObjFunction* function) {
    int         count   = function->upvalue_count;
    ObjClosure* closure = (ObjClosure*)heap_allocate_object(heap, closure_size(count), OBJ_CLOSURE);
    closure->function      = function;
    closure->upvalue_count = count;
    for (int i = 0; i < count; i++) closure->upvalues[i] = NULL;
    return closure;
}

ObjUpvalue* new_upvalue(Heap* heap, Value* location) {
    ObjUpvalue* upvalue = (ObjUpvalue*)heap_allocate_object(heap, sizeof(ObjUpvalue), OBJ_UPVALUE);
    upvalue->location   = location;
    upvalue->closed     = NIL_VAL;
    upvalue->next_open  = NULL;
    return upvalue;
}

ObjList* new_list(Heap* heap) {
    ObjList* list = (ObjList*)heap_allocate_object(heap, sizeof(ObjList), OBJ_LIST);
    list->printing = false;
    value_array_init(&list->items);
    return list;
}

ObjMap* new_map(Heap* heap) {
    ObjMap* map = (ObjMap*)heap_allocate_object(heap, sizeof(ObjMap), OBJ_MAP);
    map->printing = false;
    map_init(&map->map);
    return map;
}

static void print_function(FILE* out, const ObjFunction* function) {
    if (function->name != NULL) fprintf(out, "<fn %s>", function->name->chars);
    else                        fprintf(out, "<fn>");
}

/* Deeper than this, only "..." is printed, because each level uses some of the C stack. */
#define PRINT_DEPTH_MAX 100

static void print_list(FILE* out, ObjList* list, int depth);
static void print_map(FILE* out, ObjMap* map, int depth);

static void print_element(FILE* out, Value value, int depth) {
    if      (IS_LIST(value)) print_list(out, AS_LIST(value), depth);
    else if (IS_MAP(value))  print_map(out, AS_MAP(value), depth);
    else                     value_print_quoted(out, value);
}

static void print_list(FILE* out, ObjList* list, int depth) {
    if (list->printing || depth == PRINT_DEPTH_MAX) {
        fprintf(out, "[...]");
        return;
    }
    list->printing = true;
    fprintf(out, "[");
    for (int i = 0; i < list->items.count; i++) {
        if (i > 0) fprintf(out, ", ");
        print_element(out, list->items.values[i], depth + 1);
    }
    fprintf(out, "]");
    list->printing = false;
}

static void print_map(FILE* out, ObjMap* map, int depth) {
    if (map->printing || depth == PRINT_DEPTH_MAX) {
        fprintf(out, "{...}");
        return;
    }
    map->printing = true;
    fprintf(out, "{");
    for (int i = 0; i < map->map.count; i++) {
        if (i > 0) fprintf(out, ", ");
        value_print_quoted(out, map->map.entries[i].key);
        fprintf(out, ": ");
        print_element(out, map->map.entries[i].value, depth + 1);
    }
    fprintf(out, "}");
    map->printing = false;
}

void obj_print(FILE* out, Value value) {
    switch (OBJ_TYPE(value)) {
    case OBJ_STRING:
        fprintf(out, "%s", AS_CSTRING(value));
        break;
    case OBJ_FUNCTION:
        print_function(out, AS_FUNCTION(value));
        break;
    case OBJ_CLOSURE:
        print_function(out, AS_CLOSURE(value)->function);
        break;
    case OBJ_NATIVE:
        fprintf(out, "<fn %s>", AS_NATIVE(value)->name->chars);
        break;
    case OBJ_UPVALUE: /* never a value that a program can reach */
        fprintf(out, "<upvalue>");
        break;
    case OBJ_LIST:
        print_list(out, AS_LIST(value), 0);
        break;
    case OBJ_MAP:
        print_map(out, AS_MAP(value), 0);
        break;
    }
}
