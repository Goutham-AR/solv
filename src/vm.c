#include "vm.h"
#include "compiler.h"
#include "debug.h"
#include "object.h"
#include "equal.h"
#include "memory.h"
#include "numbers.h"
#include "tasks.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

static void vm_reset_stack(VM* vm) {
    vm->stack_top     = vm->stack;
    vm->frame_count   = 0;
    vm->open_upvalues = NULL;
}

FILE* vm_error_file(VM* vm) { return vm->tasks == NULL ? stderr : tasks_error_file(vm); }

/* Deep recursion would print a line per call, so only the ends of the trace are shown. */
#define TRACE_EDGE 5

/*
 * The calls inside the standard library are left out: a mistake there is one in
 * how it was called, and so the trace starts at that line.
 */
static void print_stack_trace(VM* vm) {
    FILE* out = vm_error_file(vm);
    int   shown[FRAMES_MAX]; /* the frames that the trace has, the innermost first */
    int count = 0;
    for (int i = vm->frame_count - 1; i >= 0; i--) {
        if (!vm->frames[i].closure->function->in_library) shown[count++] = i;
    }
    int skipped = count - 2 * TRACE_EDGE;
    for (int k = 0; k < count; k++) {
        if (skipped > 0 && k == TRACE_EDGE) {
            fprintf(out, "... %d more calls\n", skipped);
            k += skipped;
        }
        int i = shown[k];
        const CallFrame*   frame       = &vm->frames[i];
        const ObjFunction* function    = frame->closure->function;
        size_t             instruction = (size_t)(frame->ip - function->bytecode.code - 1);
        fprintf(out, "[line %d", function->bytecode.lines[instruction]);
        if (function->path != NULL) fprintf(out, " of %s", function->path->chars);
        fprintf(out, "] in ");
        if (i == 0)                      fprintf(out, "script\n");
        else if (function->name == NULL) fprintf(out, "anonymous function\n");
        else                             fprintf(out, "%s()\n", function->name->chars);
    }
}

static void runtime_error(VM* vm, const char* format, ...) {
    FILE*   out = vm_error_file(vm);
    va_list args;
    va_start(args, format);
    vfprintf(out, format, args);
    va_end(args);
    fprintf(out, "\n");
    print_stack_trace(vm);
}

bool vm_error(VM* vm, const char* format, ...) {
    FILE*   out = vm_error_file(vm);
    va_list args;
    va_start(args, format);
    vfprintf(out, format, args);
    va_end(args);
    fprintf(out, "\n");
    print_stack_trace(vm);
    return false;
}

static Result undefined_variable(VM* vm, const ObjGlobal* global) {
    runtime_error(vm, "Undefined variable '%s'.", global->name->chars);
    return RESULT_RUNTIME_ERROR;
}

static bool vm_push(VM* vm, Value value) {
    if (vm->stack_top == vm->stack + STACK_MAX) {
        runtime_error(vm, "Stack overflow");
        return false;
    }
    *vm->stack_top++ = value;
    return true;
}
static Value vm_pop(VM* vm)                      { return *--vm->stack_top; }

bool vm_keep(VM* vm, Value value) { return vm_push(vm, value); }
void vm_let_go(VM* vm, int count) { vm->stack_top -= count; }
static Value vm_peek(const VM* vm, int distance) { return vm->stack_top[-1 - distance]; }

static bool is_falsey(Value value) {
    return IS_NIL(value) || (IS_BOOL(value) && !AS_BOOL(value));
}

static COPY_INTO_CALLER void concatenate(VM* vm) {
    ObjString* b      = AS_STRING(vm_pop(vm));
    ObjString* a      = AS_STRING(vm_pop(vm));
    int        length = a->length + b->length;
    char*      chars  = ALLOCATE(&vm->heap, char, length + 1);
    memcpy(chars,             a->chars, (size_t)a->length);
    memcpy(chars + a->length, b->chars, (size_t)b->length);
    chars[length] = '\0';
    vm_push(vm, OBJ_VAL(take_string(&vm->heap, chars, length))); /* fits: two were popped */
}

/* Whether two strings are on top of the stack, for `<` and the like. If not, that is an error. */
KEEP_APART static bool are_strings(VM* vm) {
    if (IS_STRING(vm_peek(vm, 0)) && IS_STRING(vm_peek(vm, 1))) return true;
    runtime_error(vm, "Operands must be two numbers or two strings");
    return false;
}

/*
 * Takes the upper one of two strings off the stack. Below 0 if the lower one comes before
 * it, 0 if they are the same and above 0 if it comes after. In UTF-8, the order of the
 * bytes is that of the code points.
 */
KEEP_APART static int string_order(VM* vm) {
    const ObjString* b      = AS_STRING(vm_pop(vm));
    const ObjString* a      = AS_STRING(vm_peek(vm, 0));
    int              shared = a->length < b->length ? a->length : b->length;
    int              order  = memcmp(a->chars, b->chars, (size_t)shared);
    return order != 0 ? order : a->length - b->length;
}

/* Returns the upvalue for a stack slot. Closures over the same variable share one. */
static ObjUpvalue* capture_upvalue(VM* vm, Value* slot) {
    ObjUpvalue** link = &vm->open_upvalues;
    while (*link != NULL && (*link)->location > slot) link = &(*link)->next_open;
    if (*link != NULL && (*link)->location == slot) return *link;

    ObjUpvalue* upvalue = new_upvalue(&vm->heap, slot);
    upvalue->next_open  = *link;
    *link               = upvalue;
    return upvalue;
}

/* Moves captured variables at `last` or above off the stack, which is about to drop them. */
static void close_upvalues(VM* vm, const Value* last) {
    while (vm->open_upvalues != NULL && vm->open_upvalues->location >= last) {
        ObjUpvalue* upvalue = vm->open_upvalues;
        vm->open_upvalues   = upvalue->next_open;
        upvalue->closed     = *upvalue->location;
        upvalue->location   = &upvalue->closed;
        upvalue->next_open  = NULL;
    }
}

static bool check_arity(VM* vm, int arity, int arg_count) {
    if (arg_count == arity) return true;
    runtime_error(vm, "Expected %d argument%s but got %d", arity, arity == 1 ? "" : "s", arg_count);
    return false;
}

/*
 * Calls a function whose arguments are already on the stack. A native one runs
 * right away and leaves its result there. Otherwise this only adds the frame.
 */
static bool call_value(VM* vm, Value callee, int arg_count) {
    if (IS_NATIVE(callee)) {
        ObjNative* native = AS_NATIVE(callee);
        if (!check_arity(vm, native->arity, arg_count)) return false;
        Value result;
        if (!native->function(vm, vm->stack_top - arg_count, &result)) {
            /* It waits, and its result comes when the task goes on, see tasks.h. */
            if (vm->switching) vm->stack_top -= arg_count + 1;
            return false;
        }
        vm->stack_top -= arg_count + 1;
        return vm_push(vm, result);
    }
    if (IS_STRUCT(callee)) {
        const char* name = AS_STRUCT(callee)->name->chars;
        runtime_error(vm, "%s is a struct, so it is created with its fields: %s { ... }", name, name);
        return false;
    }
    if (IS_ENUM(callee)) {
        const char* name = AS_ENUM(callee)->name->chars;
        runtime_error(vm, "%s is an enum, so its values are created with a variant: %s.Name(...)", name, name);
        return false;
    }
    if (!IS_CLOSURE(callee)) {
        runtime_error(vm, "Can only call functions");
        return false;
    }
    ObjClosure*  closure  = AS_CLOSURE(callee);
    ObjFunction* function = closure->function;
    if (!check_arity(vm, function->arity, arg_count)) return false;
    if (vm->frame_count == FRAMES_MAX) {
        runtime_error(vm, "Stack overflow");
        return false;
    }
    CallFrame* frame = &vm->frames[vm->frame_count++];
    frame->closure   = closure;
    frame->ip        = function->bytecode.code;
    frame->slots     = vm->stack_top - arg_count - 1;
    return true;
}

static void no_match_error(VM* vm, Value value) {
    FILE* out = vm_error_file(vm);
    fprintf(out, "nothing in this match fits ");
    value_print_quoted(out, value); /* a likely reason is "9" instead of 9 */
    fprintf(out, "\n");
    print_stack_trace(vm);
}

static void needs_error(VM* vm, const char* condition) {
    const ObjString* name = vm->frames[vm->frame_count - 1].closure->function->name;
    /* The mistake is in the call, so the trace starts at the caller's line. */
    vm->frame_count--;
    runtime_error(vm, "%s needs %s", name != NULL ? name->chars : "anonymous function", condition);
}

static bool in_range(Value value, Value low, Value high, bool inclusive) {
    if (!IS_NUMBER(value)) return false;
    double n = AS_NUMBER(value);
    if (n != n) return false; /* NaN, as from 0 / 0, is in no range */
    if (!IS_NIL(low) && n < AS_NUMBER(low)) return false;
    if (IS_NIL(high)) return true;
    return inclusive ? n <= AS_NUMBER(high) : n < AS_NUMBER(high);
}

static bool check_key(VM* vm, Value key) {
    if (map_is_key(key)) return true;
    if (IS_NUMBER(key)) runtime_error(vm, "The result of 0 / 0 can't be a map key, because it equals nothing");
    else                runtime_error(vm, "A map key must be a string, a number or a boolean");
    return false;
}

/*
 * Returns where a list or map keeps the element for `index`, or NULL after
 * reporting an error. The place moves when an element is added.
 */
static Value* find_element(VM* vm, Value collection, Value index) {
    if (IS_MAP(collection)) {
        if (!check_key(vm, index)) return NULL;
        Value* value = map_find(&AS_MAP(collection)->map, index);
        if (value == NULL) {
            FILE* out = vm_error_file(vm);
            fprintf(out, "This map has no key ");
            value_print_quoted(out, index);
            fprintf(out, "\n");
            print_stack_trace(vm);
        }
        return value;
    }
    if (!IS_LIST(collection)) {
        runtime_error(vm, "Only lists and maps have elements");
        return NULL;
    }
    ValueArray* items = &AS_LIST(collection)->items;
    if (!IS_NUMBER(index) || AS_NUMBER(index) != floor(AS_NUMBER(index))) {
        runtime_error(vm, "The position in a list must be a whole number");
        return NULL;
    }
    double position = AS_NUMBER(index);
    if (position < 0 || position >= items->count) {
        char text[NUMBER_TEXT_SIZE];
        format_number(position, text);
        runtime_error(vm, "There is no position %s in a list of length %d", text, items->count);
        return NULL;
    }
    return &items->values[(int)position];
}

static bool set_element(VM* vm, Value collection, Value index, Value value) {
    if (IS_MAP(collection)) {
        if (!check_key(vm, index)) return false;
        map_set(&vm->heap, &AS_MAP(collection)->map, index, value);
        return true;
    }
    Value* element = find_element(vm, collection, index);
    if (element == NULL) return false;
    *element = value;
    return true;
}

/* ── Structs and enums ── */

/* A struct or an enum, as far as the names in it are concerned. */
typedef struct {
    const char* kind;
    ObjString*  name;
    Table*      members;
    bool        is_value; /* whether it was found through a value of it */
} TypeInfo;

/* Finds the struct or enum that `value` is, or is a value of. Returns false if there is none. */
static bool find_type(Value value, TypeInfo* info) {
    if (IS_STRUCT(value) || IS_INSTANCE(value)) {
        ObjStruct* type = IS_STRUCT(value) ? AS_STRUCT(value) : AS_INSTANCE(value)->type;
        *info = (TypeInfo){"struct", type->name, &type->members, IS_INSTANCE(value)};
        return true;
    }
    if (IS_ENUM(value) || IS_VARIANT(value)) {
        ObjEnum* type = IS_ENUM(value) ? AS_ENUM(value) : AS_VARIANT(value)->type;
        *info = (TypeInfo){"enum", type->name, &type->members, IS_VARIANT(value)};
        return true;
    }
    return false;
}

static bool member_error(VM* vm, const char* format, const ObjString* type, const ObjString* name) {
    runtime_error(vm, format, type->chars, name->chars);
    return false;
}

/* Returns the place of a field, or NULL after reporting an error. */
static Value* find_field(VM* vm, ObjInstance* instance, ObjString* name) {
    Value member;
    if (!table_get(&instance->type->members, name, &member)) {
        member_error(vm, "%s has no field called %s", instance->type->name, name);
        return NULL;
    }
    if (!IS_NUMBER(member)) {
        member_error(vm, "%s.%s is a method, not a field", instance->type->name, name);
        return NULL;
    }
    return &instance->fields[(int)AS_NUMBER(member)];
}

static bool init_field(VM* vm, ObjInstance* instance, ObjString* name, Value value) {
    Value* field = find_field(vm, instance, name);
    if (field == NULL) return false;
    if (!IS_UNSET(*field)) return member_error(vm, "This %s gets the field %s twice", instance->type->name, name);
    *field = value;
    return true;
}

/*
 * Creates a variant that holds the values on top of the stack, and leaves them there.
 * `brackets` tells `Name.variant()` from `Name.variant`.
 */
static bool create_variant(VM* vm, ObjEnum* type, int index, bool brackets, int value_count, Value* result) {
    const EnumVariant* variant  = &type->variants[index];
    int                expected = variant->value_count;
    if (expected == 0 && brackets)
        return member_error(vm, "%s.%s holds no values, so it is used without brackets", type->name, variant->name);
    if (value_count != expected) {
        runtime_error(vm, "%s.%s needs %d value%s but got %d", type->name->chars, variant->name->chars,
                      expected, expected == 1 ? "" : "s", value_count);
        return false;
    }
    *result = OBJ_VAL(new_variant(&vm->heap, type, index, vm->stack_top - value_count));
    return true;
}

static bool no_member_error(VM* vm, Value value, const TypeInfo* type, const ObjString* name) {
    const char* format = "%s has no field or method called %s";
    if (IS_ENUM(value)) format = "%s has no variant or method called %s";
    if (IS_VARIANT(value))
        format = "%s has no method called %s, and what a variant holds is only read with match";
    return member_error(vm, format, type->name, name);
}

/* Finds what `value.name` stands for, unless it is a method with `self`. */
static bool get_member(VM* vm, Value value, ObjString* name, Value* result) {
    TypeInfo type;
    if (!find_type(value, &type)) {
        runtime_error(vm, "Only structs have fields and methods");
        return false;
    }
    Value member;
    if (!table_get(type.members, name, &member)) return no_member_error(vm, value, &type, name);

    if (IS_NUMBER(member)) {
        int index = (int)AS_NUMBER(member);
        if (IS_ENUM(value)) return create_variant(vm, AS_ENUM(value), index, false, 0, result);
        if (IS_VARIANT(value))
            return member_error(vm, "%s.%s is a variant, so it is used on the enum and not on a value", type.name, name);
        if (IS_STRUCT(value))
            return member_error(vm, "%s is the struct itself, only its values have the field %s", type.name, name);
        *result = AS_INSTANCE(value)->fields[index];
        return true;
    }
    bool has_self = AS_CLOSURE(member)->function->has_self;
    if (type.is_value && has_self)
        return member_error(vm, "%s.%s is a method, so it can only be called", type.name, name);
    if (type.is_value || has_self) {
        runtime_error(vm, has_self ? "%s.%s has self, so it is called on a value and not on the %s"
                                   : "%s.%s has no self, so it is called on the %s and not on a value",
                      type.name->chars, name->chars, type.kind);
        return false;
    }
    *result = member;
    return true;
}

/*
 * Returns a field by the position that the checker gave it, or NULL after reporting an
 * error. That only happens if the checker is wrong, but the check takes no time that can
 * be measured, and without it such a mistake would read or change any memory.
 */
static Value* field_at(VM* vm, Value value, int position) {
    if (IS_INSTANCE(value) && position < AS_INSTANCE(value)->field_count) return &AS_INSTANCE(value)->fields[position];
    runtime_error(vm, "Only structs have fields and methods");
    return NULL;
}

/* Calls the method `callee` of the value that is below the arguments. */
static COPY_INTO_CALLER bool call_method(VM* vm, Value* receiver, Value callee, int arg_count) {
    /* Before counting `self`, which isn't written as an argument. */
    if (!check_arity(vm, AS_CLOSURE(callee)->function->arity - 1, arg_count)) return false;
    /* The function goes below its arguments, the first of which is the value. */
    if (!vm_push(vm, NIL_VAL)) return false;
    for (Value* place = vm->stack_top - 1; place > receiver; place--) *place = place[-1];
    *receiver = callee;
    return call_value(vm, callee, arg_count + 1);
}

/* Runs `value.name(...)`, with the value and the arguments on the stack. */
static bool invoke(VM* vm, ObjString* name, int arg_count) {
    Value*   receiver = vm->stack_top - arg_count - 1;
    TypeInfo type;
    Value    member;
    if (find_type(*receiver, &type) && table_get(type.members, name, &member)) {
        if (type.is_value && IS_CLOSURE(member) && AS_CLOSURE(member)->function->has_self)
            return call_method(vm, receiver, member, arg_count);
        if (IS_ENUM(*receiver) && IS_NUMBER(member)) {
            Value variant;
            if (!create_variant(vm, AS_ENUM(*receiver), (int)AS_NUMBER(member), true, arg_count, &variant)) return false;
            *receiver     = variant;
            vm->stack_top = receiver + 1;
            return true;
        }
    }
    if (!get_member(vm, *receiver, name, &member)) return false;
    *receiver = member;
    return call_value(vm, member, arg_count);
}

/* The methods of a struct or enum, or of a value of one. NULL for anything else. */
static ValueArray* methods_of(Value value) {
    if (IS_INSTANCE(value)) return &AS_INSTANCE(value)->type->methods;
    if (IS_VARIANT(value))  return &AS_VARIANT(value)->type->methods;
    if (IS_STRUCT(value))   return &AS_STRUCT(value)->methods;
    return IS_ENUM(value) ? &AS_ENUM(value)->methods : NULL;
}

/* The same as invoke(), for the method that the checker gave this position. */
static COPY_INTO_CALLER bool invoke_at(VM* vm, ObjString* name, int position, int arg_count) {
    Value*            receiver = vm->stack_top - arg_count - 1;
    const ValueArray* methods  = methods_of(*receiver);
    /* This tells what is wrong: the line that defines the method didn't run. */
    if (methods == NULL || position >= methods->count || IS_UNSET(methods->values[position]))
        return invoke(vm, name, arg_count);

    Value method = methods->values[position];
#ifndef NDEBUG
    TypeInfo type;
    Value    member;
    assert(find_type(*receiver, &type) && table_get(type.members, name, &member) && values_equal(member, method));
    assert(type.is_value == AS_CLOSURE(method)->function->has_self);
#endif
    if (AS_CLOSURE(method)->function->has_self) return call_method(vm, receiver, method, arg_count);
    *receiver = method;
    return call_value(vm, method, arg_count);
}

/* See OP_CHECK_FIELD. */
static void check_field(Value value, ObjString* name, int position, bool has_value) {
    Value member;
    bool  is_right = IS_INSTANCE(value) && table_get(&AS_INSTANCE(value)->type->members, name, &member) &&
                    IS_NUMBER(member) && (int)AS_NUMBER(member) == position &&
                    IS_UNSET(AS_INSTANCE(value)->fields[position]) != has_value;
    if (is_right) return;
    fprintf(stderr, "The checker gave %s the wrong position %d\n", name->chars, position);
    abort();
}

static bool add_method(VM* vm, Value value, ObjString* name, Value closure) {
    TypeInfo type;
    if (!find_type(value, &type) || type.is_value) {
        runtime_error(vm, "Only structs can have methods");
        return false;
    }
    Value member;
    if (table_get(type.members, name, &member) && IS_NUMBER(member))
        return member_error(vm, IS_ENUM(value) ? "%s already has a variant called %s"
                                               : "%s already has a field called %s", type.name, name);
    table_set(&vm->heap, type.members, name, closure);
    return true;
}

/*
 * Whether `value` is the variant of `type` called `name`, which the pattern says holds
 * `value_count` values. Returns false after reporting an error if there is no such variant.
 */
static COPY_INTO_CALLER bool is_variant(VM* vm, Value value, Value type, ObjString* name, int value_count, bool* result) {
    if (!IS_ENUM(type)) {
        runtime_error(vm, "Only enums have variants to match");
        return false;
    }
    ObjEnum* wanted = AS_ENUM(type);
    Value    member;
    if (!table_get(&wanted->members, name, &member) || !IS_NUMBER(member))
        return member_error(vm, "%s has no variant called %s", wanted->name, name);
    int index    = (int)AS_NUMBER(member);
    int expected = wanted->variants[index].value_count;
    if (value_count != expected) {
        runtime_error(vm, "%s.%s holds %d value%s but this pattern has %d", wanted->name->chars, name->chars,
                      expected, expected == 1 ? "" : "s", value_count);
        return false;
    }
    *result = IS_VARIANT(value) && AS_VARIANT(value)->type == wanted && AS_VARIANT(value)->index == index;
    return true;
}

static bool is_simple(Value value, SimpleType type) {
    switch (type) {
    case SIMPLE_NUMBER: return IS_NUMBER(value);
    case SIMPLE_STRING: return IS_STRING(value);
    case SIMPLE_BOOL:   return IS_BOOL(value);
    }
    return false;
}

/* Whether `value` is one of the struct or enum `type`. Returns false after reporting an error if it is neither. */
static bool is_of_type(VM* vm, Value value, Value type, bool* result) {
    if (IS_STRUCT(type)) {
        *result = IS_INSTANCE(value) && AS_INSTANCE(value)->type == AS_STRUCT(type);
    } else if (IS_ENUM(type)) {
        *result = IS_VARIANT(value) && AS_VARIANT(value)->type == AS_ENUM(type);
    } else {
        runtime_error(vm, "Only structs and enums can be the type of a pattern");
        return false;
    }
    return true;
}

/*
 * OP_FOR_NEXT over what isn't a list or map: a channel, see tasks_next(). Returns false
 * if the loop of the VM has to return `stop`.
 */
KEEP_APART static bool next_of_channel(VM* vm, CallFrame* frame, Value collection, int offset, Result* stop) {
    if (!IS_CHANNEL(collection)) {
        runtime_error(vm, "Can only loop over lists and maps");
        *stop = RESULT_RUNTIME_ERROR;
        return false;
    }
    Value value;
    switch (tasks_next(vm, AS_CHANNEL(collection), &value)) {
    case NEXT_VALUE:
        *stop = RESULT_RUNTIME_ERROR;
        return vm_push(vm, value);
    case NEXT_END:
        frame->ip += offset;
        return true;
    case NEXT_WAITS:
        break;
    }
    frame->ip -= 3; /* OP_FOR_NEXT runs again, and then finds the value, see tasks_next() */
    *stop = vm->switching ? RESULT_OK : RESULT_RUNTIME_ERROR;
    return false;
}

/*
 * Finishes [struct, new value]. If fields are missing, this calls the closure that
 * sets the defaults and returns the value. Otherwise it leaves the value itself.
 */
static bool finish_new(VM* vm) {
    Value              value    = vm_peek(vm, 0);
    const ObjInstance* instance = AS_INSTANCE(value);
    const ObjStruct*   type     = instance->type;
    bool               complete = true;
    for (int i = 0; i < instance->field_count; i++) {
        if (!IS_UNSET(instance->fields[i])) continue;
        if (!type->fields[i].has_default)
            return member_error(vm, "This %s needs a value for %s", type->name, type->fields[i].name);
        complete = false;
    }
    if (complete) {
        vm_pop(vm);
        vm->stack_top[-1] = value;
        return true;
    }
    vm->stack_top[-2] = OBJ_VAL(type->defaults);
    return call_value(vm, vm->stack_top[-2], 1);
}

#define READ_BYTE()     (*frame->ip++)
#define READ_SHORT()    (frame->ip += 2, (u16)((frame->ip[-2] << 8) | frame->ip[-1]))
/* Only for the first operand, which OP_WIDE makes larger. */
#define READ_OPERAND()  (high | READ_BYTE())
#define READ_CONSTANT() CONSTANT(READ_OPERAND())
#define READ_STRING()   AS_STRING(READ_CONSTANT())
#define CONSTANT(index) (frame->closure->function->bytecode.constants.values[index])
#define FAR_OFFSET()    ((int)AS_NUMBER(CONSTANT(READ_SHORT())))

#define PUSH(value)                                         \
    do {                                                    \
        if (!vm_push(vm, value)) return RESULT_RUNTIME_ERROR; \
    } while (false)

#define BINARY_OP(value_macro, op)                                          \
    do {                                                                    \
        if (!IS_NUMBER(vm_peek(vm, 0)) || !IS_NUMBER(vm_peek(vm, 1))) {     \
            runtime_error(vm, "Operands must be numbers");                  \
            return RESULT_RUNTIME_ERROR;                                    \
        }                                                                   \
        double b = AS_NUMBER(vm_pop(vm));                                   \
        double a = AS_NUMBER(vm_peek(vm, 0));                               \
        vm->stack_top[-1] = value_macro(a op b);                            \
    } while (false)

#define COMPARE_OP(op)                                                      \
    do {                                                                    \
        if (IS_NUMBER(vm_peek(vm, 0)) && IS_NUMBER(vm_peek(vm, 1))) {       \
            BINARY_OP(BOOL_VAL, op);                                        \
        } else {                                                            \
            if (!are_strings(vm)) return RESULT_RUNTIME_ERROR;              \
            int order         = string_order(vm);                           \
            vm->stack_top[-1] = BOOL_VAL(order op 0);                       \
        }                                                                   \
    } while (false)

/*
 * With tasks, every jump back in a loop and every call counts down `turn`. At 0,
 * tasks_turn_over() says whether another task gets the turn. A program without tasks
 * runs a copy of the loop that has none of this, see vm_run().
 */
#define TAKE_TURN()                                                     \
    do {                                                                \
        if (takes_turns && --turn == 0) {                               \
            turn = TURN_LENGTH;                                         \
            if (tasks_turn_over(vm)) return RESULT_OK;                  \
        }                                                               \
    } while (false)

static COPY_INTO_CALLER Result run(VM* vm, const bool takes_turns) {
    CallFrame* frame = &vm->frames[vm->frame_count - 1];
    int        turn  = TURN_LENGTH;
#ifdef TRACE_VM_EXECUTION
    printf("==== Tracing execution ====\n");
#endif
    while (true) {
#ifdef TRACE_VM_EXECUTION
        printf("Stack: [");
        for (Value* slot = vm->stack; slot < vm->stack_top; slot++) {
            printf(" "); value_print(stdout, *slot); printf(" ");
        }
        printf("]\n");
        ByteCode* bytecode = &frame->closure->function->bytecode;
        debug_disassemble_instruction(bytecode, (int)(frame->ip - bytecode->code));
#endif
        int high   = 0;
        int offset = 0;
        u8  instruction;
    next:
        instruction = READ_BYTE();
        switch ((OpCode)instruction) {
        case OP_WIDE: high = READ_BYTE() << 8; goto next;

        case OP_CALL: {
            int arg_count = READ_BYTE();
            if (!call_value(vm, vm_peek(vm, arg_count), arg_count)) return RESULT_RUNTIME_ERROR;
            frame = &vm->frames[vm->frame_count - 1];
            TAKE_TURN();
            break;
        }

        case OP_IN_RANGE: {
            bool  inclusive = READ_BYTE();
            Value high      = vm_pop(vm);
            Value low       = vm_pop(vm);
            PUSH(BOOL_VAL(in_range(vm_peek(vm, 0), low, high, inclusive)));
            break;
        }

        case OP_IS_VARIANT: {
            ObjString* name = READ_STRING();
            bool       fits;
            if (!is_variant(vm, vm_peek(vm, 1), vm_peek(vm, 0), name, READ_BYTE(), &fits)) return RESULT_RUNTIME_ERROR;
            vm->stack_top[-1] = BOOL_VAL(fits);
            break;
        }

        case OP_VARIANT_VALUE: {
            const ObjVariant* variant = AS_VARIANT(vm_peek(vm, READ_OPERAND()));
            PUSH(variant->values[READ_BYTE()]);
            break;
        }

        case OP_IS_SIMPLE: {
            SimpleType type = (SimpleType)READ_BYTE();
            PUSH(BOOL_VAL(is_simple(vm_peek(vm, 0), type)));
            break;
        }

        case OP_IS_OF_TYPE: {
            bool fits;
            if (!is_of_type(vm, vm_peek(vm, 1), vm_peek(vm, 0), &fits)) return RESULT_RUNTIME_ERROR;
            vm->stack_top[-1] = BOOL_VAL(fits);
            break;
        }

        case OP_NO_MATCH:
            no_match_error(vm, vm_peek(vm, 0));
            return RESULT_RUNTIME_ERROR;

        case OP_NEEDS: {
            ObjString* condition = READ_STRING();
            if (is_falsey(vm_pop(vm))) {
                needs_error(vm, condition->chars);
                return RESULT_RUNTIME_ERROR;
            }
            break;
        }

        case OP_RETURN: {
            Value result = vm_pop(vm);
            /* The script ends with only itself on the stack, or the compiler miscounted. */
            assert(vm->frame_count > 1 || vm->stack_top == frame->slots + 1);
            close_upvalues(vm, frame->slots);
            /* Drop the function, its arguments and its locals. */
            vm->stack_top = frame->slots;
            vm->frame_count--;
            if (vm->frame_count == 0) {
                vm->returned = result; /* for a task, see tasks.c */
                return RESULT_OK;
            }
            frame = &vm->frames[vm->frame_count - 1];
            PUSH(result);
            break;
        }

        case OP_CONSTANT: PUSH(READ_CONSTANT()); break;

        case OP_NEGATE:
            if (!IS_NUMBER(vm_peek(vm, 0))) {
                runtime_error(vm, "Operand must be a number");
                return RESULT_RUNTIME_ERROR;
            }
            PUSH(NUMBER_VAL(-AS_NUMBER(vm_pop(vm))));
            break;

        case OP_ADD:
            if (IS_NUMBER(vm_peek(vm, 0)) && IS_NUMBER(vm_peek(vm, 1))) {
                BINARY_OP(NUMBER_VAL, +);
            } else if (IS_STRING(vm_peek(vm, 0)) && IS_STRING(vm_peek(vm, 1))) {
                concatenate(vm);
            } else {
                runtime_error(vm, "Operands must be two numbers or two strings");
                return RESULT_RUNTIME_ERROR;
            }
            break;

        case OP_SUBTRACT: BINARY_OP(NUMBER_VAL, -); break;
        case OP_MULTIPLY: BINARY_OP(NUMBER_VAL, *); break;
        case OP_DIVIDE:   BINARY_OP(NUMBER_VAL, /); break;
        case OP_REMAINDER: {
            if (!IS_NUMBER(vm_peek(vm, 0)) || !IS_NUMBER(vm_peek(vm, 1))) {
                runtime_error(vm, "Operands must be numbers");
                return RESULT_RUNTIME_ERROR;
            }
            double b          = AS_NUMBER(vm_pop(vm));
            vm->stack_top[-1] = NUMBER_VAL(fmod(AS_NUMBER(vm_peek(vm, 0)), b));
            break;
        }

        case OP_NIL:   PUSH(NIL_VAL);          break;
        case OP_TRUE:  PUSH(BOOL_VAL(true));   break;
        case OP_FALSE: PUSH(BOOL_VAL(false));  break;

        case OP_NOT: PUSH(BOOL_VAL(is_falsey(vm_pop(vm)))); break;

        case OP_EQUAL: {
            Value b = vm_pop(vm), a = vm_pop(vm);
            PUSH(BOOL_VAL(contents_equal(&vm->heap, a, b)));
            break;
        }

        case OP_GREATER: COMPARE_OP(>); break;
        case OP_LESS:    COMPARE_OP(<); break;

        case OP_POP: vm_pop(vm); break;
        case OP_DUP: PUSH(vm_peek(vm, 0)); break;

        case OP_SLIDE: {
            int   count   = READ_OPERAND();
            Value result  = vm_pop(vm);
            vm->stack_top -= count;
            PUSH(result);
            break;
        }

        case OP_DEFINE_GLOBAL: {
            ObjGlobal* global  = AS_GLOBAL(READ_CONSTANT());
            global->value      = vm_pop(vm);
            global->is_defined = true;
            break;
        }

        case OP_GET_GLOBAL: {
            const ObjGlobal* global = AS_GLOBAL(READ_CONSTANT());
            if (!global->is_defined) return undefined_variable(vm, global);
            PUSH(global->value);
            break;
        }

        case OP_SET_GLOBAL: {
            ObjGlobal* global = AS_GLOBAL(READ_CONSTANT());
            if (!global->is_defined) return undefined_variable(vm, global);
            global->value = vm_peek(vm, 0);
            break;
        }

        case OP_GET_LOCAL: { int slot = READ_OPERAND(); PUSH(frame->slots[slot]); break; }
        case OP_SET_LOCAL: { int slot = READ_OPERAND(); frame->slots[slot] = vm_peek(vm, 0); break; }

        case OP_GET_UPVALUE: PUSH(*frame->closure->upvalues[READ_OPERAND()]->location); break;
        case OP_SET_UPVALUE: *frame->closure->upvalues[READ_OPERAND()]->location = vm_peek(vm, 0); break;
        case OP_CLOSE_UPVALUES: close_upvalues(vm, frame->slots + READ_OPERAND()); break;

        case OP_CLOSURE: {
            ObjClosure* closure = new_closure(&vm->heap, AS_FUNCTION(READ_CONSTANT()));
            /* First, because a local function can capture the variable this becomes. */
            PUSH(OBJ_VAL(closure));
            for (int i = 0; i < closure->upvalue_count; i++) {
                int  source   = READ_SHORT();
                bool is_local = source >> 8 & 1;
                int  index    = source >> 9 << 8 | (source & 0xff);
                closure->upvalues[i] = is_local ? capture_upvalue(vm, frame->slots + index)
                                                : frame->closure->upvalues[index];
            }
            break;
        }

        case OP_LIST: PUSH(OBJ_VAL(new_list(&vm->heap))); break;
        case OP_MAP:  PUSH(OBJ_VAL(new_map(&vm->heap)));  break;

        case OP_LIST_ADD:
            value_array_write(&vm->heap, &AS_LIST(vm_peek(vm, 1))->items, vm_peek(vm, 0));
            vm_pop(vm);
            break;

        case OP_MAP_ADD:
            if (!set_element(vm, vm_peek(vm, 2), vm_peek(vm, 1), vm_peek(vm, 0))) return RESULT_RUNTIME_ERROR;
            vm->stack_top -= 2;
            break;

        case OP_GET_INDEX: {
            const Value* element = find_element(vm, vm_peek(vm, 1), vm_peek(vm, 0));
            if (element == NULL) return RESULT_RUNTIME_ERROR;
            vm->stack_top -= 2;
            PUSH(*element);
            break;
        }

        case OP_SET_INDEX: {
            Value value = vm_peek(vm, 0);
            if (!set_element(vm, vm_peek(vm, 2), vm_peek(vm, 1), value)) return RESULT_RUNTIME_ERROR;
            vm->stack_top -= 3;
            PUSH(value);
            break;
        }

        case OP_FOR_NEXT_FAR: offset = FAR_OFFSET(); goto for_next;
        case OP_FOR_NEXT:     offset = READ_SHORT();
        for_next: {
            Value collection = vm_peek(vm, 1);
            int   position   = (int)AS_NUMBER(vm_peek(vm, 0));
            if (!IS_LIST(collection) && !IS_MAP(collection)) {
                Result stop;
                if (!next_of_channel(vm, frame, collection, offset, &stop)) return stop;
                break;
            }
            /* Read again for each pass, because the body can add elements. */
            int count = IS_LIST(collection) ? AS_LIST(collection)->items.count : AS_MAP(collection)->map.count;
            if (position == count) {
                frame->ip += offset;
                break;
            }
            vm->stack_top[-1] = NUMBER_VAL(position + 1);
            PUSH(IS_LIST(collection) ? AS_LIST(collection)->items.values[position]
                                     : AS_MAP(collection)->map.entries[position].key);
            break;
        }

        case OP_STRUCT: {
            ObjStruct* type   = new_struct(&vm->heap, READ_STRING(), AS_CLOSURE(vm_peek(vm, 0)));
            vm->stack_top[-1] = OBJ_VAL(type);
            break;
        }

        case OP_FIELD: {
            ObjString* name = READ_STRING();
            struct_add_field(&vm->heap, AS_STRUCT(vm_peek(vm, 0)), name, READ_BYTE());
            break;
        }

        case OP_METHOD:
            if (!add_method(vm, vm_peek(vm, 1), READ_STRING(), vm_peek(vm, 0))) return RESULT_RUNTIME_ERROR;
            vm->stack_top -= 2;
            break;

        case OP_METHOD_AT: {
            ObjString* name = READ_STRING();
            if (!add_method(vm, vm_peek(vm, 1), name, vm_peek(vm, 0))) return RESULT_RUNTIME_ERROR;
            ValueArray* methods  = methods_of(vm_peek(vm, 1));
            int         position = READ_BYTE();
            while (methods->count <= position) value_array_write(&vm->heap, methods, UNSET_VAL);
            methods->values[position] = vm_peek(vm, 0);
            vm->stack_top -= 2;
            break;
        }

        case OP_ENUM: PUSH(OBJ_VAL(new_enum(&vm->heap, READ_STRING()))); break;

        case OP_VARIANT: {
            ObjString* name = READ_STRING();
            enum_add_variant(&vm->heap, AS_ENUM(vm_peek(vm, 0)), name, READ_BYTE());
            break;
        }

        case OP_NEW:
            if (!IS_STRUCT(vm_peek(vm, 0))) {
                runtime_error(vm, "Only a struct can be created with { }");
                return RESULT_RUNTIME_ERROR;
            }
            PUSH(OBJ_VAL(new_instance(&vm->heap, AS_STRUCT(vm_peek(vm, 0)))));
            break;

        case OP_INIT_FIELD:
            if (!init_field(vm, AS_INSTANCE(vm_peek(vm, 1)), READ_STRING(), vm_peek(vm, 0)))
                return RESULT_RUNTIME_ERROR;
            vm_pop(vm);
            break;

        case OP_DEFAULT: {
            int position = READ_BYTE();
            offset       = READ_SHORT();
            if (!IS_UNSET(AS_INSTANCE(vm_peek(vm, 0))->fields[position])) frame->ip += offset;
            break;
        }

        case OP_NEW_DONE:
            if (!finish_new(vm)) return RESULT_RUNTIME_ERROR;
            frame = &vm->frames[vm->frame_count - 1];
            break;

        case OP_GET_FIELD: {
            Value field;
            if (!get_member(vm, vm_peek(vm, 0), READ_STRING(), &field)) return RESULT_RUNTIME_ERROR;
            vm->stack_top[-1] = field;
            break;
        }

        case OP_SET_FIELD: {
            ObjString* name = READ_STRING();
            if (!IS_INSTANCE(vm_peek(vm, 1))) {
                runtime_error(vm, "Only the fields of a struct's values can be changed");
                return RESULT_RUNTIME_ERROR;
            }
            Value* field = find_field(vm, AS_INSTANCE(vm_peek(vm, 1)), name);
            if (field == NULL) return RESULT_RUNTIME_ERROR;
            Value value       = vm_pop(vm);
            *field            = value;
            vm->stack_top[-1] = value;
            break;
        }

        case OP_INVOKE: {
            ObjString* name = READ_STRING();
            if (!invoke(vm, name, READ_BYTE())) return RESULT_RUNTIME_ERROR;
            frame = &vm->frames[vm->frame_count - 1];
            break;
        }

        case OP_INIT_FIELD_AT: {
            Value* field = field_at(vm, vm_peek(vm, 1), READ_BYTE());
            if (field == NULL) return RESULT_RUNTIME_ERROR;
            *field = vm_pop(vm);
            break;
        }

        case OP_GET_FIELD_AT: {
            const Value* field = field_at(vm, vm_peek(vm, 0), READ_BYTE());
            if (field == NULL) return RESULT_RUNTIME_ERROR;
            vm->stack_top[-1] = *field;
            break;
        }

        case OP_SET_FIELD_AT: {
            Value* field = field_at(vm, vm_peek(vm, 1), READ_BYTE());
            if (field == NULL) return RESULT_RUNTIME_ERROR;
            Value value       = vm_pop(vm);
            *field            = value;
            vm->stack_top[-1] = value;
            break;
        }

        case OP_CALL_FIELD_AT: {
            int          position  = READ_BYTE();
            int          arg_count = READ_BYTE();
            Value*       callee    = vm->stack_top - arg_count - 1;
            const Value* field     = field_at(vm, *callee, position);
            if (field == NULL) return RESULT_RUNTIME_ERROR;
            *callee = *field;
            if (!call_value(vm, *callee, arg_count)) return RESULT_RUNTIME_ERROR;
            frame = &vm->frames[vm->frame_count - 1];
            break;
        }

        case OP_INVOKE_AT: {
            ObjString* name     = READ_STRING();
            int        position = READ_BYTE();
            if (!invoke_at(vm, name, position, READ_BYTE())) return RESULT_RUNTIME_ERROR;
            frame = &vm->frames[vm->frame_count - 1];
            break;
        }

        case OP_CHECK_FIELD: {
            ObjString* name     = READ_STRING();
            int        position = READ_BYTE();
            Value      value    = vm_peek(vm, READ_BYTE());
            check_field(value, name, position, READ_BYTE());
            break;
        }

        case OP_JMP_IF_FALSE:
            offset = READ_SHORT();
            if (is_falsey(vm_peek(vm, 0))) frame->ip += offset;
            break;
        case OP_JMP:  offset = READ_SHORT(); frame->ip += offset; break;
        case OP_LOOP: offset = READ_SHORT(); frame->ip -= offset; TAKE_TURN(); break;

        case OP_JMP_IF_FALSE_FAR:
            offset = FAR_OFFSET();
            if (is_falsey(vm_peek(vm, 0))) frame->ip += offset;
            break;
        case OP_JMP_FAR:  offset = FAR_OFFSET(); frame->ip += offset; break;
        case OP_LOOP_FAR: offset = FAR_OFFSET(); frame->ip -= offset; TAKE_TURN(); break;
        }
    }
}

#undef PUSH
#undef READ_BYTE
#undef READ_SHORT
#undef READ_OPERAND
#undef READ_CONSTANT
#undef READ_STRING
#undef CONSTANT
#undef FAR_OFFSET
#undef BINARY_OP
#undef TAKE_TURN

/*
 * A program starts without tasks, in the copy of the loop in run_script(). The first call
 * of std.tasks that starts them stops that, and the program goes on in this one, see
 * tasks_go_on().
 */
KEEP_APART Result vm_run(VM* vm) { return run(vm, true); }

static bool native_print(VM* vm, const Value* args, Value* result) {
    (void)vm;
    value_print(stdout, args[0]);
    printf("\n");
    *result = NIL_VAL;
    return true;
}

static bool native_push(VM* vm, const Value* args, Value* result) {
    if (!IS_LIST(args[0])) {
        runtime_error(vm, "push needs a list to add to");
        return false;
    }
    value_array_write(&vm->heap, &AS_LIST(args[0])->items, args[1]);
    *result = NIL_VAL;
    return true;
}

static int count_characters(const ObjString* string) {
    int count = 0;
    /* In UTF-8, every byte of a character but the first looks like 10xxxxxx. */
    for (int i = 0; i < string->length; i++) count += ((u8)string->chars[i] & 0xC0) != 0x80;
    return count;
}

static bool native_len(VM* vm, const Value* args, Value* result) {
    if      (IS_LIST(args[0]))   *result = NUMBER_VAL(AS_LIST(args[0])->items.count);
    else if (IS_MAP(args[0]))    *result = NUMBER_VAL(AS_MAP(args[0])->map.count);
    else if (IS_STRING(args[0])) *result = NUMBER_VAL(count_characters(AS_STRING(args[0])));
    else {
        runtime_error(vm, "len needs a list, a map or a string");
        return false;
    }
    return true;
}

static bool native_has(VM* vm, const Value* args, Value* result) {
    if (!IS_MAP(args[0])) {
        runtime_error(vm, "has needs a map to look in");
        return false;
    }
    if (!check_key(vm, args[1])) return false;
    *result = BOOL_VAL(map_find(&AS_MAP(args[0])->map, args[1]) != NULL);
    return true;
}

static void define_native(VM* vm, const char* name, int arity, NativeFn function) {
    ObjGlobal* global  = globals_find(&vm->session.globals, name, (int)strlen(name));
    global->value      = OBJ_VAL(new_native(&vm->heap, global->name, arity, function));
    global->is_defined = true;
}

static void mark_vm_roots(Heap* heap, void* owner) {
    const VM* vm = owner;
    /* This includes every function that is running, in slot 0 of its frame. */
    for (const Value* slot = vm->stack; slot < vm->stack_top; slot++) heap_mark_value(heap, *slot);
    for (ObjUpvalue* upvalue = vm->open_upvalues; upvalue != NULL; upvalue = upvalue->next_open)
        heap_mark_object(heap, (Obj*)upvalue);
    heap_mark_value(heap, vm->returned);
    if (vm->tasks != NULL) tasks_mark(heap, vm->tasks);
}

void vm_init(VM* vm, bool is_repl) {
    vm_reset_stack(vm);
    vm->tasks     = NULL;
    vm->switching = false;
    vm->returned  = NIL_VAL;
    heap_init(&vm->heap);
    vm->roots = (RootSource){.mark = mark_vm_roots, .owner = vm};
    heap_add_roots(&vm->heap, &vm->roots);
    session_init(&vm->session, &vm->heap, is_repl);
    define_native(vm, "print", 1, native_print);
    define_native(vm, "push",  2, native_push);
    define_native(vm, "len",   1, native_len);
    define_native(vm, "has",   2, native_has);
    globals_accept_built_in(&vm->session.globals);
}

void vm_free(VM* vm) {
    tasks_free(vm);
    session_free(&vm->session);
    heap_free(&vm->heap);
}

Result run_script(VM* vm, ObjFunction* script) {
    vm_push(vm, OBJ_VAL(script)); /* so that it stays while the closure is created */
    Value closure = OBJ_VAL(new_closure(&vm->heap, script));
    vm_pop(vm);
    vm_push(vm, closure);
    call_value(vm, closure, 0);
    Result result = vm->tasks == NULL ? run(vm, false) : vm_run(vm);
    if (vm->tasks != NULL) result = tasks_run_main(vm, result);
    vm_clear_stack(vm);
    return result;
}

void vm_clear_stack(VM* vm) {
    /* After an error, a global can hold a closure whose variables are still on the stack. */
    close_upvalues(vm, vm->stack);
    vm_reset_stack(vm); /* an error leaves values there */
}

Result interpret(VM* vm, const char* source) {
    Session* session = &vm->session;
    if (session_compile(session, source) == NULL) return RESULT_COMPILE_ERROR;

    Result result = RESULT_OK;
    int    i      = 0;
    while (i < session->script_count && result == RESULT_OK) result = run_script(vm, session->scripts[i++]);
    /* Nothing of the program itself has run if it was a module that had the error. */
    if (i < session->script_count) session_undo(session);
    session->script_count = 0;
    return result;
}
