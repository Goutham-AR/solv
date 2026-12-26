#include "vm.h"
#include "compiler.h"
#include "debug.h"
#include "object.h"
#include "memory.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stdarg.h>

static void vm_reset_stack(VM* vm) {
    vm->stack_top     = vm->stack;
    vm->frame_count   = 0;
    vm->open_upvalues = NULL;
}

/* Deep recursion would print a line per call, so only the ends of the trace are shown. */
#define TRACE_EDGE 5

static void print_stack_trace(const VM* vm) {
    int skipped = vm->frame_count - 2 * TRACE_EDGE;
    for (int i = vm->frame_count - 1; i >= 0; i--) {
        if (skipped > 0 && i == vm->frame_count - 1 - TRACE_EDGE) {
            fprintf(stderr, "... %d more calls\n", skipped);
            i -= skipped;
        }
        const CallFrame*   frame       = &vm->frames[i];
        const ObjFunction* function    = frame->closure->function;
        size_t             instruction = (size_t)(frame->ip - function->bytecode.code - 1);
        fprintf(stderr, "[line %d] in ", function->bytecode.lines[instruction]);
        if (i == 0)                      fprintf(stderr, "script\n");
        else if (function->name == NULL) fprintf(stderr, "anonymous function\n");
        else                             fprintf(stderr, "%s()\n", function->name->chars);
    }
}

static void runtime_error(VM* vm, const char* format, ...) {
    va_list args;
    va_start(args, format);
    vfprintf(stderr, format, args);
    va_end(args);
    fprintf(stderr, "\n");
    print_stack_trace(vm);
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
static Value vm_peek(const VM* vm, int distance) { return vm->stack_top[-1 - distance]; }

static bool is_falsey(Value value) {
    return IS_NIL(value) || (IS_BOOL(value) && !AS_BOOL(value));
}

static void concatenate(VM* vm) {
    ObjString* b      = AS_STRING(vm_pop(vm));
    ObjString* a      = AS_STRING(vm_pop(vm));
    int        length = a->length + b->length;
    char*      chars  = ALLOCATE(&vm->heap, char, length + 1);
    memcpy(chars,             a->chars, (size_t)a->length);
    memcpy(chars + a->length, b->chars, (size_t)b->length);
    chars[length] = '\0';
    vm_push(vm, OBJ_VAL(take_string(&vm->heap, chars, length))); /* fits: two were popped */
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
        if (!native->function(vm, vm->stack_top - arg_count, &result)) return false;
        vm->stack_top -= arg_count + 1;
        return vm_push(vm, result);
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
    fprintf(stderr, "nothing in this match fits ");
    value_print_quoted(stderr, value); /* a likely reason is "9" instead of 9 */
    fprintf(stderr, "\n");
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
            fprintf(stderr, "This map has no key ");
            value_print_quoted(stderr, index);
            fprintf(stderr, "\n");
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
        runtime_error(vm, "There is no position %.15g in a list of length %d", position, items->count);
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

#define READ_BYTE()     (*frame->ip++)
#define READ_SHORT()    (frame->ip += 2, (u16)((frame->ip[-2] << 8) | frame->ip[-1]))
#define READ_CONSTANT() (frame->closure->function->bytecode.constants.values[READ_BYTE()])
#define READ_STRING()   AS_STRING(READ_CONSTANT())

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
        double a = AS_NUMBER(vm_pop(vm));                                   \
        PUSH(value_macro(a op b));                                          \
    } while (false)

static Result vm_run(VM* vm) {
    CallFrame* frame = &vm->frames[vm->frame_count - 1];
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
        u8 instruction = READ_BYTE();
        switch ((OpCode)instruction) {
        case OP_CALL: {
            int arg_count = READ_BYTE();
            if (!call_value(vm, vm_peek(vm, arg_count), arg_count)) return RESULT_RUNTIME_ERROR;
            frame = &vm->frames[vm->frame_count - 1];
            break;
        }

        case OP_IN_RANGE: {
            bool  inclusive = READ_BYTE();
            Value high      = vm_pop(vm);
            Value low       = vm_pop(vm);
            PUSH(BOOL_VAL(in_range(vm_peek(vm, 0), low, high, inclusive)));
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
            if (vm->frame_count == 0) return RESULT_OK;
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
            if      (IS_STRING(vm_peek(vm, 0)) && IS_STRING(vm_peek(vm, 1))) { concatenate(vm); }
            else if (IS_NUMBER(vm_peek(vm, 0)) && IS_NUMBER(vm_peek(vm, 1))) {
                double b = AS_NUMBER(vm_pop(vm));
                double a = AS_NUMBER(vm_pop(vm));
                PUSH(NUMBER_VAL(a + b));
            } else {
                runtime_error(vm, "Operands must be two numbers or two strings");
                return RESULT_RUNTIME_ERROR;
            }
            break;

        case OP_SUBTRACT: BINARY_OP(NUMBER_VAL, -); break;
        case OP_MULTIPLY: BINARY_OP(NUMBER_VAL, *); break;
        case OP_DIVIDE:   BINARY_OP(NUMBER_VAL, /); break;

        case OP_NIL:   PUSH(NIL_VAL);          break;
        case OP_TRUE:  PUSH(BOOL_VAL(true));   break;
        case OP_FALSE: PUSH(BOOL_VAL(false));  break;

        case OP_NOT: PUSH(BOOL_VAL(is_falsey(vm_pop(vm)))); break;

        case OP_EQUAL: {
            Value b = vm_pop(vm), a = vm_pop(vm);
            PUSH(BOOL_VAL(values_equal(a, b)));
            break;
        }

        case OP_GREATER: BINARY_OP(BOOL_VAL, >); break;
        case OP_LESS:    BINARY_OP(BOOL_VAL, <); break;

        case OP_POP: vm_pop(vm); break;
        case OP_DUP: PUSH(vm_peek(vm, 0)); break;

        case OP_SLIDE: {
            u8    count   = READ_BYTE();
            Value result  = vm_pop(vm);
            vm->stack_top -= count;
            PUSH(result);
            break;
        }

        case OP_DEFINE_GLOBAL: {
            ObjString* name = READ_STRING();
            table_set(&vm->heap, &vm->globals, name, vm_peek(vm, 0));
            vm_pop(vm);
            break;
        }

        case OP_GET_GLOBAL: {
            ObjString* name = READ_STRING();
            Value      val;
            if (!table_get(&vm->globals, name, &val)) {
                runtime_error(vm, "Undefined variable '%s'.", name->chars);
                return RESULT_RUNTIME_ERROR;
            }
            PUSH(val);
            break;
        }

        case OP_SET_GLOBAL: {
            ObjString* name = READ_STRING();
            if (table_set(&vm->heap, &vm->globals, name, vm_peek(vm, 0))) {
                /* table_set returned true → new key → variable was not declared */
                table_delete(&vm->globals, name);
                runtime_error(vm, "Undefined variable '%s'.", name->chars);
                return RESULT_RUNTIME_ERROR;
            }
            break;
        }

        case OP_GET_LOCAL: { u8 slot = READ_BYTE(); PUSH(frame->slots[slot]); break; }
        case OP_SET_LOCAL: { u8 slot = READ_BYTE(); frame->slots[slot] = vm_peek(vm, 0); break; }

        case OP_GET_UPVALUE: PUSH(*frame->closure->upvalues[READ_BYTE()]->location); break;
        case OP_SET_UPVALUE: *frame->closure->upvalues[READ_BYTE()]->location = vm_peek(vm, 0); break;
        case OP_CLOSE_UPVALUES: close_upvalues(vm, frame->slots + READ_BYTE()); break;

        case OP_CLOSURE: {
            ObjClosure* closure = new_closure(&vm->heap, AS_FUNCTION(READ_CONSTANT()));
            /* First, because a local function can capture the variable this becomes. */
            PUSH(OBJ_VAL(closure));
            for (int i = 0; i < closure->upvalue_count; i++) {
                bool is_local = READ_BYTE();
                u8   index    = READ_BYTE();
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

        case OP_FOR_NEXT: {
            u16   offset     = READ_SHORT();
            Value collection = vm_peek(vm, 1);
            int   position   = (int)AS_NUMBER(vm_peek(vm, 0));
            if (!IS_LIST(collection) && !IS_MAP(collection)) {
                runtime_error(vm, "Can only loop over lists and maps");
                return RESULT_RUNTIME_ERROR;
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

        case OP_JMP_IF_FALSE: {
            u16 offset = READ_SHORT();
            if (is_falsey(vm_peek(vm, 0))) frame->ip += offset;
            break;
        }
        case OP_JMP: { u16 offset = READ_SHORT(); frame->ip += offset; break; }
        case OP_LOOP:{ u16 offset = READ_SHORT(); frame->ip -= offset; break; }
        }
    }
}

#undef PUSH
#undef READ_BYTE
#undef READ_SHORT
#undef READ_CONSTANT
#undef READ_STRING
#undef BINARY_OP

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
    ObjString* string = copy_string(&vm->heap, name, (int)strlen(name));
    /* First without a value, so that the string stays while the native is created */
    table_set(&vm->heap, &vm->globals, string, NIL_VAL);
    table_set(&vm->heap, &vm->globals, string, OBJ_VAL(new_native(&vm->heap, string, arity, function)));
}

static void mark_vm_roots(Heap* heap, void* owner) {
    const VM* vm = owner;
    /* This includes every function that is running, in slot 0 of its frame. */
    for (const Value* slot = vm->stack; slot < vm->stack_top; slot++) heap_mark_value(heap, *slot);
    for (ObjUpvalue* upvalue = vm->open_upvalues; upvalue != NULL; upvalue = upvalue->next_open)
        heap_mark_object(heap, (Obj*)upvalue);
    heap_mark_table(heap, &vm->globals);
}

void vm_init(VM* vm) {
    vm_reset_stack(vm);
    table_init(&vm->globals);
    heap_init(&vm->heap);
    vm->roots = (RootSource){.mark = mark_vm_roots, .owner = vm};
    heap_add_roots(&vm->heap, &vm->roots);
    define_native(vm, "print", 1, native_print);
    define_native(vm, "push",  2, native_push);
    define_native(vm, "len",   1, native_len);
    define_native(vm, "has",   2, native_has);
}

void vm_free(VM* vm) {
    table_free(&vm->heap, &vm->globals);
    heap_free(&vm->heap);
}

Result interpret(VM* vm, const char* source) {
    ObjFunction* script = compile(&vm->heap, source);
    if (script == NULL) return RESULT_COMPILE_ERROR;

    vm_push(vm, OBJ_VAL(script)); /* so that it stays while the closure is created */
    Value closure = OBJ_VAL(new_closure(&vm->heap, script));
    vm_pop(vm);
    vm_push(vm, closure);
    call_value(vm, closure, 0);
    Result result = vm_run(vm);

    /* After an error, a global can hold a closure whose variables are still on the stack. */
    close_upvalues(vm, vm->stack);
    vm_reset_stack(vm); /* an error leaves values there */
    return result;
}
