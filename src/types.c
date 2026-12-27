#include "types.h"
#include <string.h>

/*
 * How many types can be inside each other. Written ones have their own limit in the
 * parser, but a program can put a list in a list in a list with any number of
 * variables, and all functions here are recursive.
 */
#define DEPTH_MAX 2000

Type* simple_type(TypeKind kind) {
    static Type types[] = {
        [TYPE_ERROR]  = {.kind = TYPE_ERROR},  [TYPE_NEVER]  = {.kind = TYPE_NEVER},
        [TYPE_NOTHING] = {.kind = TYPE_NOTHING}, [TYPE_NUMBER] = {.kind = TYPE_NUMBER},
        [TYPE_STRING] = {.kind = TYPE_STRING}, [TYPE_BOOL]   = {.kind = TYPE_BOOL},
        [TYPE_NIL]    = {.kind = TYPE_NIL},
    };
    return &types[kind];
}

static Type* new_type(TypeMaker* maker, TypeKind kind) {
    Type* type = POOL_NEW(maker->pool, Type);
    type->kind = kind;
    return type;
}

Type* list_type(TypeMaker* maker, Type* element) {
    Type* type                  = new_type(maker, TYPE_LIST);
    type->as.collection.element = element;
    return type;
}

Type* map_type(TypeMaker* maker, Type* key, Type* value) {
    Type* type                  = new_type(maker, TYPE_MAP);
    type->as.collection.key     = key;
    type->as.collection.element = value;
    return type;
}

Type* function_type(TypeMaker* maker, int count) {
    Type* type                   = new_type(maker, TYPE_FUNCTION);
    type->as.function.parameters = POOL_ARRAY(maker->pool, Type*, count);
    type->as.function.count      = count;
    return type;
}

Type* optional_type(TypeMaker* maker, Type* not_nil) {
    Type* type       = new_type(maker, TYPE_OPTIONAL);
    type->as.not_nil = not_nil;
    return type;
}

Type* unknown_type(TypeMaker* maker, const Node* node, int level) {
    Type* type             = new_type(maker, TYPE_UNKNOWN);
    type->as.unknown.node  = node;
    type->as.unknown.level = level;
    if (maker->last_unknown == NULL) maker->first_unknown = type;
    else                             maker->last_unknown->as.unknown.next = type;
    maker->last_unknown = type;
    return type;
}

Type* settled(Type* type) {
    Type* last = type;
    while (last->kind == TYPE_UNKNOWN && last->as.unknown.settled != NULL) last = last->as.unknown.settled;
    /* The next time is faster, however many unknown types have settled each other. */
    while (type != last) {
        Type* next               = type->as.unknown.settled;
        type->as.unknown.settled = last;
        type                     = next;
    }
    return last;
}

Type* without_nil(Type* type) {
    type = settled(type);
    return type->kind == TYPE_OPTIONAL ? settled(type->as.not_nil) : type;
}

/* Whether `unknown` is `type` or a part of it. Also true if that is too deep to tell. */
static bool contains(Type* type, const Type* unknown, int depth) {
    type = settled(type);
    if (type == unknown || depth > DEPTH_MAX) return true;
    if (type->kind == TYPE_LIST) return contains(type->as.collection.element, unknown, depth + 1);
    if (type->kind == TYPE_MAP)
        return contains(type->as.collection.key, unknown, depth + 1) ||
               contains(type->as.collection.element, unknown, depth + 1);
    if (type->kind == TYPE_OPTIONAL) return contains(type->as.not_nil, unknown, depth + 1);
    if (type->kind != TYPE_FUNCTION) return false;
    for (int i = 0; i < type->as.function.count; i++) {
        if (contains(type->as.function.parameters[i], unknown, depth + 1)) return true;
    }
    return type->as.function.result != NULL && contains(type->as.function.result, unknown, depth + 1);
}

static Type* leaves_inside(Type* type, int level, int depth) {
    if (type == NULL || depth > DEPTH_MAX) return NULL; /* no type that deep can settle anything */
    type        = settled(type);
    Type* found = NULL;
    switch (type->kind) {
    case TYPE_UNKNOWN:
        if (type->as.unknown.level > level) type->as.unknown.level = level;
        return NULL;
    case TYPE_STRUCT: case TYPE_ENUM:
        return type->as.declared.level > level ? type : NULL;
    case TYPE_OPTIONAL:
        return leaves_inside(type->as.not_nil, level, depth + 1);
    case TYPE_LIST: case TYPE_MAP:
        if (type->kind == TYPE_MAP) found = leaves_inside(type->as.collection.key, level, depth + 1);
        return found != NULL ? found : leaves_inside(type->as.collection.element, level, depth + 1);
    case TYPE_FUNCTION:
        for (int i = 0; i < type->as.function.count && found == NULL; i++)
            found = leaves_inside(type->as.function.parameters[i], level, depth + 1);
        return found != NULL ? found : leaves_inside(type->as.function.result, level, depth + 1);
    default:
        return NULL;
    }
}

Type* leaves_block(Type* type, int level) { return leaves_inside(type, level, 0); }

/* `type` is not the same unknown type. */
static Fit settle(Type* unknown, Type* type) {
    if (type->kind == TYPE_UNKNOWN) {
        type->as.unknown.is_key |= unknown->as.unknown.is_key;
        type->as.unknown.quiet  |= unknown->as.unknown.quiet;
        leaves_block(type, unknown->as.unknown.level);
    } else {
        if (type->kind == TYPE_NIL) return FITS_NOT_BY_NIL;
        if (!is_value_type(type)) return FITS_NOT;
        if (unknown->as.unknown.is_key && !fits_as_key(type)) return FITS_NOT_AS_KEY;
        if (contains(type, unknown, 0)) return FITS_INSIDE_ITSELF;
        if (leaves_block(type, unknown->as.unknown.level) != NULL) return FITS_NOT_OUTSIDE;
        if (unknown->as.unknown.quiet) quiet(type);
    }
    unknown->as.unknown.settled = type;
    return FITS;
}

static Fit fit_inside(Type* a, Type* b, int depth) {
    a = settled(a);
    b = settled(b);
    if (a == b) return FITS;
    if (depth > DEPTH_MAX) return FITS_TOO_DEEP;
    if (a->kind == TYPE_ERROR || b->kind == TYPE_ERROR) {
        quiet(a);
        quiet(b);
        return FITS;
    }
    if (a->kind == TYPE_UNKNOWN) return settle(a, b);
    if (b->kind == TYPE_UNKNOWN) return settle(b, a);
    if (a->kind != b->kind) return FITS_NOT;

    switch (a->kind) {
    case TYPE_MAP: {
        Fit keys = fit_inside(a->as.collection.key, b->as.collection.key, depth + 1);
        if (keys != FITS) return keys;
        return fit_inside(a->as.collection.element, b->as.collection.element, depth + 1);
    }
    case TYPE_OPTIONAL:
        return fit_inside(a->as.not_nil, b->as.not_nil, depth + 1);
    case TYPE_LIST:
        return fit_inside(a->as.collection.element, b->as.collection.element, depth + 1);
    case TYPE_FUNCTION:
        if (a->as.function.count != b->as.function.count) return FITS_NOT;
        for (int i = 0; i < a->as.function.count; i++) {
            Fit parameter = fit_inside(a->as.function.parameters[i], b->as.function.parameters[i], depth + 1);
            if (parameter != FITS) return parameter;
        }
        return fit_inside(a->as.function.result, b->as.function.result, depth + 1);
    default: /* the simple types and those of structs and enums are only the same as themselves */
        return FITS_NOT;
    }
}

Fit fit(Type* a, Type* b) { return fit_inside(a, b, 0); }

Fit fit_value(Type* wanted, Type* found, bool or_nil) {
    wanted = settled(wanted);
    found  = settled(found);
    if (wanted->kind != TYPE_OPTIONAL && !or_nil) return fit(wanted, found);
    if (found->kind == TYPE_NIL) return FITS;
    if (found->kind == TYPE_UNKNOWN) return fit(wanted, found); /* nothing says that it is without nil */
    return fit(without_nil(wanted), without_nil(found));
}

static bool same_inside(Type* a, Type* b, int depth) {
    a = settled(a);
    b = settled(b);
    if (a == b) return true;
    if (a->kind != b->kind || depth > DEPTH_MAX) return false;
    switch (a->kind) {
    case TYPE_MAP:
        return same_inside(a->as.collection.key, b->as.collection.key, depth + 1) &&
               same_inside(a->as.collection.element, b->as.collection.element, depth + 1);
    case TYPE_OPTIONAL:
        return same_inside(a->as.not_nil, b->as.not_nil, depth + 1);
    case TYPE_LIST:
        return same_inside(a->as.collection.element, b->as.collection.element, depth + 1);
    case TYPE_FUNCTION:
        if (a->as.function.count != b->as.function.count) return false;
        for (int i = 0; i < a->as.function.count; i++) {
            if (!same_inside(a->as.function.parameters[i], b->as.function.parameters[i], depth + 1)) return false;
        }
        return same_inside(a->as.function.result, b->as.function.result, depth + 1);
    default:
        return false;
    }
}

bool same_type(Type* a, Type* b) { return same_inside(a, b, 0); }

/* Whether a part of it is unknown or an error. With `make_quiet`, those become quiet. */
static bool find_gaps(Type* type, bool make_quiet, int depth) {
    type = settled(type);
    if (depth > DEPTH_MAX) return true;
    switch (type->kind) {
    case TYPE_UNKNOWN:
        if (make_quiet) type->as.unknown.quiet = true;
        return true;
    case TYPE_NUMBER: case TYPE_STRING: case TYPE_BOOL: case TYPE_STRUCT: case TYPE_ENUM: case TYPE_NOTHING:
        return false;
    case TYPE_OPTIONAL:
        return find_gaps(type->as.not_nil, make_quiet, depth + 1);
    case TYPE_LIST: case TYPE_MAP: {
        bool key = type->kind == TYPE_MAP && find_gaps(type->as.collection.key, make_quiet, depth + 1);
        return find_gaps(type->as.collection.element, make_quiet, depth + 1) || key;
    }
    case TYPE_FUNCTION: {
        Type* result = type->as.function.result;
        bool  found  = result == NULL || find_gaps(result, make_quiet, depth + 1);
        for (int i = 0; i < type->as.function.count; i++)
            found = find_gaps(type->as.function.parameters[i], make_quiet, depth + 1) || found;
        return found;
    }
    default:
        return true;
    }
}

void quiet(Type* type)    { find_gaps(type, true, 0); }
bool has_gaps(Type* type) { return find_gaps(type, false, 0); }

bool fits_as_key(Type* type) {
    type = settled(type);
    if (type->kind == TYPE_UNKNOWN) type->as.unknown.is_key = true;
    return type->kind == TYPE_STRING || type->kind == TYPE_NUMBER || type->kind == TYPE_BOOL ||
           type->kind == TYPE_UNKNOWN || type->kind == TYPE_ERROR;
}

bool is_value_type(Type* type) {
    switch (settled(type)->kind) {
    case TYPE_ERROR: case TYPE_NEVER: case TYPE_NOTHING: case TYPE_STRUCT_ITSELF: case TYPE_ENUM_ITSELF:
    case TYPE_BUILT_IN:
        return false;
    default:
        return true;
    }
}

/* ── Text ── */

static void write_inside(Text* text, Type* type, bool lines, int depth) {
    type = settled(type);
    if (depth > DEPTH_MAX) {
        text_add_string(text, "...");
        return;
    }
    switch (type->kind) {
    case TYPE_NOTHING: text_add_string(text, "nothing"); break;
    case TYPE_NUMBER:  text_add_string(text, "number");  break;
    case TYPE_STRING:  text_add_string(text, "string");  break;
    case TYPE_BOOL:    text_add_string(text, "bool");    break;
    case TYPE_NIL:     text_add_string(text, "nil");     break;
    case TYPE_OPTIONAL: {
        /* Without brackets, the '?' would belong to what the function gives back. */
        bool brackets = settled(type->as.not_nil)->kind == TYPE_FUNCTION;
        if (brackets) text_add_string(text, "(");
        write_inside(text, type->as.not_nil, lines, depth + 1);
        text_add_string(text, brackets ? ")?" : "?");
        break;
    }
    case TYPE_LIST:
        text_add_string(text, "[");
        write_inside(text, type->as.collection.element, lines, depth + 1);
        text_add_string(text, "]");
        break;
    case TYPE_MAP:
        text_add_string(text, "{");
        write_inside(text, type->as.collection.key, lines, depth + 1);
        text_add_string(text, ": ");
        write_inside(text, type->as.collection.element, lines, depth + 1);
        text_add_string(text, "}");
        break;
    case TYPE_FUNCTION: {
        Type* result = type->as.function.result;
        text_add_string(text, "def(");
        for (int i = 0; i < type->as.function.count; i++) {
            if (i > 0) text_add_string(text, ", ");
            write_inside(text, type->as.function.parameters[i], lines, depth + 1);
        }
        text_add_string(text, ")");
        if (result == NULL || settled(result)->kind != TYPE_NOTHING) {
            text_add_string(text, " -> ");
            write_inside(text, result != NULL ? result : simple_type(TYPE_ERROR), lines, depth + 1);
        }
        break;
    }
    case TYPE_STRUCT: case TYPE_STRUCT_ITSELF: case TYPE_ENUM: case TYPE_ENUM_ITSELF:
        text_add(text, type->as.declared.name.start, type->as.declared.name.length);
        if (lines) {
            text_add_string(text, " (line ");
            text_add_number(text, type->as.declared.name.line);
            text_add_string(text, ")");
        }
        break;
    default:
        text_add_string(text, "...");
        break;
    }
}

void write_type(Text* text, Type* type, bool lines) { write_inside(text, type, lines, 0); }

void describe_type(Text* text, Type* type, bool lines) {
    type = settled(type);
    if (type->kind == TYPE_OPTIONAL) {
        describe_type(text, type->as.not_nil, lines);
        text_add_string(text, " or nil");
        return;
    }
    if ((type->kind == TYPE_LIST || type->kind == TYPE_MAP) &&
        (settled(type->as.collection.element)->kind == TYPE_UNKNOWN ||
         settled(type->as.collection.element)->kind == TYPE_ERROR)) {
        text_add_string(text, type->kind == TYPE_LIST ? "a list" : "a map"); /* no more is known about it */
        return;
    }
    switch (type->kind) {
    case TYPE_NOTHING: case TYPE_NIL: break;
    case TYPE_LIST:     text_add_string(text, "a list of type ");     break;
    case TYPE_MAP:      text_add_string(text, "a map of type ");      break;
    case TYPE_FUNCTION: text_add_string(text, "a function of type "); break;
    case TYPE_STRUCT: case TYPE_ENUM:
        text_add_string(text, strchr("AEIOUaeiou", type->as.declared.name.start[0]) != NULL ? "an " : "a ");
        break;
    default:            text_add_string(text, "a "); break;
    }
    write_type(text, type, lines);
}
