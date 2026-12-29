#include "parser.h"
#include "escapes.h"
#include "numbers.h"
#include <string.h>

typedef enum {
    PREC_NONE,
    PREC_ASSIGNMENT,
    PREC_OR,
    PREC_AND,
    PREC_EQUALITY,
    PREC_COMPARISON,
    PREC_TERM,
    PREC_FACTOR,
    PREC_UNARY,
    PREC_CALL,
    PREC_PRIMARY
} Precedence;

/*
 * How many expressions, blocks, patterns and types can be inside each other. Parsing
 * and generating code take a few C function calls for each, which must fit the C stack.
 */
#define NESTING_MAX 1000

typedef enum {
    IN_CODE,
    IN_SIGNATURE, /* between the name of a function and its body or `needs` */
    IN_TYPE,
} ErrorPlace;

/* Where `break` and `continue` can stand. */
typedef enum {
    NO_LOOP, /* in no loop of this function */
    IN_HEAD, /* in a condition or step, which run again on each pass */
    IN_BODY,
} LoopPlace;

typedef struct {
    Scanner          scanner;
    NodeArena*       arena;
    ErrorList*       errors;
    ErrorList*       known;      /* see parse() */
    int              next_known; /* the first of them that hasn't been reached */
    Error*           raised;     /* the one that started panic_mode, or NULL */
    Token            current;
    Token            previous;
    bool             panic_mode; /* no more errors are reported before the next statement */
    bool             skipping;   /* the same, but only if the parser itself found the error */
    ErrorPlace       error_place; /* where the last error was */
    int              brace_depth; /* '{' read so far without their '}' */
    int              nesting;     /* the same for brackets of any kind */
    /*
     * Where a '{' starts the block after a condition and not a struct value: the
     * nesting that the innermost `if`, `while`, `for`, `match` or `needs` around
     * this point began at, or -1. Inside brackets, structs are allowed again.
     */
    int              header_nesting;
    int              depth;          /* how many expressions, blocks, patterns and types are around this point */
    int              type_depth;     /* how many types */
    bool             in_signature;   /* see ErrorPlace */
    int              block_depth;    /* how many blocks */
    int              function_depth; /* how many functions, or structs with their defaults */
    LoopPlace        loop_place;     /* in the innermost loop of this function */
    int              pattern_names;  /* how many names patterns have introduced so far */
    bool             has_modules;    /* whether a name can be followed by one in that module, see parse() */
    bool             uses_ended;     /* whether there was other code, so that no `use` can follow */
    bool             is_library;     /* whether it is a module of the standard library, see parse_library() */
} Parser;

typedef Node* (*PrefixFn)(Parser* p, bool can_assign);
typedef Node* (*InfixFn)(Parser* p, Node* left, bool can_assign);

typedef struct {
    PrefixFn   prefix;
    InfixFn    infix;
    Precedence precedence;
} ParseRule;

/* ── Forward declarations for parse functions referenced in the rules table ── */
static Node* parse_number(Parser* p, bool can_assign);
static Node* parse_grouping(Parser* p, bool can_assign);
static Node* parse_unary(Parser* p, bool can_assign);
static Node* parse_binary(Parser* p, Node* left, bool can_assign);
static Node* parse_literal(Parser* p, bool can_assign);
static Node* parse_string(Parser* p, bool can_assign);
static Node* parse_variable(Parser* p, bool can_assign);
static Node* parse_and(Parser* p, Node* left, bool can_assign);
static Node* parse_or(Parser* p, Node* left, bool can_assign);
static Node* parse_function(Parser* p, bool can_assign);
static Node* parse_call(Parser* p, Node* left, bool can_assign);
static Node* parse_if(Parser* p, bool can_assign);
static Node* parse_match(Parser* p, bool can_assign);
static Node* parse_list(Parser* p, bool can_assign);
static Node* parse_map(Parser* p, bool can_assign);
static Node* parse_index(Parser* p, Node* left, bool can_assign);
static Node* parse_dot(Parser* p, Node* left, bool can_assign);
static Node* any_statement(Parser* p);

/* ── Forward declarations for blocks, which expressions can contain ── */
static Node* block(Parser* p);
static Node* required_block(Parser* p, const char* error_msg);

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
    [TokenPercent]      = {NULL,           parse_binary, PREC_FACTOR},
    [TokenNot]          = {parse_unary,    NULL,         PREC_NONE},
    [TokenNotEqual]     = {NULL,           parse_binary, PREC_EQUALITY},
    [TokenEqual]        = {NULL,           NULL,         PREC_NONE},
    [TokenEqualEqual]   = {NULL,           parse_binary, PREC_EQUALITY},
    [TokenGreater]      = {NULL,           parse_binary, PREC_COMPARISON},
    [TokenGreaterEqual] = {NULL,           parse_binary, PREC_COMPARISON},
    [TokenLess]         = {NULL,           parse_binary, PREC_COMPARISON},
    [TokenLessEqual]    = {NULL,           parse_binary, PREC_COMPARISON},
    [TokenPipe]         = {NULL,           NULL,         PREC_NONE},
    [TokenQuestion]     = {NULL,           NULL,         PREC_NONE},
    [TokenFatArrow]     = {NULL,           NULL,         PREC_NONE},
    [TokenArrow]        = {NULL,           NULL,         PREC_NONE},
    [TokenDotDot]       = {NULL,           NULL,         PREC_NONE},
    [TokenDotDotEqual]  = {NULL,           NULL,         PREC_NONE},
    [TokenIdentifier]   = {parse_variable, NULL,         PREC_NONE},
    [TokenString]       = {parse_string,   NULL,         PREC_NONE},
    [TokenNumber]       = {parse_number,   NULL,         PREC_NONE},
    [TokenAnd]          = {NULL,           parse_and,    PREC_AND},
    [TokenAs]           = {NULL,           NULL,         PREC_NONE},
    [TokenBreak]        = {NULL,           NULL,         PREC_NONE},
    [TokenContinue]     = {NULL,           NULL,         PREC_NONE},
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
    [TokenPub]          = {NULL,           NULL,         PREC_NONE},
    [TokenReturn]       = {NULL,           NULL,         PREC_NONE},
    [TokenStruct]       = {NULL,           NULL,         PREC_NONE},
    [TokenTrue]         = {parse_literal,  NULL,         PREC_NONE},
    [TokenDef]          = {parse_function, NULL,         PREC_NONE},
    [TokenUse]          = {NULL,           NULL,         PREC_NONE},
    [TokenWhile]        = {NULL,           NULL,         PREC_NONE},
    [TokenError]        = {NULL,           NULL,         PREC_NONE},
    [TokenEof]          = {NULL,           NULL,         PREC_NONE},
};

static const ParseRule* get_rule(TokenType type) { return &rules[type]; }

/* ── Error helpers ── */

static void error_at(Parser* p, const Token* token, const char* msg) {
    if (p->panic_mode) {
        if (!p->skipping) p->raised->hides_another = true;
        return;
    }
    p->panic_mode  = true;
    p->skipping    = true;
    p->error_place = p->type_depth > 0 ? IN_TYPE : p->in_signature ? IN_SIGNATURE : IN_CODE;
    error_list_add(p->arena->heap, p->errors, *token, msg);
    DEBUG_BREAK();
}

static void error_at_current(Parser* p, const char* msg) { error_at(p, &p->current,  msg); }
static void error(Parser* p, const char* msg)            { error_at(p, &p->previous, msg); }

/* Reports the next known error if it is at the last token. */
static void check_known_errors(Parser* p) {
    if (p->next_known == p->known->count) return;
    Error* known = &p->known->items[p->next_known];
    if (known->token.start != p->previous.start) return;
    p->next_known++;
    if (p->panic_mode) return;
    error(p, known->message);
    p->skipping = false;
    p->raised   = known;
}

/* ── Tokens ── */

static int nesting_change(TokenType type) {
    switch (type) {
    case TokenLeftParen:  case TokenLeftBracket:  case TokenLeftBrace:  return 1;
    case TokenRightParen: case TokenRightBracket: case TokenRightBrace: return -1;
    default:                                                            return 0;
    }
}

static void parser_advance(Parser* p) {
    p->previous = p->current;
    p->nesting += nesting_change(p->previous.type);
    if (p->nesting < 0) p->nesting = 0; /* there was one too many */
    if (p->previous.type == TokenLeftBrace) p->brace_depth++;
    if (p->previous.type == TokenRightBrace && p->brace_depth > 0) p->brace_depth--;
    while (true) {
        p->current = scanner_scan_token(&p->scanner);
        if (p->current.type != TokenError) break;
        error_at_current(p, p->current.start);
    }
    check_known_errors(p);
}

static void parser_consume(Parser* p, TokenType type, const char* msg) {
    if (p->current.type == type) { parser_advance(p); return; }
    error_at_current(p, msg);
}

static bool parser_match(Parser* p, TokenType type) {
    if (p->current.type != type) return false;
    parser_advance(p);
    return true;
}

/*
 * ── Nodes ──
 *
 * The code generator gives instructions the line that the parser has got to when
 * all of their operands are read, and reports its own errors at the last token
 * before that. So all tokens in the tree must come from last_token().
 */

static Token last_token(const Parser* p) {
    Token token       = p->previous;
    token.after_error = p->skipping;
    return token;
}

/* Ends a node with the last token. This can be repeated when more of it has been read. */
static Node* finish(Parser* p, Node* node) {
    node->last      = last_token(p);
    const char* end = node->last.start + node->last.length;
    node->length    = end > node->start ? (int)(end - node->start) : 0; /* nothing if it is missing */
    return node;
}

static Node* new_node(Parser* p, NodeType type, const Token* first) {
    Node* node  = node_arena_add(p->arena, type);
    node->line  = first->line;
    node->start = first->start;
    return node;
}

/* A node whose first token is the last one read, and which may be complete with it. */
static Node* new_node_here(Parser* p, NodeType type) {
    return finish(p, new_node(p, type, &p->previous));
}

/* A node that starts where `first`, a part of it, does. */
static Node* new_node_around(Parser* p, NodeType type, const Node* first) {
    Node* node  = node_arena_add(p->arena, type);
    node->line  = first->line;
    node->start = first->start;
    return node;
}

/* A node that continues the expression `left`. */
static Node* new_node_after(Parser* p, NodeType type, Node* left) {
    Node* node  = new_node_around(p, type, left);
    node->left  = left;
    left->outer = node;
    return node;
}

/* Reads a name. After an error, it is whatever the last token was. */
static Token consume_name(Parser* p, const char* error_msg) {
    parser_consume(p, TokenIdentifier, error_msg);
    return last_token(p);
}

/* Reports an error if the last token is the name of one of the nodes. */
static void check_new_name(Parser* p, const NodeList* list, const char* error_msg) {
    for (const Node* node = list->first; node != NULL; node = node->next) {
        if (identifiers_equal(&p->previous, &node->as.name)) error(p, error_msg);
    }
}

/* Whether there are too many levels around this point for another one, which is an error. */
static bool too_deep(Parser* p, const char* error_msg) {
    if (p->depth < NESTING_MAX) return false;
    error_at_current(p, error_msg);
    return true;
}

#define CODE_TOO_DEEP "Too many expressions or blocks inside each other"
#define TYPE_TOO_DEEP "Too many types, expressions or blocks inside each other"

/* ── Types ── */

static Node* type(Parser* p);

/* Reads '->' if it is next. Everywhere else, this is a '-' and a '>'. */
static bool match_arrow(Parser* p) {
    if (p->current.type == TokenMinus) p->current = scanner_join_arrow(&p->scanner, p->current);
    return parser_match(p, TokenArrow);
}

/* Reads the '>' that ends a list of types, also if it is the start of a '>='. */
static void consume_greater(Parser* p, const char* error_msg) {
    if (p->current.type == TokenGreaterEqual) p->current = scanner_split_greater_equal(&p->scanner);
    parser_consume(p, TokenGreater, error_msg);
}

/* One or more types with ',' between them. */
static NodeList types(Parser* p) {
    NodeList list = {0};
    do {
        node_list_add(&list, type(p));
    } while (parser_match(p, TokenComma));
    return list;
}

/* `Name` or `Name<A, B>`, after the name, which can also be that of a module and `.Name`. */
static Node* name_type(Parser* p) {
    Node* node    = new_node_here(p, NODE_NAME_TYPE);
    node->as.name = last_token(p);
    if (p->has_modules && parser_match(p, TokenDot)) {
        node->as.module = node->as.name;
        node->as.name   = consume_name(p, "Expect the name of a type after '.'");
    }
    if (parser_match(p, TokenLess)) {
        node->as.parts = types(p);
        consume_greater(p, "Expect ',' or '>' after type");
    }
    return finish(p, node);
}

/* `[T]`, after '['. */
static Node* list_type(Parser* p) {
    Node* node     = new_node_here(p, NODE_LIST_TYPE);
    node->as.value = type(p);
    parser_consume(p, TokenRightBracket, "Expect ']' after type of list elements");
    return finish(p, node);
}

/* `{K: V}`, after '{'. */
static Node* map_type(Parser* p) {
    int   depth  = p->brace_depth - 1; /* outside of it */
    Node* node   = new_node_here(p, NODE_MAP_TYPE);
    node->as.key = type(p);
    parser_consume(p, TokenColon, "Expect ':' after type of map keys");
    node->as.value = type(p);
    parser_consume(p, TokenRightBrace, "Expect '}' after type of map values");
    /* After an error, or the '}' would look like the end of the statement, before the body. */
    while (p->brace_depth > depth && p->current.type != TokenEof) parser_advance(p);
    return finish(p, node);
}

/* `def(A, B) -> R` or `def(A, B)`, after 'def'. */
static Node* function_type(Parser* p) {
    Node* node = new_node_here(p, NODE_FUNCTION_TYPE);
    parser_consume(p, TokenLeftParen, "Expect '(' after 'def' in a type");
    if (p->current.type != TokenRightParen) node->as.parts = types(p);
    parser_consume(p, TokenRightParen, "Expect ',' or ')' after parameter type");
    if (match_arrow(p)) node->as.value = type(p);
    return finish(p, node);
}

/* A type without a '?' after it. */
static Node* single_type(Parser* p) {
    if (parser_match(p, TokenIdentifier))  return name_type(p);
    if (parser_match(p, TokenNil)) { /* the type whose only value is nil */
        Node* node    = new_node_here(p, NODE_NAME_TYPE);
        node->as.name = p->previous;
        return finish(p, node);
    }
    if (parser_match(p, TokenLeftBracket)) return list_type(p);
    if (parser_match(p, TokenLeftBrace))   return map_type(p);
    if (parser_match(p, TokenDef))         return function_type(p);
    if (parser_match(p, TokenLeftParen)) {
        Node* node = type(p); /* the brackets are not part of it */
        parser_consume(p, TokenRightParen, "Expect ')' after type");
        return node;
    }
    error_at_current(p, "Expect a type");
    return new_node_here(p, NODE_MISSING);
}

static bool is_nil_type(const Node* node) {
    return node->type == NODE_NAME_TYPE && node->as.name.type == TokenNil;
}

static Node* type(Parser* p) {
    p->type_depth++;
    if (too_deep(p, TYPE_TOO_DEEP)) {
        p->type_depth--;
        return new_node_here(p, NODE_MISSING);
    }
    p->depth++;
    Token first = p->current;
    Node* node  = single_type(p);
    while (parser_match(p, TokenQuestion)) {
        if (node->type == NODE_OPTIONAL_TYPE || is_nil_type(node)) {
            error(p, "This type already includes nil");
            break;
        }
        Node* optional     = new_node(p, NODE_OPTIONAL_TYPE, &first);
        optional->as.value = node;
        node               = finish(p, optional);
    }
    p->depth--;
    p->type_depth--;
    return node;
}

/* Whether the next tokens are a ':' and what can be a type. */
static bool at_annotation(const Parser* p) {
    if (p->current.type != TokenColon) return false;
    Scanner scanner = p->scanner; /* a copy, to look ahead */
    switch (scanner_scan_token(&scanner).type) {
    case TokenIdentifier: case TokenLeftBracket: case TokenLeftBrace: case TokenDef: case TokenLeftParen:
        return true;
    default:
        return false;
    }
}

/* The type after a name that is being defined, from ':', or NULL if there is none. */
static Node* annotation(Parser* p) { return parser_match(p, TokenColon) ? type(p) : NULL; }

/* `<T, U>` after a name that is being defined, or nothing. */
static NodeList type_parameters(Parser* p) {
    NodeList list = {0};
    if (!parser_match(p, TokenLess)) return list;
    do {
        Node* parameter    = new_node(p, NODE_NAME, &p->current);
        parameter->as.name = consume_name(p, "Expect type parameter name");
        check_new_name(p, &list, "There is already a type parameter with this name");
        node_list_add(&list, finish(p, parameter));
    } while (parser_match(p, TokenComma));
    consume_greater(p, "Expect ',' or '>' after type parameter");
    return list;
}

/* ── Expression parse functions ── */

/* Parses an expression whose first token has already been consumed. */
static Node* continue_expression(Parser* p, Precedence precedence) {
    PrefixFn prefix = get_rule(p->previous.type)->prefix;
    if (prefix == NULL) {
        error(p, "Expect expression");
        return new_node_here(p, NODE_MISSING);
    }

    bool  can_assign = (precedence <= PREC_ASSIGNMENT);
    Node* node       = prefix(p, can_assign);

    while (precedence <= get_rule(p->current.type)->precedence) {
        parser_advance(p);
        InfixFn infix = get_rule(p->previous.type)->infix;
        node = infix(p, node, can_assign);
    }
    if (can_assign && parser_match(p, TokenEqual)) {
        error(p, "Invalid assignment target.");
        /* Around it, so that the expression itself keeps its place. */
        node = finish(p, new_node_after(p, NODE_MISSING, node));
    }
    return node;
}

static Node* parse_precedence(Parser* p, Precedence precedence) {
    if (p->current.type == TokenRightBrace) {
        /* Not consumed, because it still closes the block around this. */
        error_at_current(p, "Expect expression");
        return new_node_here(p, NODE_MISSING);
    }
    if (too_deep(p, CODE_TOO_DEEP)) {
        parser_advance(p); /* or a statement could end without having read anything */
        return new_node_here(p, NODE_MISSING);
    }
    p->depth++;
    parser_advance(p);
    Node* node = continue_expression(p, precedence);
    p->depth--;
    return node;
}

static Node* expression(Parser* p) { return parse_precedence(p, PREC_ASSIGNMENT); }

/* An expression that the '{' of a block follows. */
static Node* header_expression(Parser* p, Precedence precedence) {
    int outer         = p->header_nesting;
    p->header_nesting = p->nesting;
    Node* node        = parse_precedence(p, precedence);
    p->header_nesting = outer;
    return node;
}

/* The value of the last token, which is a number. */
static double number_value(Parser* p) {
    const Token*  token = &p->previous;
    NumberProblem problem;
    double        number       = read_number(token->start, token->length, &problem);
    size_t        length       = (size_t)token->length;
    bool          has_exponent = memchr(token->start, 'e', length) != NULL || memchr(token->start, 'E', length) != NULL;
    if (has_exponent) { /* it is easy to get wrong */
        if (problem == NUMBER_TOO_LARGE) error(p, "This number is too large. The largest one is about 1.8e308");
        if (problem == NUMBER_TOO_SMALL) error(p, "This number is too close to 0. The closest one is about 5e-324");
    }
    return number;
}

static Node* parse_number(Parser* p, bool can_assign) {
    (void)can_assign;
    Node* node      = new_node_here(p, NODE_NUMBER);
    node->as.number = number_value(p);
    return node;
}

static Node* parse_grouping(Parser* p, bool can_assign) {
    (void)can_assign;
    Node* node     = new_node_here(p, NODE_GROUPING);
    node->as.value = expression(p);
    parser_consume(p, TokenRightParen, "Expect ')' after expression");
    return finish(p, node);
}

static Node* parse_unary(Parser* p, bool can_assign) {
    (void)can_assign;
    Node* node     = new_node_here(p, NODE_UNARY);
    node->as.op    = p->previous.type;
    node->as.value = parse_precedence(p, PREC_UNARY);
    return finish(p, node);
}

static Node* parse_binary(Parser* p, Node* left, bool can_assign) {
    (void)can_assign;
    Node* node            = new_node_after(p, NODE_BINARY, left);
    node->as.op           = p->previous.type;
    const ParseRule* rule = get_rule(node->as.op);
    node->as.value        = parse_precedence(p, (Precedence)(rule->precedence + 1));
    return finish(p, node);
}

static Node* parse_literal(Parser* p, bool can_assign) {
    (void)can_assign;
    Node* node  = new_node_here(p, NODE_LITERAL);
    node->as.op = p->previous.type;
    return node;
}

/* Reports the first wrong escape in the last token, which is a string. */
static void check_escapes(Parser* p) {
    const Token* string       = &p->previous;
    Token        wrong        = *string;
    bool         is_character = false;
    wrong.length = find_wrong_escape(string->start + 1, string->length - 2, &wrong.start, &is_character);
    if (wrong.length == 0) return;
    /* The line of a string is the one that it ends in */
    for (const char* c = wrong.start; c < string->start + string->length; c++) wrong.line -= *c == '\n';
    error_at(p, &wrong, is_character ? "No character has this number. The escapes in a string are " ESCAPES
                                     : "The escapes in a string are " ESCAPES);
}

static Node* parse_string(Parser* p, bool can_assign) {
    (void)can_assign;
    check_escapes(p);
    return new_node_here(p, NODE_STRING);
}

/* The rest of `Name { field: value, ... }`, from '{'. */
static Node* struct_value(Parser* p, Node* type) {
    parser_advance(p);
    Node* node  = new_node_after(p, NODE_STRUCT_VALUE, type);
    node->as.at = last_token(p);
    while (p->current.type != TokenRightBrace) {
        Node* field    = new_node(p, NODE_FIELD_VALUE, &p->current);
        field->as.name = consume_name(p, "Expect field name");
        parser_consume(p, TokenColon, "Expect ':' after field name");
        field->as.value = expression(p);
        node_list_add(&node->as.parts, finish(p, field));
        if (!parser_match(p, TokenComma)) break;
    }
    parser_consume(p, TokenRightBrace, "Expect ',' or '}' after field value");
    return finish(p, node);
}

static Node* parse_variable(Parser* p, bool can_assign) {
    Node* node    = new_node_here(p, NODE_VARIABLE);
    node->as.name = last_token(p);
    if (can_assign && parser_match(p, TokenEqual)) {
        node->type     = NODE_ASSIGN;
        node->as.value = expression(p);
        return finish(p, node);
    }
    if (p->current.type == TokenLeftBrace && p->nesting > p->header_nesting) return struct_value(p, node);
    return node;
}

/* A row of the same operator, 'and' or 'or', from the first one on. */
static Node* logical_row(Parser* p, Node* first, NodeType type, TokenType op, Precedence precedence) {
    Node* node = new_node_around(p, type, first);
    node_list_add(&node->as.parts, first);
    do {
        node_list_add(&node->as.parts, parse_precedence(p, (Precedence)(precedence + 1)));
    } while (parser_match(p, op));
    return finish(p, node);
}

static Node* parse_and(Parser* p, Node* left, bool can_assign) {
    (void)can_assign;
    return logical_row(p, left, NODE_AND, TokenAnd, PREC_AND);
}

static Node* parse_or(Parser* p, Node* left, bool can_assign) {
    (void)can_assign;
    return logical_row(p, left, NODE_OR, TokenOr, PREC_OR);
}

/* The rest of a call, after '('. */
static NodeList arguments(Parser* p) {
    NodeList list = {0};
    if (p->current.type != TokenRightParen) {
        do {
            if (list.count == UINT8_MAX) error_at_current(p, "Can't have more than 255 arguments");
            node_list_add(&list, expression(p));
        } while (parser_match(p, TokenComma));
    }
    parser_consume(p, TokenRightParen, "Expect ')' after arguments");
    return list;
}

static Node* parse_call(Parser* p, Node* left, bool can_assign) {
    (void)can_assign;
    Node* node     = new_node_after(p, NODE_CALL, left);
    node->as.parts = arguments(p);
    return finish(p, node);
}

static Node* parse_dot(Parser* p, Node* left, bool can_assign) {
    Node* node    = new_node_after(p, NODE_GET_FIELD, left);
    node->as.name = consume_name(p, "Expect a field or method name after '.'");
    if (can_assign && parser_match(p, TokenEqual)) {
        node->type     = NODE_SET_FIELD;
        node->as.value = expression(p);
    } else if (parser_match(p, TokenLeftParen)) {
        node->type     = NODE_INVOKE;
        node->as.parts = arguments(p);
    } else if (p->has_modules && left->type == NODE_VARIABLE && p->current.type == TokenLeftBrace &&
               p->nesting > p->header_nesting) {
        return struct_value(p, finish(p, node));
    }
    return finish(p, node);
}

/* ── Lists and maps ── */

static Node* parse_list(Parser* p, bool can_assign) {
    (void)can_assign;
    Node* node = new_node_here(p, NODE_LIST);
    while (p->current.type != TokenRightBracket) {
        node_list_add(&node->as.parts, expression(p));
        if (!parser_match(p, TokenComma)) break;
    }
    parser_consume(p, TokenRightBracket, "Expect ',' or ']' after list element");
    return finish(p, node);
}

static Node* parse_map(Parser* p, bool can_assign) {
    (void)can_assign;
    Node* node = new_node_here(p, NODE_MAP);
    while (p->current.type != TokenRightBrace) {
        Node* entry   = new_node(p, NODE_MAP_ENTRY, &p->current);
        entry->as.key = expression(p);
        parser_consume(p, TokenColon, "Expect ':' after map key");
        entry->as.value = expression(p);
        node_list_add(&node->as.parts, finish(p, entry));
        if (!parser_match(p, TokenComma)) break;
    }
    parser_consume(p, TokenRightBrace, "Expect ',' or '}' after map value");
    return finish(p, node);
}

static Node* parse_index(Parser* p, Node* left, bool can_assign) {
    Node* node   = new_node_after(p, NODE_GET_INDEX, left);
    node->as.key = expression(p);
    parser_consume(p, TokenRightBracket, "Expect ']' after list position or map key");
    if (can_assign && parser_match(p, TokenEqual)) {
        node->type     = NODE_SET_INDEX;
        node->as.value = expression(p);
    }
    return finish(p, node);
}

/* ── if ── */

/* Everything after 'if', with any number of `else if` and an `else`. */
static Node* if_expression(Parser* p) {
    Node* node = new_node_here(p, NODE_IF);
    while (true) {
        Node* branch             = new_node_here(p, NODE_BRANCH);
        branch->as.arm.condition = header_expression(p, PREC_ASSIGNMENT);
        branch->as.arm.value     = required_block(p, "Expect '{' after condition");
        node_list_add(&node->as.parts, finish(p, branch));

        if (!parser_match(p, TokenElse)) break;
        if (parser_match(p, TokenIf)) continue;
        node->as.value = required_block(p, "Expect '{' after else");
        break;
    }
    return finish(p, node);
}

static Node* parse_if(Parser* p, bool can_assign) {
    (void)can_assign;
    return if_expression(p);
}

/* ── match ── */

/* A pattern, which starts with the last token if that is a name, and else with the next. */
static Node* new_pattern(Parser* p, NodeType type) {
    bool  named             = p->previous.type == TokenIdentifier;
    Node* node              = new_node(p, type, named ? &p->previous : &p->current);
    node->as.pattern.before = last_token(p);
    return node;
}

static bool at_number(Parser* p) {
    return p->current.type == TokenNumber || p->current.type == TokenMinus;
}

static Node* number_pattern(Parser* p) {
    Node* node     = new_node(p, NODE_NUMBER, &p->current);
    bool  negative = parser_match(p, TokenMinus);
    parser_consume(p, TokenNumber, "Expect a number");
    double number   = number_value(p);
    node->as.number = negative ? 0 - number : number; /* 0 - 0 avoids a negative zero */
    return finish(p, node);
}

static bool at_range(Parser* p) {
    return p->current.type == TokenDotDot || p->current.type == TokenDotDotEqual;
}

/* The rest of a range, from '..' or '..='. `low` is NULL for an open start. */
static Node* range_pattern(Parser* p, Node* node, Node* low) {
    bool inclusive = p->current.type == TokenDotDotEqual;
    parser_advance(p);
    node->type                 = NODE_RANGE_PATTERN;
    node->as.pattern.low       = low;
    node->as.pattern.inclusive = inclusive;
    if (at_number(p)) {
        node->as.pattern.high = number_pattern(p);
    } else if (inclusive || low == NULL) {
        error_at_current(p, inclusive ? "Expect a number after '..='" : "Expect a number after '..'");
    }
    return finish(p, node);
}

/* One pattern without a name. */
static Node* simple_pattern(Parser* p) {
    Node* node = new_pattern(p, NODE_VALUE_PATTERN);
    if (at_range(p)) return range_pattern(p, node, NULL);
    if (at_number(p)) {
        Node* number = number_pattern(p);
        if (at_range(p)) return range_pattern(p, node, number);
        node->as.pattern.low = number;
        return finish(p, node);
    }
    switch (p->current.type) {
    case TokenString: case TokenTrue: case TokenFalse: case TokenNil:
        node->as.pattern.low = parse_precedence(p, PREC_PRIMARY);
        if (at_range(p)) error_at_current(p, "Ranges fit only numbers");
        break;
    default:
        error_at_current(p, "Expect a pattern");
        node->type = NODE_MISSING;
    }
    return finish(p, node);
}

#define NAME_WITH_PIPE    "A name fits anything, so it can't be combined with '|'"
#define NAMES_INSIDE_PIPE "A pattern with '|' can't introduce names"

/*
 * Reads a name, if one is next. Returns whether it is a pattern by itself, which
 * fits anything. If not, it was that of an enum, and '.' is next, or it has a type.
 */
static bool match_bare_name(Parser* p) {
    return parser_match(p, TokenIdentifier) && p->current.type != TokenDot && !at_annotation(p);
}

/* The pattern for the name that match_bare_name() has read. */
static Node* bare_name(Parser* p) {
    bool  any             = is_underscore(&p->previous);
    Node* node            = new_pattern(p, any ? NODE_ANY_PATTERN : NODE_NAME_PATTERN);
    node->as.pattern.name = last_token(p);
    if (!any) p->pattern_names++;
    return finish(p, node);
}

static Node* pattern(Parser* p, bool in_pipe);

/* One place in the brackets of a variant pattern. */
static Node* variant_place(Parser* p, bool in_pipe) {
    if (!match_bare_name(p)) return pattern(p, in_pipe);
    if (p->current.type == TokenPipe) error_at_current(p, NAME_WITH_PIPE);
    if (in_pipe && !is_underscore(&p->previous)) error(p, NAMES_INSIDE_PIPE);
    return bare_name(p);
}

/* The rest of `Enum.variant` or `Enum.variant(pattern, ...)`, from '.'. A module can come first. */
static Node* variant_pattern(Parser* p, bool in_pipe) {
    Node* node = new_pattern(p, NODE_VARIANT_PATTERN);
    parser_advance(p);
    node->as.pattern.name = consume_name(p, "Expect variant name after '.'");
    if (p->has_modules && parser_match(p, TokenDot)) {
        node->as.pattern.module = node->as.pattern.before;
        node->as.pattern.before = node->as.pattern.name;
        node->as.pattern.name   = consume_name(p, "Expect variant name after '.'");
    }
    if (!parser_match(p, TokenLeftParen)) return finish(p, node);

    NodeList* places = &node->as.pattern.parts;
    do {
        if (places->count == UINT8_MAX) {
            error_at_current(p, "Can't have more than 255 values in a variant");
            break;
        }
        node_list_add(places, variant_place(p, in_pipe));
    } while (parser_match(p, TokenComma));
    parser_consume(p, TokenRightParen, "Expect ',' or ')' in pattern");
    return finish(p, node);
}

/* Why a pattern can't have this type, or NULL if it can. */
static const char* wrong_pattern_type(const Node* type) {
    switch (type->type) {
    case NODE_OPTIONAL_TYPE:
        return "The type of a pattern can't end with '?'. Fit nil by itself, as in nil | _: number";
    case NODE_LIST_TYPE:
    case NODE_MAP_TYPE:
        return "A running program can't tell the types of what is inside a list or map. "
               "Put it in a variant of an enum of your own, and match that";
    case NODE_FUNCTION_TYPE:
        return "A running program can't tell the types of a function. "
               "Put it in a variant of an enum of your own, and match that";
    case NODE_NAME_TYPE:
        if (type->as.parts.count > 0)
            return "A running program can't tell the types between '<' and '>'. "
                   "Put it in a variant of an enum of your own, and match that";
        if (token_is(&type->as.name, "any"))
            return "Everything fits any, so leave out the type here";
        return NULL;
    default: /* missing */
        return NULL;
    }
}

/* The rest of `name: type`, from ':'. */
static Node* type_pattern(Parser* p, bool in_pipe) {
    Node* node            = new_pattern(p, NODE_TYPE_PATTERN);
    node->as.pattern.name = last_token(p);
    if (!is_underscore(&p->previous)) {
        if (in_pipe) error(p, NAMES_INSIDE_PIPE);
        p->pattern_names++;
    }
    parser_advance(p);
    Token start           = p->current;
    node->as.pattern.type = type(p);
    const char* problem   = wrong_pattern_type(node->as.pattern.type);
    if (problem != NULL) error_at(p, &start, problem);
    if (node->as.pattern.type->type != NODE_NAME_TYPE) node->type = NODE_MISSING;
    return finish(p, node);
}

/* A pattern without '|', whose name has been read if it starts with one. */
static Node* single_pattern(Parser* p, bool in_pipe) {
    if (p->previous.type == TokenIdentifier) {
        if (p->current.type == TokenDot)   return variant_pattern(p, in_pipe);
        if (p->current.type == TokenColon) return type_pattern(p, in_pipe);
    }
    return simple_pattern(p);
}

/*
 * One or more patterns separated by '|', after match_bare_name(). `in_pipe` tells
 * that this is inside a pattern with '|', so it can't have names.
 */
static Node* pattern(Parser* p, bool in_pipe) {
    if (too_deep(p, CODE_TOO_DEEP)) return finish(p, new_pattern(p, NODE_MISSING));
    p->depth++;
    int   names = p->pattern_names;
    Node* node  = single_pattern(p, in_pipe);
    if (p->current.type == TokenPipe) {
        if (p->pattern_names > names) error_at_current(p, NAMES_INSIDE_PIPE);

        Node* first             = node;
        node                    = new_node_around(p, NODE_EITHER_PATTERN, first);
        node->as.pattern.before = first->as.pattern.before;
        node_list_add(&node->as.pattern.parts, first);
        while (parser_match(p, TokenPipe)) {
            Token pipe = last_token(p);
            if (match_bare_name(p)) {
                error(p, NAME_WITH_PIPE);
                break;
            }
            Node* other            = single_pattern(p, true);
            other->as.pattern.pipe = pipe;
            node_list_add(&node->as.pattern.parts, other);
        }
        finish(p, node);
    }
    p->depth--;
    return node;
}

/* `pattern => value` or `pattern if condition => value`. */
static Node* match_arm(Parser* p) {
    Node* node = new_node(p, NODE_ARM, &p->current);
    if (match_bare_name(p)) {
        node->as.arm.pattern = bare_name(p);
        if (p->current.type == TokenPipe) error_at_current(p, NAME_WITH_PIPE);
    } else {
        node->as.arm.pattern = pattern(p, false);
    }
    if (parser_match(p, TokenIf)) node->as.arm.condition = expression(p);

    parser_consume(p, TokenFatArrow, "Expect '=>' after pattern");
    bool is_block      = parser_match(p, TokenLeftBrace);
    node->as.arm.value = is_block ? block(p) : expression(p);
    finish(p, node);

    if (!parser_match(p, TokenComma) && !is_block && p->current.type != TokenRightBrace)
        error_at_current(p, "Expect ',' between match arms");
    return node;
}

/* Everything after 'match'. */
static Node* match_expression(Parser* p) {
    Node* node     = new_node_here(p, NODE_MATCH);
    bool  fits_all = false;

    node->as.value = header_expression(p, PREC_ASSIGNMENT);
    parser_consume(p, TokenLeftBrace, "Expect '{' after match value");

    while (p->current.type != TokenRightBrace && p->current.type != TokenEof && !p->panic_mode) {
        if (fits_all) {
            error_at_current(p, "This can't be reached, because the arm above fits anything");
            break;
        }
        Node* arm = match_arm(p);
        node_list_add(&node->as.parts, arm);
        fits_all = arm_fits_all(arm);
    }
    parser_consume(p, TokenRightBrace, "Expect '}' after match arms");
    return finish(p, node);
}

static Node* parse_match(Parser* p, bool can_assign) {
    (void)can_assign;
    return match_expression(p);
}

/* ── Functions ── */

static NodeList parameters(Parser* p) {
    NodeList list = {0};
    parser_consume(p, TokenLeftParen, "Expect '(' before parameters");
    if (p->current.type != TokenRightParen) {
        do {
            if (list.count == UINT8_MAX) error_at_current(p, "Can't have more than 255 parameters");
            Node* parameter    = new_node(p, NODE_NAME, &p->current);
            parameter->as.name = consume_name(p, "Expect parameter name");
            if (p->current.type == TokenColon && is_self(&parameter->as.name))
                error_at_current(p, "'self' can't have a type");
            parameter->as.annotation = annotation(p);
            /* In the standard library, those at the end can be left out of a call, and are nil then. */
            if (p->is_library && parser_match(p, TokenEqual)) {
                parameter->as.at = p->previous;
                parser_consume(p, TokenNil, "Expect nil after '=' of a parameter");
            } else if (list.last != NULL && list.last->as.at.length > 0) {
                error_at_current(p, "A parameter after one that can be left out has to be one too");
            }
            node_list_add(&list, finish(p, parameter));
        } while (parser_match(p, TokenComma));
    }
    parser_consume(p, TokenRightParen, "Expect ')' after parameters");
    return list;
}

/*
 * Everything after the name of a function. `name` is NULL for a function without
 * one, which has no type parameters either. The body is `= expression` or a block,
 * which needs no ';' after it.
 */
static Node* function(Parser* p, const Token* name) {
    Node* node = new_node(p, NODE_FUNCTION, name != NULL ? name : &p->previous);
    LoopPlace outer = p->loop_place;
    p->loop_place   = NO_LOOP;
    p->function_depth++;

    p->in_signature = true;
    if (name != NULL) {
        node->as.function.name            = *name;
        node->as.function.type_parameters = type_parameters(p);
    }
    node->as.function.parameters = parameters(p);
    if (match_arrow(p)) node->as.function.result = type(p);
    p->in_signature = false;

    if (parser_match(p, TokenNeeds)) /* no assignment: the '=' of a body can follow */
        node->as.function.needs = header_expression(p, PREC_OR);

    if (p->is_library && name != NULL && node->as.function.needs == NULL && p->current.type == TokenSemiColon) {
        /* written in C, see library.h: the body is an empty block, which the checker doesn't look at */
        node->as.function.is_native = true;
        node->as.function.body      = new_node_here(p, NODE_BLOCK);
    } else if (parser_match(p, TokenEqual)) {
        node->as.function.body = expression(p);
    } else {
        node->as.function.body = required_block(p, "Expect '=' or '{' before function body");
    }

    p->function_depth--;
    p->loop_place = outer;
    return finish(p, node);
}

static Node* parse_function(Parser* p, bool can_assign) {
    (void)can_assign;
    return function(p, NULL);
}

/* ── Statements ── */

/* A statement ends with ';', which the last one in a block can leave out. */
static void end_statement(Parser* p, const char* error_msg) {
    if (p->current.type == TokenRightBrace && p->block_depth > 0) return;
    parser_consume(p, TokenSemiColon, error_msg);
}

/* Ends a statement that is an expression, after its ';' if it has one. */
static Node* finish_expression(Parser* p, Node* node) {
    node->as.has_semicolon = p->previous.type == TokenSemiColon;
    return finish(p, node);
}

/* A statement that is an expression with a block, so that no ';' has to follow. */
static Node* block_statement(Parser* p, Node* value) {
    Node* node     = new_node_around(p, NODE_EXPRESSION_STATEMENT, value);
    node->as.value = value;
    parser_match(p, TokenSemiColon);
    return finish_expression(p, node);
}

static Node* return_statement(Parser* p) {
    Node* node = new_node_here(p, NODE_RETURN);
    if (p->function_depth == 0) error(p, "Can't return from top-level code");
    if (p->current.type != TokenSemiColon && p->current.type != TokenRightBrace)
        node->as.value = expression(p);
    end_statement(p, "Expect ';' after return value");
    return finish(p, node);
}

static Node* break_statement(Parser* p) {
    Node* node = new_node_here(p, NODE_BREAK);
    if (p->loop_place == NO_LOOP) error(p, "Can't break outside of a loop");
    if (p->loop_place == IN_HEAD) error(p, "Can't break in the condition or step of a loop, only in its block");
    end_statement(p, "Expect ';' after 'break'");
    return finish(p, node);
}

static Node* continue_statement(Parser* p) {
    Node* node = new_node_here(p, NODE_CONTINUE);
    if (p->loop_place == NO_LOOP) error(p, "Can't continue outside of a loop");
    if (p->loop_place == IN_HEAD) error(p, "Can't continue in the condition or step of a loop, only in its block");
    end_statement(p, "Expect ';' after 'continue'");
    return finish(p, node);
}

static Node* loop_body(Parser* p, const char* error_msg) {
    LoopPlace outer = p->loop_place;
    p->loop_place   = IN_BODY;
    Node* body      = required_block(p, error_msg);
    p->loop_place   = outer;
    return body;
}

static Node* while_statement(Parser* p) {
    Node*     node          = new_node_here(p, NODE_WHILE);
    LoopPlace outer         = p->loop_place;
    p->loop_place           = IN_HEAD;
    node->as.loop.condition = header_expression(p, PREC_ASSIGNMENT);
    p->loop_place           = outer;
    node->as.loop.body      = loop_body(p, "Expect '{' after condition");
    return finish(p, node);
}

/* The rest of `def name: type = value;`, after the name. */
static Node* variable_declaration(Parser* p, Node* node) {
    node->as.annotation = annotation(p);
    if (parser_match(p, TokenEqual)) node->as.value = expression(p);
    parser_consume(p, TokenSemiColon, "Expect ';' after variable declaration");
    return finish(p, node);
}

/* `(params) = value;` or `(params) { ... }`, with any types, after the name. */
static Node* named_function(Parser* p, const Token* name) {
    Node* node = function(p, name);
    if (node->as.function.body->type == NODE_BLOCK)
        parser_match(p, TokenSemiColon); /* optional after a block */
    else
        parser_consume(p, TokenSemiColon, "Expect ';' after function body");
    return node;
}

/* The rest of `def Name.method(params) ...`, from '.'. */
static Node* method_declaration(Parser* p, Node* node, Token type) {
    parser_advance(p);
    node->type              = NODE_DEF_METHOD;
    node->as.method.type    = type;
    node->as.method.dot     = last_token(p);
    node->as.method.name    = consume_name(p, "Expect method name after '.'");
    if (p->has_modules && p->current.type == TokenDot)
        error_at_current(p, "Methods can only be added in the file of their struct or enum");
    Token name              = type; /* `Name.method` as written, for stack traces */
    name.length             = (int)(p->previous.start + p->previous.length - type.start);
    node->as.method.function = named_function(p, &name);
    return finish(p, node);
}

/* Everything after 'def', unless that is a function without a name. */
static Node* def_declaration(Parser* p) {
    Node* node = new_node_here(p, NODE_DEF_VARIABLE);
    Token name = consume_name(p, "Expect variable name.");
    if (p->current.type == TokenDot) return method_declaration(p, node, name);
    node->as.name = name;
    if (p->current.type != TokenLeftParen && p->current.type != TokenLess) return variable_declaration(p, node);
    node->type     = NODE_DEF_FUNCTION;
    node->as.value = named_function(p, &name);
    return finish(p, node);
}

/* Reads a name if one is next and there is no error to recover from, or reports one. */
static bool match_name(Parser* p, const char* error_msg) {
    bool ok = !p->panic_mode && p->current.type == TokenIdentifier;
    parser_consume(p, TokenIdentifier, error_msg);
    return ok && !p->skipping; /* there can be a wrong character after the name */
}

static Node* struct_declaration(Parser* p) {
    Node* node               = new_node_here(p, NODE_STRUCT);
    node->as.name            = consume_name(p, "Expect struct name");
    node->as.type_parameters = type_parameters(p);
    if (p->is_library && parser_match(p, TokenSemiColon)) {
        /* made in C, as Task in std.tasks: it has no fields, and only C makes its values */
        node->as.has_semicolon = true;
        return finish(p, node);
    }
    LoopPlace outer          = p->loop_place;
    p->loop_place            = NO_LOOP;
    p->function_depth++; /* the defaults are code of a function that sets them */

    NodeList* fields = &node->as.parts;
    parser_consume(p, TokenLeftBrace, "Expect '{' after struct name");
    while (p->current.type != TokenRightBrace) {
        if (!match_name(p, "Expect field name")) break;
        check_new_name(p, fields, "This struct already has a field with this name");
        if (fields->count == UINT8_MAX) {
            error(p, "Can't have more than 255 fields");
            break;
        }
        Node* field          = new_node_here(p, NODE_FIELD);
        field->as.name       = last_token(p);
        field->as.annotation = annotation(p);
        if (parser_match(p, TokenEqual)) {
            field->as.at    = last_token(p);
            field->as.value = expression(p);
        }
        node_list_add(fields, finish(p, field));
        if (!parser_match(p, TokenComma)) break;
    }
    parser_consume(p, TokenRightBrace, "Expect ',' or '}' after field");
    p->function_depth--;
    p->loop_place = outer;
    return finish(p, node);
}

/* The names and types of what a variant holds, after '('. The names only document the enum. */
static void variant_values(Parser* p, NodeList* names) {
    do {
        if (names->count == UINT8_MAX) {
            error_at_current(p, "Can't have more than 255 values in a variant");
            break;
        }
        if (!match_name(p, "Expect value name")) break;
        check_new_name(p, names, "This variant already has a value with this name");
        Node* name          = new_node_here(p, NODE_NAME);
        name->as.name       = last_token(p);
        name->as.annotation = annotation(p);
        node_list_add(names, finish(p, name));
    } while (parser_match(p, TokenComma));
    parser_consume(p, TokenRightParen, "Expect ',' or ')' after value name");
}

static Node* enum_declaration(Parser* p) {
    Node* node               = new_node_here(p, NODE_ENUM);
    node->as.name            = consume_name(p, "Expect enum name");
    node->as.type_parameters = type_parameters(p);

    NodeList* variants = &node->as.parts;
    parser_consume(p, TokenLeftBrace, "Expect '{' after enum name");
    while (p->current.type != TokenRightBrace) {
        if (!match_name(p, "Expect variant name")) break;
        check_new_name(p, variants, "This enum already has a variant with this name");
        if (variants->count == UINT8_MAX) {
            error(p, "Can't have more than 255 variants");
            break;
        }
        Node* variant    = new_node_here(p, NODE_VARIANT);
        variant->as.name = last_token(p);
        if (parser_match(p, TokenLeftParen)) variant_values(p, &variant->as.parts);
        node_list_add(variants, finish(p, variant));
        if (!parser_match(p, TokenComma)) break;
    }
    parser_consume(p, TokenRightBrace, "Expect ',' or '}' after variant");
    return finish(p, node);
}

/* The rest of `for name in list { ... }`, from 'in'. */
static Node* for_in_loop(Parser* p, Node* node, bool brackets) {
    node->type         = NODE_FOR_IN;
    node->as.loop.name = last_token(p);
    parser_advance(p);
    node->as.loop.in   = last_token(p);
    node->as.loop.list = expression(p);
    if (brackets) parser_consume(p, TokenRightParen, "Expect ')' after for clauses.");
    node->as.loop.at   = last_token(p);
    node->as.loop.body = loop_body(p, "Expect '{' after for clauses");
    return finish(p, node);
}

/*
 * `for name in list { ... }` or `for start; condition; step { ... }`, where each
 * of the three can be empty. An opening '(' always counts as brackets around all
 * of it.
 */
static Node* for_loop(Parser* p) {
    Node* node     = new_node_here(p, NODE_FOR);
    bool  brackets = parser_match(p, TokenLeftParen);

    if (parser_match(p, TokenSemiColon)) {
        /* no initializer */
    } else if (parser_match(p, TokenDef)) {
        Node* start         = new_node_here(p, NODE_DEF_VARIABLE);
        start->as.name      = consume_name(p, "Expect variable name.");
        node->as.loop.start = variable_declaration(p, start);
    } else {
        Node* start = new_node(p, NODE_EXPRESSION_STATEMENT, &p->current);
        if (parser_match(p, TokenIdentifier)) {
            if (p->current.type == TokenIn) return for_in_loop(p, node, brackets);
            start->as.value = continue_expression(p, PREC_ASSIGNMENT);
        } else {
            start->as.value = expression(p);
        }
        parser_consume(p, TokenSemiColon, "Expect ';' after loop initializer");
        node->as.loop.start = finish(p, start);
    }

    LoopPlace outer = p->loop_place; /* what comes before runs only once, as a part of the code around the loop */
    p->loop_place   = IN_HEAD;
    if (!parser_match(p, TokenSemiColon)) {
        node->as.loop.condition = expression(p);
        parser_consume(p, TokenSemiColon, "Expect ';' after loop condition");
    }
    node->as.loop.at = last_token(p);

    if (p->current.type != (brackets ? TokenRightParen : TokenLeftBrace)) node->as.loop.step = expression(p);
    if (brackets) parser_consume(p, TokenRightParen, "Expect ')' after for clauses.");
    p->loop_place = outer;

    node->as.loop.body = loop_body(p, "Expect '{' after for clauses");
    return finish(p, node);
}

static Node* for_statement(Parser* p) {
    int outer         = p->header_nesting;
    p->header_nesting = p->nesting;
    Node* node        = for_loop(p);
    p->header_nesting = outer;
    return node;
}

static bool starts_statement(TokenType type) {
    switch (type) {
    case TokenStruct: case TokenEnum: case TokenDef: case TokenFor: case TokenIf:
    case TokenMatch: case TokenWhile: case TokenReturn: case TokenPub: case TokenUse:
    case TokenBreak: case TokenContinue:
        return true;
    default:
        return false;
    }
}

/* Whether the next token is a 'def' that starts a type, if the ones before it belong to types. */
static bool at_function_type(const Parser* p) {
    if (p->current.type != TokenDef) return false;
    switch (p->previous.type) {
    case TokenColon: case TokenComma: case TokenLeftParen: case TokenLeftBracket:
    case TokenLess: case TokenGreater: /* the end of a '->' */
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
    bool       closed = false; /* whether a '}' that may end the statement was just skipped */
    ErrorPlace place  = p->error_place;
    /* In the middle of something, these are meant to be names, and the message about that is enough. */
    bool is_word = p->current.type == TokenUse || p->current.type == TokenPub || p->current.type == TokenBreak ||
                   p->current.type == TokenContinue;
    if (is_word && p->previous.type != TokenSemiColon && p->previous.type != TokenRightBrace) parser_advance(p);
    while (p->current.type != TokenEof) {
        if (p->previous.type == TokenColon && place == IN_SIGNATURE) place = IN_TYPE;
        if (p->previous.type == TokenEqual || p->previous.type == TokenNeeds) place = IN_CODE;
        if (p->brace_depth <= depth) {
            if (closed || p->previous.type == TokenSemiColon) break;
            if (p->current.type == TokenRightBrace && depth > 0) break;
            if (starts_statement(p->current.type) && !(place == IN_TYPE && at_function_type(p))) break;
        }
        parser_advance(p);
        closed = p->previous.type == TokenRightBrace && p->current.type != TokenElse &&
                 p->current.type != TokenSemiColon;
    }
    p->panic_mode = false;
    p->skipping   = false;
}

/* The names of `use tools { max, Pair }`, after '{'. */
static NodeList used_names(Parser* p) {
    NodeList list = {0};
    do {
        if (list.count > 0 && p->current.type == TokenRightBrace) break; /* after the last ',' */
        Node* name    = new_node(p, NODE_NAME, &p->current);
        name->as.name = consume_name(p, "Expect a name from the module");
        node_list_add(&list, finish(p, name));
        if (p->current.type == TokenAs)
            error_at_current(p, "Only a module can get another name, as in use tools as other, and then other.max");
    } while (parser_match(p, TokenComma));
    parser_consume(p, TokenRightBrace, "Expect ',' or '}' after a name from the module");
    return list;
}

/* `use games.chess`, with `as name` or `{ names }` after it, after 'use'. */
static Node* use_statement(Parser* p) {
    Node* node          = new_node_here(p, NODE_USE);
    node->as.use.module = NO_MODULE;
    if (p->uses_ended) error(p, "'use' has to come first, before all other code");
    p->has_modules = true;
    do {
        Node* part    = new_node(p, NODE_NAME, &p->current);
        part->as.name = consume_name(p, "Expect the name of a module");
        node_list_add(&node->as.use.path, finish(p, part));
    } while (parser_match(p, TokenDot));
    node->as.use.name = last_token(p);
    if (parser_match(p, TokenAs)) {
        node->as.use.has_as = true;
        node->as.use.name   = consume_name(p, "Expect a name after 'as'");
    } else if (parser_match(p, TokenLeftBrace)) {
        node->as.use.names = used_names(p);
    }
    parser_consume(p, TokenSemiColon, "Expect ';' after 'use'");
    return finish(p, node);
}

/* Whether the next tokens are 'def' and '(', so that a function without a name follows. */
static bool at_nameless_function(const Parser* p) {
    Scanner scanner = p->scanner; /* a copy, to look ahead */
    return p->current.type == TokenDef && scanner_scan_token(&scanner).type == TokenLeftParen;
}

/* A definition after 'pub'. */
static Node* pub_statement(Parser* p) {
    if (p->block_depth > 0) error(p, "'pub' can only be used at the top level, because other files can't see what is inside a block");
    switch (p->current.type) {
    case TokenUse:
        error_at_current(p, "'pub' can't pass on what a file uses, so the other file needs a 'use' of its own");
        parser_advance(p);
        return use_statement(p);
    case TokenDef: case TokenStruct: case TokenEnum:
        if (at_nameless_function(p)) error_at_current(p, "A function needs a name after 'pub'");
        p->uses_ended = true;
        Node* node    = any_statement(p);
        node->is_pub  = true;
        return node;
    default:
        error_at_current(p, "Expect 'def', 'struct' or 'enum' after 'pub'");
        p->uses_ended = true;
        return new_node_here(p, NODE_MISSING);
    }
}

static Node* any_statement(Parser* p) {
    if (parser_match(p, TokenUse)) return use_statement(p);
    if (parser_match(p, TokenPub)) return pub_statement(p);
    p->uses_ended = true;
    if (parser_match(p, TokenDef)) {
        if (p->current.type != TokenLeftParen) return def_declaration(p);
        /* A function without a name is a value. */
        Node* node     = new_node_here(p, NODE_EXPRESSION_STATEMENT);
        node->as.value = continue_expression(p, PREC_ASSIGNMENT);
        end_statement(p, "Expect ';' after expression");
        return finish_expression(p, node);
    }
    if (parser_match(p, TokenStruct)) {
        Node* node = struct_declaration(p);
        parser_match(p, TokenSemiColon);
        return node;
    }
    if (parser_match(p, TokenEnum)) {
        Node* node = enum_declaration(p);
        parser_match(p, TokenSemiColon);
        return node;
    }
    if (parser_match(p, TokenReturn))   return return_statement(p);
    if (parser_match(p, TokenBreak))    return break_statement(p);
    if (parser_match(p, TokenContinue)) return continue_statement(p);
    if (parser_match(p, TokenWhile)) {
        Node* node = while_statement(p);
        parser_match(p, TokenSemiColon);
        return node;
    }
    if (parser_match(p, TokenFor)) {
        Node* node = for_statement(p);
        parser_match(p, TokenSemiColon);
        return node;
    }
    if (parser_match(p, TokenIf))        return block_statement(p, if_expression(p));
    if (parser_match(p, TokenMatch))     return block_statement(p, match_expression(p));
    if (parser_match(p, TokenLeftBrace)) return block_statement(p, block(p));

    Node* node     = new_node(p, NODE_EXPRESSION_STATEMENT, &p->current);
    node->as.value = expression(p);
    end_statement(p, p->current.type == TokenColon
        ? "Expect ';' after expression, or brackets around a map or struct here"
        : "Expect ';' after expression");
    return finish_expression(p, node);
}

/* Parses one statement or declaration, and reads at least one token. */
static Node* statement(Parser* p) {
    int   brace_depth = p->brace_depth;
    Node* node;
    if (too_deep(p, CODE_TOO_DEEP)) {
        parser_advance(p);
        node = new_node_here(p, NODE_MISSING);
    } else {
        p->depth++;
        node = any_statement(p);
        p->depth--;
    }
    if (p->panic_mode) synchronize(p, brace_depth);
    return node;
}

/* Everything after '{'. */
static Node* block(Parser* p) {
    Node* node = new_node_here(p, NODE_BLOCK);
    p->block_depth++;
    while (p->current.type != TokenRightBrace && p->current.type != TokenEof)
        node_list_add(&node->as.parts, statement(p));
    parser_consume(p, TokenRightBrace, "Expect '}' after block");
    p->block_depth--;
    return finish(p, node);
}

static Node* required_block(Parser* p, const char* error_msg) {
    if (parser_match(p, TokenLeftBrace)) return block(p);
    error_at_current(p, error_msg);
    return new_node_here(p, NODE_MISSING);
}

/* Gets the parser to the first token of a program. */
static void start(Parser* p, const char* source) {
    p->header_nesting = -1;
    scanner_init(&p->scanner, source);
    p->current = (Token){.type = TokenEof, .start = "", .length = 0, .line = 1};
    parser_advance(p);
}

Node* parse_uses(NodeArena* arena, const char* source) {
    ErrorList known = {0}, errors = {0};
    Parser    p     = {.arena = arena, .errors = &errors, .known = &known};
    start(&p, source);
    Node* uses = new_node(&p, NODE_BLOCK, &p.current);
    while (p.current.type == TokenUse) {
        int   count = errors.count;
        Node* node  = statement(&p);
        if (errors.count == count) node_list_add(&uses->as.parts, node);
    }
    error_list_free(arena->heap, &errors);
    return finish(&p, uses);
}

static Node* parse_any(NodeArena* arena, const char* source, bool has_modules, bool is_library, ErrorList* known,
                       ErrorList* errors) {
    Parser p = {.arena = arena, .errors = errors, .known = known, .has_modules = has_modules, .is_library = is_library};
    start(&p, source);

    Node* program = new_node(&p, NODE_BLOCK, &p.current);
    while (!parser_match(&p, TokenEof)) {
        if (parser_match(&p, TokenRightBrace)) {
            error(&p, "Unmatched '}'");
            p.panic_mode = false;
            p.skipping   = false;
        } else {
            node_list_add(&program->as.parts, statement(&p));
        }
    }
    return finish(&p, program);
}

Node* parse(NodeArena* arena, const char* source, bool has_modules, ErrorList* known, ErrorList* errors) {
    return parse_any(arena, source, has_modules, false, known, errors);
}

Node* parse_library(NodeArena* arena, const char* source, ErrorList* known, ErrorList* errors) {
    return parse_any(arena, source, true, true, known, errors);
}
