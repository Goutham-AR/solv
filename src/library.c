#include "library_parts.h"
#include "numbers.h"
#include <math.h>
#include <string.h>

/* Made from the folder std by embed_library.cmake. */
struct LibrarySource {
    const char* name;
    const char* source;
};
extern const struct LibrarySource library_sources[];

typedef struct {
    const char*            name;
    const LibraryFunction* functions;
} LibraryModule;

/* The modules that have functions in C, which end with one whose name is NULL. */
static const LibraryModule modules[] = {
    {"files", files_functions},
    {"http", http_functions},
    {"http", net_functions}, /* the sockets, which aren't std.net yet */
    {"lists", lists_functions},
    {"maps", maps_functions},
    {"math", math_functions},
    {"strings", strings_functions},
    {"system", system_functions},
    {"tasks", tasks_functions},
    {"time", time_functions},
    {NULL, NULL},
};

const char* library_source(const char* name) {
    for (const struct LibrarySource* module = library_sources; module->name != NULL; module++) {
        if (strcmp(module->name, name) == 0) return module->source;
    }
    return NULL;
}

const char* library_module(int number) {
    for (int i = 0; library_sources[i].name != NULL; i++) {
        if (i == number) return library_sources[i].name;
    }
    return NULL;
}

const char* library_names(void) {
    static char names[256];
    if (names[0] != '\0') return names;
    int count = 0;
    while (library_sources[count].name != NULL) count++;
    for (int i = 0; i < count; i++) {
        if (i > 0) strcat(names, i < count - 1 ? ", " : " and ");
        strcat(names, "std.");
        strcat(names, library_sources[i].name);
    }
    return names;
}

NativeFn library_function(const char* path, const char* name) {
    const char* start  = path + strlen("std."); /* the path of a module of Solv is its name */
    size_t      length = strlen(start);
    for (const LibraryModule* module = modules; module->name != NULL; module++) {
        if (strlen(module->name) != length || memcmp(module->name, start, length) != 0) continue;
        for (const LibraryFunction* function = module->functions; function->name != NULL; function++) {
            if (strcmp(function->name, name) == 0) return function->function;
        }
    }
    return NULL;
}

/* ── For the functions ── */

/* What a value is, as in "a number". */
static const char* kind_of(Value value) {
    switch (value.type) {
    case VAL_BOOL:   return "a bool";
    case VAL_NIL:    return "nil";
    case VAL_NUMBER: return "a number";
    case VAL_UNSET:  return "nothing";
    case VAL_OBJ:    break;
    }
    switch (OBJ_TYPE(value)) {
    case OBJ_STRING:   return "a string";
    case OBJ_LIST:     return "a list";
    case OBJ_MAP:      return "a map";
    case OBJ_INSTANCE: return "a value of a struct";
    case OBJ_VARIANT:  return "a value of an enum";
    case OBJ_STRUCT:   return "a struct";
    case OBJ_ENUM:     return "an enum";
    case OBJ_TASK:     return "a task";
    case OBJ_CHANNEL:  return "a channel";
    default:           return "a function";
    }
}

static bool wrong_kind(VM* vm, const char* function, Value value, const char* wanted) {
    return vm_error(vm, "%s got %s where %s has to be", function, kind_of(value), wanted);
}

bool need_number(VM* vm, const char* function, Value value) {
    return IS_NUMBER(value) || wrong_kind(vm, function, value, "a number");
}
bool need_string(VM* vm, const char* function, Value value) {
    return IS_STRING(value) || wrong_kind(vm, function, value, "a string");
}
bool need_list(VM* vm, const char* function, Value value) {
    return IS_LIST(value) || wrong_kind(vm, function, value, "a list");
}
bool need_map(VM* vm, const char* function, Value value) {
    return IS_MAP(value) || wrong_kind(vm, function, value, "a map");
}
bool need_task(VM* vm, const char* function, Value value) {
    return is_obj_type(value, OBJ_TASK) || wrong_kind(vm, function, value, "a task");
}
bool need_channel(VM* vm, const char* function, Value value) {
    return is_obj_type(value, OBJ_CHANNEL) || wrong_kind(vm, function, value, "a channel");
}

bool need_whole(VM* vm, const char* function, const char* what, double number) {
    if (isfinite(number) && floor(number) == number) return true;
    char text[NUMBER_TEXT_SIZE];
    format_number(number, text);
    return vm_error(vm, "%s: %s %s isn't a whole number", function, what, text);
}

bool list_add(VM* vm, ObjList* list, Value value) {
    value_array_write(&vm->heap, &list->items, value); /* this doesn't collect garbage */
    return true;
}

Value string_value(VM* vm, const char* chars, int length) { return OBJ_VAL(copy_string(&vm->heap, chars, length)); }

int character_count(const char* chars, int length) {
    int count = 0;
    for (int i = 0; i < length; i++) count += ((u8)chars[i] & 0xC0) != 0x80;
    return count;
}

int byte_of_character(const char* chars, int length, int position) {
    int i = 0;
    while (i < length && position > 0) {
        i++;
        while (i < length && ((u8)chars[i] & 0xC0) == 0x80) i++;
        position--;
    }
    return i;
}
