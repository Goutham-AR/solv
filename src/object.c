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
    function->has_self      = false;
    function->upvalue_count = 0;
    function->name          = NULL;
    function->path          = NULL;
    function->in_library    = false;
    bytecode_init(&function->bytecode);
    return function;
}

ObjGlobal* new_global(Heap* heap, ObjString* name) {
    ObjGlobal* global  = (ObjGlobal*)heap_allocate_object(heap, sizeof(ObjGlobal), OBJ_GLOBAL);
    global->name       = name;
    global->value      = NIL_VAL;
    global->is_defined = false;
    return global;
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

ObjStruct* new_struct(Heap* heap, ObjString* name, ObjClosure* defaults) {
    ObjStruct* type      = (ObjStruct*)heap_allocate_object(heap, sizeof(ObjStruct), OBJ_STRUCT);
    type->name           = name;
    type->field_count    = 0;
    type->field_capacity = 0;
    type->fields         = NULL;
    type->defaults       = defaults;
    table_init(&type->members);
    value_array_init(&type->methods);
    return type;
}

void struct_add_field(Heap* heap, ObjStruct* type, ObjString* name, bool has_default) {
    if (type->field_count == type->field_capacity) {
        int old              = type->field_capacity;
        type->field_capacity = GROW_CAPACITY(old);
        type->fields         = GROW_ARRAY(heap, StructField, type->fields, old, type->field_capacity);
    }
    table_set(heap, &type->members, name, NUMBER_VAL(type->field_count));
    type->fields[type->field_count++] = (StructField){.name = name, .has_default = has_default};
}

size_t instance_size(int field_count) {
    return sizeof(ObjInstance) + sizeof(Value) * (size_t)field_count;
}

ObjInstance* new_instance(Heap* heap, ObjStruct* type) {
    int          count    = type->field_count;
    ObjInstance* instance = (ObjInstance*)heap_allocate_object(heap, instance_size(count), OBJ_INSTANCE);
    instance->type        = type;
    instance->printing    = false;
    instance->field_count = count;
    for (int i = 0; i < count; i++) instance->fields[i] = UNSET_VAL;
    return instance;
}

ObjEnum* new_enum(Heap* heap, ObjString* name) {
    ObjEnum* type          = (ObjEnum*)heap_allocate_object(heap, sizeof(ObjEnum), OBJ_ENUM);
    type->name             = name;
    type->variant_count    = 0;
    type->variant_capacity = 0;
    type->variants         = NULL;
    table_init(&type->members);
    value_array_init(&type->methods);
    return type;
}

void enum_add_variant(Heap* heap, ObjEnum* type, ObjString* name, int value_count) {
    if (type->variant_count == type->variant_capacity) {
        int old                = type->variant_capacity;
        type->variant_capacity = GROW_CAPACITY(old);
        type->variants         = GROW_ARRAY(heap, EnumVariant, type->variants, old, type->variant_capacity);
    }
    table_set(heap, &type->members, name, NUMBER_VAL(type->variant_count));
    type->variants[type->variant_count++] = (EnumVariant){.name = name, .value_count = value_count};
}

size_t variant_size(int value_count) {
    return sizeof(ObjVariant) + sizeof(Value) * (size_t)value_count;
}

ObjVariant* new_variant(Heap* heap, ObjEnum* type, int index, const Value* values) {
    int         count   = type->variants[index].value_count;
    ObjVariant* variant = (ObjVariant*)heap_allocate_object(heap, variant_size(count), OBJ_VARIANT);
    variant->type       = type;
    variant->index      = index;
    variant->printing   = false;
    variant->count      = count;
    for (int i = 0; i < count; i++) variant->values[i] = values[i];
    return variant;
}

static void print_function(FILE* out, const ObjFunction* function) {
    if (function->name != NULL) fprintf(out, "<fn %s>", function->name->chars);
    else                        fprintf(out, "<fn>");
}

/* Deeper than this, only "..." is printed, because each level uses some of the C stack. */
#define PRINT_DEPTH_MAX 100

static void print_list(FILE* out, ObjList* list, int depth);
static void print_map(FILE* out, ObjMap* map, int depth);
static void print_instance(FILE* out, ObjInstance* instance, int depth);
static void print_variant(FILE* out, ObjVariant* variant, int depth);

static void print_element(FILE* out, Value value, int depth) {
    if      (IS_LIST(value))     print_list(out, AS_LIST(value), depth);
    else if (IS_MAP(value))      print_map(out, AS_MAP(value), depth);
    else if (IS_INSTANCE(value)) print_instance(out, AS_INSTANCE(value), depth);
    else if (IS_VARIANT(value))  print_variant(out, AS_VARIANT(value), depth);
    else                         value_print_quoted(out, value);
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

static void print_instance(FILE* out, ObjInstance* instance, int depth) {
    const ObjStruct* type = instance->type;
    if (instance->printing || depth == PRINT_DEPTH_MAX) {
        fprintf(out, "%s {...}", type->name->chars);
        return;
    }
    instance->printing = true;
    fprintf(out, "%s {", type->name->chars);
    for (int i = 0; i < instance->field_count; i++) {
        fprintf(out, "%s%s: ", i > 0 ? ", " : "", type->fields[i].name->chars);
        print_element(out, instance->fields[i], depth + 1);
    }
    fprintf(out, "}");
    instance->printing = false;
}

static void print_variant(FILE* out, ObjVariant* variant, int depth) {
    const ObjEnum* type = variant->type;
    fprintf(out, "%s.%s", type->name->chars, type->variants[variant->index].name->chars);
    if (variant->count == 0) return;
    if (variant->printing || depth == PRINT_DEPTH_MAX) {
        fprintf(out, "(...)");
        return;
    }
    variant->printing = true;
    fprintf(out, "(");
    for (int i = 0; i < variant->count; i++) {
        if (i > 0) fprintf(out, ", ");
        print_element(out, variant->values[i], depth + 1);
    }
    fprintf(out, ")");
    variant->printing = false;
}

void obj_print(FILE* out, Value value) {
    switch (OBJ_TYPE(value)) {
    case OBJ_STRING:
        fwrite(AS_CSTRING(value), 1, (size_t)AS_STRING(value)->length, out); /* it can have a \u{0} */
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
    case OBJ_GLOBAL: /* the same */
        fprintf(out, "%s", AS_GLOBAL(value)->name->chars);
        break;
    case OBJ_LIST:
        print_list(out, AS_LIST(value), 0);
        break;
    case OBJ_MAP:
        print_map(out, AS_MAP(value), 0);
        break;
    case OBJ_STRUCT:
        fprintf(out, "<struct %s>", AS_STRUCT(value)->name->chars);
        break;
    case OBJ_INSTANCE:
        print_instance(out, AS_INSTANCE(value), 0);
        break;
    case OBJ_ENUM:
        fprintf(out, "<enum %s>", AS_ENUM(value)->name->chars);
        break;
    case OBJ_VARIANT:
        print_variant(out, AS_VARIANT(value), 0);
        break;
    case OBJ_TASK:
        fprintf(out, "<task>");
        break;
    case OBJ_CHANNEL:
        fprintf(out, "<channel>");
        break;
    }
}
