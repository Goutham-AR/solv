#include "vm.h"
#include "compiler.h"
#include "debug.h"
#include "object.h"
#include "memory.h"
#include <stdio.h>
#include <string.h>
#include <stdarg.h>

static void vm_reset_stack(VM* vm) {
    vm->stack_top   = vm->stack;
    vm->frame_count = 0;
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
        const ObjFunction* function    = frame->function;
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
    char*      chars  = ALLOCATE(char, length + 1);
    memcpy(chars,             a->chars, (size_t)a->length);
    memcpy(chars + a->length, b->chars, (size_t)b->length);
    chars[length] = '\0';
    vm_push(vm, OBJ_VAL(take_string(&vm->heap, chars, length))); /* fits: two were popped */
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
        Value result   = native->function(vm->stack_top - arg_count);
        vm->stack_top -= arg_count + 1;
        return vm_push(vm, result);
    }
    if (!IS_FUNCTION(callee)) {
        runtime_error(vm, "Can only call functions");
        return false;
    }
    ObjFunction* function = AS_FUNCTION(callee);
    if (!check_arity(vm, function->arity, arg_count)) return false;
    if (vm->frame_count == FRAMES_MAX) {
        runtime_error(vm, "Stack overflow");
        return false;
    }
    CallFrame* frame = &vm->frames[vm->frame_count++];
    frame->function  = function;
    frame->ip        = function->bytecode.code;
    frame->slots     = vm->stack_top - arg_count - 1;
    return true;
}

static void no_match_error(VM* vm, Value value) {
    /* Quotes tell the string "9" from the number 9, a likely reason for no match. */
    const char* quote = IS_STRING(value) ? "\"" : "";
    fprintf(stderr, "nothing in this match fits %s", quote);
    value_print(stderr, value);
    fprintf(stderr, "%s\n", quote);
    print_stack_trace(vm);
}

static void needs_error(VM* vm, const char* condition) {
    const ObjString* name = vm->frames[vm->frame_count - 1].function->name;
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

#define READ_BYTE()     (*frame->ip++)
#define READ_SHORT()    (frame->ip += 2, (u16)((frame->ip[-2] << 8) | frame->ip[-1]))
#define READ_CONSTANT() (frame->function->bytecode.constants.values[READ_BYTE()])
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
        debug_disassemble_instruction(&frame->function->bytecode,
                                      (int)(frame->ip - frame->function->bytecode.code));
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
            table_set(&vm->globals, name, vm_peek(vm, 0));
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
            if (table_set(&vm->globals, name, vm_peek(vm, 0))) {
                /* table_set returned true → new key → variable was not declared */
                table_delete(&vm->globals, name);
                runtime_error(vm, "Undefined variable '%s'.", name->chars);
                return RESULT_RUNTIME_ERROR;
            }
            break;
        }

        case OP_GET_LOCAL: { u8 slot = READ_BYTE(); PUSH(frame->slots[slot]); break; }
        case OP_SET_LOCAL: { u8 slot = READ_BYTE(); frame->slots[slot] = vm_peek(vm, 0); break; }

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

static Value native_print(const Value* args) {
    value_print(stdout, args[0]);
    printf("\n");
    return NIL_VAL;
}

static void define_native(VM* vm, const char* name, int arity, NativeFn function) {
    ObjString* string = copy_string(&vm->heap, name, (int)strlen(name));
    table_set(&vm->globals, string, OBJ_VAL(new_native(&vm->heap, string, arity, function)));
}

void vm_init(VM* vm) {
    vm_reset_stack(vm);
    table_init(&vm->globals);
    heap_init(&vm->heap);
    define_native(vm, "print", 1, native_print);
}

void vm_free(VM* vm) {
    table_free(&vm->globals);
    heap_free(&vm->heap);
}

Result interpret(VM* vm, const char* source) {
    ObjFunction* script = compile(&vm->heap, source);
    if (script == NULL) return RESULT_COMPILE_ERROR;

    vm_reset_stack(vm);
    vm_push(vm, OBJ_VAL(script));
    call_value(vm, OBJ_VAL(script), 0);
    Result result = vm_run(vm);

    /*
     * No code can hold on to the script itself, so free its bytecode now. The
     * functions it defined are separate objects and live as long as the heap.
     */
    bytecode_free(&script->bytecode);
    return result;
}
