#include "codegen.h"
#include "library.h"
#include "constants.h"
#include "escapes.h"
#include <string.h>
#ifdef DEBUG_PRINT_BYTECODE
#include "debug.h"
#endif

#define CONSTANTS_MAX (UINT16_MAX + 1)
#define LOCALS_MAX    (1 << 14) /* no more fit on the stack, see STACK_MAX */
#define UPVALUES_MAX  (1 << 14) /* OP_CLOSURE has room for twice as many */

typedef struct {
    Token name;
    int   depth;
    int   slot;        /* position in the function's part of the stack */
    bool  initialized; /* false while its own initializer is being compiled */
    bool  captured;    /* whether a function inside this one uses it */
} Local;

/* Where a closure finds a variable it captures, at the time it is created. */
typedef struct {
    bool is_local; /* a local of the function directly around it, or one that captured itself */
    int  index;    /* a stack slot or an upvalue index of that function */
} UpvalueSource;

/* A jump whose target isn't known yet. */
typedef struct {
    int offset;
    int height; /* of the stack when it jumps */
} Jump;

typedef struct {
    Jump* jumps;
    int   count;
    int   capacity;
} JumpList;

/* A loop whose block is being compiled. */
typedef struct Loop {
    struct Loop* outer;
    int          height;      /* of the stack where `break` and `continue` jump to */
    int          local_count; /* the locals from there on are those of one pass */
    int          start;       /* where the next pass starts, or -1 if that comes after the block */
    JumpList     breaks;
    JumpList     continues;   /* only if `start` is -1 */
} Loop;

/* State of one function being compiled. Nested functions link to the one around them. */
typedef struct Compiler {
    struct Compiler* enclosing;
    ObjFunction*     function;
    ConstantIndex    constants;
    Local*           locals;
    int              local_count;
    int              local_capacity;
    UpvalueSource*   upvalues; /* function->upvalue_count of them */
    int              upvalue_capacity;
    int              scope_depth;
    /*
     * How many values the function has on the stack at this point in the code.
     * A local can be declared in the middle of an expression, above values that
     * are still waiting, so its slot comes from here and not from local_count.
     */
    int              stack_height;
    Loop*            loop; /* the innermost one, or NULL */
} Compiler;

typedef struct {
    Heap*      heap;     /* owns the objects used as constants */
    Globals*   globals;
    Compiler*  compiler; /* innermost function being compiled */
    ErrorList* errors;
    Token      previous; /* the last token that the code so far comes from */
    bool       had_error;
    bool       panic_mode; /* no more errors are reported before the next statement */
} Generator;

/* For locals that a program can't use, because no identifier matches it. */
static const Token NO_NAME = {.type = TokenIdentifier, .start = "", .length = 0, .line = 0};

/* The code from here on comes from what follows `token`. */
static void at(Generator* g, Token token) { g->previous = token; }

/* The same for the first token of a node, which must not be used to report errors. */
static void at_start(Generator* g, const Node* node) { g->previous.line = node->line; }

/* Whether the parser or the generator found an error before this point in the same statement. */
static bool after_error(const Generator* g) { return g->panic_mode || g->previous.after_error; }

/* Reports an error at the last token. */
static void error(Generator* g, const char* msg) {
    if (after_error(g)) return;
    g->panic_mode = true;
    g->had_error  = true;
    error_list_add(g->heap, g->errors, g->previous, msg);
}

/* ── Functions ── */

static ByteCode* current_bytecode(Generator* g) { return &g->compiler->function->bytecode; }

static Local* new_local(Generator* g) {
    Compiler* compiler = g->compiler;
    if (compiler->local_count == compiler->local_capacity) {
        int old                  = compiler->local_capacity;
        compiler->local_capacity = GROW_CAPACITY(old);
        compiler->locals         = GROW_ARRAY(g->heap, Local, compiler->locals, old, compiler->local_capacity);
    }
    return &compiler->locals[compiler->local_count++];
}

/* Emitted code goes to a new function until end_function(). Its Compiler has to be freed after that. */
static ObjFunction* begin_function(Generator* g) {
    ObjFunction* function = new_function(g->heap);
    function->path        = g->globals->path;
    function->in_library  = g->globals->in_library;
    Compiler*    compiler = ALLOCATE(g->heap, Compiler, 1);
    *compiler             = (Compiler){.enclosing = g->compiler, .function = function, .stack_height = 1};
    g->compiler           = compiler;

    /* The VM keeps the called function in slot 0. */
    *new_local(g) = (Local){.name = NO_NAME, .initialized = true};
    return function;
}

static ObjFunction* end_function(Generator* g) {
    Compiler*    compiler = g->compiler;
    ObjFunction* function = compiler->function;
#ifdef DEBUG_PRINT_BYTECODE
    if (!g->had_error) debug_disassemble_function(function);
#endif
    g->compiler = compiler->enclosing;
    return function;
}

static void free_compiler(Generator* g, Compiler* compiler) {
    constant_index_free(g->heap, &compiler->constants);
    FREE_ARRAY(g->heap, Local, compiler->locals, compiler->local_capacity);
    FREE_ARRAY(g->heap, UpvalueSource, compiler->upvalues, compiler->upvalue_capacity);
    FREE_ARRAY(g->heap, Compiler, compiler, 1);
}

/* ── Emit helpers ── */

static void emit_byte(Generator* g, u8 byte) {
    bytecode_write_byte(g->heap, current_bytecode(g), byte, g->previous.line);
}

/*
 * How an instruction changes the number of values on the stack. OP_CALL,
 * OP_INVOKE, the ones like it and OP_SLIDE also drop as many values as an operand says.
 */
static int stack_effect(OpCode code) {
    switch (code) {
    case OP_CONSTANT: case OP_NIL: case OP_TRUE: case OP_FALSE:
    case OP_GET_GLOBAL: case OP_GET_LOCAL: case OP_GET_UPVALUE:
    case OP_CLOSURE: case OP_DUP: case OP_LIST: case OP_MAP:
    case OP_FOR_NEXT: /* unless it jumps */ case OP_NEW:
    case OP_ENUM: case OP_VARIANT_VALUE: case OP_IS_SIMPLE:
        return 1;
    case OP_ADD: case OP_SUBTRACT: case OP_MULTIPLY: case OP_DIVIDE: case OP_REMAINDER:
    case OP_EQUAL: case OP_GREATER: case OP_LESS:
    case OP_POP: case OP_DEFINE_GLOBAL: case OP_RETURN:
    case OP_IN_RANGE: case OP_NEEDS: case OP_LIST_ADD: case OP_GET_INDEX:
    case OP_INIT_FIELD: case OP_NEW_DONE: case OP_SET_FIELD:
    case OP_INIT_FIELD_AT: case OP_SET_FIELD_AT:
        return -1;
    case OP_MAP_ADD: case OP_SET_INDEX: case OP_METHOD: case OP_METHOD_AT:
        return -2;
    case OP_NEGATE: case OP_NOT: case OP_SET_GLOBAL: case OP_SET_LOCAL:
    case OP_SET_UPVALUE: case OP_CLOSE_UPVALUES:
    case OP_JMP_IF_FALSE: case OP_JMP: case OP_LOOP:
    case OP_CALL: case OP_SLIDE: case OP_NO_MATCH: case OP_INVOKE:
    case OP_STRUCT: case OP_FIELD: case OP_DEFAULT: case OP_GET_FIELD:
    case OP_VARIANT: case OP_IS_VARIANT: case OP_IS_OF_TYPE:
    case OP_GET_FIELD_AT: case OP_CALL_FIELD_AT: case OP_INVOKE_AT: case OP_CHECK_FIELD:
    case OP_WIDE: case OP_FOR_NEXT_FAR: case OP_JMP_IF_FALSE_FAR: case OP_JMP_FAR: case OP_LOOP_FAR:
        return 0;
    }
    return 0;
}

static void emit_opcode(Generator* g, OpCode code) {
    bytecode_write_opcode(g->heap, current_bytecode(g), code, g->previous.line);
    g->compiler->stack_height += stack_effect(code);
}
static void emit_opcodes(Generator* g, OpCode c1, OpCode c2) {
    emit_opcode(g, c1);
    emit_opcode(g, c2);
}
/* Every call produces a value: nil unless the code returns something else. */
static void emit_return(Generator* g) { emit_opcodes(g, OP_NIL, OP_RETURN); }

/* The operand can have two bytes. The first one goes into an OP_WIDE then. */
static void emit_opcode_and_operand(Generator* g, OpCode code, int operand) {
    assert(operand >= 0 && operand <= UINT16_MAX);
    if (operand > UINT8_MAX) {
        emit_opcode(g, OP_WIDE);
        emit_byte(g, (u8)(operand >> 8));
    }
    emit_opcode(g, code);
    emit_byte(g, (u8)(operand & 0xff));
    if (code == OP_CALL || code == OP_SLIDE) g->compiler->stack_height -= operand;
}

/*
 * Returns the index of `value` in the constant table, adding it if needed.
 * Equal constants share one place, and running out of places is a compile error.
 */
static int make_constant(Generator* g, Value value) {
    const ValueArray* constants = &current_bytecode(g)->constants;
    ConstantIndex*    index     = &g->compiler->constants;
    int               found     = constant_index_find(index, constants, value);
    if (found != -1) return found;
    if (constants->count == CONSTANTS_MAX) {
        error(g, "A function or the top level can't use more than 65536 different numbers, strings, functions and names");
        return 0;
    }
    bytecode_add_constant(g->heap, current_bytecode(g), value);
    constant_index_add(g->heap, index, constants);
    return constants->count - 1;
}

static void emit_constant(Generator* g, Value value) {
    emit_opcode_and_operand(g, OP_CONSTANT, make_constant(g, value));
}

/* The offset of a jump, for patch_jump() to fill in. */
static int emit_jump_offset(Generator* g) {
    emit_byte(g, 0xff);
    emit_byte(g, 0xff);
    return current_bytecode(g)->count - 2;
}

static int emit_jump(Generator* g, OpCode opcode) {
    emit_opcode(g, opcode);
    return emit_jump_offset(g);
}

/* The instruction that jumps like `code`, but has the distance as a constant. */
static OpCode far_jump(OpCode code) {
    switch (code) {
    case OP_FOR_NEXT:     return OP_FOR_NEXT_FAR;
    case OP_JMP_IF_FALSE: return OP_JMP_IF_FALSE_FAR;
    case OP_JMP:          return OP_JMP_FAR;
    default:              return OP_LOOP_FAR;
    }
}

/*
 * Sets how far the jump with its operand at `offset` goes. That has two bytes, which
 * is enough for nearly all. A longer distance becomes a constant, so that the code
 * after the jump stays where it is.
 */
static void set_jump(Generator* g, int offset, int distance) {
    if (distance > UINT16_MAX) {
        distance        = make_constant(g, NUMBER_VAL(distance));
        u8* instruction = &current_bytecode(g)->code[offset - 1];
        *instruction    = to_u8(far_jump(to_op(*instruction)));
    }
    current_bytecode(g)->code[offset]     = (u8)(distance >> 8);
    current_bytecode(g)->code[offset + 1] = (u8)(distance & 0xff);
}

static void emit_loop(Generator* g, int loop_start) {
    int offset = emit_jump(g, OP_LOOP);
    set_jump(g, offset, offset + 2 - loop_start);
}

static void patch_jump(Generator* g, int offset) { set_jump(g, offset, current_bytecode(g)->count - offset - 2); }

/* ── Variable / scope helpers ── */

static int identifier_constant(Generator* g, const Token* name) {
    return make_constant(g, OBJ_VAL(copy_string(g->heap, name->start, name->length)));
}

/* In front of an instruction that uses a field by its position, see OP_CHECK_FIELD. */
static void check_field(Generator* g, const Token* name, u8 position, int distance, bool has_value) {
#ifndef NDEBUG
    emit_opcode_and_operand(g, OP_CHECK_FIELD, identifier_constant(g, name));
    emit_byte(g, position);
    emit_byte(g, (u8)distance);
    emit_byte(g, has_value);
#else
    (void)g; (void)name; (void)position; (void)distance; (void)has_value;
#endif
}

static int global_constant(Generator* g, const Token* name) {
    return make_constant(g, OBJ_VAL(globals_find(g->globals, name->start, name->length)));
}

static Local* find_local(Compiler* compiler, const Token* name) {
    for (int i = compiler->local_count - 1; i >= 0; i--) {
        if (identifiers_equal(name, &compiler->locals[i].name)) return &compiler->locals[i];
    }
    return NULL;
}

/* Returns the local of `compiler` called `name`, or NULL if it has none. */
static Local* resolve_local(Generator* g, Compiler* compiler, const Token* name) {
    Local* local = find_local(compiler, name);
    if (local != NULL && !local->initialized)
        error(g, "Can't read local variable in its own initializer.");
    return local;
}

/* Returns the index of the upvalue for a variable, adding it if needed. */
static int add_upvalue(Generator* g, Compiler* compiler, bool is_local, int index) {
    int count = compiler->function->upvalue_count;
    for (int i = 0; i < count; i++) {
        const UpvalueSource* upvalue = &compiler->upvalues[i];
        if (upvalue->is_local == is_local && upvalue->index == index) return i;
    }
    if (count == UPVALUES_MAX) {
        error(g, "Too many captured variables in function");
        return 0;
    }
    if (count == compiler->upvalue_capacity) {
        compiler->upvalue_capacity = GROW_CAPACITY(count);
        compiler->upvalues = GROW_ARRAY(g->heap, UpvalueSource, compiler->upvalues, count, compiler->upvalue_capacity);
    }
    compiler->upvalues[count] = (UpvalueSource){.is_local = is_local, .index = index};
    return compiler->function->upvalue_count++;
}

/*
 * Returns the upvalue index of the enclosing functions' variable called `name`,
 * or -1 if the name is a global. Every function in between captures it as well,
 * because only the function that declares it has it on the stack.
 */
static int resolve_upvalue(Generator* g, Compiler* compiler, const Token* name) {
    if (compiler->enclosing == NULL) return -1;
    Local* local = resolve_local(g, compiler->enclosing, name);
    if (local != NULL) {
        local->captured = true;
        return add_upvalue(g, compiler, true, local->slot);
    }
    int upvalue = resolve_upvalue(g, compiler->enclosing, name);
    return upvalue == -1 ? -1 : add_upvalue(g, compiler, false, upvalue);
}

static void mark_initialized(Generator* g) {
    g->compiler->locals[g->compiler->local_count - 1].initialized = true;
}

static void define_variable(Generator* g, int global) {
    if (g->compiler->scope_depth > 0) { mark_initialized(g); return; }
    emit_opcode_and_operand(g, OP_DEFINE_GLOBAL, global);
}

/* Adds a local whose value will be the next one pushed. */
static void add_local(Generator* g, Token name) {
    if (g->compiler->stack_height >= LOCALS_MAX) {
        error(g, "Too many local variables in function");
        return;
    }
    *new_local(g) = (Local){.name = name, .depth = g->compiler->scope_depth, .slot = g->compiler->stack_height};
}

/* Adds a local without a name, for the next value pushed. */
static void hidden_local(Generator* g) {
    add_local(g, NO_NAME);
    mark_initialized(g);
}

/* Reports an error if the scope already has a local called like the last token. */
static void check_new_name(Generator* g) {
    const Token* name = &g->previous;
    for (int i = g->compiler->local_count - 1; i >= 0; i--) {
        Local* local = &g->compiler->locals[i];
        if (local->depth < g->compiler->scope_depth) break;
        if (identifiers_equal(name, &local->name))
            error(g, "Already variable with this name in this scope");
    }
}

/* Adds a local called like the last token, unless this is the top level. */
static void declare_variable(Generator* g) {
    if (g->compiler->scope_depth == 0) return;
    check_new_name(g);
    add_local(g, g->previous);
}

/* Declares a variable called like the last token. Returns the variable's constant for a global. */
static int declared_name(Generator* g) {
    declare_variable(g);
    if (g->compiler->scope_depth > 0) return 0;
    return global_constant(g, &g->previous);
}

/* The instructions that read and change a variable. */
typedef struct {
    OpCode get_op;
    OpCode set_op;
    int    arg;
} Variable;

static Variable resolve_variable(Generator* g, const Token* name) {
    const Local* local = resolve_local(g, g->compiler, name);
    if (local != NULL) return (Variable){OP_GET_LOCAL, OP_SET_LOCAL, local->slot};
    int upvalue = resolve_upvalue(g, g->compiler, name);
    if (upvalue != -1) return (Variable){OP_GET_UPVALUE, OP_SET_UPVALUE, upvalue};
    return (Variable){OP_GET_GLOBAL, OP_SET_GLOBAL, global_constant(g, name)};
}

static void get_variable(Generator* g, const Token* name) {
    Variable variable = resolve_variable(g, name);
    emit_opcode_and_operand(g, variable.get_op, variable.arg);
}

/* The number of the module that a name stands for here, or NO_MODULE. Any variable of a block hides that. */
static int find_module(Generator* g, const Token* name) {
    for (Compiler* compiler = g->compiler; compiler != NULL; compiler = compiler->enclosing) {
        if (find_local(compiler, name) != NULL) return NO_MODULE;
    }
    return globals_find_module(g->globals, name->start, name->length);
}

static void get_from_module(Generator* g, int module, const Token* name) {
    ObjGlobal* global = globals_find_in(g->globals, module, name->start, name->length);
    emit_opcode_and_operand(g, OP_GET_GLOBAL, make_constant(g, OBJ_VAL(global)));
}

/* Pushes a struct or enum, whose name can come after that of a module. */
static void get_type(Generator* g, const Token* module_name, const Token* name) {
    int module = module_name->length > 0 ? find_module(g, module_name) : NO_MODULE;
    if (module != NO_MODULE) get_from_module(g, module, name);
    else                     get_variable(g, name);
}

/* ── Scope helpers ── */

static void begin_scope(Generator* g) { g->compiler->scope_depth++; }

/* Whether a function captured any local from index `first` on. */
static bool any_captured(const Compiler* compiler, int first) {
    for (int i = first; i < compiler->local_count; i++) {
        if (compiler->locals[i].captured) return true;
    }
    return false;
}

/*
 * Gives captured locals from index `first` on their own storage, so that the
 * functions that captured them keep them when their slots are dropped or reused.
 */
static void close_captured(Generator* g, int first) {
    if (any_captured(g->compiler, first))
        emit_opcode_and_operand(g, OP_CLOSE_UPVALUES, g->compiler->locals[first].slot);
}

/* Drops the scope's locals. With `keep_top`, the value above them stays. */
static void end_scope(Generator* g, bool keep_top) {
    Compiler* compiler = g->compiler;
    int       first    = compiler->local_count;
    compiler->scope_depth--;
    while (compiler->locals[first - 1].depth > compiler->scope_depth) first--;

    int count = compiler->local_count - first;
    if (count == 0) return;
    close_captured(g, first);
    compiler->local_count = first;
    if (keep_top) {
        emit_opcode_and_operand(g, OP_SLIDE, count);
    } else {
        while (count-- > 0) emit_opcode(g, OP_POP);
    }
}

/* ── Jumps ── */

/* Emits a jump and adds it to the list. */
static void jump_list_emit(Generator* g, JumpList* list, OpCode opcode) {
    if (list->count == list->capacity) {
        int old        = list->capacity;
        list->capacity = GROW_CAPACITY(old);
        list->jumps    = GROW_ARRAY(g->heap, Jump, list->jumps, old, list->capacity);
    }
    int offset = emit_jump(g, opcode);
    list->jumps[list->count++] = (Jump){.offset = offset, .height = g->compiler->stack_height};
}

static void jump_list_free(Generator* g, JumpList* list) {
    FREE_ARRAY(g->heap, Jump, list->jumps, list->capacity);
    *list = (JumpList){0};
}

/* Points every jump at the current position, and empties the list. */
static void jump_list_patch(Generator* g, JumpList* list) {
    for (int i = 0; i < list->count; i++) patch_jump(g, list->jumps[i].offset);
    jump_list_free(g, list);
}

static void drop_to(Generator* g, int height) {
    while (g->compiler->stack_height > height) emit_opcode(g, OP_POP);
}

/*
 * Points the jumps from index `first` on at code that drops everything above
 * `height`, and removes them from the list. The code is a row of OP_POPs, which
 * each jump enters where the stack is as high as it was at the jump. With
 * `captured`, variables above `height` were captured before the last of the jumps.
 */
static void jump_list_drop(Generator* g, JumpList* list, int first, int height, bool captured) {
    int top = height;
    for (int i = first; i < list->count; i++) {
        if (list->jumps[i].height > top) top = list->jumps[i].height;
    }
    int close_at = captured ? list->jumps[list->count - 1].height : -1;

    for (g->compiler->stack_height = top; g->compiler->stack_height > height;) {
        int here = g->compiler->stack_height;
        for (int i = first; i < list->count; i++) {
            if (list->jumps[i].height == here) patch_jump(g, list->jumps[i].offset);
        }
        if (here == close_at) emit_opcode_and_operand(g, OP_CLOSE_UPVALUES, height);
        emit_opcode(g, OP_POP);
    }
    list->count = first;
}

/* Takes the bool on top of the stack, and jumps to `fails` if it is false. */
static void continue_if_true(Generator* g, JumpList* fails) {
    jump_list_emit(g, fails, OP_JMP_IF_FALSE);
    emit_opcode(g, OP_POP);
}

/* ── Forward declarations for blocks and expressions, which can contain each other ── */
static void expression(Generator* g, const Node* node);
static void block_body(Generator* g, const Node* node, bool want_value);
static void block(Generator* g, const Node* node, bool want_value);

/*
 * ── Expressions ──
 *
 * Each leaves one value on the stack, also where the parser found an error and a part is
 * missing. No such code ever runs, but the slots of the locals after it depend on the count.
 */

static void binary_operator(Generator* g, TokenType op) {
    switch (op) {
    case TokenPlus:         emit_opcode(g, OP_ADD);              break;
    case TokenMinus:        emit_opcode(g, OP_SUBTRACT);         break;
    case TokenStar:         emit_opcode(g, OP_MULTIPLY);         break;
    case TokenSlash:        emit_opcode(g, OP_DIVIDE);           break;
    case TokenPercent:      emit_opcode(g, OP_REMAINDER);        break;
    case TokenNotEqual:     emit_opcodes(g, OP_EQUAL,   OP_NOT); break;
    case TokenEqualEqual:   emit_opcode(g, OP_EQUAL);            break;
    case TokenGreater:      emit_opcode(g, OP_GREATER);          break;
    case TokenLess:         emit_opcode(g, OP_LESS);             break;
    case TokenGreaterEqual: emit_opcodes(g, OP_LESS,    OP_NOT); break;
    case TokenLessEqual:    emit_opcodes(g, OP_GREATER, OP_NOT); break;
    default:                break;
    }
}

static void literal(Generator* g, TokenType type) {
    switch (type) {
    case TokenTrue:  emit_opcode(g, OP_TRUE);  break;
    case TokenFalse: emit_opcode(g, OP_FALSE); break;
    case TokenNil:   emit_opcode(g, OP_NIL);   break;
    default:         break;
    }
}

static void and_expression(Generator* g, const Node* node) {
    JumpList ends = {0};
    for (const Node* operand = node->as.parts.first; operand != NULL; operand = operand->next) {
        expression(g, operand);
        if (operand->next != NULL) continue_if_true(g, &ends);
    }
    jump_list_patch(g, &ends);
}

static void or_expression(Generator* g, const Node* node) {
    JumpList ends = {0};
    for (const Node* operand = node->as.parts.first; operand != NULL; operand = operand->next) {
        expression(g, operand);
        if (operand->next == NULL) break;
        int else_jump = emit_jump(g, OP_JMP_IF_FALSE);
        jump_list_emit(g, &ends, OP_JMP);
        patch_jump(g, else_jump);
        emit_opcode(g, OP_POP);
    }
    jump_list_patch(g, &ends);
}

/* Pushes the arguments of a call, with nil for those left out at the end, and returns how many there are. */
static u8 arguments(Generator* g, const Node* node) {
    for (const Node* argument = node->as.parts.first; argument != NULL; argument = argument->next)
        expression(g, argument);
    at(g, node->last);
    for (int i = 0; i < node->as.nils; i++) emit_opcode(g, OP_NIL);
    return (u8)(node->as.parts.count + node->as.nils);
}

/* Whether the field of the value `distance` below the top is known by its position, which the next instruction uses. */
static bool is_at_position(Generator* g, const Node* node, int distance) {
    if (node->as.place.kind != FIELD_AT) return false;
    check_field(g, &node->as.name, node->as.place.position, distance, node->type != NODE_FIELD_VALUE);
    return true;
}

/* Emits `at` with the position of a field, or if that isn't known, `by_name`. */
static void use_field(Generator* g, const Node* node, OpCode at, OpCode by_name, int distance) {
    if (is_at_position(g, node, distance)) emit_opcode_and_operand(g, at, node->as.place.position);
    else                                   emit_opcode_and_operand(g, by_name, identifier_constant(g, &node->as.name));
}

static void struct_value(Generator* g, const Node* node) {
    at(g, node->as.at);
    emit_opcode(g, OP_NEW);
    for (const Node* field = node->as.parts.first; field != NULL; field = field->next) {
        at(g, field->as.name);
        expression(g, field->as.value);
        use_field(g, field, OP_INIT_FIELD_AT, OP_INIT_FIELD, 1);
    }
    at(g, node->last);
    if (node->as.has_all_fields) emit_opcode_and_operand(g, OP_SLIDE, 1); /* the struct */
    else                         emit_opcode(g, OP_NEW_DONE);
}

/* The elements are added one by one, so their number isn't limited by an operand. */
static void list(Generator* g, const Node* node) {
    at_start(g, node);
    emit_opcode(g, OP_LIST);
    for (const Node* element = node->as.parts.first; element != NULL; element = element->next) {
        expression(g, element);
        emit_opcode(g, OP_LIST_ADD);
    }
}

static void map(Generator* g, const Node* node) {
    at_start(g, node);
    emit_opcode(g, OP_MAP);
    for (const Node* entry = node->as.parts.first; entry != NULL; entry = entry->next) {
        expression(g, entry->as.key);
        expression(g, entry->as.value);
        emit_opcode(g, OP_MAP_ADD);
    }
}

/* ── if ── */

/* Leaves one value: that of the branch taken, or nil. */
static void if_expression(Generator* g, const Node* node) {
    JumpList ends = {0};
    for (const Node* branch = node->as.parts.first; branch != NULL; branch = branch->next) {
        expression(g, branch->as.arm.condition);
        int then_jump = emit_jump(g, OP_JMP_IF_FALSE);
        int height    = g->compiler->stack_height; /* with the condition on top, in both branches */
        emit_opcode(g, OP_POP);
        block(g, branch->as.arm.value, true);
        jump_list_emit(g, &ends, OP_JMP);

        patch_jump(g, then_jump);
        g->compiler->stack_height = height;
        emit_opcode(g, OP_POP);
    }
    if (node->as.value != NULL) block(g, node->as.value, true);
    else                        emit_opcode(g, OP_NIL);
    jump_list_patch(g, &ends);
}

/* ── match ── */

static Value range_end(const Node* number) {
    return number != NULL ? NUMBER_VAL(number->as.number) : NIL_VAL;
}

static void pattern(Generator* g, const Node* node, JumpList* fails);

/* Whether a pattern is `name: type` and not `_: type`. */
static bool is_typed_name(const Node* node) {
    return node->type == NODE_TYPE_PATTERN && !is_underscore(&node->as.pattern.name);
}

/* Pushes whether the value on top of the stack has the type of the pattern. */
static void type_pattern(Generator* g, const Node* node) {
    const Token* type = &node->as.pattern.type->as.name;
    at(g, *type);
    if (node->as.pattern.type->as.module.length > 0) {
        get_type(g, &node->as.pattern.type->as.module, type);
        emit_opcode(g, OP_IS_OF_TYPE);
    } else if (token_is(type, "number")) {
        emit_opcode_and_operand(g, OP_IS_SIMPLE, SIMPLE_NUMBER);
    } else if (token_is(type, "string")) {
        emit_opcode_and_operand(g, OP_IS_SIMPLE, SIMPLE_STRING);
    } else if (token_is(type, "bool")) {
        emit_opcode_and_operand(g, OP_IS_SIMPLE, SIMPLE_BOOL);
    } else {
        get_variable(g, type);
        emit_opcode(g, OP_IS_OF_TYPE);
    }
}

/*
 * One place in the brackets of a variant pattern. What the variant holds there is
 * pushed as a local, unless the pattern is '_'. `variant` is the variant's slot.
 */
static void variant_place(Generator* g, const Node* node, JumpList* fails, int variant, u8 position) {
    if (node->type == NODE_ANY_PATTERN) return;
    at(g, node->as.pattern.before);
    if (node->type == NODE_NAME_PATTERN) {
        declare_variable(g);
        mark_initialized(g);
    } else {
        hidden_local(g);
    }
    emit_opcode_and_operand(g, OP_VARIANT_VALUE, g->compiler->stack_height - 1 - variant);
    emit_byte(g, position);
    if (node->type != NODE_NAME_PATTERN) pattern(g, node, fails);
    if (is_typed_name(node)) {
        /* Only now, because the type may have the same name. */
        at(g, node->as.pattern.name);
        check_new_name(g);
        g->compiler->locals[g->compiler->local_count - 1].name = node->as.pattern.name;
    }
}

static void variant_pattern(Generator* g, const Node* node, JumpList* fails) {
    int             variant = g->compiler->stack_height - 1;
    const NodeList* places  = &node->as.pattern.parts;
    at(g, node->as.pattern.before);
    get_type(g, &node->as.pattern.module, &node->as.pattern.before);
    at(g, node->as.pattern.name);
    emit_opcode_and_operand(g, OP_IS_VARIANT, identifier_constant(g, &node->as.pattern.name));
    emit_byte(g, (u8)places->count);
    continue_if_true(g, fails);

    u8 position = 0;
    for (const Node* place = places->first; place != NULL; place = place->next)
        variant_place(g, place, fails, variant, position++);
}

/* A pattern without '|'. */
static void single_pattern(Generator* g, const Node* node, JumpList* fails) {
    switch (node->type) {
    case NODE_VARIANT_PATTERN:
        variant_pattern(g, node, fails);
        at(g, node->last);
        return;
    case NODE_RANGE_PATTERN:
        at(g, node->last);
        emit_constant(g, range_end(node->as.pattern.low));
        emit_constant(g, range_end(node->as.pattern.high));
        emit_opcode_and_operand(g, OP_IN_RANGE, node->as.pattern.inclusive);
        break;
    case NODE_VALUE_PATTERN: {
        const Node* value = node->as.pattern.low;
        at(g, value->type == NODE_NUMBER ? value->last : node->as.pattern.before);
        emit_opcode(g, OP_DUP);
        expression(g, value);
        emit_opcode(g, OP_EQUAL);
        break;
    }
    case NODE_TYPE_PATTERN:
        type_pattern(g, node);
        break;
    default: /* missing */
        emit_opcode(g, OP_TRUE);
        break;
    }
    at(g, node->last);
    continue_if_true(g, fails);
}

/*
 * Compares the value on top of the stack with a pattern. If it fits, the code
 * goes on, with the pattern's locals above the value. If not, it jumps to
 * `fails`, with any number of them there.
 */
static void pattern(Generator* g, const Node* node, JumpList* fails) {
    if (node->type != NODE_EITHER_PATTERN) {
        single_pattern(g, node, fails);
        return;
    }
    Compiler* compiler    = g->compiler;
    int       height      = compiler->stack_height;
    int       first_local = compiler->local_count;
    int       first_fail  = fails->count;

    JumpList fits = {0};
    for (const Node* part = node->as.pattern.parts.first; part != NULL; part = part->next) {
        single_pattern(g, part, fails);
        at(g, part->next != NULL ? part->next->as.pattern.pipe : node->last);
        drop_to(g, height);
        compiler->local_count = first_local;
        if (part->next == NULL) break;
        jump_list_emit(g, &fits, OP_JMP);
        jump_list_drop(g, fails, first_fail, height, false);
    }
    jump_list_patch(g, &fits);
}

/*
 * Compiles `pattern => value` or `pattern if condition => value`, with the
 * subject on top of the stack. If the arm fits, its value replaces the subject
 * and a jump is added to `ends`. If not, the subject is left for the next arm.
 */
static void match_arm(Generator* g, const Node* node, JumpList* ends) {
    Compiler*   compiler = g->compiler;
    int         height   = compiler->stack_height;
    int         first    = compiler->local_count;
    JumpList    fails    = {0};
    const Node* fits     = node->as.arm.pattern;
    const Node* value    = node->as.arm.value;

    begin_scope(g);
    if (fits->type != NODE_ANY_PATTERN && fits->type != NODE_NAME_PATTERN) pattern(g, fits, &fails);
    if (fits->type == NODE_NAME_PATTERN || is_typed_name(fits)) {
        /* A copy, so that changing the name leaves the subject alone. */
        at(g, fits->as.pattern.name);
        declare_variable(g);
        emit_opcode(g, OP_DUP);
        mark_initialized(g);
    }

    if (node->as.arm.condition != NULL) {
        expression(g, node->as.arm.condition);
        continue_if_true(g, &fails);
    }
    bool captured = any_captured(compiler, first); /* by the condition, so even if the arm fails */

    if (value->type == NODE_BLOCK) block(g, value, true);
    else                           expression(g, value);
    end_scope(g, true);
    emit_opcode_and_operand(g, OP_SLIDE, 1); /* the subject */
    jump_list_emit(g, ends, OP_JMP);

    jump_list_drop(g, &fails, 0, height, captured);
    jump_list_free(g, &fails);
}

/* Leaves one value: that of the first arm that fits. */
static void match_expression(Generator* g, const Node* node) {
    JumpList ends     = {0};
    bool     fits_all = false;

    expression(g, node->as.value);
    int height = g->compiler->stack_height;
    for (const Node* arm = node->as.parts.first; arm != NULL; arm = arm->next) {
        match_arm(g, arm, &ends);
        fits_all = arm_fits_all(arm);
    }
    if (!fits_all) {
        at_start(g, node);
        emit_opcode(g, OP_NO_MATCH);
    }
    at(g, node->last);
    jump_list_patch(g, &ends);
    g->compiler->stack_height = height; /* the result took the subject's place */
}

/* ── Functions ── */

/* Ends the innermost function, and pushes a closure of it in the one around it. */
static void end_closure(Generator* g) {
    Compiler*    compiler = g->compiler;
    ObjFunction* function = end_function(g);
    emit_opcode_and_operand(g, OP_CLOSURE, make_constant(g, OBJ_VAL(function)));
    for (int i = 0; i < function->upvalue_count; i++) {
        const UpvalueSource* source = &compiler->upvalues[i];
        emit_byte(g, (u8)(source->index >> 8 << 1 | source->is_local));
        emit_byte(g, (u8)(source->index & 0xff));
    }
    free_compiler(g, compiler);
}

static void parameters(Generator* g, const NodeList* list) {
    ObjFunction* function = g->compiler->function;
    if (list->count > 0) function->has_self = is_self(&list->first->as.name);
    function->arity = list->count;
    for (const Node* parameter = list->first; parameter != NULL; parameter = parameter->next) {
        at(g, parameter->as.name);
        declare_variable(g);
        mark_initialized(g);
        g->compiler->stack_height++; /* the caller has already pushed the argument */
    }
}

/* The error message quotes the condition as written. */
static void needs_clause(Generator* g, const Node* condition) {
    expression(g, condition);
    if (after_error(g)) return;
    ObjString* text = copy_string(g->heap, condition->start, condition->length);
    emit_opcode_and_operand(g, OP_NEEDS, make_constant(g, OBJ_VAL(text)));
}

/* Pushes a function of the standard library that is written in C. */
static void native_function(Generator* g, const Node* node) {
    const Token* name = &node->as.function.name;
    char         text[64];
    snprintf(text, sizeof text, "%.*s", name->length, name->start);
    NativeFn function = library_function(g->globals->path->chars, text);
    if (function == NULL) {
        error(g, "There is no function in C with this name");
        return;
    }
    ObjNative* native = new_native(g->heap, NULL, node->as.function.parameters.count, function);
    emit_constant(g, OBJ_VAL(native));
    native->name = copy_string(g->heap, name->start, name->length); /* only now, as a constant keeps the function */
}

/* Compiles the parameters and body of a function, and pushes a closure of it. */
static void function(Generator* g, const Node* node) {
    if (node->as.function.is_native) {
        native_function(g, node);
        return;
    }
    const Token* name = &node->as.function.name;
    const Node*  body = node->as.function.body;
    ObjFunction* fn   = begin_function(g);
    /* Only now, because from here on a garbage collection knows about the function. */
    if (name->length > 0) fn->name = copy_string(g->heap, name->start, name->length);

    begin_scope(g);
    parameters(g, &node->as.function.parameters);
    if (node->as.function.needs != NULL) needs_clause(g, node->as.function.needs);
    if (body->type != NODE_BLOCK) {
        expression(g, body);
    } else if (node->as.function.result != NULL) {
        block_body(g, body, true);
    } else {
        block_body(g, body, false);
        emit_opcode(g, OP_NIL);
    }
    emit_opcode(g, OP_RETURN);

    /* OP_RETURN drops the whole frame, so the scope needs no end_scope(). */
    end_closure(g);
}

/* ── Strings ── */

/* The string that a STRING stands for. */
static ObjString* string_value(Heap* heap, const Node* node) {
    const char* start  = node->start + 1;
    int         length = node->length - 2;
    if (memchr(start, '\\', (size_t)length) == NULL) return copy_string(heap, start, length);
    StringReader counting = read_string(start, length);
    StringReader reading  = counting;
    int          count    = 0;
    for (char byte; next_byte(&counting, &byte);) count++;
    char* chars = ALLOCATE(heap, char, count + 1);
    for (int i = 0; i < count; i++) next_byte(&reading, &chars[i]);
    chars[count] = '\0';
    return take_string(heap, chars, count);
}

/* ── All expressions ── */

/* Compiles an expression whose `left`, if it has one, is on the stack already. */
static void expression_after_left(Generator* g, const Node* node) {
    switch (node->type) {
    case NODE_NUMBER:
        at(g, node->last);
        emit_constant(g, NUMBER_VAL(node->as.number));
        break;
    case NODE_STRING:
        at(g, node->last);
        emit_constant(g, OBJ_VAL(string_value(g->heap, node)));
        break;
    case NODE_LITERAL:
        at(g, node->last);
        literal(g, node->as.op);
        break;
    case NODE_GROUPING:
        expression(g, node->as.value);
        break;
    case NODE_UNARY:
        expression(g, node->as.value);
        emit_opcode(g, node->as.op == TokenMinus ? OP_NEGATE : OP_NOT);
        break;
    case NODE_BINARY:
        expression(g, node->as.value);
        binary_operator(g, node->as.op);
        break;
    case NODE_AND:
        and_expression(g, node);
        break;
    case NODE_OR:
        or_expression(g, node);
        break;
    case NODE_VARIABLE:
        at(g, node->as.name);
        get_variable(g, &node->as.name);
        break;
    case NODE_ASSIGN: {
        at(g, node->as.name);
        Variable variable = resolve_variable(g, &node->as.name);
        expression(g, node->as.value);
        emit_opcode_and_operand(g, variable.set_op, variable.arg);
        break;
    }
    case NODE_CALL:
        emit_opcode_and_operand(g, OP_CALL, arguments(g, node));
        break;
    case NODE_GET_FIELD:
        at(g, node->as.name);
        use_field(g, node, OP_GET_FIELD_AT, OP_GET_FIELD, 0);
        break;
    case NODE_SET_FIELD:
        at(g, node->as.name);
        expression(g, node->as.value);
        use_field(g, node, OP_SET_FIELD_AT, OP_SET_FIELD, 1);
        break;
    case NODE_INVOKE: {
        at(g, node->as.name);
        u8 arg_count = arguments(g, node);
        if (is_at_position(g, node, arg_count)) {
            emit_opcode_and_operand(g, OP_CALL_FIELD_AT, node->as.place.position);
        } else {
            bool is_known = node->as.place.kind == METHOD_AT;
            emit_opcode_and_operand(g, is_known ? OP_INVOKE_AT : OP_INVOKE, identifier_constant(g, &node->as.name));
            if (is_known) emit_byte(g, node->as.place.position);
        }
        emit_byte(g, arg_count);
        g->compiler->stack_height -= arg_count;
        break;
    }
    case NODE_GET_INDEX:
        expression(g, node->as.key);
        at(g, node->last);
        emit_opcode(g, OP_GET_INDEX);
        break;
    case NODE_SET_INDEX:
        expression(g, node->as.key);
        expression(g, node->as.value);
        emit_opcode(g, OP_SET_INDEX);
        break;
    case NODE_LIST:         list(g, node);             break;
    case NODE_MAP:          map(g, node);              break;
    case NODE_STRUCT_VALUE: struct_value(g, node);     break;
    case NODE_IF:           if_expression(g, node);    break;
    case NODE_MATCH:        match_expression(g, node); break;
    case NODE_FUNCTION:     function(g, node);         break;
    default: /* missing, but around an assignment target its `left` is there */
        if (node->left == NULL) emit_opcode(g, OP_NIL);
        break;
    }
    at(g, node->last);
}

/* Compiles an expression whose `left` is a module, which is no value and so not on the stack. */
static void expression_after_module(Generator* g, const Node* node, int module) {
    at(g, node->as.name);
    switch (node->type) {
    case NODE_GET_FIELD:
        get_from_module(g, module, &node->as.name);
        break;
    case NODE_INVOKE: {
        get_from_module(g, module, &node->as.name);
        u8 arg_count = arguments(g, node);
        emit_opcode_and_operand(g, OP_CALL, arg_count);
        break;
    }
    default: /* the checker accepts nothing else */
        emit_opcode(g, OP_NIL);
        expression_after_left(g, node);
        break;
    }
    at(g, node->last);
}

static void expression(Generator* g, const Node* node) {
    const Node* part = node;
    while (part->left != NULL) part = part->left;
    int module = part != node && part->type == NODE_VARIABLE ? find_module(g, &part->as.name) : NO_MODULE;
    if (module != NO_MODULE) {
        part = part->outer;
        expression_after_module(g, part, module);
    } else {
        expression_after_left(g, part);
    }
    while (part != node) {
        part = part->outer;
        expression_after_left(g, part);
    }
}

/* ── Statements ── */

static void return_statement(Generator* g, const Node* node) {
    if (node->as.value != NULL) {
        expression(g, node->as.value);
    } else {
        at_start(g, node);
        emit_opcode(g, OP_NIL);
    }
    at(g, node->last);
    emit_opcode(g, OP_RETURN);
}

/* `break` or `continue`: removes the locals of this pass, and what waits on the stack above them. */
static void leave_pass(Generator* g, const Node* node) {
    Loop* loop   = g->compiler->loop;
    int   height = g->compiler->stack_height;
    at(g, node->last);
    if (loop == NULL) return; /* the parser has reported that */
    close_captured(g, loop->local_count);
    drop_to(g, loop->height);
    if      (node->type == NODE_BREAK) jump_list_emit(g, &loop->breaks, OP_JMP);
    else if (loop->start == -1)        jump_list_emit(g, &loop->continues, OP_JMP);
    else                               emit_loop(g, loop->start);
    g->compiler->stack_height = height; /* for the code after it, which never runs */
}

static void loop_body(Generator* g, const Node* body, Loop* loop) {
    loop->outer       = g->compiler->loop;
    g->compiler->loop = loop;
    block(g, body, false);
    g->compiler->loop = loop->outer;
    jump_list_patch(g, &loop->continues);
}

static void while_statement(Generator* g, const Node* node) {
    int  loop_start = current_bytecode(g)->count;
    Loop loop       = {.height = g->compiler->stack_height, .local_count = g->compiler->local_count, .start = loop_start};
    expression(g, node->as.loop.condition);
    int exit_jump = emit_jump(g, OP_JMP_IF_FALSE);
    int height    = g->compiler->stack_height; /* with the condition on top */
    emit_opcode(g, OP_POP);

    loop_body(g, node->as.loop.body, &loop);
    emit_loop(g, loop_start);

    patch_jump(g, exit_jump);
    g->compiler->stack_height = height;
    emit_opcode(g, OP_POP);
    jump_list_patch(g, &loop.breaks);
}

static void variable_declaration(Generator* g, const Node* node) {
    at(g, node->as.name);
    int global = declared_name(g);
    if (node->as.value != NULL) expression(g, node->as.value);
    else                        emit_opcode(g, OP_NIL);
    at(g, node->last);
    define_variable(g, global);
}

static void function_declaration(Generator* g, const Node* node) {
    at(g, node->as.name);
    int global = declared_name(g);
    /* The body can use the name to recurse: it only runs once the variable has its value. */
    if (g->compiler->scope_depth > 0) mark_initialized(g);
    function(g, node->as.value);
    at(g, node->last);
    define_variable(g, global);
}

static void method_declaration(Generator* g, const Node* node) {
    at(g, node->as.method.dot);
    get_variable(g, &node->as.method.type);
    at(g, node->as.method.name);
    int name = identifier_constant(g, &node->as.method.name);
    function(g, node->as.method.function);
    at(g, node->last);
    bool is_known = node->as.method.place.kind == METHOD_AT;
    emit_opcode_and_operand(g, is_known ? OP_METHOD_AT : OP_METHOD, name);
    if (is_known) emit_byte(g, node->as.method.place.position);
}

/* Compiles and pushes the closure that gives a new value of a struct its defaults. */
static void struct_defaults(Generator* g, const Node* node) {
    ObjFunction* fn = begin_function(g);
    fn->name        = copy_string(g->heap, node->as.name.start, node->as.name.length);
    fn->arity       = 1;
    begin_scope(g);
    hidden_local(g); /* the new value */
    g->compiler->stack_height++;

    u8 position = 0;
    for (const Node* field = node->as.parts.first; field != NULL; field = field->next, position++) {
        if (field->as.value == NULL) continue;
        at(g, field->as.at);
        emit_opcode_and_operand(g, OP_DEFAULT, position);
        int skip = emit_jump_offset(g);
        expression(g, field->as.value);
        check_field(g, &field->as.name, position, 1, false);
        emit_opcode_and_operand(g, OP_INIT_FIELD_AT, position);
        if (current_bytecode(g)->count - skip - 2 > UINT16_MAX) error(g, "The default of a field is too long");
        else                                                    patch_jump(g, skip);
    }
    at(g, node->last);
    emit_opcode(g, OP_RETURN);
    end_closure(g);
}

/* A struct of the standard library whose values C makes, such as Task, see struct_declaration() in parser.c. */
static void struct_made_in_c(Generator* g, const Node* node, int global) {
    const Token* name = &node->as.name;
    ObjStruct*   type = new_struct(g->heap, NULL, NULL);
    emit_constant(g, OBJ_VAL(type));
    type->name      = copy_string(g->heap, name->start, name->length); /* only now, as a constant keeps it */
    define_variable(g, global);
}

static void struct_declaration(Generator* g, const Node* node) {
    at(g, node->as.name);
    int global = declared_name(g);
    if (node->as.has_semicolon) {
        struct_made_in_c(g, node, global);
        return;
    }
    /* As in a function, the defaults and methods can use the name. */
    if (g->compiler->scope_depth > 0) mark_initialized(g);

    struct_defaults(g, node);
    emit_opcode_and_operand(g, OP_STRUCT, identifier_constant(g, &node->as.name));
    for (const Node* field = node->as.parts.first; field != NULL; field = field->next) {
        emit_opcode_and_operand(g, OP_FIELD, identifier_constant(g, &field->as.name));
        emit_byte(g, field->as.value != NULL);
    }
    define_variable(g, global);
}

static void enum_declaration(Generator* g, const Node* node) {
    at(g, node->as.name);
    int global = declared_name(g);
    emit_opcode_and_operand(g, OP_ENUM, identifier_constant(g, &node->as.name));
    for (const Node* variant = node->as.parts.first; variant != NULL; variant = variant->next) {
        at(g, variant->as.name);
        int name = identifier_constant(g, &variant->as.name);
        at(g, variant->last);
        emit_opcode_and_operand(g, OP_VARIANT, name);
        emit_byte(g, (u8)variant->as.parts.count);
    }
    at(g, node->last);
    define_variable(g, global);
}

static void for_in_statement(Generator* g, const Node* node) {
    begin_scope(g);
    at(g, node->as.loop.in);
    hidden_local(g); /* the list or map */
    expression(g, node->as.loop.list);
    hidden_local(g); /* the position in it */
    emit_constant(g, NUMBER_VAL(0));

    int loop_start = current_bytecode(g)->count;
    int height     = g->compiler->stack_height;
    Loop loop      = {.height = height, .local_count = g->compiler->local_count, .start = loop_start};
    begin_scope(g); /* for each pass, so that each has its own variable */
    at(g, node->as.loop.at);
    add_local(g, node->as.loop.name);
    int exit_jump = emit_jump(g, OP_FOR_NEXT);
    mark_initialized(g);
    loop_body(g, node->as.loop.body, &loop);
    end_scope(g, false);
    emit_loop(g, loop_start);

    patch_jump(g, exit_jump);
    jump_list_patch(g, &loop.breaks);
    g->compiler->stack_height = height;
    end_scope(g, false);
}

static void for_statement(Generator* g, const Node* node) {
    int         first = g->compiler->local_count;
    const Node* start = node->as.loop.start;
    begin_scope(g);
    if (start != NULL && start->type == NODE_DEF_VARIABLE) {
        variable_declaration(g, start);
    } else if (start != NULL) {
        expression(g, start->as.value);
        at(g, start->last);
        emit_opcode(g, OP_POP);
    }

    int loop_start = current_bytecode(g)->count;
    int exit_jump  = -1;
    int height     = g->compiler->stack_height;

    if (node->as.loop.condition != NULL) expression(g, node->as.loop.condition);
    at(g, node->as.loop.at);
    if (node->as.loop.condition != NULL) {
        exit_jump = emit_jump(g, OP_JMP_IF_FALSE);
        emit_opcode(g, OP_POP);
    }

    if (node->as.loop.step != NULL) {
        int body_jump       = emit_jump(g, OP_JMP);
        int increment_start = current_bytecode(g)->count;
        expression(g, node->as.loop.step);
        emit_opcode(g, OP_POP);
        emit_loop(g, loop_start);
        loop_start = increment_start;
        patch_jump(g, body_jump);
    }

    Loop loop = {.height = height, .local_count = g->compiler->local_count, .start = -1};
    loop_body(g, node->as.loop.body, &loop);
    /*
     * Functions keep this pass's loop variable. The slot still has its value, so
     * from here on it serves as a new variable for the step and the next pass.
     */
    close_captured(g, first);
    emit_loop(g, loop_start);

    if (exit_jump != -1) {
        patch_jump(g, exit_jump);
        g->compiler->stack_height = height + 1; /* with the condition on top */
        emit_opcode(g, OP_POP);
    }
    jump_list_patch(g, &loop.breaks);
    end_scope(g, false);
}

/*
 * Compiles one statement or declaration. Returns whether it left a value on the
 * stack, which the caller either pops or uses as the value of the block.
 */
static bool statement(Generator* g, const Node* node) {
    int  height      = g->compiler->stack_height;
    int  local_count = g->compiler->local_count;
    bool has_value   = node->type == NODE_EXPRESSION_STATEMENT;

    switch (node->type) {
    case NODE_EXPRESSION_STATEMENT:
        if (node->as.value->type == NODE_BLOCK) block(g, node->as.value, true);
        else                                    expression(g, node->as.value);
        break;
    case NODE_RETURN:       return_statement(g, node);     break;
    case NODE_BREAK:
    case NODE_CONTINUE:     leave_pass(g, node);           break;
    case NODE_WHILE:        while_statement(g, node);      break;
    case NODE_FOR:          for_statement(g, node);        break;
    case NODE_FOR_IN:       for_in_statement(g, node);     break;
    case NODE_DEF_VARIABLE: variable_declaration(g, node); break;
    case NODE_DEF_FUNCTION: function_declaration(g, node); break;
    case NODE_DEF_METHOD:   method_declaration(g, node);   break;
    case NODE_STRUCT:       struct_declaration(g, node);   break;
    case NODE_ENUM:         enum_declaration(g, node);     break;
    default: /* missing, or a `use`, for which globals_start() has done everything */
        break;
    }
    at(g, node->last);
    g->panic_mode = false;

    /* A statement adds only its value and the locals it declares. */
    height += (g->compiler->local_count - local_count) + has_value;
    assert(g->had_error || g->compiler->stack_height == height);
    g->compiler->stack_height = height; /* after an error, the count may be off */
    return has_value;
}

/* The statements of a block, in the current scope. */
static void block_body(Generator* g, const Node* node, bool want_value) {
    bool has_value = false;
    for (const Node* part = node->as.parts.first; part != NULL; part = part->next) {
        has_value = statement(g, part);
        if (has_value && (part->next != NULL || part->as.has_semicolon || !want_value)) {
            emit_opcode(g, OP_POP);
            has_value = false;
        }
    }
    at(g, node->last);
    if (want_value && !has_value) emit_opcode(g, OP_NIL);
}

/*
 * A block in a new scope. With `want_value`, it leaves the value of the last
 * statement, or nil if that has none or if a ';' drops it. Otherwise it leaves nothing.
 */
static void block(Generator* g, const Node* node, bool want_value) {
    if (node->type == NODE_MISSING) {
        at(g, node->last);
        if (want_value) emit_opcode(g, OP_NIL);
        return;
    }
    begin_scope(g);
    block_body(g, node, want_value);
    end_scope(g, want_value);
}

/* The functions being compiled, which hold all constants found so far. */
static void mark_generator_roots(Heap* heap, void* owner) {
    const Generator* g = owner;
    for (const Compiler* c = g->compiler; c != NULL; c = c->enclosing)
        heap_mark_object(heap, (Obj*)c->function);
}

ObjFunction* generate(Globals* globals, const Node* program, const char* path, bool parsed, ErrorList* errors) {
    Heap*      heap  = globals->heap;
    Generator  g     = {.heap = heap, .globals = globals, .errors = errors, .had_error = !parsed};
    RootSource roots = {.mark = mark_generator_roots, .owner = &g};
    heap_add_roots(heap, &roots);
    globals_start(globals, program, path);

    begin_function(&g);
    for (const Node* part = program->as.parts.first; part != NULL; part = part->next) {
        if (statement(&g, part)) emit_opcode(&g, OP_POP);
    }
    at(&g, program->last);
    emit_return(&g);
    Compiler*    compiler = g.compiler;
    ObjFunction* script   = end_function(&g);
    free_compiler(&g, compiler);

    heap_remove_roots(heap, &roots);
    return script;
}
