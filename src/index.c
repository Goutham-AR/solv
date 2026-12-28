#include "index.h"
#include "check_parts.h"
#include <stdlib.h>
#include <string.h>

/*
 * The checker calls index_note() for each name that it looks up or that a program defines.
 * For a hover or a definition, the index keeps those at the place that was asked about.
 * For a completion, the language server has put a name that nothing defines at the
 * place, and the index keeps what the checker knew when it got there: the names in the
 * scopes around it, or the type before a '.'. All of it is turned into an answer once
 * the checker is done, while the types and the sources are still there.
 */

/* The programs that were checked, and the checker that knows their types. */
typedef struct {
    Checker*       checker;
    const Program* programs;
    int            count;
} Programs;

typedef struct Note {
    const char* start;
    int         length;
    NoteKind    kind;
    const void* target;
} Note;

/* The names that a scope had when the checker got to the place. Later ones come before them in its lists. */
typedef struct {
    Variable* variables;
    TypeName* type_names;
} SavedScope;

typedef struct Snapshot {
    Type*                left;   /* the type before the '.', or NULL */
    const CheckedModule* module; /* the file that was checked, or NULL for the main file */
    SavedScope*          scopes; /* from the innermost one out */
    int                  count;
} Snapshot;

static char* duplicate(const char* text) {
    size_t length = strlen(text);
    char*  copy   = malloc(length + 1);
    if (copy == NULL) abort();
    memcpy(copy, text, length + 1);
    return copy;
}

void index_init(Index* index, Question question, const char* path, int offset, bool in_bytes) {
    *index = (Index){.question = question, .path = path, .offset = offset, .in_bytes = in_bytes};
}

void index_free(Index* index) {
    free(index->hover);
    free(index->target_path);
    for (int i = 0; i < index->item_count; i++) {
        free(index->items[i].label);
        free(index->items[i].detail);
    }
    free(index->items);
    free(index->notes);
    if (index->snapshot != NULL) free(index->snapshot->scopes);
    free(index->snapshot);
    *index = (Index){0};
}

void index_start(Index* index, const char* source, const char* path) {
    index->recording = index->path == NULL ? path == NULL : path != NULL && strcmp(path, index->path) == 0;
    if (index->recording) index->source = source;
}

/* ── What the checker tells ── */

static void take_snapshot(Index* index, Checker* c, PlaceKind place, Type* left) {
    Snapshot* snapshot = calloc(1, sizeof(Snapshot));
    if (snapshot == NULL) abort();
    snapshot->left   = left;
    snapshot->module = c->module;
    for (const Scope* scope = c->scope; scope != NULL; scope = scope->outer) snapshot->count++;
    snapshot->scopes = calloc((size_t)snapshot->count + 1, sizeof(SavedScope));
    if (snapshot->scopes == NULL) abort();
    int i = 0;
    for (const Scope* scope = c->scope; scope != NULL; scope = scope->outer)
        snapshot->scopes[i++] = (SavedScope){.variables = scope->variables, .type_names = scope->type_names};
    index->snapshot = snapshot;
    index->place    = place;
}

static bool is_member(NoteKind kind) {
    return kind == NOTE_MEMBER || kind == NOTE_TYPE_MEMBER || kind == NOTE_PATTERN_MEMBER;
}

void index_note(Index* index, Checker* c, const Token* name, NoteKind kind, const void* target, Type* left) {
    if (!index->recording || name->start < index->source || name->start >= c->source_end) return;
    int offset = (int)(name->start - index->source);
    if (index->question == ASK_COMPLETION) {
        if (offset != index->offset || index->snapshot != NULL) return;
        switch (kind) {
        case NOTE_VARIABLE:       take_snapshot(index, c, PLACE_NAME, NULL); break;
        case NOTE_TYPE_MODULE:    take_snapshot(index, c, PLACE_TYPE, NULL); break;
        case NOTE_DEFINITION:     take_snapshot(index, c, NO_PLACE, NULL); break; /* a new name: nothing to complete */
        case NOTE_TYPE:           take_snapshot(index, c, PLACE_TYPE, NULL); break;
        case NOTE_MEMBER:         take_snapshot(index, c, PLACE_MEMBER, left); break;
        case NOTE_TYPE_MEMBER:    take_snapshot(index, c, PLACE_TYPE_MEMBER, left); break;
        case NOTE_PATTERN_MEMBER: take_snapshot(index, c, PLACE_PATTERN_MEMBER, left); break;
        default: break;
        }
        return;
    }
    if (target == NULL || is_member(kind)) return;
    if (index->offset < offset || index->offset > offset + name->length) return;
    if (index->note_count == index->note_capacity) {
        index->note_capacity = GROW_CAPACITY(index->note_capacity);
        index->notes         = realloc(index->notes, sizeof(Note) * (size_t)index->note_capacity);
        if (index->notes == NULL) abort();
    }
    index->notes[index->note_count++] = (Note){.start = name->start, .length = name->length, .kind = kind, .target = target};
}

/* ── Places ── */

/* How many bytes the character at `c` has, and how many UTF-16 units. A byte that isn't valid UTF-8 counts as one character. */
static int character_size(const unsigned char* c, int* units) {
    *units = 1;
    int size = c[0] < 0x80 ? 1 : c[0] >= 0xC2 && c[0] <= 0xDF ? 2 : c[0] >= 0xE0 && c[0] <= 0xEF ? 3
             : c[0] >= 0xF0 && c[0] <= 0xF4 ? 4 : 1;
    for (int i = 1; i < size; i++) {
        if ((c[i] & 0xC0) != 0x80) return 1;
    }
    if (size == 4) *units = 2;
    return size;
}

/* Whether a line ends at `c`, which then is its last character: a '\n', a '\r' without one after it, or both. */
static bool ends_line(const char* c) { return *c == '\n' || (*c == '\r' && c[1] != '\n'); }

Position index_position(const char* text, int offset, bool in_bytes) {
    Position    position = {0};
    const char* end      = text + offset;
    const char* line     = text;
    for (const char* c = text; c < end && *c != '\0'; c++) {
        if (!ends_line(c)) continue;
        position.line++;
        line = c + 1;
    }
    for (const char* c = line; c < end && *c != '\0' && *c != '\n' && *c != '\r';) {
        int units;
        int size = character_size((const unsigned char*)c, &units);
        position.character += in_bytes ? size : units;
        c += size;
    }
    return position;
}

int index_offset(const char* text, Position position, bool in_bytes) {
    const char* c = text;
    for (int line = 0; line < position.line && *c != '\0'; c++) {
        if (ends_line(c)) line++;
    }
    for (int count = 0; count < position.character && *c != '\0' && *c != '\n' && *c != '\r';) {
        int units;
        int size = character_size((const unsigned char*)c, &units);
        count += in_bytes ? size : units;
        if (count > position.character) break;
        c += size;
    }
    return (int)(c - text);
}

/* ── Answers ── */

static const Program* program_with(const Programs* session, const char* place) {
    for (int i = 0; i < session->count; i++) {
        const char* source = session->programs[i].source;
        if (place >= source && place <= source + strlen(source)) return &session->programs[i];
    }
    return NULL;
}

static const Program* program_of_module(const Programs* session, int module) {
    for (int i = 0; i < session->count; i++) {
        if (session->programs[i].module == module) return &session->programs[i];
    }
    return NULL;
}

static void set_target(Index* index, const Program* program, const char* start, int length) {
    if (program == NULL) return;
    index->has_target        = true;
    index->target_path       = program->path != NULL ? duplicate(program->path) : NULL;
    index->target_in_library = program->in_library;
    index->target_start      = index_position(program->source, (int)(start - program->source), index->in_bytes);
    index->target_end        = index_position(program->source, (int)(start + length - program->source), index->in_bytes);
}

/* What a variable stands for in its own file, if a `use` has taken it from there. */
static const Variable* original(const Variable* variable) {
    for (int depth = 0; variable->from != NULL && depth < 100; depth++) {
        const Variable* other = find_in_scope(&variable->from->scope, &variable->name);
        if (other == NULL || other == variable) break;
        variable = other;
    }
    return variable;
}

static Type* type_of(const Variable* variable) {
    return variable->function != NULL ? variable->function->type : variable->type;
}

static void add_type(Text* text, Type* type) {
    if (type == NULL) text_add_string(text, "?");
    else              write_type(text, type, false);
}

/* `Shape.Round(circle: Circle)`, or `Shape.Empty`. */
static void add_variant_text(Text* text, const Variant* variant) {
    write_declared_name(text, variant->type);
    text_add_string(text, ".");
    text_add(text, variant->name.start, variant->name.length);
    int i = 0;
    for (const Node* node = variant->node->as.parts.first; node != NULL; node = node->next, i++) {
        text_add_string(text, i == 0 ? "(" : ", ");
        text_add(text, node->as.name.start, node->as.name.length);
        text_add_string(text, ": ");
        add_type(text, i < variant->count ? variant->values[i] : NULL);
    }
    if (i > 0) text_add_string(text, ")");
}

/* `struct Circle { r: number }` or `enum Shape { Round(circle: Circle), Square(side: number) }`. */
static void add_declared_text(Text* text, const TypeInfo* info) {
    text_add_string(text, is_enum(info) ? "enum " : "struct ");
    write_type(text, info->type, false);
    int count = is_enum(info) ? info->type->as.declared.variant_count : info->field_count;
    for (int i = 0; i < count; i++) {
        text_add_string(text, i == 0 ? " { " : ", ");
        if (is_enum(info)) {
            const Variant* variant = &info->type->as.declared.variants[i];
            text_add(text, variant->name.start, variant->name.length);
            int j = 0;
            for (const Node* node = variant->node->as.parts.first; node != NULL; node = node->next, j++) {
                text_add_string(text, j == 0 ? "(" : ", ");
                text_add(text, node->as.name.start, node->as.name.length);
                text_add_string(text, ": ");
                add_type(text, j < variant->count ? variant->values[j] : NULL);
            }
            if (j > 0) text_add_string(text, ")");
        } else {
            text_add(text, info->fields[i].name.start, info->fields[i].name.length);
            text_add_string(text, ": ");
            add_type(text, info->fields[i].type);
        }
    }
    if (count > 0) text_add_string(text, " }");
    else if (is_enum(info) || !info->node->as.has_semicolon) text_add_string(text, " {}"); /* not Task or Channel, which have no { } */
}

static void add_line_comment(Text* text, const char* start, const char* end) {
    while (start < end && (*start == '/' || *start == ' ' || *start == '\t')) start++;
    while (end > start && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r')) end--;
    if (end == start) return;
    if (text->length > 0) text_add_string(text, "\n");
    text_add(text, start, (int)(end - start));
}

/*
 * Whether a name is the one that its line defines: the first after `def`, `struct`, `enum`
 * or `pub`, or the first on the line, as a field or a variant. Only that one has the
 * comments around the line.
 */
static bool defined_by_line(const char* line, const char* name) {
    static const char* const words[] = {"pub", "def", "struct", "enum", NULL};
    const char*              c       = line;
    while (c < name) {
        while (*c == ' ' || *c == '\t') c++;
        if (c == name) return true;
        bool is_word = false;
        for (int i = 0; words[i] != NULL && !is_word; i++) {
            size_t length = strlen(words[i]);
            if (strncmp(c, words[i], length) == 0 && (c[length] == ' ' || c[length] == '\t')) {
                c += length;
                is_word = true;
            }
        }
        if (is_word) continue;
        /* the struct of a method, as in `def Circle.area` */
        const char* start = c;
        while ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '_') c++;
        if (c == start || *c != '.' || c + 1 != name) return false;
        return true;
    }
    return c == name;
}

/* The comment of a definition: the lines of `//` right above it, or else the one at the end of its line. */
static void add_comment(Text* text, const char* source, const char* name) {
    const char* line = name;
    while (line > source && line[-1] != '\n') line--;
    if (!defined_by_line(line, name)) return;
    const char* first = line; /* of the comment lines above */
    while (first > source) {
        const char* above = first - 1;
        while (above > source && above[-1] != '\n') above--;
        const char* c = above;
        while (*c == ' ' || *c == '\t') c++;
        if (c[0] != '/' || c[1] != '/') break;
        first = above;
    }
    for (const char* c = first; c < line;) {
        const char* end   = strchr(c, '\n');
        const char* start = c;
        while (*start == ' ' || *start == '\t') start++;
        add_line_comment(text, start, end);
        c = end + 1;
    }
    if (first < line) return;
    bool in_string = false;
    for (const char* c = name; *c != '\0' && *c != '\n'; c++) {
        if (*c == '"') in_string = !in_string;
        else if (in_string && *c == '\\' && c[1] != '\0') c++;
        else if (!in_string && c[0] == '/' && c[1] == '/') {
            add_line_comment(text, c, c + strcspn(c, "\n"));
            return;
        }
    }
}

/* Describes what a variable stands for. Returns the name that defines it, or NULL if that is a file or nothing. */
static const Token* describe_variable(Index* index, const Programs* session, const Variable* variable, Text* code) {
    variable   = original(variable);
    Type* type = type_of(variable);
    if (type != NULL && is_kind(type, TYPE_MODULE_ITSELF)) {
        const CheckedModule* module = settled(type)->as.module;
        text_add_string(code, "module ");
        text_add(code, variable->name.start, variable->name.length);
        const Program* program = program_of_module(session, module->number);
        if (program != NULL && program->path != NULL) {
            text_add_string(code, " (");
            text_add_string(code, program->path);
            text_add_string(code, ")");
        }
        if (program != NULL) set_target(index, program, program->source, 0);
        return NULL;
    }
    if (type != NULL && (is_kind(type, TYPE_STRUCT_ITSELF) || is_kind(type, TYPE_ENUM_ITSELF))) {
        const TypeInfo* info = settled(type)->as.declared.info;
        add_declared_text(code, info);
        return &info->name;
    }
    text_add(code, variable->name.start, variable->name.length);
    text_add_string(code, ": ");
    if (type != NULL && is_kind(type, TYPE_BUILT_IN)) {
        static const char* const built_ins[] = {"def(any)", "def([T], T)", "def(string or [T] or {K: V}) -> number",
                                                "def({K: V}, K) -> bool"};
        text_add_string(code, built_ins[settled(type)->as.built_in]);
        return NULL;
    }
    add_type(code, type);
    return &variable->name;
}

/* Finds what the name at the place stands for, and where that is defined. */
static void answer_name(Index* index, const Programs* session) {
    if (index->note_count == 0) return;
    const Note*  note    = &index->notes[0];
    Text         code    = {.pool = &session->checker->pool};
    const Token* defined = NULL; /* the name that defines it */
    switch (note->kind) {
    case NOTE_VARIABLE:
    case NOTE_DEFINITION:
    case NOTE_TYPE_MODULE:
        defined = describe_variable(index, session, note->target, &code);
        break;
    case NOTE_FIELD: {
        const Field* field = note->target;
        text_add(&code, field->name.start, field->name.length);
        text_add_string(&code, ": ");
        add_type(&code, field->type);
        defined = &field->name;
        break;
    }
    case NOTE_METHOD: {
        const Function* method = note->target;
        text_add(&code, method->name.start, method->name.length);
        text_add_string(&code, ": ");
        add_type(&code, method->type);
        defined = &method->name;
        break;
    }
    case NOTE_VARIANT: {
        const Variant* variant = note->target;
        add_variant_text(&code, variant);
        defined = &variant->name;
        break;
    }
    case NOTE_INFO: {
        const TypeInfo* info = note->target;
        add_declared_text(&code, info);
        defined = &info->name;
        break;
    }
    case NOTE_TYPE: {
        const TypeName* type_name = note->target;
        if (type_name->info != NULL) {
            add_declared_text(&code, type_name->info);
            defined = &type_name->info->name;
        } else {
            text_add_string(&code, "type parameter ");
            text_add(&code, type_name->name.start, type_name->name.length);
            defined = &type_name->name;
        }
        break;
    }
    default:
        return;
    }
    const Program* program = defined != NULL ? program_with(session, defined->start) : NULL;
    if (program != NULL) set_target(index, program, defined->start, defined->length);
    if (code.length == 0) return;

    Text hover = {.pool = code.pool};
    text_add_string(&hover, "```solv\n");
    text_add_string(&hover, code.chars);
    text_add_string(&hover, "\n```");
    if (program != NULL) {
        Text comment = {.pool = code.pool};
        add_comment(&comment, program->source, defined->start);
        if (comment.length > 0) {
            text_add_string(&hover, "\n\n");
            text_add_string(&hover, comment.chars);
        }
    }
    index->hover = duplicate(hover.chars);
}

/* ── Completion ── */

static bool has_item(const Index* index, const char* label, int length) {
    for (int i = 0; i < index->item_count; i++) {
        if ((int)strlen(index->items[i].label) == length && memcmp(index->items[i].label, label, (size_t)length) == 0) return true;
    }
    return false;
}

static void add_item(Index* index, const char* label, int length, ItemKind kind, Text* detail) {
    if (length == 0 || has_item(index, label, length)) return;
    if (index->item_count == index->item_capacity) {
        index->item_capacity = GROW_CAPACITY(index->item_capacity);
        index->items         = realloc(index->items, sizeof(Item) * (size_t)index->item_capacity);
        if (index->items == NULL) abort();
    }
    char* copy = malloc((size_t)length + 1);
    if (copy == NULL) abort();
    memcpy(copy, label, (size_t)length);
    copy[length] = '\0';
    bool known = detail != NULL && detail->length > 0 && strcmp(detail->chars, "...") != 0; /* "..." is a type that isn't known yet */
    index->items[index->item_count++] = (Item){.label = copy, .kind = kind, .detail = known ? duplicate(detail->chars) : NULL};
}

static void add_token(Index* index, const Token* name, ItemKind kind, Text* detail) {
    add_item(index, name->start, name->length, kind, detail);
}

static void add_variable_item(Index* index, Pool* pool, const Variable* variable) {
    Text      detail = {.pool = pool};
    ItemKind  kind   = ITEM_VARIABLE;
    const Variable* source = original(variable);
    Type*     type   = type_of(source);
    if (type != NULL) {
        Type* kind_of = settled(type);
        if (kind_of->kind == TYPE_MODULE_ITSELF) {
            kind = ITEM_MODULE;
            text_add_string(&detail, "module");
        } else if (kind_of->kind == TYPE_STRUCT_ITSELF || kind_of->kind == TYPE_ENUM_ITSELF) {
            kind = kind_of->kind == TYPE_STRUCT_ITSELF ? ITEM_STRUCT : ITEM_ENUM;
            text_add_string(&detail, kind == ITEM_STRUCT ? "struct" : "enum");
        } else if (kind_of->kind == TYPE_BUILT_IN) {
            static const char* const built_ins[] = {"def(any)", "def([T], T)", "def(string or [T] or {K: V}) -> number",
                                                    "def({K: V}, K) -> bool"};
            kind = ITEM_FUNCTION;
            text_add_string(&detail, built_ins[kind_of->as.built_in]);
        } else {
            if (kind_of->kind == TYPE_FUNCTION) kind = ITEM_FUNCTION;
            write_type(&detail, type, false);
        }
    }
    add_token(index, &variable->name, kind, &detail);
}

static void add_type_name_item(Index* index, const TypeName* type_name) {
    ItemKind kind = type_name->info == NULL ? ITEM_TYPE_PARAMETER : is_enum(type_name->info) ? ITEM_ENUM : ITEM_STRUCT;
    add_token(index, &type_name->name, kind, NULL);
}

/* Whether the file that was checked can use a method. */
static bool can_use(const Snapshot* snapshot, const Function* method) {
    return method->info == NULL || method->info->module == snapshot->module || method->declaration->is_pub;
}

static void add_members(Index* index, Checker* c, const Snapshot* snapshot, PlaceKind place) {
    Pool* pool = &c->pool;
    Type* left = snapshot->left != NULL ? settled(snapshot->left) : NULL;
    if (left != NULL && left->kind == TYPE_OPTIONAL) left = without_nil(left);
    if (left == NULL) return;

    if (left->kind == TYPE_MODULE_ITSELF) {
        for (const Variable* variable = left->as.module->scope.variables; variable != NULL; variable = variable->next) {
            if (variable->node == NULL || variable->use != NULL || !variable->node->is_pub) continue;
            Type* type      = type_of(variable);
            bool  is_struct = type != NULL && is_kind(type, TYPE_STRUCT_ITSELF);
            bool  is_enum_  = type != NULL && is_kind(type, TYPE_ENUM_ITSELF);
            if (place == PLACE_TYPE_MEMBER && !is_struct && !is_enum_) continue;
            if (place == PLACE_PATTERN_MEMBER && !is_enum_) continue;
            add_variable_item(index, pool, variable);
        }
        return;
    }
    if (place == PLACE_TYPE_MEMBER) return;
    bool itself = left->kind == TYPE_STRUCT_ITSELF || left->kind == TYPE_ENUM_ITSELF;
    if (!itself && left->kind != TYPE_STRUCT && left->kind != TYPE_ENUM) return;
    TypeInfo* info = left->as.declared.info;
    if (itself && is_enum(info)) {
        for (int i = 0; i < info->type->as.declared.variant_count; i++) {
            const Variant* variant = &info->type->as.declared.variants[i];
            Text           detail  = {.pool = pool};
            add_variant_text(&detail, variant);
            add_token(index, &variant->name, ITEM_CASE, &detail);
        }
    }
    if (place == PLACE_PATTERN_MEMBER) return;
    if (!itself) {
        for (int i = 0; i < info->field_count; i++) {
            const Field* field  = &info->fields[i];
            Text         detail = {.pool = pool};
            if (field->type != NULL) write_type(&detail, part_of_value(c, left, info, field->type), false);
            add_token(index, &field->name, ITEM_FIELD, &detail);
        }
    }
    for (const Function* method = info->methods; method != NULL; method = method->next_method) {
        if (method->has_self == itself || !can_use(snapshot, method)) continue;
        Text detail = {.pool = pool};
        if (method->type != NULL) write_type(&detail, method->type, false);
        add_token(index, &method->name, ITEM_METHOD, &detail);
    }
}

static void answer_completion(Index* index, Checker* c) {
    const Snapshot* snapshot = index->snapshot;
    if (snapshot == NULL || index->place == NO_PLACE) return;
    if (index->place != PLACE_NAME && index->place != PLACE_TYPE) {
        add_members(index, c, snapshot, index->place);
        return;
    }
    for (int i = 0; i < snapshot->count; i++) {
        const SavedScope* scope = &snapshot->scopes[i];
        if (index->place == PLACE_NAME) {
            for (const Variable* variable = scope->variables; variable != NULL; variable = variable->next)
                add_variable_item(index, &c->pool, variable);
            continue;
        }
        for (const TypeName* type_name = scope->type_names; type_name != NULL; type_name = type_name->next)
            add_type_name_item(index, type_name);
        for (const Variable* variable = scope->variables; variable != NULL; variable = variable->next) {
            Type* type = type_of(variable);
            if (type != NULL && is_kind(type, TYPE_MODULE_ITSELF)) add_variable_item(index, &c->pool, variable);
        }
    }
    if (index->place == PLACE_TYPE) {
        static const char* const built_in[] = {"number", "string", "bool", "any", "nil"};
        for (int i = 0; i < 5; i++) add_item(index, built_in[i], (int)strlen(built_in[i]), ITEM_KEYWORD, NULL);
    }
}

void index_checked(Index* index, Checker* checker, const Program* programs, int count) {
    Programs session = {.checker = checker, .programs = programs, .count = count};
    index->checked   = true;
    index->recording = false;
    if (index->question == ASK_COMPLETION) answer_completion(index, checker);
    else                                   answer_name(index, &session);
}
