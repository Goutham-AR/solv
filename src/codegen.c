#include "codegen.h"
#ifdef DEBUG_PRINT_BYTECODE
#include "debug.h"
#endif

#define LOCALS_MAX   (UINT8_MAX + 1)
#define UPVALUES_MAX (UINT8_MAX + 1)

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
    u8   index;    /* a stack slot or an upvalue index of that function */
} UpvalueSource;

/* State of one function being compiled. Nested functions link to the one around them. */
typedef struct Compiler {
    struct Compiler* enclosing;
    ObjFunction*     function;
    Local            locals[LOCALS_MAX];
    int              local_count;
    UpvalueSource    upvalues[UPVALUES_MAX]; /* function->upvalue_count of them */
    int              scope_depth;
    /*
     * How many values the function has on the stack at this point in the code.
     * A local can be declared in the middle of an expression, above values that
     * are still waiting, so its slot comes from here and not from local_count.
     */
    int              stack_height;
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

/* Emitted code goes to a new function until end_function(). Its Compiler has to be freed after that. */
static ObjFunction* begin_function(Generator* g) {
    ObjFunction* function = new_function(g->heap);
    /* Not on the C stack, which has no room for many of these inside each other. */
    Compiler* compiler    = ALLOCATE(g->heap, Compiler, 1);
    compiler->enclosing   = g->compiler;
    compiler->function    = function;
    compiler->scope_depth = 0;

    /* The VM keeps the called function in slot 0. */
    compiler->locals[0].name        = NO_NAME;
    compiler->locals[0].depth       = 0;
    compiler->locals[0].slot        = 0;
    compiler->locals[0].initialized = true;
    compiler->locals[0].captured    = false;
    compiler->local_count           = 1;
    compiler->stack_height          = 1;

    g->compiler = compiler;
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

static void free_compiler(Generator* g, Compiler* compiler) { FREE_ARRAY(g->heap, Compiler, compiler, 1); }

/* ── Emit helpers ── */

static void emit_byte(Generator* g, u8 byte) {
    bytecode_write_byte(g->heap, current_bytecode(g), byte, g->previous.line);
}

/*
 * How an instruction changes the number of values on the stack. OP_CALL,
 * OP_INVOKE and OP_SLIDE also drop as many values as an operand says.
 */
static int stack_effect(OpCode code) {
    switch (code) {
    case OP_CONSTANT: case OP_NIL: case OP_TRUE: case OP_FALSE:
    case OP_GET_GLOBAL: case OP_GET_LOCAL: case OP_GET_UPVALUE:
    case OP_CLOSURE: case OP_DUP: case OP_LIST: case OP_MAP:
    case OP_FOR_NEXT: /* unless it jumps */ case OP_NEW:
    case OP_ENUM: case OP_VARIANT_VALUE: case OP_IS_SIMPLE:
        return 1;
    case OP_ADD: case OP_SUBTRACT: case OP_MULTIPLY: case OP_DIVIDE:
    case OP_EQUAL: case OP_GREATER: case OP_LESS:
    case OP_POP: case OP_DEFINE_GLOBAL: case OP_RETURN:
    case OP_IN_RANGE: case OP_NEEDS: case OP_LIST_ADD: case OP_GET_INDEX:
    case OP_INIT_FIELD: case OP_NEW_DONE: case OP_SET_FIELD:
        return -1;
    case OP_MAP_ADD: case OP_SET_INDEX: case OP_METHOD:
        return -2;
    case OP_NEGATE: case OP_NOT: case OP_SET_GLOBAL: case OP_SET_LOCAL:
    case OP_SET_UPVALUE: case OP_CLOSE_UPVALUES:
    case OP_JMP_IF_FALSE: case OP_JMP: case OP_LOOP:
    case OP_CALL: case OP_SLIDE: case OP_NO_MATCH: case OP_INVOKE:
    case OP_STRUCT: case OP_FIELD: case OP_DEFAULT: case OP_GET_FIELD:
    case OP_VARIANT: case OP_IS_VARIANT: case OP_IS_OF_TYPE:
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

static void emit_opcode_and_operand(Generator* g, OpCode code, u8 operand) {
    emit_opcode(g, code);
    emit_byte(g, operand);
    if (code == OP_CALL || code == OP_SLIDE) g->compiler->stack_height -= operand;
}

/*
 * Returns the index of `value` in the constant table, adding it if needed.
 * Constant operands are a single byte, so equal constants share one slot and
 * running out of slots is a compile error. Every constant index must come from
 * here: casting an unchecked index to u8 would silently select another constant.
 */
static u8 make_constant(Generator* g, Value value) {
    const ValueArray* constants = &current_bytecode(g)->constants;
    for (int i = 0; i < constants->count; i++) {
        if (values_equal(constants->values[i], value)) return (u8)i;
    }
    if (constants->count > UINT8_MAX) {
        error(g, "Too many constants in one chunk");
        return 0;
    }
    return (u8)bytecode_add_constant(g->heap, current_bytecode(g), value);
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

static void emit_loop(Generator* g, int loop_start) {
    emit_opcode(g, OP_LOOP);
    int offset = current_bytecode(g)->count - loop_start + 2;
    if (offset > UINT16_MAX) error(g, "Loop body too large");
    emit_byte(g, (u8)((offset >> 8) & 0xff));
    emit_byte(g, (u8)(offset & 0xff));
}

static void patch_jump(Generator* g, int offset) {
    int jump = current_bytecode(g)->count - offset - 2;
    if (jump > UINT16_MAX) error(g, "Too much code to jump over");
    current_bytecode(g)->code[offset]     = (u8)((jump >> 8) & 0xff);
    current_bytecode(g)->code[offset + 1] = (u8)(jump & 0xff);
}

/* ── Variable / scope helpers ── */

static u8 identifier_constant(Generator* g, const Token* name) {
    return make_constant(g, OBJ_VAL(copy_string(g->heap, name->start, name->length)));
}

static u8 global_constant(Generator* g, const Token* name) {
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
static int add_upvalue(Generator* g, Compiler* compiler, bool is_local, u8 index) {
    int count = compiler->function->upvalue_count;
    for (int i = 0; i < count; i++) {
        const UpvalueSource* upvalue = &compiler->upvalues[i];
        if (upvalue->is_local == is_local && upvalue->index == index) return i;
    }
    if (count == UPVALUES_MAX) {
        error(g, "Too many captured variables in function");
        return 0;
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
        return add_upvalue(g, compiler, true, (u8)local->slot);
    }
    int upvalue = resolve_upvalue(g, compiler->enclosing, name);
    return upvalue == -1 ? -1 : add_upvalue(g, compiler, false, (u8)upvalue);
}

static void mark_initialized(Generator* g) {
    g->compiler->locals[g->compiler->local_count - 1].initialized = true;
}

static void define_variable(Generator* g, u8 global) {
    if (g->compiler->scope_depth > 0) { mark_initialized(g); return; }
    emit_opcode_and_operand(g, OP_DEFINE_GLOBAL, global);
}

/* Adds a local whose value will be the next one pushed. */
static void add_local(Generator* g, Token name) {
    if (g->compiler->local_count == LOCALS_MAX || g->compiler->stack_height > UINT8_MAX) {
        error(g, "Too many local variables in function");
        return;
    }
    Local* local = &g->compiler->locals[g->compiler->local_count++];
    local->name        = name;
    local->depth       = g->compiler->scope_depth;
    local->slot        = g->compiler->stack_height;
    local->initialized = false;
    local->captured    = false;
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
static u8 declared_name(Generator* g) {
    declare_variable(g);
    if (g->compiler->scope_depth > 0) return 0;
    return global_constant(g, &g->previous);
}

/* The instructions that read and change a variable. */
typedef struct {
    OpCode get_op;
    OpCode set_op;
    u8     arg;
} Variable;

static Variable resolve_variable(Generator* g, const Token* name) {
    const Local* local = resolve_local(g, g->compiler, name);
    if (local != NULL) return (Variable){OP_GET_LOCAL, OP_SET_LOCAL, (u8)local->slot};
    int upvalue = resolve_upvalue(g, g->compiler, name);
    if (upvalue != -1) return (Variable){OP_GET_UPVALUE, OP_SET_UPVALUE, (u8)upvalue};
    return (Variable){OP_GET_GLOBAL, OP_SET_GLOBAL, global_constant(g, name)};
}

static void get_variable(Generator* g, const Token* name) {
    Variable variable = resolve_variable(g, name);
    emit_opcode_and_operand(g, variable.get_op, variable.arg);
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
        emit_opcode_and_operand(g, OP_CLOSE_UPVALUES, (u8)g->compiler->locals[first].slot);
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
        emit_opcode_and_operand(g, OP_SLIDE, (u8)count);
    } else {
        while (count-- > 0) emit_opcode(g, OP_POP);
    }
}

/* ── Jumps ── */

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
        if (here == close_at) emit_opcode_and_operand(g, OP_CLOSE_UPVALUES, (u8)height);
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

/* ── Expressions ── */

static void binary_operator(Generator* g, TokenType op) {
    switch (op) {
    case TokenPlus:         emit_opcode(g, OP_ADD);              break;
    case TokenMinus:        emit_opcode(g, OP_SUBTRACT);         break;
    case TokenStar:         emit_opcode(g, OP_MULTIPLY);         break;
    case TokenSlash:        emit_opcode(g, OP_DIVIDE);           break;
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

/* Pushes the arguments of a call, and returns how many there are. */
static u8 arguments(Generator* g, const Node* node) {
    for (const Node* argument = node->as.parts.first; argument != NULL; argument = argument->next)
        expression(g, argument);
    at(g, node->last);
    return (u8)node->as.parts.count;
}

static void struct_value(Generator* g, const Node* node) {
    at(g, node->as.at);
    emit_opcode(g, OP_NEW);
    for (const Node* field = node->as.parts.first; field != NULL; field = field->next) {
        at(g, field->as.name);
        u8 name = identifier_constant(g, &field->as.name);
        expression(g, field->as.value);
        emit_opcode_and_operand(g, OP_INIT_FIELD, name);
    }
    at(g, node->last);
    emit_opcode(g, OP_NEW_DONE);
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
    if (token_is(type, "number")) {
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
    /* No more than 255, because everything above the variant is a local. */
    int distance = g->compiler->stack_height - 1 - variant;
    emit_opcode_and_operand(g, OP_VARIANT_VALUE, (u8)distance);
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
    get_variable(g, &node->as.pattern.before);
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
        emit_byte(g, compiler->upvalues[i].is_local);
        emit_byte(g, compiler->upvalues[i].index);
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

/* Compiles the parameters and body of a function, and pushes a closure of it. */
static void function(Generator* g, const Node* node) {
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
        emit_constant(g, OBJ_VAL(copy_string(g->heap, node->start + 1, node->length - 2)));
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
        emit_opcode_and_operand(g, OP_GET_FIELD, identifier_constant(g, &node->as.name));
        break;
    case NODE_SET_FIELD: {
        at(g, node->as.name);
        u8 name = identifier_constant(g, &node->as.name);
        expression(g, node->as.value);
        emit_opcode_and_operand(g, OP_SET_FIELD, name);
        break;
    }
    case NODE_INVOKE: {
        at(g, node->as.name);
        u8 name      = identifier_constant(g, &node->as.name);
        u8 arg_count = arguments(g, node);
        emit_opcode_and_operand(g, OP_INVOKE, name);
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
    default: /* missing */
        break;
    }
    at(g, node->last);
}

static void expression(Generator* g, const Node* node) {
    const Node* part = node;
    while (part->left != NULL) part = part->left;
    for (; part != node; part = part->outer) expression_after_left(g, part);
    expression_after_left(g, node);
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

static void while_statement(Generator* g, const Node* node) {
    int loop_start = current_bytecode(g)->count;
    expression(g, node->as.loop.condition);
    int exit_jump = emit_jump(g, OP_JMP_IF_FALSE);
    int height    = g->compiler->stack_height; /* with the condition on top */
    emit_opcode(g, OP_POP);

    block(g, node->as.loop.body, false);
    emit_loop(g, loop_start);

    patch_jump(g, exit_jump);
    g->compiler->stack_height = height;
    emit_opcode(g, OP_POP);
}

static void variable_declaration(Generator* g, const Node* node) {
    at(g, node->as.name);
    u8 global = declared_name(g);
    if (node->as.value != NULL) expression(g, node->as.value);
    else                        emit_opcode(g, OP_NIL);
    at(g, node->last);
    define_variable(g, global);
}

static void function_declaration(Generator* g, const Node* node) {
    at(g, node->as.name);
    u8 global = declared_name(g);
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
    u8 name = identifier_constant(g, &node->as.method.name);
    function(g, node->as.method.function);
    at(g, node->last);
    emit_opcode_and_operand(g, OP_METHOD, name);
}

/* Compiles and pushes the closure that gives a new value of a struct its defaults. */
static void struct_defaults(Generator* g, const Node* node) {
    ObjFunction* fn = begin_function(g);
    fn->name        = copy_string(g->heap, node->as.name.start, node->as.name.length);
    fn->arity       = 1;
    begin_scope(g);
    hidden_local(g); /* the new value */
    g->compiler->stack_height++;

    for (const Node* field = node->as.parts.first; field != NULL; field = field->next) {
        if (field->as.value == NULL) continue;
        at(g, field->as.at);
        u8 name = identifier_constant(g, &field->as.name);
        emit_opcode_and_operand(g, OP_DEFAULT, name);
        int skip = emit_jump_offset(g);
        expression(g, field->as.value);
        emit_opcode_and_operand(g, OP_INIT_FIELD, name);
        patch_jump(g, skip);
    }
    at(g, node->last);
    emit_opcode(g, OP_RETURN);
    end_closure(g);
}

static void struct_declaration(Generator* g, const Node* node) {
    at(g, node->as.name);
    u8 global = declared_name(g);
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
    u8 global = declared_name(g);
    emit_opcode_and_operand(g, OP_ENUM, identifier_constant(g, &node->as.name));
    for (const Node* variant = node->as.parts.first; variant != NULL; variant = variant->next) {
        at(g, variant->as.name);
        u8 name = identifier_constant(g, &variant->as.name);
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
    begin_scope(g); /* for each pass, so that each has its own variable */
    at(g, node->as.loop.at);
    add_local(g, node->as.loop.name);
    int exit_jump = emit_jump(g, OP_FOR_NEXT);
    mark_initialized(g);
    block(g, node->as.loop.body, false);
    end_scope(g, false);
    emit_loop(g, loop_start);

    patch_jump(g, exit_jump);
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

    block(g, node->as.loop.body, false);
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
    case NODE_WHILE:        while_statement(g, node);      break;
    case NODE_FOR:          for_statement(g, node);        break;
    case NODE_FOR_IN:       for_in_statement(g, node);     break;
    case NODE_DEF_VARIABLE: variable_declaration(g, node); break;
    case NODE_DEF_FUNCTION: function_declaration(g, node); break;
    case NODE_DEF_METHOD:   method_declaration(g, node);   break;
    case NODE_STRUCT:       struct_declaration(g, node);   break;
    case NODE_ENUM:         enum_declaration(g, node);     break;
    default: /* missing */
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

ObjFunction* generate(Globals* globals, const Node* program, bool parsed, ErrorList* errors) {
    Heap*      heap  = globals->heap;
    Generator  g     = {.heap = heap, .globals = globals, .errors = errors, .had_error = !parsed};
    RootSource roots = {.mark = mark_generator_roots, .owner = &g};
    heap_add_roots(heap, &roots);
    globals_start(globals, program);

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
