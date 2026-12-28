#include "heap.h"
#include "object.h"
#include "tasks.h"

/* A collection starts when memory use has doubled since the last one, but not below this. */
#define HEAP_GROW_FACTOR 2
#define FIRST_COLLECTION ((size_t)1024 * 1024)

void heap_init(Heap* heap) {
    heap->objects         = NULL;
    heap->roots           = NULL;
    heap->bytes_allocated = 0;
    heap->next_collection = FIRST_COLLECTION;
    heap->gray            = NULL;
    heap->gray_count      = 0;
    heap->gray_capacity   = 0;
    table_init(&heap->strings);
}

static void free_object(Heap* heap, Obj* object) {
    switch (object->type) {
    case OBJ_STRING: {
        ObjString* string = (ObjString*)object;
        FREE_ARRAY(heap, char, string->chars, string->length + 1);
        reallocate(heap, string, sizeof(ObjString), 0);
        break;
    }
    case OBJ_FUNCTION: {
        ObjFunction* function = (ObjFunction*)object;
        bytecode_free(heap, &function->bytecode);
        reallocate(heap, function, sizeof(ObjFunction), 0);
        break;
    }
    case OBJ_NATIVE:
        reallocate(heap, object, sizeof(ObjNative), 0);
        break;
    case OBJ_CLOSURE:
        reallocate(heap, object, closure_size(((ObjClosure*)object)->upvalue_count), 0);
        break;
    case OBJ_UPVALUE:
        reallocate(heap, object, sizeof(ObjUpvalue), 0);
        break;
    case OBJ_GLOBAL:
        reallocate(heap, object, sizeof(ObjGlobal), 0);
        break;
    case OBJ_LIST:
        value_array_free(heap, &((ObjList*)object)->items);
        reallocate(heap, object, sizeof(ObjList), 0);
        break;
    case OBJ_MAP:
        map_free(heap, &((ObjMap*)object)->map);
        reallocate(heap, object, sizeof(ObjMap), 0);
        break;
    case OBJ_STRUCT: {
        ObjStruct* type = (ObjStruct*)object;
        FREE_ARRAY(heap, StructField, type->fields, type->field_capacity);
        table_free(heap, &type->members);
        value_array_free(heap, &type->methods);
        reallocate(heap, type, sizeof(ObjStruct), 0);
        break;
    }
    case OBJ_INSTANCE: /* its type may be gone already */
        reallocate(heap, object, instance_size(((ObjInstance*)object)->field_count), 0);
        break;
    case OBJ_ENUM: {
        ObjEnum* type = (ObjEnum*)object;
        FREE_ARRAY(heap, EnumVariant, type->variants, type->variant_capacity);
        table_free(heap, &type->members);
        value_array_free(heap, &type->methods);
        reallocate(heap, type, sizeof(ObjEnum), 0);
        break;
    }
    case OBJ_VARIANT: /* by its own count, so that no other object is needed to free it */
        reallocate(heap, object, variant_size(((ObjVariant*)object)->count), 0);
        break;
    case OBJ_TASK:
    case OBJ_CHANNEL:
        tasks_free_object(heap, object);
        break;
    }
}

void heap_free(Heap* heap) {
    Obj* object = heap->objects;
    while (object != NULL) {
        Obj* next = object->next;
        free_object(heap, object);
        object = next;
    }
    table_free(heap, &heap->strings);
    FREE_ARRAY(heap, Obj*, heap->gray, heap->gray_capacity);
    assert(heap->bytes_allocated == 0); /* or some code gave reallocate() a wrong old size */
    heap_init(heap);
}

void heap_add_roots(Heap* heap, RootSource* source) {
    source->next = heap->roots;
    heap->roots  = source;
}

void heap_remove_roots(Heap* heap, RootSource* source) {
    assert(heap->roots == source);
    heap->roots = source->next;
}

/* ── Garbage collection: mark all objects in use, then free the others ── */

void heap_mark_object(Heap* heap, Obj* object) {
    if (object == NULL || object->marked) return;
    object->marked = true;
    if (object->type == OBJ_STRING) return; /* refers to nothing */

    /* Not marked from here, because a long chain of objects would overflow the C stack. */
    if (heap->gray_count == heap->gray_capacity) {
        int old             = heap->gray_capacity;
        heap->gray_capacity = GROW_CAPACITY(old);
        heap->gray          = GROW_ARRAY(heap, Obj*, heap->gray, old, heap->gray_capacity);
    }
    heap->gray[heap->gray_count++] = object;
}

void heap_mark_value(Heap* heap, Value value) {
    if (IS_OBJ(value)) heap_mark_object(heap, AS_OBJ(value));
}

void heap_mark_table(Heap* heap, const Table* table) {
    for (int i = 0; i < table->capacity; i++) {
        heap_mark_object(heap, (Obj*)table->entries[i].key);
        heap_mark_value(heap, table->entries[i].value);
    }
}

static void mark_values(Heap* heap, const ValueArray* array) {
    for (int i = 0; i < array->count; i++) heap_mark_value(heap, array->values[i]);
}

static void mark_references(Heap* heap, Obj* object) {
    switch (object->type) {
    case OBJ_STRING:
        break;
    case OBJ_FUNCTION: {
        const ObjFunction* function = (ObjFunction*)object;
        heap_mark_object(heap, (Obj*)function->name);
        heap_mark_object(heap, (Obj*)function->path);
        mark_values(heap, &function->bytecode.constants);
        break;
    }
    case OBJ_NATIVE:
        heap_mark_object(heap, (Obj*)((ObjNative*)object)->name);
        break;
    case OBJ_CLOSURE: {
        const ObjClosure* closure = (ObjClosure*)object;
        heap_mark_object(heap, (Obj*)closure->function);
        /* Some are still NULL if capturing one of the variables started this collection. */
        for (int i = 0; i < closure->upvalue_count; i++)
            heap_mark_object(heap, (Obj*)closure->upvalues[i]);
        break;
    }
    case OBJ_UPVALUE:
        /* While it is open, the value is on the stack, which is marked anyway. */
        heap_mark_value(heap, ((ObjUpvalue*)object)->closed);
        break;
    case OBJ_GLOBAL:
        heap_mark_object(heap, (Obj*)((ObjGlobal*)object)->name);
        heap_mark_value(heap, ((ObjGlobal*)object)->value);
        break;
    case OBJ_LIST:
        mark_values(heap, &((ObjList*)object)->items);
        break;
    case OBJ_MAP: {
        const Map* map = &((ObjMap*)object)->map;
        for (int i = 0; i < map->count; i++) {
            heap_mark_value(heap, map->entries[i].key);
            heap_mark_value(heap, map->entries[i].value);
        }
        break;
    }
    case OBJ_STRUCT: {
        const ObjStruct* type = (ObjStruct*)object;
        heap_mark_object(heap, (Obj*)type->name);
        heap_mark_object(heap, (Obj*)type->defaults);
        heap_mark_table(heap, &type->members); /* this includes the names of all fields, and all of type->methods */
        break;
    }
    case OBJ_INSTANCE: {
        const ObjInstance* instance = (ObjInstance*)object;
        heap_mark_object(heap, (Obj*)instance->type);
        for (int i = 0; i < instance->field_count; i++) heap_mark_value(heap, instance->fields[i]);
        break;
    }
    case OBJ_ENUM: {
        const ObjEnum* type = (ObjEnum*)object;
        heap_mark_object(heap, (Obj*)type->name);
        heap_mark_table(heap, &type->members); /* this includes the names of all variants, and all of type->methods */
        break;
    }
    case OBJ_VARIANT: {
        const ObjVariant* variant = (ObjVariant*)object;
        heap_mark_object(heap, (Obj*)variant->type);
        for (int i = 0; i < variant->count; i++) heap_mark_value(heap, variant->values[i]);
        break;
    }
    case OBJ_TASK:
    case OBJ_CHANNEL:
        tasks_mark_object(heap, object);
        break;
    }
}

static void free_unmarked(Heap* heap) {
    Obj** link = &heap->objects;
    while (*link != NULL) {
        Obj* object = *link;
        if (object->marked) {
            object->marked = false; /* for the next collection */
            link           = &object->next;
        } else {
            *link = object->next;
            free_object(heap, object);
        }
    }
}

static void collect_garbage(Heap* heap) {
    for (RootSource* source = heap->roots; source != NULL; source = source->next)
        source->mark(heap, source->owner);
    while (heap->gray_count > 0) mark_references(heap, heap->gray[--heap->gray_count]);

    /* The table doesn't keep its strings alive, so it has to let go of them first. */
    table_remove_unmarked(heap, &heap->strings);
    free_unmarked(heap);

    heap->next_collection = heap->bytes_allocated * HEAP_GROW_FACTOR;
    if (heap->next_collection < FIRST_COLLECTION) heap->next_collection = FIRST_COLLECTION;
}

Obj* heap_allocate_object(Heap* heap, size_t size, ObjType type) {
    /*
     * Only here, and not whenever an array grows: the array's owner would be
     * halfway through a change, with a new value that nothing marks yet.
     */
#ifdef DEBUG_STRESS_GC
    collect_garbage(heap);
#else
    if (heap->bytes_allocated + size > heap->next_collection) collect_garbage(heap);
#endif

    Obj* object    = (Obj*)reallocate(heap, NULL, 0, size);
    object->type   = type;
    object->marked = false;
    object->next   = heap->objects;
    heap->objects  = object;
    return object;
}
