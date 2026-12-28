#include "types.h"
#include <string.h>

/*
 * How many types can be inside each other. Written ones have their own limit in the
 * parser, but a program can put a list in a list in a list with any number of
 * variables, and all functions here are recursive.
 */
#define DEPTH_MAX 2000

/*
 * The number of parts can double with each struct that has the same type twice, so it
 * needs a limit, too. SIZE_MAX_CHECKED is that for one expression, and the other one
 * for all that settling unknown types can make of it.
 */
#define SIZE_MAX_CHECKED 10000
#define STEPS_MAX        1000000

/* How far a function has gone into a type. */
typedef struct {
    int depth;
    int steps;
} Walk;

/* Goes one type deeper. If this returns false, there are too many. */
static bool enter(Walk* walk) {
    walk->steps++;
    if (walk->depth >= DEPTH_MAX || walk->steps > STEPS_MAX) return false;
    walk->depth++;
    return true;
}

static void leave(Walk* walk) { walk->depth--; }

Type* simple_type(TypeKind kind) {
    static Type types[] = {
        [TYPE_ERROR]  = {.kind = TYPE_ERROR},  [TYPE_NEVER]  = {.kind = TYPE_NEVER},
        [TYPE_NOTHING] = {.kind = TYPE_NOTHING}, [TYPE_NUMBER] = {.kind = TYPE_NUMBER},
        [TYPE_STRING] = {.kind = TYPE_STRING}, [TYPE_BOOL]   = {.kind = TYPE_BOOL},
        [TYPE_NIL]    = {.kind = TYPE_NIL},    [TYPE_ANY]    = {.kind = TYPE_ANY},
    };
    return &types[kind];
}

Type* written_nil_type(void) {
    static Type type = {.kind = TYPE_NIL};
    return &type;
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

Type* with_arguments(TypeMaker* maker, const Type* declared, Type** arguments) {
    Type* type                  = new_type(maker, declared->kind);
    *type                       = *declared;
    type->as.declared.arguments = arguments;
    return type;
}

static Type* last_settled(Type* type) {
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

Type* settled(Type* type) {
    type = last_settled(type);
    while (type->kind == TYPE_OPTIONAL) {
        Type* inner = last_settled(type->as.not_nil);
        if (inner->kind != TYPE_OPTIONAL && inner->kind != TYPE_ANY) break;
        type = inner;
    }
    return type;
}

bool is_kind(Type* type, TypeKind kind) { return settled(type)->kind == kind; }
bool is_only_nil(Type* type)             { return settled(type) == simple_type(TYPE_NIL); }

Type* without_nil(Type* type) {
    type = settled(type);
    return type->kind == TYPE_OPTIONAL ? settled(type->as.not_nil) : type;
}

/* ── Going through a type ── */

/* The types that are directly inside another one. */
static int part_count(const Type* type) {
    switch (type->kind) {
    case TYPE_LIST: case TYPE_OPTIONAL: return 1;
    case TYPE_MAP:                      return 2;
    case TYPE_FUNCTION:                 return type->as.function.count + (type->as.function.result != NULL);
    case TYPE_STRUCT: case TYPE_ENUM:   return type->as.declared.argument_count;
    default:                            return 0;
    }
}

static Type* part_at(const Type* type, int i) {
    switch (type->kind) {
    case TYPE_LIST:     return type->as.collection.element;
    case TYPE_MAP:      return i == 0 ? type->as.collection.key : type->as.collection.element;
    case TYPE_OPTIONAL: return type->as.not_nil;
    case TYPE_FUNCTION: return i < type->as.function.count ? type->as.function.parameters[i] : type->as.function.result;
    default:            return type->as.declared.arguments[i];
    }
}

/* Whether `part` is `type` or a part of it. Also true if there are too many to tell. */
static bool contains(Type* type, const Type* part, Walk* walk) {
    type = settled(type);
    if (type == part) return true;
    if (!enter(walk)) return true;
    bool found = false;
    for (int i = 0; i < part_count(type) && !found; i++) found = contains(part_at(type, i), part, walk);
    leave(walk);
    return found;
}

bool has_part(Type* type, const Type* part) { return contains(type, part, &(Walk){0}); }

static Type* find_private(Type* type, Walk* walk) {
    type = settled(type);
    if (type->kind == TYPE_STRUCT || type->kind == TYPE_ENUM) {
        const Naming* naming = type->as.declared.naming;
        if (naming->is_private && naming->module->is_current) return type;
    }
    if (!enter(walk)) return NULL;
    Type* found = NULL;
    for (int i = 0; i < part_count(type) && found == NULL; i++) found = find_private(part_at(type, i), walk);
    leave(walk);
    return found;
}

Type* private_part(Type* type) { return find_private(type, &(Walk){0}); }

static int count_parts(Type* type, int count, int depth) {
    type = settled(type);
    count++;
    if (depth > DEPTH_MAX) return count;
    for (int i = 0; i < part_count(type) && count <= SIZE_MAX_CHECKED; i++) count = count_parts(part_at(type, i), count, depth + 1);
    return count;
}

bool is_too_big(Type* type) { return count_parts(type, 0, 0) > SIZE_MAX_CHECKED; }

static Type* leaves_inside(Type* type, int level, const struct Scope* own, const struct Scope* own_type, Walk* walk) {
    type = settled(type);
    switch (type->kind) {
    case TYPE_UNKNOWN:
        if (type->as.unknown.level > level) type->as.unknown.level = level;
        return NULL;
    case TYPE_PARAMETER:
        return type->as.parameter.level > level && type->as.parameter.scope != own && type->as.parameter.scope != own_type ? type : NULL;
    case TYPE_STRUCT: case TYPE_ENUM:
        if (type->as.declared.level > level) return type;
        break;
    default:
        break;
    }
    if (!enter(walk)) return type;
    Type* found = NULL;
    for (int i = 0; i < part_count(type) && found == NULL; i++) found = leaves_inside(part_at(type, i), level, own, own_type, walk);
    leave(walk);
    return found;
}

Type* leaves_block(Type* type, int level, const struct Scope* own, const struct Scope* own_type) {
    return leaves_inside(type, level, own, own_type, &(Walk){0});
}

/* ── Type parameters ── */

/* What replace_inside() looks for. Without parameters, it replaces what isn't known by the first argument. */
typedef struct {
    TypeMaker*   maker;
    Type* const* parameters;
    Type* const* arguments;
    int          count;
    Walk         walk;
} Replacement;

static Type* replace_inside(Replacement* r, Type* type) {
    type = settled(type);
    if (type->kind == TYPE_PARAMETER) {
        for (int i = 0; i < r->count; i++) {
            if (r->parameters[i] == type) return r->arguments[i];
        }
        return type;
    }
    if (type->kind == TYPE_UNKNOWN && r->parameters == NULL) return r->arguments[0];
    int count = part_count(type);
    if (count == 0) return type;
    if (!enter(&r->walk)) {
        r->maker->gave_up = true;
        return simple_type(TYPE_ERROR);
    }
    Type*  few[4];
    Type** parts   = count <= 4 ? few : POOL_ARRAY(r->maker->pool, Type*, count);
    bool   changes = false;
    for (int i = 0; i < count; i++) {
        Type* part = part_at(type, i);
        parts[i]   = replace_inside(r, part);
        changes    = changes || parts[i] != settled(part);
    }
    leave(&r->walk);
    if (!changes) return type;

    switch (type->kind) {
    case TYPE_LIST:     return list_type(r->maker, parts[0]);
    case TYPE_MAP:      return map_type(r->maker, parts[0], parts[1]);
    case TYPE_OPTIONAL: return optional_type(r->maker, parts[0]);
    case TYPE_FUNCTION: {
        Type* result              = function_type(r->maker, type->as.function.count);
        result->as.function.about = type->as.function.about;
        for (int i = 0; i < type->as.function.count; i++) result->as.function.parameters[i] = parts[i];
        if (type->as.function.result != NULL) result->as.function.result = parts[count - 1];
        return result;
    }
    default: {
        Type** arguments = POOL_ARRAY(r->maker->pool, Type*, count);
        for (int i = 0; i < count; i++) arguments[i] = parts[i];
        return with_arguments(r->maker, type, arguments);
    }
    }
}

Type* replace_parameters(TypeMaker* maker, Type* type, Type* const* parameters, Type* const* arguments, int count) {
    if (count == 0) return type;
    Replacement r = {.maker = maker, .parameters = parameters, .arguments = arguments, .count = count};
    return replace_inside(&r, type);
}

Type* example_of(TypeMaker* maker, Type* type, Type* example) {
    Replacement r = {.maker = maker, .arguments = &example};
    return replace_inside(&r, type);
}

Type* value_of_variant(TypeMaker* maker, Type* type, const Variant* variant, int position) {
    type = without_nil(type);
    return replace_parameters(maker, variant->values[position], variant->type->as.declared.arguments,
                              type->as.declared.arguments, type->as.declared.argument_count);
}

/* ── Comparing ── */

/* `type` is not the same unknown type. */
static Fit settle(TypeMaker* maker, Type* unknown, Type* type) {
    if (type->kind == TYPE_UNKNOWN) {
        type->as.unknown.is_key |= unknown->as.unknown.is_key;
        type->as.unknown.quiet  |= unknown->as.unknown.quiet;
        leaves_block(type, unknown->as.unknown.level, NULL, NULL);
    } else {
        if (type == simple_type(TYPE_NIL)) return FITS_NOT_BY_NIL;
        if (!is_value_type(type)) return FITS_NOT;
        maker->culprit = type;
        if (unknown->as.unknown.is_key && !fits_as_key(type)) return FITS_NOT_AS_KEY;
        Walk walk = {0};
        if (contains(type, unknown, &walk)) return walk.steps > STEPS_MAX ? FITS_TOO_DEEP : FITS_INSIDE_ITSELF;
        maker->culprit = leaves_block(type, unknown->as.unknown.level, NULL, NULL);
        if (maker->culprit != NULL) return FITS_NOT_OUTSIDE;
        if (unknown->as.unknown.quiet) quiet(type);
    }
    unknown->as.unknown.settled = type;
    return FITS;
}

static bool is_declared(const Type* type) { return type->kind == TYPE_STRUCT || type->kind == TYPE_ENUM; }

/* Whether two types that aren't unknown are of the same kind and have as many parts, which can differ. */
static bool same_outside(const Type* a, const Type* b) {
    if (a->kind != b->kind) return false;
    if (a->kind == TYPE_NIL) return true; /* the written one and that of nil itself */
    if (is_declared(a)) return a->as.declared.info == b->as.declared.info;
    if (a->kind == TYPE_FUNCTION)
        return a->as.function.count == b->as.function.count && part_count(a) == part_count(b);
    return part_count(a) > 0; /* the simple types and type parameters are only the same as themselves */
}

static Fit fit_inside(TypeMaker* maker, Type* a, Type* b, Walk* walk) {
    a = settled(a);
    b = settled(b);
    if (a == b) return FITS;
    if (a->kind == TYPE_ERROR || b->kind == TYPE_ERROR) {
        quiet(a);
        quiet(b);
        return FITS;
    }
    if (a->kind == TYPE_UNKNOWN) return settle(maker, a, b);
    if (b->kind == TYPE_UNKNOWN) return settle(maker, b, a);
    /* A 'T?' whose T isn't known yet is any if the T is. */
    if (a->kind == TYPE_OPTIONAL && b->kind == TYPE_ANY) return fit_inside(maker, a->as.not_nil, b, walk);
    if (b->kind == TYPE_OPTIONAL && a->kind == TYPE_ANY) return fit_inside(maker, a, b->as.not_nil, walk);
    if (!same_outside(a, b)) return FITS_NOT;
    if (!enter(walk)) return FITS_TOO_DEEP;

    Fit result = FITS;
    for (int i = 0; i < part_count(a) && result == FITS; i++) result = fit_inside(maker, part_at(a, i), part_at(b, i), walk);
    leave(walk);
    return result;
}

Fit fit(TypeMaker* maker, Type* a, Type* b) { return fit_inside(maker, a, b, &(Walk){0}); }

Fit fit_value(TypeMaker* maker, Type* wanted, Type* found, bool or_nil) {
    wanted = settled(wanted);
    found  = settled(found);
    if (wanted->kind == TYPE_ANY && (is_value_type(found) || found->kind == TYPE_ERROR)) return FITS;
    if (wanted->kind != TYPE_OPTIONAL && !or_nil) return fit(maker, wanted, found);
    if (found->kind == TYPE_NIL) return FITS;
    if (found == without_nil(wanted)) return FITS;
    if (found->kind == TYPE_UNKNOWN) return fit(maker, wanted, found); /* nothing says that it is without nil */
    return fit(maker, without_nil(wanted), without_nil(found));
}

static bool could_fit_inside(Type* a, Type* b, Walk* walk) {
    a = settled(a);
    b = settled(b);
    if (a == b || a->kind == TYPE_ERROR || b->kind == TYPE_ERROR || a->kind == TYPE_UNKNOWN || b->kind == TYPE_UNKNOWN) return true;
    if (a->kind == TYPE_OPTIONAL && b->kind == TYPE_ANY) return is_kind(a->as.not_nil, TYPE_UNKNOWN);
    if (b->kind == TYPE_OPTIONAL && a->kind == TYPE_ANY) return is_kind(b->as.not_nil, TYPE_UNKNOWN);
    if (!same_outside(a, b) || !enter(walk)) return false;
    bool result = true;
    for (int i = 0; i < part_count(a) && result; i++) result = could_fit_inside(part_at(a, i), part_at(b, i), walk);
    leave(walk);
    return result;
}

bool could_fit(Type* wanted, Type* found) {
    return is_kind(wanted, TYPE_ANY) || could_fit_inside(without_nil(wanted), without_nil(found), &(Walk){0});
}

static bool same_inside(Type* a, Type* b, Walk* walk) {
    a = settled(a);
    b = settled(b);
    if (a == b) return true;
    if (!same_outside(a, b) || !enter(walk)) return false;
    bool result = true;
    for (int i = 0; i < part_count(a) && result; i++) result = same_inside(part_at(a, i), part_at(b, i), walk);
    leave(walk);
    return result;
}

bool same_type(Type* a, Type* b) { return same_inside(a, b, &(Walk){0}); }

/* Whether a part of it is unknown or an error. With `make_quiet`, those become quiet. */
static bool find_gaps(Type* type, bool make_quiet, Walk* walk) {
    type = settled(type);
    switch (type->kind) {
    case TYPE_UNKNOWN:
        if (make_quiet) type->as.unknown.quiet = true;
        return true;
    case TYPE_NUMBER: case TYPE_STRING: case TYPE_BOOL: case TYPE_NOTHING: case TYPE_ANY: case TYPE_PARAMETER:
        return false;
    case TYPE_OPTIONAL: case TYPE_LIST: case TYPE_MAP: case TYPE_FUNCTION: case TYPE_STRUCT: case TYPE_ENUM:
        break;
    default:
        return true;
    }
    if (!enter(walk)) return true;
    bool found = type->kind == TYPE_FUNCTION && type->as.function.result == NULL;
    for (int i = 0; i < part_count(type); i++) found = find_gaps(part_at(type, i), make_quiet, walk) || found;
    leave(walk);
    return found;
}

void quiet(Type* type)    { find_gaps(type, true, &(Walk){0}); }
bool has_gaps(Type* type) { return find_gaps(type, false, &(Walk){0}); }

bool fits_as_key(Type* type) {
    type = settled(type);
    if (type->kind == TYPE_UNKNOWN)   type->as.unknown.is_key   = true;
    if (type->kind == TYPE_PARAMETER) type->as.parameter.is_key = true;
    return type->kind == TYPE_STRING || type->kind == TYPE_NUMBER || type->kind == TYPE_BOOL ||
           type->kind == TYPE_UNKNOWN || type->kind == TYPE_PARAMETER || type->kind == TYPE_ERROR;
}

bool is_value_type(Type* type) {
    switch (settled(type)->kind) {
    case TYPE_ERROR: case TYPE_NEVER: case TYPE_NOTHING: case TYPE_STRUCT_ITSELF: case TYPE_ENUM_ITSELF:
    case TYPE_BUILT_IN: case TYPE_MODULE_ITSELF:
        return false;
    default:
        return true;
    }
}

/* ── Text ── */

/* Longer types end with "..." in a message. */
#define TEXT_MAX 2000

/* Adds the line of a name, and the path if that is in another file. */
static void write_line(Text* text, const Token* name, const ModuleName* module) {
    text_add_string(text, " (line ");
    text_add_number(text, name->line);
    if (module != NULL && !module->is_current) {
        text_add_string(text, " of ");
        text_add_string(text, module->path);
    }
    text_add_string(text, ")");
}

void write_declared_name(Text* text, const Type* type) {
    const Token*      name   = &type->as.declared.name;
    const Naming*     naming = type->as.declared.naming;
    const ModuleName* module = naming->module;
    if (module != NULL && !module->is_current && !naming->is_taken) {
        if (module->shown.length > 0) text_add(text, module->shown.start, module->shown.length);
        else                          text_add_string(text, module->name);
        text_add_string(text, ".");
    }
    text_add(text, name->start, name->length);
}

/* The name of a struct or enum. In the REPL, a later one can have the same. With `lines`, its line is added. */
static void write_declared(Text* text, const Type* type, bool lines) {
    const Naming* naming = type->as.declared.naming;
    if (naming->is_replaced) text_add_string(text, "older ");
    write_declared_name(text, type);
    if (lines) write_line(text, &type->as.declared.name, naming->module);
}

static void write_inside(Text* text, Type* type, bool lines, Walk* walk) {
    type = settled(type);
    if (text->length > TEXT_MAX || !enter(walk)) {
        text_add_string(text, "...");
        return;
    }
    switch (type->kind) {
    case TYPE_NOTHING: text_add_string(text, "nothing"); break;
    case TYPE_NUMBER:  text_add_string(text, "number");  break;
    case TYPE_STRING:  text_add_string(text, "string");  break;
    case TYPE_BOOL:    text_add_string(text, "bool");    break;
    case TYPE_NIL:     text_add_string(text, "nil");     break;
    case TYPE_ANY:     text_add_string(text, "any");     break;
    case TYPE_PARAMETER: {
        const Token* name = &type->as.parameter.name;
        text_add(text, name->start, name->length);
        if (lines) write_line(text, name, NULL);
        break;
    }
    case TYPE_OPTIONAL: {
        /* Without brackets, the '?' would belong to what the function gives back. */
        bool brackets = settled(type->as.not_nil)->kind == TYPE_FUNCTION;
        if (brackets) text_add_string(text, "(");
        write_inside(text, type->as.not_nil, lines, walk);
        text_add_string(text, brackets ? ")?" : "?");
        break;
    }
    case TYPE_LIST:
        text_add_string(text, "[");
        write_inside(text, type->as.collection.element, lines, walk);
        text_add_string(text, "]");
        break;
    case TYPE_MAP:
        text_add_string(text, "{");
        write_inside(text, type->as.collection.key, lines, walk);
        text_add_string(text, ": ");
        write_inside(text, type->as.collection.element, lines, walk);
        text_add_string(text, "}");
        break;
    case TYPE_FUNCTION: {
        Type* result = type->as.function.result;
        text_add_string(text, "def(");
        for (int i = 0; i < type->as.function.count; i++) {
            if (i > 0) text_add_string(text, ", ");
            write_inside(text, type->as.function.parameters[i], lines, walk);
        }
        text_add_string(text, ")");
        if (result == NULL || settled(result)->kind != TYPE_NOTHING) {
            text_add_string(text, " -> ");
            write_inside(text, result != NULL ? result : simple_type(TYPE_ERROR), lines, walk);
        }
        break;
    }
    case TYPE_STRUCT: case TYPE_STRUCT_ITSELF: case TYPE_ENUM: case TYPE_ENUM_ITSELF:
        write_declared(text, type, lines);
        for (int i = 0; i < part_count(type); i++) {
            text_add_string(text, i == 0 ? "<" : ", ");
            write_inside(text, part_at(type, i), lines, walk);
        }
        if (part_count(type) > 0) text_add_string(text, ">");
        break;
    default:
        text_add_string(text, "...");
        break;
    }
    leave(walk);
}

void write_type(Text* text, Type* type, bool lines) { write_inside(text, type, lines, &(Walk){0}); }

/* "a " or "an ". A single letter is read as in the alphabet: an S, a U. */
static void write_article(Text* text, const char* name, int length) {
    const char* with_n = length == 1 ? "AEFHILMNORSX" : "AEIOUaeiou";
    text_add_string(text, strchr(with_n, name[0]) != NULL ? "an " : "a ");
}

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
        if (type->as.declared.naming->is_replaced) {
            text_add_string(text, "an ");
        } else {
            Text name = {.pool = text->pool};
            write_declared_name(&name, type);
            write_article(text, name.chars, name.length);
        }
        if (!has_gaps(type)) break;
        write_declared(text, type, lines); /* no more is known about it */
        return;
    case TYPE_PARAMETER: write_article(text, type->as.parameter.name.start, type->as.parameter.name.length); break;
    case TYPE_ANY:      text_add_string(text, "an "); break;
    default:            text_add_string(text, "a "); break;
    }
    write_type(text, type, lines);
}
