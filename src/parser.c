#include "parser.h"
#include "object.h"
#include "compiler.h"
#ifdef DEBUG_PRINT_BYTECODE
#include "debug.h"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ── Forward declarations for parse functions referenced in the rules table ── */
static void parse_number(Parser* p, bool can_assign);
static void parse_grouping(Parser* p, bool can_assign);
static void parse_unary(Parser* p, bool can_assign);
static void parse_binary(Parser* p, bool can_assign);
static void parse_literal(Parser* p, bool can_assign);
static void parse_string(Parser* p, bool can_assign);
static void parse_variable(Parser* p, bool can_assign);
static void parse_and(Parser* p, bool can_assign);
static void parse_or(Parser* p, bool can_assign);
static void parse_function(Parser* p, bool can_assign);
static void parse_call(Parser* p, bool can_assign);
static void parse_if(Parser* p, bool can_assign);
static void parse_match(Parser* p, bool can_assign);
static void parse_list(Parser* p, bool can_assign);
static void parse_map(Parser* p, bool can_assign);
static void parse_index(Parser* p, bool can_assign);
static void parse_dot(Parser* p, bool can_assign);

/* ── Forward declarations for blocks, which expressions can contain ── */
static void block_body(Parser* p, bool want_value);
static void block(Parser* p, bool want_value);
static void required_block(Parser* p, bool want_value, const char* error_msg);

/* ── Pratt parser rules table (indexed by TokenType) ── */
static const ParseRule rules[] = {
    [TokenLeftParen]    = {parse_grouping, parse_call,   PREC_CALL},
    [TokenRightParen]   = {NULL,           NULL,         PREC_NONE},
    [TokenLeftBrace]    = {parse_map,      NULL,         PREC_NONE},
    [TokenRightBrace]   = {NULL,           NULL,         PREC_NONE},
    [TokenLeftBracket]  = {parse_list,     parse_index,  PREC_CALL},
    [TokenRightBracket] = {NULL,           NULL,         PREC_NONE},
    [TokenComma]        = {NULL,           NULL,         PREC_NONE},
    [TokenDot]          = {NULL,           parse_dot,    PREC_CALL},
    [TokenColon]        = {NULL,           NULL,         PREC_NONE},
    [TokenMinus]        = {parse_unary,    parse_binary, PREC_TERM},
    [TokenPlus]         = {NULL,           parse_binary, PREC_TERM},
    [TokenSemiColon]    = {NULL,           NULL,         PREC_NONE},
    [TokenSlash]        = {NULL,           parse_binary, PREC_FACTOR},
    [TokenStar]         = {NULL,           parse_binary, PREC_FACTOR},
    [TokenNot]          = {parse_unary,    NULL,         PREC_NONE},
    [TokenNotEqual]     = {NULL,           parse_binary, PREC_EQUALITY},
    [TokenEqual]        = {NULL,           NULL,         PREC_NONE},
    [TokenEqualEqual]   = {NULL,           parse_binary, PREC_EQUALITY},
    [TokenGreater]      = {NULL,           parse_binary, PREC_COMPARISON},
    [TokenGreaterEqual] = {NULL,           parse_binary, PREC_COMPARISON},
    [TokenLess]         = {NULL,           parse_binary, PREC_COMPARISON},
    [TokenLessEqual]    = {NULL,           parse_binary, PREC_COMPARISON},
    [TokenPipe]         = {NULL,           NULL,         PREC_NONE},
    [TokenFatArrow]     = {NULL,           NULL,         PREC_NONE},
    [TokenDotDot]       = {NULL,           NULL,         PREC_NONE},
    [TokenDotDotEqual]  = {NULL,           NULL,         PREC_NONE},
    [TokenIdentifier]   = {parse_variable, NULL,         PREC_NONE},
    [TokenString]       = {parse_string,   NULL,         PREC_NONE},
    [TokenNumber]       = {parse_number,   NULL,         PREC_NONE},
    [TokenAnd]          = {NULL,           parse_and,    PREC_AND},
    [TokenElse]         = {NULL,           NULL,         PREC_NONE},
    [TokenEnum]         = {NULL,           NULL,         PREC_NONE},
    [TokenFalse]        = {parse_literal,  NULL,         PREC_NONE},
    [TokenFor]          = {NULL,           NULL,         PREC_NONE},
    [TokenIf]           = {parse_if,       NULL,         PREC_NONE},
    [TokenIn]           = {NULL,           NULL,         PREC_NONE},
    [TokenMatch]        = {parse_match,    NULL,         PREC_NONE},
    [TokenNeeds]        = {NULL,           NULL,         PREC_NONE},
    [TokenNil]          = {parse_literal,  NULL,         PREC_NONE},
    [TokenOr]           = {NULL,           parse_or,     PREC_OR},
    [TokenReturn]       = {NULL,           NULL,         PREC_NONE},
    [TokenStruct]       = {NULL,           NULL,         PREC_NONE},
    [TokenTrue]         = {parse_literal,  NULL,         PREC_NONE},
    [TokenDef]          = {parse_function, NULL,         PREC_NONE},
    [TokenWhile]        = {NULL,           NULL,         PREC_NONE},
    [TokenError]        = {NULL,           NULL,         PREC_NONE},
    [TokenEof]          = {NULL,           NULL,         PREC_NONE},
};

/* For locals that a program can't use, because no identifier matches it. */
static const Token NO_NAME = {.type = TokenIdentifier, .start = "", .length = 0, .line = 0};
/* An ordinary name, except that a function with it as first parameter is called on a value. */
static const Token SELF = {.type = TokenIdentifier, .start = "self", .length = 4, .line = 0};

static const ParseRule* get_rule(TokenType type) { return &rules[type]; }

/* ── Error helpers ── */

static void error_at(Parser* p, Token* token, const char* msg) {
    if (p->panic_mode) return;
    p->panic_mode = true;
    fprintf(stderr, "[line %d] Error", token->line);
    if (token->type == TokenEof) {
        fprintf(stderr, " at end");
    } else if (token->type != TokenError) {
        fprintf(stderr, " at '%.*s'", token->length, token->start);
    }
    fprintf(stderr, ": %s\n", msg);
    p->had_error = true;
    DEBUG_BREAK();
}

static void error_at_current(Parser* p, const char* msg) { error_at(p, &p->current,  msg); }
static void error(Parser* p, const char* msg)             { error_at(p, &p->previous, msg); }

/* ── Public parser API ── */

void parser_init(Parser* p, Scanner* scanner, Heap* heap) {
    p->scanner    = scanner;
    p->compiler   = NULL;
    p->heap       = heap;
    p->current    = (Token){.type = TokenEof, .start = "", .length = 0, .line = 1};
    p->previous   = p->current;
    p->had_error  = false;
    p->panic_mode = false;
    p->brace_depth    = 0;
    p->nesting        = 0;
    p->header_nesting = -1;
}

static int nesting_change(TokenType type) {
    switch (type) {
    case TokenLeftParen:  case TokenLeftBracket:  case TokenLeftBrace:  return 1;
    case TokenRightParen: case TokenRightBracket: case TokenRightBrace: return -1;
    default:                                                            return 0;
    }
}

void parser_advance(Parser* p) {
    p->previous = p->current;
    p->nesting += nesting_change(p->previous.type);
    if (p->nesting < 0) p->nesting = 0; /* there was one too many */
    if (p->previous.type == TokenLeftBrace) p->brace_depth++;
    if (p->previous.type == TokenRightBrace && p->brace_depth > 0) p->brace_depth--;
    while (true) {
        p->current = scanner_scan_token(p->scanner);
        if (p->current.type != TokenError) break;
        error_at_current(p, p->current.start);
    }
}

void parser_consume(Parser* p, TokenType type, const char* msg) {
    if (p->current.type == type) { parser_advance(p); return; }
    error_at_current(p, msg);
}

bool parser_match(Parser* p, TokenType type) {
    if (p->current.type != type) return false;
    parser_advance(p);
    return true;
}

bool parser_has_error(Parser* p) { return p->had_error; }

static ByteCode* current_bytecode(Parser* p) { return &p->compiler->function->bytecode; }

void parser_begin_function(Parser* p, Compiler* compiler, ObjFunction* function) {
    compiler->enclosing   = p->compiler;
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

    p->compiler = compiler;
}

ObjFunction* parser_end_function(Parser* p) {
    ObjFunction* function = p->compiler->function;
#ifdef DEBUG_PRINT_BYTECODE
    if (!p->had_error) debug_disassemble_function(function);
#endif
    p->compiler = p->compiler->enclosing;
    return function;
}

/* ── Emit helpers ── */

void parser_emit_byte(Parser* p, u8 byte) {
    bytecode_write_byte(p->heap, current_bytecode(p), byte, p->previous.line);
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
    case OP_ENUM: case OP_VARIANT_VALUE:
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
    case OP_VARIANT: case OP_IS_VARIANT:
        return 0;
    }
    return 0;
}

void parser_emit_opcode(Parser* p, OpCode code) {
    bytecode_write_opcode(p->heap, current_bytecode(p), code, p->previous.line);
    p->compiler->stack_height += stack_effect(code);
}
void parser_emit_opcodes(Parser* p, OpCode c1, OpCode c2) {
    parser_emit_opcode(p, c1);
    parser_emit_opcode(p, c2);
}
/* Every call produces a value: nil unless the code returns something else. */
void parser_emit_return(Parser* p) { parser_emit_opcodes(p, OP_NIL, OP_RETURN); }

void parser_emit_opcode_and_operand(Parser* p, OpCode code, u8 operand) {
    parser_emit_opcode(p, code);
    parser_emit_byte(p, operand);
    if (code == OP_CALL || code == OP_SLIDE) p->compiler->stack_height -= operand;
}

/*
 * Returns the index of `value` in the constant table, adding it if needed.
 * Constant operands are a single byte, so equal constants share one slot and
 * running out of slots is a compile error. Every constant index must come from
 * here: casting an unchecked index to u8 would silently select another constant.
 */
static u8 make_constant(Parser* p, Value value) {
    const ValueArray* constants = &current_bytecode(p)->constants;
    for (int i = 0; i < constants->count; i++) {
        if (values_equal(constants->values[i], value)) return (u8)i;
    }
    if (constants->count > UINT8_MAX) {
        error(p, "Too many constants in one chunk");
        return 0;
    }
    return (u8)bytecode_add_constant(p->heap, current_bytecode(p), value);
}

void parser_emit_constant(Parser* p, Value value) {
    parser_emit_opcode_and_operand(p, OP_CONSTANT, make_constant(p, value));
}

/* The offset of a jump, for parser_patch_jump() to fill in. */
static int emit_jump_offset(Parser* p) {
    parser_emit_byte(p, 0xff);
    parser_emit_byte(p, 0xff);
    return current_bytecode(p)->count - 2;
}

int parser_emit_jump(Parser* p, OpCode opcode) {
    parser_emit_opcode(p, opcode);
    return emit_jump_offset(p);
}

void parser_emit_loop(Parser* p, int loop_start) {
    parser_emit_opcode(p, OP_LOOP);
    int offset = current_bytecode(p)->count - loop_start + 2;
    if (offset > UINT16_MAX) error(p, "Loop body too large");
    parser_emit_byte(p, (u8)((offset >> 8) & 0xff));
    parser_emit_byte(p, (u8)(offset & 0xff));
}

void parser_patch_jump(Parser* p, int offset) {
    int jump = current_bytecode(p)->count - offset - 2;
    if (jump > UINT16_MAX) error(p, "Too much code to jump over");
    current_bytecode(p)->code[offset]     = (u8)((jump >> 8) & 0xff);
    current_bytecode(p)->code[offset + 1] = (u8)(jump & 0xff);
}

/* ── Variable / scope helpers ── */

static u8 identifier_constant(Parser* p, Token* name) {
    return make_constant(p, OBJ_VAL(copy_string(p->heap, name->start, name->length)));
}

static bool identifiers_equal(const Token* a, const Token* b) {
    if (a->length != b->length) return false;
    return memcmp(a->start, b->start, (size_t)a->length) == 0;
}

static Local* find_local(Compiler* compiler, Token* name) {
    for (int i = compiler->local_count - 1; i >= 0; i--) {
        if (identifiers_equal(name, &compiler->locals[i].name)) return &compiler->locals[i];
    }
    return NULL;
}

/* Returns the local of `compiler` called `name`, or NULL if it has none. */
static Local* resolve_local(Parser* p, Compiler* compiler, Token* name) {
    Local* local = find_local(compiler, name);
    if (local != NULL && !local->initialized)
        error(p, "Can't read local variable in its own initializer.");
    return local;
}

/* Returns the index of the upvalue for a variable, adding it if needed. */
static int add_upvalue(Parser* p, Compiler* compiler, bool is_local, u8 index) {
    int count = compiler->function->upvalue_count;
    for (int i = 0; i < count; i++) {
        const UpvalueSource* upvalue = &compiler->upvalues[i];
        if (upvalue->is_local == is_local && upvalue->index == index) return i;
    }
    if (count == UPVALUES_MAX) {
        error(p, "Too many captured variables in function");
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
static int resolve_upvalue(Parser* p, Compiler* compiler, Token* name) {
    if (compiler->enclosing == NULL) return -1;
    Local* local = resolve_local(p, compiler->enclosing, name);
    if (local != NULL) {
        local->captured = true;
        return add_upvalue(p, compiler, true, (u8)local->slot);
    }
    int upvalue = resolve_upvalue(p, compiler->enclosing, name);
    return upvalue == -1 ? -1 : add_upvalue(p, compiler, false, (u8)upvalue);
}

static void mark_initialized(Parser* p) {
    p->compiler->locals[p->compiler->local_count - 1].initialized = true;
}

static void define_variable(Parser* p, u8 global) {
    if (p->compiler->scope_depth > 0) { mark_initialized(p); return; }
    parser_emit_opcode_and_operand(p, OP_DEFINE_GLOBAL, global);
}

/* Adds a local whose value will be the next one pushed. */
static void add_local(Parser* p, Token name) {
    if (p->compiler->local_count == LOCALS_MAX || p->compiler->stack_height > UINT8_MAX) {
        error(p, "Too many local variables in function");
        return;
    }
    Local* local = &p->compiler->locals[p->compiler->local_count++];
    local->name        = name;
    local->depth       = p->compiler->scope_depth;
    local->slot        = p->compiler->stack_height;
    local->initialized = false;
    local->captured    = false;
}

/* Adds a local without a name, for the next value pushed. */
static void hidden_local(Parser* p) {
    add_local(p, NO_NAME);
    mark_initialized(p);
}

/* Adds a local called like the last token, unless this is the top level. */
static void declare_variable(Parser* p) {
    if (p->compiler->scope_depth == 0) return;
    Token* name = &p->previous;
    for (int i = p->compiler->local_count - 1; i >= 0; i--) {
        Local* local = &p->compiler->locals[i];
        if (local->depth < p->compiler->scope_depth) break;
        if (identifiers_equal(name, &local->name))
            error(p, "Already variable with this name in this scope");
    }
    add_local(p, *name);
}

/* Declares a variable called like the last token. Returns the name's constant for a global. */
static u8 declared_name(Parser* p) {
    declare_variable(p);
    if (p->compiler->scope_depth > 0) return 0;
    return identifier_constant(p, &p->previous);
}

static u8 parse_variable_name(Parser* p, const char* error_msg) {
    parser_consume(p, TokenIdentifier, error_msg);
    return declared_name(p);
}

static void named_variable(Parser* p, Token name, bool can_assign) {
    OpCode       get_op, set_op;
    int          arg;
    const Local* local = resolve_local(p, p->compiler, &name);
    if (local != NULL) {
        arg    = local->slot;
        get_op = OP_GET_LOCAL;
        set_op = OP_SET_LOCAL;
    } else if ((arg = resolve_upvalue(p, p->compiler, &name)) != -1) {
        get_op = OP_GET_UPVALUE;
        set_op = OP_SET_UPVALUE;
    } else {
        arg    = identifier_constant(p, &name);
        get_op = OP_GET_GLOBAL;
        set_op = OP_SET_GLOBAL;
    }
    if (can_assign && parser_match(p, TokenEqual)) {
        parser_expression(p);
        parser_emit_opcode_and_operand(p, set_op, (u8)arg);
    } else {
        parser_emit_opcode_and_operand(p, get_op, (u8)arg);
    }
}

/* ── Expression parse functions ── */

/* Parses an expression whose first token has already been consumed. */
static void continue_expression(Parser* p, Precedence precedence) {
    ParseFn prefix = get_rule(p->previous.type)->prefix;
    if (prefix == NULL) { error(p, "Expect expression"); return; }

    bool can_assign = (precedence <= PREC_ASSIGNMENT);
    prefix(p, can_assign);

    while (precedence <= get_rule(p->current.type)->precedence) {
        parser_advance(p);
        ParseFn infix = get_rule(p->previous.type)->infix;
        infix(p, can_assign);
    }
    if (can_assign && parser_match(p, TokenEqual))
        error(p, "Invalid assignment target.");
}

void parser_parse_precedence(Parser* p, Precedence precedence) {
    if (p->current.type == TokenRightBrace) {
        /* Not consumed, because it still closes the block around this. */
        error_at_current(p, "Expect expression");
        return;
    }
    parser_advance(p);
    continue_expression(p, precedence);
}

void parser_expression(Parser* p) {
    parser_parse_precedence(p, PREC_ASSIGNMENT);
}

/* An expression that the '{' of a block follows. */
static void header_expression(Parser* p, Precedence precedence) {
    int outer         = p->header_nesting;
    p->header_nesting = p->nesting;
    parser_parse_precedence(p, precedence);
    p->header_nesting = outer;
}

static void parse_number(Parser* p, bool can_assign) {
    (void)can_assign;
    parser_emit_constant(p, NUMBER_VAL(strtod(p->previous.start, NULL)));
}

static void parse_grouping(Parser* p, bool can_assign) {
    (void)can_assign;
    parser_expression(p);
    parser_consume(p, TokenRightParen, "Expect ')' after expression");
}

static void parse_unary(Parser* p, bool can_assign) {
    (void)can_assign;
    TokenType op = p->previous.type;
    parser_parse_precedence(p, PREC_UNARY);
    switch (op) {
    case TokenMinus: parser_emit_opcode(p, OP_NEGATE); break;
    case TokenNot:   parser_emit_opcode(p, OP_NOT);    break;
    default:         break;
    }
}

static void parse_binary(Parser* p, bool can_assign) {
    (void)can_assign;
    TokenType        op   = p->previous.type;
    const ParseRule* rule = get_rule(op);
    parser_parse_precedence(p, (Precedence)(rule->precedence + 1));
    switch (op) {
    case TokenPlus:         parser_emit_opcode(p, OP_ADD);                      break;
    case TokenMinus:        parser_emit_opcode(p, OP_SUBTRACT);                 break;
    case TokenStar:         parser_emit_opcode(p, OP_MULTIPLY);                 break;
    case TokenSlash:        parser_emit_opcode(p, OP_DIVIDE);                   break;
    case TokenNotEqual:     parser_emit_opcodes(p, OP_EQUAL,   OP_NOT);         break;
    case TokenEqualEqual:   parser_emit_opcode(p, OP_EQUAL);                    break;
    case TokenGreater:      parser_emit_opcode(p, OP_GREATER);                  break;
    case TokenLess:         parser_emit_opcode(p, OP_LESS);                     break;
    case TokenGreaterEqual: parser_emit_opcodes(p, OP_LESS,    OP_NOT);         break;
    case TokenLessEqual:    parser_emit_opcodes(p, OP_GREATER, OP_NOT);         break;
    default:                break;
    }
}

static void parse_literal(Parser* p, bool can_assign) {
    (void)can_assign;
    switch (p->previous.type) {
    case TokenTrue:  parser_emit_opcode(p, OP_TRUE);  break;
    case TokenFalse: parser_emit_opcode(p, OP_FALSE); break;
    case TokenNil:   parser_emit_opcode(p, OP_NIL);   break;
    default:         break;
    }
}

static void parse_string(Parser* p, bool can_assign) {
    (void)can_assign;
    parser_emit_constant(p,
        OBJ_VAL(copy_string(p->heap, p->previous.start + 1, p->previous.length - 2)));
}

/* The rest of `Name { field: value, ... }`, from '{'. */
static void struct_value(Parser* p) {
    parser_advance(p);
    parser_emit_opcode(p, OP_NEW);
    while (p->current.type != TokenRightBrace) {
        parser_consume(p, TokenIdentifier, "Expect field name");
        u8 field = identifier_constant(p, &p->previous);
        parser_consume(p, TokenColon, "Expect ':' after field name");
        parser_expression(p);
        parser_emit_opcode_and_operand(p, OP_INIT_FIELD, field);
        if (!parser_match(p, TokenComma)) break;
    }
    parser_consume(p, TokenRightBrace, "Expect ',' or '}' after field value");
    parser_emit_opcode(p, OP_NEW_DONE);
}

static void parse_variable(Parser* p, bool can_assign) {
    const char* name = p->previous.start;
    named_variable(p, p->previous, can_assign);
    if (p->previous.start != name) return; /* it was an assignment */
    if (p->current.type == TokenLeftBrace && p->nesting > p->header_nesting) struct_value(p);
}

static void parse_and(Parser* p, bool can_assign) {
    (void)can_assign;
    int end_jump = parser_emit_jump(p, OP_JMP_IF_FALSE);
    parser_emit_opcode(p, OP_POP);
    parser_parse_precedence(p, PREC_AND);
    parser_patch_jump(p, end_jump);
}

static void parse_or(Parser* p, bool can_assign) {
    (void)can_assign;
    int else_jump = parser_emit_jump(p, OP_JMP_IF_FALSE);
    int end_jump  = parser_emit_jump(p, OP_JMP);
    parser_patch_jump(p, else_jump);
    parser_emit_opcode(p, OP_POP);
    parser_parse_precedence(p, PREC_OR);
    parser_patch_jump(p, end_jump);
}

/* The rest of a call, after '('. Returns the number of arguments. */
static u8 arguments(Parser* p) {
    int arg_count = 0;
    if (p->current.type != TokenRightParen) {
        do {
            if (arg_count == UINT8_MAX) error_at_current(p, "Can't have more than 255 arguments");
            parser_expression(p);
            arg_count++;
        } while (parser_match(p, TokenComma));
    }
    parser_consume(p, TokenRightParen, "Expect ')' after arguments");
    return (u8)arg_count;
}

static void parse_call(Parser* p, bool can_assign) {
    (void)can_assign;
    parser_emit_opcode_and_operand(p, OP_CALL, arguments(p));
}

static void parse_dot(Parser* p, bool can_assign) {
    parser_consume(p, TokenIdentifier, "Expect a field or method name after '.'");
    u8 name = identifier_constant(p, &p->previous);
    if (can_assign && parser_match(p, TokenEqual)) {
        parser_expression(p);
        parser_emit_opcode_and_operand(p, OP_SET_FIELD, name);
    } else if (parser_match(p, TokenLeftParen)) {
        u8 arg_count = arguments(p);
        parser_emit_opcode_and_operand(p, OP_INVOKE, name);
        parser_emit_byte(p, arg_count);
        p->compiler->stack_height -= arg_count;
    } else {
        parser_emit_opcode_and_operand(p, OP_GET_FIELD, name);
    }
}

/* ── Lists and maps ── */

/* The elements are added one by one, so their number isn't limited by an operand. */
static void parse_list(Parser* p, bool can_assign) {
    (void)can_assign;
    parser_emit_opcode(p, OP_LIST);
    while (p->current.type != TokenRightBracket) {
        parser_expression(p);
        parser_emit_opcode(p, OP_LIST_ADD);
        if (!parser_match(p, TokenComma)) break;
    }
    parser_consume(p, TokenRightBracket, "Expect ',' or ']' after list element");
}

static void parse_map(Parser* p, bool can_assign) {
    (void)can_assign;
    parser_emit_opcode(p, OP_MAP);
    while (p->current.type != TokenRightBrace) {
        parser_expression(p);
        parser_consume(p, TokenColon, "Expect ':' after map key");
        parser_expression(p);
        parser_emit_opcode(p, OP_MAP_ADD);
        if (!parser_match(p, TokenComma)) break;
    }
    parser_consume(p, TokenRightBrace, "Expect ',' or '}' after map value");
}

static void parse_index(Parser* p, bool can_assign) {
    parser_expression(p);
    parser_consume(p, TokenRightBracket, "Expect ']' after list position or map key");
    if (can_assign && parser_match(p, TokenEqual)) {
        parser_expression(p);
        parser_emit_opcode(p, OP_SET_INDEX);
    } else {
        parser_emit_opcode(p, OP_GET_INDEX);
    }
}

/* ── Scope helpers ── */

static void begin_scope(Parser* p) { p->compiler->scope_depth++; }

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
static void close_captured(Parser* p, int first) {
    if (any_captured(p->compiler, first))
        parser_emit_opcode_and_operand(p, OP_CLOSE_UPVALUES, (u8)p->compiler->locals[first].slot);
}

/* Drops the scope's locals. With `keep_top`, the value above them stays. */
static void end_scope(Parser* p, bool keep_top) {
    Compiler* compiler = p->compiler;
    int       first    = compiler->local_count;
    compiler->scope_depth--;
    while (compiler->locals[first - 1].depth > compiler->scope_depth) first--;

    int count = compiler->local_count - first;
    if (count == 0) return;
    close_captured(p, first);
    compiler->local_count = first;
    if (keep_top) {
        parser_emit_opcode_and_operand(p, OP_SLIDE, (u8)count);
    } else {
        while (count-- > 0) parser_emit_opcode(p, OP_POP);
    }
}

/* ── if ── */

/* Everything after 'if'. Leaves one value: that of the branch taken, or nil. */
static void if_expression(Parser* p) {
    header_expression(p, PREC_ASSIGNMENT);
    int then_jump = parser_emit_jump(p, OP_JMP_IF_FALSE);
    int height    = p->compiler->stack_height; /* with the condition on top, in both branches */
    parser_emit_opcode(p, OP_POP);
    required_block(p, true, "Expect '{' after condition");
    int else_jump = parser_emit_jump(p, OP_JMP);

    parser_patch_jump(p, then_jump);
    p->compiler->stack_height = height;
    parser_emit_opcode(p, OP_POP);
    if (!parser_match(p, TokenElse)) {
        parser_emit_opcode(p, OP_NIL);
    } else if (parser_match(p, TokenIf)) {
        if_expression(p);
    } else {
        required_block(p, true, "Expect '{' after else");
    }
    parser_patch_jump(p, else_jump);
}

static void parse_if(Parser* p, bool can_assign) {
    (void)can_assign;
    if_expression(p);
}

/* ── match ── */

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
static void jump_list_emit(Parser* p, JumpList* list, OpCode opcode) {
    if (list->count == list->capacity) {
        int old        = list->capacity;
        list->capacity = GROW_CAPACITY(old);
        list->jumps    = GROW_ARRAY(p->heap, Jump, list->jumps, old, list->capacity);
    }
    int offset = parser_emit_jump(p, opcode);
    list->jumps[list->count++] = (Jump){.offset = offset, .height = p->compiler->stack_height};
}

static void jump_list_free(Parser* p, JumpList* list) {
    FREE_ARRAY(p->heap, Jump, list->jumps, list->capacity);
    *list = (JumpList){0};
}

/* Points every jump at the current position, and empties the list. */
static void jump_list_patch(Parser* p, JumpList* list) {
    for (int i = 0; i < list->count; i++) parser_patch_jump(p, list->jumps[i].offset);
    jump_list_free(p, list);
}

static void drop_to(Parser* p, int height) {
    while (p->compiler->stack_height > height) parser_emit_opcode(p, OP_POP);
}

/*
 * Points the jumps from index `first` on at code that drops everything above
 * `height`, and removes them from the list. The code is a row of OP_POPs, which
 * each jump enters where the stack is as high as it was at the jump. With
 * `captured`, variables above `height` were captured before the last of the jumps.
 */
static void jump_list_drop(Parser* p, JumpList* list, int first, int height, bool captured) {
    int top = height;
    for (int i = first; i < list->count; i++) {
        if (list->jumps[i].height > top) top = list->jumps[i].height;
    }
    int close_at = captured ? list->jumps[list->count - 1].height : -1;

    for (p->compiler->stack_height = top; p->compiler->stack_height > height;) {
        int here = p->compiler->stack_height;
        for (int i = first; i < list->count; i++) {
            if (list->jumps[i].height == here) parser_patch_jump(p, list->jumps[i].offset);
        }
        if (here == close_at) parser_emit_opcode_and_operand(p, OP_CLOSE_UPVALUES, (u8)height);
        parser_emit_opcode(p, OP_POP);
    }
    list->count = first;
}

/* Takes the bool on top of the stack, and jumps to `fails` if it is false. */
static void continue_if_true(Parser* p, JumpList* fails) {
    jump_list_emit(p, fails, OP_JMP_IF_FALSE);
    parser_emit_opcode(p, OP_POP);
}

static bool at_number(Parser* p) {
    return p->current.type == TokenNumber || p->current.type == TokenMinus;
}

static Value number_pattern(Parser* p) {
    bool negative = parser_match(p, TokenMinus);
    parser_consume(p, TokenNumber, "Expect a number");
    double number = strtod(p->previous.start, NULL);
    return NUMBER_VAL(negative ? 0 - number : number); /* 0 - 0 avoids a negative zero */
}

/* The rest of a range, from '..' or '..='. `low` is nil for an open start. */
static void range_pattern(Parser* p, Value low) {
    bool inclusive = p->current.type == TokenDotDotEqual;
    parser_advance(p);
    Value high = NIL_VAL;
    if (at_number(p)) {
        high = number_pattern(p);
    } else if (inclusive || IS_NIL(low)) {
        error_at_current(p, inclusive ? "Expect a number after '..='" : "Expect a number after '..'");
    }
    parser_emit_constant(p, low);
    parser_emit_constant(p, high);
    parser_emit_opcode_and_operand(p, OP_IN_RANGE, inclusive);
}

static bool at_range(Parser* p) {
    return p->current.type == TokenDotDot || p->current.type == TokenDotDotEqual;
}

/* Compiles one pattern without a name: [subject] -> [subject, bool]. */
static void simple_pattern(Parser* p) {
    if (at_range(p)) {
        range_pattern(p, NIL_VAL);
        return;
    }
    if (at_number(p)) {
        Value number = number_pattern(p);
        if (at_range(p)) {
            range_pattern(p, number);
            return;
        }
        parser_emit_opcode(p, OP_DUP);
        parser_emit_constant(p, number);
        parser_emit_opcode(p, OP_EQUAL);
        return;
    }
    switch (p->current.type) {
    case TokenString: case TokenTrue: case TokenFalse: case TokenNil:
        parser_emit_opcode(p, OP_DUP);
        parser_parse_precedence(p, PREC_PRIMARY);
        parser_emit_opcode(p, OP_EQUAL);
        if (at_range(p)) error_at_current(p, "Ranges fit only numbers");
        break;
    default:
        error_at_current(p, "Expect a pattern");
    }
}

#define NAME_WITH_PIPE    "A name fits anything, so it can't be combined with '|'"
#define NAMES_INSIDE_PIPE "A pattern with '|' can't introduce names"

/*
 * Reads a name, if one is next. Returns whether it is a pattern by itself, which
 * fits anything. If not, it was that of an enum, and '.' is next.
 */
static bool match_bare_name(Parser* p) {
    return parser_match(p, TokenIdentifier) && p->current.type != TokenDot;
}

static bool is_underscore(const Token* name) { return name->length == 1 && name->start[0] == '_'; }

static bool any_named(const Compiler* compiler, int first) {
    for (int i = first; i < compiler->local_count; i++) {
        if (compiler->locals[i].name.length > 0) return true;
    }
    return false;
}

static void pattern(Parser* p, JumpList* fails, bool in_pipe);

/*
 * One place in the brackets of a variant pattern. What the variant holds there is
 * pushed as a local, unless the pattern is '_'. `variant` is the variant's slot.
 */
static void variant_place(Parser* p, JumpList* fails, bool in_pipe, int variant, u8 position) {
    bool bare = match_bare_name(p);
    if (bare) {
        if (p->current.type == TokenPipe) error_at_current(p, NAME_WITH_PIPE);
        if (is_underscore(&p->previous)) return;
        if (in_pipe) error(p, NAMES_INSIDE_PIPE);
        declare_variable(p);
        mark_initialized(p);
    } else {
        hidden_local(p);
    }
    /* No more than 255, because everything above the variant is a local. */
    int distance = p->compiler->stack_height - 1 - variant;
    parser_emit_opcode_and_operand(p, OP_VARIANT_VALUE, (u8)distance);
    parser_emit_byte(p, position);
    if (!bare) pattern(p, fails, in_pipe);
}

/* The rest of `Enum.variant` or `Enum.variant(pattern, ...)`, from '.'. */
static void variant_pattern(Parser* p, JumpList* fails, bool in_pipe) {
    int variant = p->compiler->stack_height - 1;
    named_variable(p, p->previous, false);
    parser_advance(p);
    parser_consume(p, TokenIdentifier, "Expect variant name after '.'");
    parser_emit_opcode_and_operand(p, OP_IS_VARIANT, identifier_constant(p, &p->previous));
    int count_offset = current_bytecode(p)->count;
    parser_emit_byte(p, 0);
    continue_if_true(p, fails);
    if (!parser_match(p, TokenLeftParen)) return;

    int count = 0;
    do {
        if (count == UINT8_MAX) {
            error_at_current(p, "Can't have more than 255 values in a variant");
            break;
        }
        variant_place(p, fails, in_pipe, variant, (u8)count++);
    } while (parser_match(p, TokenComma));
    parser_consume(p, TokenRightParen, "Expect ',' or ')' in pattern");
    current_bytecode(p)->code[count_offset] = (u8)count;
}

/* A pattern without '|', whose name has been read if it starts with one. */
static void single_pattern(Parser* p, JumpList* fails, bool in_pipe) {
    if (p->previous.type == TokenIdentifier && p->current.type == TokenDot) {
        variant_pattern(p, fails, in_pipe);
    } else {
        simple_pattern(p);
        continue_if_true(p, fails);
    }
}

/*
 * One or more patterns separated by '|', for the value on top of the stack, after
 * match_bare_name(). If one fits, the code goes on, with the pattern's locals
 * above the value. If not, it jumps to `fails`, with any number of them there.
 * `in_pipe` tells that this is inside a pattern with '|', so it can't have names.
 */
static void pattern(Parser* p, JumpList* fails, bool in_pipe) {
    Compiler* compiler    = p->compiler;
    int       height      = compiler->stack_height;
    int       first_local = compiler->local_count;
    int       first_fail  = fails->count;

    single_pattern(p, fails, in_pipe);
    if (p->current.type != TokenPipe) return;
    if (any_named(compiler, first_local)) error_at_current(p, NAMES_INSIDE_PIPE);

    JumpList fits = {0};
    while (parser_match(p, TokenPipe)) {
        drop_to(p, height);
        compiler->local_count = first_local;
        jump_list_emit(p, &fits, OP_JMP);
        jump_list_drop(p, fails, first_fail, height, false);
        if (match_bare_name(p)) {
            error(p, NAME_WITH_PIPE);
            break;
        }
        single_pattern(p, fails, true);
    }
    drop_to(p, height);
    compiler->local_count = first_local;
    jump_list_patch(p, &fits);
}

/*
 * Compiles `pattern => value` or `pattern if condition => value`, with the
 * subject on top of the stack. If the arm fits, its value replaces the subject
 * and a jump is added to `ends`. If not, the subject is left for the next arm.
 * Returns whether the arm fits anything, so that no other arm can follow.
 */
static bool match_arm(Parser* p, JumpList* ends) {
    Compiler* compiler = p->compiler;
    int       height   = compiler->stack_height;
    int       first    = compiler->local_count;
    JumpList  fails    = {0};

    begin_scope(p);
    bool fits_all = match_bare_name(p);
    if (fits_all) {
        if (!is_underscore(&p->previous)) {
            /* A copy, so that changing the name leaves the subject alone. */
            declare_variable(p);
            parser_emit_opcode(p, OP_DUP);
            mark_initialized(p);
        }
        if (p->current.type == TokenPipe) error_at_current(p, NAME_WITH_PIPE);
    } else {
        pattern(p, &fails, false);
    }

    if (parser_match(p, TokenIf)) {
        parser_expression(p);
        continue_if_true(p, &fails);
        fits_all = false;
    }
    bool captured = any_captured(compiler, first); /* by the condition, so even if the arm fails */

    parser_consume(p, TokenFatArrow, "Expect '=>' after pattern");
    bool is_block = parser_match(p, TokenLeftBrace);
    if (is_block) block(p, true);
    else          parser_expression(p);
    end_scope(p, true);
    parser_emit_opcode_and_operand(p, OP_SLIDE, 1); /* the subject */
    jump_list_emit(p, ends, OP_JMP);

    jump_list_drop(p, &fails, 0, height, captured);
    jump_list_free(p, &fails);

    if (!parser_match(p, TokenComma) && !is_block && p->current.type != TokenRightBrace)
        error_at_current(p, "Expect ',' between match arms");
    return fits_all;
}

/* Everything after 'match'. Leaves one value: that of the first arm that fits. */
static void match_expression(Parser* p) {
    int      line     = p->previous.line;
    JumpList ends     = {0};
    bool     fits_all = false;

    header_expression(p, PREC_ASSIGNMENT);
    int height = p->compiler->stack_height;
    parser_consume(p, TokenLeftBrace, "Expect '{' after match value");

    while (p->current.type != TokenRightBrace && p->current.type != TokenEof && !p->panic_mode) {
        if (fits_all) {
            error_at_current(p, "This can't be reached, because the arm above fits anything");
            break;
        }
        fits_all = match_arm(p, &ends);
    }
    parser_consume(p, TokenRightBrace, "Expect '}' after match arms");

    if (!fits_all) bytecode_write_opcode(p->heap, current_bytecode(p), OP_NO_MATCH, line);
    jump_list_patch(p, &ends);
    p->compiler->stack_height = height; /* the result took the subject's place */
}

static void parse_match(Parser* p, bool can_assign) {
    (void)can_assign;
    match_expression(p);
}

/* ── Functions ── */

static void parameters(Parser* p) {
    parser_consume(p, TokenLeftParen, "Expect '(' before parameters");
    if (p->current.type != TokenRightParen) {
        do {
            if (p->compiler->function->arity == UINT8_MAX)
                error_at_current(p, "Can't have more than 255 parameters");
            bool first = p->compiler->function->arity++ == 0;
            parse_variable_name(p, "Expect parameter name");
            if (first) p->compiler->function->has_self = identifiers_equal(&p->previous, &SELF);
            mark_initialized(p);
            p->compiler->stack_height++; /* the caller has already pushed the argument */
        } while (parser_match(p, TokenComma));
    }
    parser_consume(p, TokenRightParen, "Expect ')' after parameters");
}

/* The rest of `needs condition`. The error message quotes the condition as written. */
static void needs_clause(Parser* p) {
    const char* start = p->current.start;
    header_expression(p, PREC_OR); /* no assignment: the '=' of a body can follow */
    if (p->panic_mode) return;
    int length = (int)(p->previous.start + p->previous.length - start);
    parser_emit_opcode_and_operand(p, OP_NEEDS,
                                   make_constant(p, OBJ_VAL(copy_string(p->heap, start, length))));
}

/* Pushes a closure of a function that has just been compiled. */
static void emit_closure(Parser* p, ObjFunction* fn, const Compiler* compiler) {
    parser_emit_opcode_and_operand(p, OP_CLOSURE, make_constant(p, OBJ_VAL(fn)));
    for (int i = 0; i < fn->upvalue_count; i++) {
        parser_emit_byte(p, compiler->upvalues[i].is_local);
        parser_emit_byte(p, compiler->upvalues[i].index);
    }
}

/*
 * Compiles the parameters and body of a function, and pushes a closure of it.
 * `name` is NULL for a function without one. The body is `= expression` or a
 * block. Returns whether it was a block, which needs no ';' after it.
 */
static bool function(Parser* p, const Token* name) {
    ObjFunction* fn = new_function(p->heap);
    Compiler     compiler;
    parser_begin_function(p, &compiler, fn);
    /* Only now, because from here on a garbage collection knows about the function. */
    if (name != NULL) fn->name = copy_string(p->heap, name->start, name->length);

    begin_scope(p);
    parameters(p);
    if (parser_match(p, TokenNeeds)) needs_clause(p);

    bool is_block = false;
    if (parser_match(p, TokenEqual)) {
        parser_expression(p);
        parser_emit_opcode(p, OP_RETURN);
    } else if (parser_match(p, TokenLeftBrace)) {
        is_block = true;
        block_body(p, true);
        parser_emit_opcode(p, OP_RETURN);
    } else {
        error_at_current(p, "Expect '=' or '{' before function body");
    }

    /* OP_RETURN drops the whole frame, so the scope needs no end_scope(). */
    parser_end_function(p);
    emit_closure(p, fn, &compiler);
    return is_block;
}

static void parse_function(Parser* p, bool can_assign) {
    (void)can_assign;
    function(p, NULL);
}

/* ── Statements ── */

/* A statement ends with ';', which the last one in a block can leave out. */
static void end_statement(Parser* p, const char* error_msg) {
    if (p->current.type == TokenRightBrace && p->compiler->scope_depth > 0) return;
    parser_consume(p, TokenSemiColon, error_msg);
}

static void return_statement(Parser* p) {
    if (p->compiler->enclosing == NULL) error(p, "Can't return from top-level code");
    if (p->current.type == TokenSemiColon || p->current.type == TokenRightBrace)
        parser_emit_opcode(p, OP_NIL);
    else
        parser_expression(p);
    end_statement(p, "Expect ';' after return value");
    parser_emit_opcode(p, OP_RETURN);
}

static void while_statement(Parser* p) {
    int loop_start = current_bytecode(p)->count;
    header_expression(p, PREC_ASSIGNMENT);
    int exit_jump = parser_emit_jump(p, OP_JMP_IF_FALSE);
    int height    = p->compiler->stack_height; /* with the condition on top */
    parser_emit_opcode(p, OP_POP);

    required_block(p, false, "Expect '{' after condition");
    parser_emit_loop(p, loop_start);

    parser_patch_jump(p, exit_jump);
    p->compiler->stack_height = height;
    parser_emit_opcode(p, OP_POP);
}

/* The rest of `def name = value;`, after the name. */
static void variable_declaration(Parser* p, u8 global) {
    if (parser_match(p, TokenEqual)) {
        parser_expression(p);
    } else {
        parser_emit_opcode(p, OP_NIL);
    }
    parser_consume(p, TokenSemiColon, "Expect ';' after variable declaration");
    define_variable(p, global);
}

/* `(params) = value;` or `(params) { ... }`, after the name. */
static void named_function(Parser* p, const Token* name) {
    if (function(p, name))
        parser_match(p, TokenSemiColon); /* optional after a block */
    else
        parser_consume(p, TokenSemiColon, "Expect ';' after function body");
}

static void function_declaration(Parser* p, u8 global) {
    Token name = p->previous;
    /* The body can use the name to recurse: it only runs once the variable has its value. */
    if (p->compiler->scope_depth > 0) mark_initialized(p);
    named_function(p, &name);
    define_variable(p, global);
}

/* The rest of `def Name.method(params) ...`, from '.'. */
static void method_declaration(Parser* p, Token type) {
    parser_advance(p);
    named_variable(p, type, false);
    parser_consume(p, TokenIdentifier, "Expect method name after '.'");
    u8    method = identifier_constant(p, &p->previous);
    Token name   = type; /* `Name.method` as written, for stack traces */
    name.length  = (int)(p->previous.start + p->previous.length - type.start);
    named_function(p, &name);
    parser_emit_opcode_and_operand(p, OP_METHOD, method);
}

static void def_declaration(Parser* p) {
    parser_consume(p, TokenIdentifier, "Expect variable name.");
    if (p->current.type == TokenDot) {
        method_declaration(p, p->previous);
        return;
    }
    u8 global = declared_name(p);
    if (p->current.type == TokenLeftParen)
        function_declaration(p, global);
    else
        variable_declaration(p, global);
}

/* Reports an error if the last token is one of the `count` names. */
static void check_new_name(Parser* p, const Token* names, int count, const char* error_msg) {
    for (int i = 0; i < count; i++) {
        if (identifiers_equal(&p->previous, &names[i])) error(p, error_msg);
    }
}

/*
 * The fields of a struct, from '{'. Compiles and pushes the closure that gives a
 * new value its defaults, and adds the names to `fields`, which has room for
 * UINT8_MAX. Returns how many there are.
 */
static int struct_fields(Parser* p, const Token* name, Token* fields, bool* has_default) {
    int          count = 0;
    ObjFunction* fn    = new_function(p->heap);
    Compiler     compiler;
    parser_begin_function(p, &compiler, fn);
    fn->name  = copy_string(p->heap, name->start, name->length);
    fn->arity = 1;
    begin_scope(p);
    hidden_local(p); /* the new value */
    compiler.stack_height++;

    parser_consume(p, TokenLeftBrace, "Expect '{' after struct name");
    while (p->current.type != TokenRightBrace) {
        parser_consume(p, TokenIdentifier, "Expect field name");
        if (p->panic_mode) break;
        Token field = p->previous;
        check_new_name(p, fields, count, "This struct already has a field with this name");
        if (count == UINT8_MAX) {
            error(p, "Can't have more than 255 fields");
            break;
        }
        fields[count]      = field;
        has_default[count] = parser_match(p, TokenEqual);
        if (has_default[count++]) {
            u8 constant = identifier_constant(p, &field);
            parser_emit_opcode_and_operand(p, OP_DEFAULT, constant);
            int skip = emit_jump_offset(p);
            parser_expression(p);
            parser_emit_opcode_and_operand(p, OP_INIT_FIELD, constant);
            parser_patch_jump(p, skip);
        }
        if (!parser_match(p, TokenComma)) break;
    }
    parser_consume(p, TokenRightBrace, "Expect ',' or '}' after field");
    parser_emit_opcode(p, OP_RETURN);
    parser_end_function(p);
    emit_closure(p, fn, &compiler);
    return count;
}

static void struct_declaration(Parser* p) {
    Token fields[UINT8_MAX];
    bool  has_default[UINT8_MAX];
    u8    global = parse_variable_name(p, "Expect struct name");
    Token name   = p->previous;
    /* As in a function, the defaults and methods can use the name. */
    if (p->compiler->scope_depth > 0) mark_initialized(p);

    int count = struct_fields(p, &name, fields, has_default);
    parser_emit_opcode_and_operand(p, OP_STRUCT, identifier_constant(p, &name));
    for (int i = 0; i < count; i++) {
        parser_emit_opcode_and_operand(p, OP_FIELD, identifier_constant(p, &fields[i]));
        parser_emit_byte(p, has_default[i]);
    }
    define_variable(p, global);
}

/*
 * The names of what a variant holds, after '('. They only document the enum, so
 * all that is kept is how many there are, which this returns.
 */
static u8 variant_values(Parser* p) {
    Token names[UINT8_MAX];
    int   count = 0;
    do {
        if (count == UINT8_MAX) {
            error_at_current(p, "Can't have more than 255 values in a variant");
            break;
        }
        parser_consume(p, TokenIdentifier, "Expect value name");
        if (p->panic_mode) break;
        check_new_name(p, names, count, "This variant already has a value with this name");
        names[count++] = p->previous;
    } while (parser_match(p, TokenComma));
    parser_consume(p, TokenRightParen, "Expect ',' or ')' after value name");
    return (u8)count;
}

static void enum_declaration(Parser* p) {
    Token variants[UINT8_MAX];
    int   count  = 0;
    u8    global = parse_variable_name(p, "Expect enum name");
    parser_emit_opcode_and_operand(p, OP_ENUM, identifier_constant(p, &p->previous));

    parser_consume(p, TokenLeftBrace, "Expect '{' after enum name");
    while (p->current.type != TokenRightBrace) {
        parser_consume(p, TokenIdentifier, "Expect variant name");
        if (p->panic_mode) break;
        check_new_name(p, variants, count, "This enum already has a variant with this name");
        if (count == UINT8_MAX) {
            error(p, "Can't have more than 255 variants");
            break;
        }
        variants[count++] = p->previous;
        u8 name           = identifier_constant(p, &p->previous);
        u8 value_count    = parser_match(p, TokenLeftParen) ? variant_values(p) : 0;
        parser_emit_opcode_and_operand(p, OP_VARIANT, name);
        parser_emit_byte(p, value_count);
        if (!parser_match(p, TokenComma)) break;
    }
    parser_consume(p, TokenRightBrace, "Expect ',' or '}' after variant");
    define_variable(p, global);
}

/* The rest of `for name in list { ... }`, from 'in'. The caller has begun a scope. */
static void for_in_loop(Parser* p, bool brackets) {
    Token name = p->previous;
    parser_advance(p);

    hidden_local(p); /* the list or map */
    parser_expression(p);
    hidden_local(p); /* the position in it */
    parser_emit_constant(p, NUMBER_VAL(0));
    if (brackets) parser_consume(p, TokenRightParen, "Expect ')' after for clauses.");

    int loop_start = current_bytecode(p)->count;
    int height     = p->compiler->stack_height;
    begin_scope(p); /* for each pass, so that each has its own variable */
    add_local(p, name);
    int exit_jump = parser_emit_jump(p, OP_FOR_NEXT);
    mark_initialized(p);
    required_block(p, false, "Expect '{' after for clauses");
    end_scope(p, false);
    parser_emit_loop(p, loop_start);

    parser_patch_jump(p, exit_jump);
    p->compiler->stack_height = height;
}

/*
 * `for name in list { ... }` or `for start; condition; step { ... }`, where each
 * of the three can be empty. An opening '(' always counts as brackets around all
 * of it.
 */
static void for_loop(Parser* p) {
    int first = p->compiler->local_count;
    begin_scope(p);
    bool brackets = parser_match(p, TokenLeftParen);

    if (parser_match(p, TokenSemiColon)) {
        /* no initializer */
    } else if (parser_match(p, TokenDef)) {
        variable_declaration(p, parse_variable_name(p, "Expect variable name."));
    } else {
        if (parser_match(p, TokenIdentifier)) {
            if (p->current.type == TokenIn) {
                for_in_loop(p, brackets);
                end_scope(p, false);
                return;
            }
            continue_expression(p, PREC_ASSIGNMENT);
        } else {
            parser_expression(p);
        }
        parser_consume(p, TokenSemiColon, "Expect ';' after loop initializer");
        parser_emit_opcode(p, OP_POP);
    }

    int loop_start = current_bytecode(p)->count;
    int exit_jump  = -1;
    int height     = p->compiler->stack_height;

    if (!parser_match(p, TokenSemiColon)) {
        parser_expression(p);
        parser_consume(p, TokenSemiColon, "Expect ';' after loop condition");
        exit_jump = parser_emit_jump(p, OP_JMP_IF_FALSE);
        parser_emit_opcode(p, OP_POP);
    }

    if (p->current.type != (brackets ? TokenRightParen : TokenLeftBrace)) {
        int body_jump       = parser_emit_jump(p, OP_JMP);
        int increment_start = current_bytecode(p)->count;
        parser_expression(p);
        parser_emit_opcode(p, OP_POP);
        parser_emit_loop(p, loop_start);
        loop_start = increment_start;
        parser_patch_jump(p, body_jump);
    }
    if (brackets) parser_consume(p, TokenRightParen, "Expect ')' after for clauses.");

    required_block(p, false, "Expect '{' after for clauses");
    /*
     * Functions keep this pass's loop variable. The slot still has its value, so
     * from here on it serves as a new variable for the step and the next pass.
     */
    close_captured(p, first);
    parser_emit_loop(p, loop_start);

    if (exit_jump != -1) {
        parser_patch_jump(p, exit_jump);
        p->compiler->stack_height = height + 1; /* with the condition on top */
        parser_emit_opcode(p, OP_POP);
    }
    end_scope(p, false);
}

static void for_statement(Parser* p) {
    int outer         = p->header_nesting;
    p->header_nesting = p->nesting;
    for_loop(p);
    p->header_nesting = outer;
}

static bool starts_statement(TokenType type) {
    switch (type) {
    case TokenStruct: case TokenEnum: case TokenDef: case TokenFor: case TokenIf:
    case TokenMatch: case TokenWhile: case TokenReturn:
        return true;
    default:
        return false;
    }
}

/*
 * After an error, skips to where the next statement probably starts. `depth` is
 * the brace depth the failed statement began at: braces opened inside it are
 * skipped whole, and the one closing the block around it is left alone.
 */
static void synchronize(Parser* p, int depth) {
    bool closed = false; /* whether a '}' that may end the statement was just skipped */
    while (p->current.type != TokenEof) {
        if (p->brace_depth <= depth) {
            if (closed || p->previous.type == TokenSemiColon) break;
            if (p->current.type == TokenRightBrace && depth > 0) break;
            if (starts_statement(p->current.type)) break;
        }
        parser_advance(p);
        closed = p->previous.type == TokenRightBrace && p->current.type != TokenElse &&
                 p->current.type != TokenSemiColon;
    }
    p->panic_mode = false;
}

/*
 * Compiles one statement or declaration. Returns whether it left a value on the
 * stack, which the caller either pops or uses as the value of the block.
 */
static bool statement(Parser* p) {
    int  depth       = p->brace_depth;
    int  height      = p->compiler->stack_height;
    int  local_count = p->compiler->local_count;
    bool has_value   = false;

    if (parser_match(p, TokenDef)) {
        if (p->current.type == TokenLeftParen) { /* a function without a name is a value */
            continue_expression(p, PREC_ASSIGNMENT);
            end_statement(p, "Expect ';' after expression");
            has_value = true;
        } else {
            def_declaration(p);
        }
    } else if (parser_match(p, TokenStruct)) {
        struct_declaration(p);
        parser_match(p, TokenSemiColon);
    } else if (parser_match(p, TokenEnum)) {
        enum_declaration(p);
        parser_match(p, TokenSemiColon);
    } else if (parser_match(p, TokenReturn)) {
        return_statement(p);
    } else if (parser_match(p, TokenWhile)) {
        while_statement(p);
        parser_match(p, TokenSemiColon);
    } else if (parser_match(p, TokenFor)) {
        for_statement(p);
        parser_match(p, TokenSemiColon);
    } else if (parser_match(p, TokenIf)) {
        if_expression(p);
        parser_match(p, TokenSemiColon);
        has_value = true;
    } else if (parser_match(p, TokenMatch)) {
        match_expression(p);
        parser_match(p, TokenSemiColon);
        has_value = true;
    } else if (parser_match(p, TokenLeftBrace)) {
        block(p, true);
        parser_match(p, TokenSemiColon);
        has_value = true;
    } else {
        parser_expression(p);
        end_statement(p, p->current.type == TokenColon
            ? "Expect ';' after expression, or brackets around a map or struct here"
            : "Expect ';' after expression");
        has_value = true;
    }

    if (p->panic_mode) synchronize(p, depth);

    /* A statement adds only its value and the locals it declares. */
    height += (p->compiler->local_count - local_count) + has_value;
    assert(p->had_error || p->compiler->stack_height == height);
    p->compiler->stack_height = height; /* after an error, the count may be off */
    return has_value;
}

/* The statements of a block and its '}', in the current scope. */
static void block_body(Parser* p, bool want_value) {
    bool has_value = false;
    while (p->current.type != TokenRightBrace && p->current.type != TokenEof) {
        if (has_value) parser_emit_opcode(p, OP_POP);
        has_value = statement(p);
    }
    parser_consume(p, TokenRightBrace, "Expect '}' after block");

    if (want_value && !has_value) parser_emit_opcode(p, OP_NIL);
    if (!want_value && has_value) parser_emit_opcode(p, OP_POP);
}

/*
 * Everything after '{', in a new scope. With `want_value`, it leaves the value
 * of the last statement, or nil if that has none. Otherwise it leaves nothing.
 */
static void block(Parser* p, bool want_value) {
    begin_scope(p);
    block_body(p, want_value);
    end_scope(p, want_value);
}

static void required_block(Parser* p, bool want_value, const char* error_msg) {
    if (parser_match(p, TokenLeftBrace)) block(p, want_value);
    else                                 error_at_current(p, error_msg);
}

/* Compiles one statement at the top level, where its value is not used. */
void parser_declaration(Parser* p) {
    if (parser_match(p, TokenRightBrace)) {
        error(p, "Unmatched '}'");
        p->panic_mode = false;
        return;
    }
    if (statement(p)) parser_emit_opcode(p, OP_POP);
}
