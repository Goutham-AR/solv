#include "check_parts.h"
#include <string.h>

/* ── Modules and the names from them ── */

static bool is_module(const Variable* variable) {
    return variable->type != NULL && is_kind(variable->type, TYPE_MODULE_ITSELF);
}

static bool is_type_itself(const Variable* variable) {
    return variable->type != NULL && (is_kind(variable->type, TYPE_STRUCT_ITSELF) || is_kind(variable->type, TYPE_ENUM_ITSELF));
}

/*
 * Tells the structs and enums of other files how the current one can write them, for
 * messages, or that this doesn't count any longer.
 */
void show_names(Checker* c, bool is_shown) {
    for (const Variable* variable = c->globals.variables; variable != NULL; variable = variable->next) {
        if (variable->use == NULL) continue;
        if (is_module(variable))           settled(variable->type)->as.module->name.shown = is_shown ? variable->name : (Token){0};
        else if (is_type_itself(variable)) settled(variable->type)->as.declared.info->naming.is_taken = is_shown;
    }
}

/* The struct or enum with the name that the current file has to write, as in shapes.Circle. */
const Token* shown(Checker* c, const TypeInfo* info) {
    Text   text  = {.pool = &c->pool};
    Token* token = POOL_NEW(&c->pool, Token);
    write_declared_name(&text, info->type);
    *token        = info->name;
    token->start  = text.chars;
    token->length = text.length;
    return token;
}

/* Reports that something of a module is private to it. */
static void report_private(Checker* c, const Token* name, const ModuleName* module) {
    if (module->in_library)
        report_token(c, name, "%N is private to %s, which uses it to do its work", name, module->path);
    else
        report_token(c, name, "%N is private to %s. Write pub in front of it there to use it here", name, module->path);
}

/* Finds what a module defines under a name, or reports that this file can't use it and returns NULL. */
Variable* find_in_module(Checker* c, const CheckedModule* module, const Token* name) {
    const char* path     = module->name.path;
    Variable*   variable = find_in_scope(&module->scope, name);
    if (variable == NULL)
        report_token(c, name, "There is nothing called %N in %s", name, path);
    else if (variable->use != NULL)
        report_token(c, name, "%s only uses %N and doesn't pass it on, so this file needs a use for it, too", path, name);
    else if (!variable->node->is_pub)
        report_private(c, name, &module->name);
    else
        return variable;
    return NULL;
}

/* Whether the current file can use a method. Reports it if not. */
bool can_use_method(Checker* c, const Function* method, const Token* name) {
    const CheckedModule* module = method->info->module;
    if (module == c->module || method->declaration->is_pub) return true;
    report_private(c, name, &module->name);
    return false;
}

/* Finds the struct or enum `module.name`, or reports that there is none and returns NULL. */
TypeInfo* type_in_module(Checker* c, const Token* module_name, const Token* name) {
    const Variable* module = find_variable(c, module_name);
    note(c, module_name, NOTE_TYPE_MODULE, module, NULL);
    if (module != NULL && is_module(module)) note(c, name, NOTE_TYPE_MEMBER, NULL, module->type);
    if (module == NULL) {
        report_token(c, module_name, "There is no module called %N in this file", module_name);
        return NULL;
    }
    if (!is_module(module)) {
        if (!module->ambiguous) report_token(c, module_name, "%N isn't a module here, so it has no types", module_name);
        return NULL;
    }
    const Variable* variable = find_in_module(c, settled(module->type)->as.module, name);
    if (variable == NULL) return NULL;
    note(c, name, NOTE_VARIABLE, variable, NULL);
    if (is_type_itself(variable)) return settled(variable->type)->as.declared.info;
    if (!variable->ambiguous) report_token(c, name, "%N isn't a struct or an enum, so it can't be a type", name);
    return NULL;
}

/* Reports that something from another file can't get a new value here. */
void report_outside(Checker* c, const Token* name, const Variable* variable, const CheckedModule* from) {
    if (is_type_itself(variable))
        report_token(c, name, is_kind(variable->type, TYPE_ENUM_ITSELF) ? "%N is an enum, so it can't be changed"
                                                                        : "%N is a struct, so it can't be changed", name);
    else
        report_token(c, name, "Only code in %s can give %N a new value", from->name.path, name);
}

/* ── use ── */

/* Adds how a `use` can avoid a name that is there already. `there` is " there" if that isn't the place of the message. */
static void add_other_way(Text* text, const Node* use, const Token* name, const char* there) {
    bool is_taken = use->as.use.names.count > 0;
    add_text(text, is_taken ? ". Use the whole module%s, as in use " : ". Give the module another name%s, as in use ", there);
    for (const Node* part = use->as.use.path.first; part != NULL; part = part->next)
        add_text(text, part->next != NULL ? "%N." : "%N as other", &part->as.name);
    if (is_taken) add_text(text, ", and write other.%N", name);
}

/*
 * Adds a name to the top level and reports it if that is there already. `node` is its
 * declaration, or the `use` that it comes from.
 */
Variable* add_global(Checker* c, const Token* name, const Node* node) {
    if (c->program > 1) replace_earlier(c, name);
    const Node* use      = node->type == NODE_USE ? node : NULL;
    Variable*   other    = find_in_scope(&c->globals, name);
    bool        built_in = find_in_scope(&c->built_ins, name) != NULL;
    Text        text     = {.pool = &c->pool};
    if (built_in) {
        add_text(&text, use == NULL ? "%N is built in, so this needs another name" : "%N is built in", name);
        if (use != NULL) add_other_way(&text, use, name, "");
    } else if (other != NULL) {
        add_text(&text, "%N is already defined on line %d", name, other->name.line);
        if (use != NULL)             add_other_way(&text, use, name, "");
        else if (other->use != NULL) add_other_way(&text, other->use, name, " there");
    }
    if (text.length > 0) report_text(c, name->start, name->length, &text);

    Variable* variable  = add_variable(c, &c->globals, name, NULL);
    variable->node      = node;
    variable->use       = use;
    variable->ambiguous = built_in || other != NULL;
    for (; other != NULL; other = other->next) {
        if (identifiers_equal(&other->name, name)) other->ambiguous = true;
    }
    return variable;
}

static CheckedModule* find_checked(const Checker* c, int number) {
    CheckedModule* module = c->modules;
    while (module->number != number) module = module->next;
    return module;
}

/* Adds a name that a `use` takes out of a module. It stands for the same thing as there. */
static void take_name(Checker* c, const Node* use, const CheckedModule* module, const Token* name) {
    note(c, name, NOTE_MEMBER, NULL, (Type*)&module->itself);
    const Variable* found    = find_in_module(c, module, name);
    Variable*       variable = add_global(c, name, use);
    variable->from     = module;
    variable->progress = DONE;
    variable->type     = simple_type(TYPE_ERROR);
    if (found == NULL || found->ambiguous) return;
    variable->type     = found->type;
    variable->function = found->function;
    if (!is_type_itself(found)) return;

    TypeName* type_name   = POOL_NEW(&c->pool, TypeName);
    *type_name            = *find_type_name_in(&module->scope, name);
    type_name->name       = *name;
    type_name->next       = c->globals.type_names;
    c->globals.type_names = type_name;
}

/* Adds what the `use` lines of a program bring into it. */
void add_used(Checker* c, const Node* program) {
    for (const Node* node = program->as.parts.first; node != NULL; node = node->next) {
        if (node->type != NODE_USE) continue;
        CheckedModule* module = find_checked(c, node->as.use.module);
        for (const Node* part = node->as.use.names.first; part != NULL; part = part->next) take_name(c, node, module, &part->as.name);
        if (node->as.use.names.count > 0) continue;
        const Token* name = node->as.use.has_as ? &node->as.use.name : &node->as.use.path.last->as.name;
        Variable* variable = add_global(c, name, node);
        variable->type     = &module->itself;
        variable->progress = DONE;
        if (node->as.use.has_as) note(c, &node->as.use.path.last->as.name, NOTE_VARIABLE, variable, NULL);
    }
}

/* ── The files ── */

/* Goes on with the top level of a module, which is empty. The one of the main file or the REPL waits. */
void enter_module(Checker* c, const Program* program) {
    CheckedModule* module     = POOL_NEW(&c->pool, CheckedModule);
    module->number            = program->module;
    module->name              = (ModuleName){.name = program->name, .path = program->path, .is_current = true,
                                             .in_library = program->in_library};
    module->itself.kind       = TYPE_MODULE_ITSELF;
    module->itself.as.module  = module;
    module->next              = c->modules;
    c->modules                = module;
    c->module                 = module;
    show_names(c, false);
    c->outside = c->globals;
    c->globals = (Scope){.outer = &c->built_ins};
}

void leave_module(Checker* c) {
    show_names(c, false);
    c->module->name.is_current = false;
    /* Whether a variable can be nil is only known in its own file. Others can run while that changes it. */
    for (Variable* variable = c->globals.variables; variable != NULL; variable = variable->next) variable->tracked = NULL;
    c->module->scope           = c->globals;
    c->globals                 = c->outside;
    c->module                  = NULL;
}

/* ── pub ── */

/* Ends the message about a type that needs a struct or enum that no other file can name, and reports it. */
static void report_hidden(Checker* c, const Token* name, Text* text, TypeInfo* hidden) {
    const char* keyword = is_enum(hidden) ? "enum" : "struct";
    if (hidden->is_in_block)
        add_text(text, "the %s %N, which is inside a block. Define %N at the top level, with pub in front of it",
                 keyword, &hidden->name, &hidden->name);
    else
        add_text(text, "the %s %N, which is private. Write pub in front of %s %N, too", keyword, &hidden->name, keyword, &hidden->name);
    report_text(c, name->start, name->length, text);
    hidden->naming.is_private = false;
}

/* Reports something pub if its type needs a struct or enum that no other file can name. Each of those only once. */
static void check_visible(Checker* c, const Token* name, Type* type) {
    Type* hidden = type != NULL ? private_part(type) : NULL;
    if (hidden == NULL) return;
    Text text = {.pool = &c->pool};
    add_text(&text, "%N is pub, but its type needs ", name);
    report_hidden(c, name, &text, hidden->as.declared.info);
}

/* The same for a part of a struct or enum. */
static void check_visible_part(Checker* c, const TypeInfo* info, const Token* name, Type* type) {
    Type* hidden = type != NULL ? private_part(type) : NULL;
    if (hidden == NULL) return;
    Text text = {.pool = &c->pool};
    add_text(&text, "%N is pub with all that is in it, but the type of %N needs ", &info->name, name);
    report_hidden(c, name, &text, hidden->as.declared.info);
}

static void check_visible_type(Checker* c, const TypeInfo* info) {
    for (int i = 0; i < info->field_count; i++) check_visible_part(c, info, &info->fields[i].name, info->fields[i].type);
    if (!is_enum(info)) return;
    for (int i = 0; i < info->type->as.declared.variant_count; i++) {
        const Variant* variant = &info->type->as.declared.variants[i];
        for (int j = 0; j < variant->count; j++) check_visible_part(c, info, &variant->name, variant->values[j]);
    }
}

/* Reports what other files could use, but not name the type of. */
void check_pub(Checker* c, const Node* program) {
    for (const Node* node = program->as.parts.first; node != NULL; node = node->next) {
        if (!node->is_pub) continue;
        if (node->type == NODE_DEF_METHOD) {
            const Function* method = c->globals.methods;
            while (method->declaration != node) method = method->next;
            if (method->info != NULL) check_visible(c, &method->name, method->info->type);
            check_visible(c, &method->name, method->type);
            continue;
        }
        const Variable* variable = c->globals.variables;
        while (variable->node != node) variable = variable->next;
        if (variable->ambiguous) continue;
        if (is_type_itself(variable)) check_visible_type(c, settled(variable->type)->as.declared.info);
        else check_visible(c, &variable->name, variable->function != NULL ? variable->function->type : variable->type);
    }
}
