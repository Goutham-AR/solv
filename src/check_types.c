#include "check_parts.h"

/* ── Structs ── */

Field* find_field(const TypeInfo* info, const Token* name) {
    for (int i = 0; i < info->field_count; i++) {
        if (identifiers_equal(&info->fields[i].name, name)) return &info->fields[i];
    }
    return NULL;
}

Function* find_method(const TypeInfo* info, const Token* name) {
    for (Function* method = info->methods; method != NULL; method = method->next_method) {
        if (identifiers_equal(&method->name, name)) return method;
    }
    return NULL;
}

/* A position that doesn't fit into an operand isn't used. A struct has no more than 255 fields. */
Place place_of_method(const Function* method) {
    if (method->position > UINT8_MAX) return (Place){.kind = BY_NAME};
    return (Place){.kind = METHOD_AT, .position = (u8)method->position};
}

static void set_place(const Node* node, Place place) { ((Node*)node)->as.place = place; }

static void set_field_place(const Node* node, const TypeInfo* info, const Field* field) {
    set_place(node, (Place){.kind = FIELD_AT, .position = (u8)(field - info->fields)});
}

/* Checks the default of a field, unless that was already done. */
void check_default(Checker* c, TypeInfo* info, Field* field) {
    if (field->progress != NOT_STARTED || field->node->as.value == NULL) return;
    field->progress = STARTED;

    Context  context       = {.function = NULL, .code = &info->defaults};
    Context* outer_context = c->context;
    Scope*   outer_scope   = c->scope;
    c->context             = &context;
    c->scope               = new_scope(c, info->scope);
    if (info->scope->parameter_count > 0) c->scope->enum_level = c->scope->level;
    flow_enter(&c->flow, &context.body, info->scope->outer != &c->globals);

    Want  want = {.use = NEEDED, .type = field->type, .what = "%N", .name = &field->name};
    Type* type = expression(c, field->node->as.value, &want);
    if (field->type == NULL) {
        if (is_only_nil(type)) type = report_only_nil(c, field->node->as.value, &field->name);
        const Type* leaving = leaves_block(type, info->type->as.declared.level, info->scope, NULL);
        field->type         = leaving == NULL ? kept(type) : report_leaving(c, field->node->as.value, leaving);
    }

    flow_leave(&c->flow);
    c->context      = outer_context;
    c->scope        = outer_scope;
    field->progress = DONE;
}

/* Finds the type of a field, as it is in the struct's own code. */
static Type* type_of_field(Checker* c, TypeInfo* info, Field* field) {
    if (field->type != NULL) return field->type;
    if (field->progress == NOT_STARTED && info->scope->outer == &c->globals && c->depth <= JUMP_DEPTH_MAX) {
        check_default(c, info, field);
        return field->type;
    }
    const Token* name = &field->name;
    report_token(c, name, field->progress == STARTED ? "The default of %N uses %N itself, so it needs a written type"
                                                     : "%N is used before this line, so it needs a written type", name, name);
    field->type = simple_type(TYPE_ERROR);
    return field->type;
}

/* Finds the type of a method that `node` gets or calls on a value of type `receiver`, or on the struct if that is NULL. */
Made use_method(Checker* c, const Node* node, Function* method, Type* receiver) {
    const Token* name = &node->as.name;
    if (c->context == NULL && method->code.global_method != NULL && in_this_program(c, method->declaration->start) &&
        c->statement->start < method->declaration->start)
        report_token(c, name, "%N is only defined on line %d, so it can't be called yet when this runs", name,
                     method->name.line);
    else
        calls_code(c, node, &method->code);
    type_of_function(c, method);
    if (node->type == NODE_INVOKE) set_place(node, place_of_method(method));
    return use_function(c, node, method, receiver);
}

bool is_enum(const TypeInfo* info) { return info->node->type == NODE_ENUM; }

static Type* no_member(Checker* c, const TypeInfo* info, const Token* name, bool itself) {
    report_token(c, name, !is_enum(info) ? "%N has no field or method called %N"
                          : itself       ? "%N has no variant or method called %N"
                                         : "%N has no method called %N, and only a match can read what a variant holds",
                 shown(c, info), name);
    return simple_type(TYPE_ERROR);
}

/* What a variant holds, as in "Shape.Rect holds 2 values (width: number, height: number)". */
void add_variant(Text* text, const TypeInfo* info, const Variant* variant) {
    int i = 0;
    write_declared_name(text, info->type);
    add_text(text, ".%N holds ", &variant->name);
    if (variant->count == 0) {
        text_add_string(text, "no values");
        return;
    }
    add_text(text, "%d value%s ", variant->count, variant->count == 1 ? "" : "s");
    for (const Node* node = variant->node->as.parts.first; node != NULL; node = node->next, i++)
        add_text(text, is_kind(variant->values[i], TYPE_ERROR) ? "%s%N" : "%s%N: %Y", i == 0 ? "(" : ", ",
                 &node->as.name, variant->values[i]);
    text_add_string(text, ")");
}

/* `Enum.Variant`, or with `node` being a call `Enum.Variant(...)`. */
Type* variant_value(Checker* c, const Node* node, const TypeInfo* info, const Variant* variant, const Want* want) {
    bool        has_brackets = node->type == NODE_INVOKE;
    int         given        = has_brackets ? node->as.parts.count : 0;
    const Node* argument     = has_brackets ? node->as.parts.first : NULL;
    const Node* value        = variant->node->as.parts.first;
    if (has_brackets && variant->count == 0) {
        report_token(c, &node->as.name, "%N.%N holds no values, so it is used without brackets", shown(c, info), &variant->name);
        for (Want any = anything(); argument != NULL; argument = argument->next) expression(c, argument, &any);
        return simple_type(TYPE_ERROR);
    }
    Made      made = make_value(c, node, info);
    Argument* list = POOL_ARRAY(&c->pool, Argument, given);
    for (int i = 0; argument != NULL; argument = argument->next, i++) {
        list[i] = (Argument){.node = argument, .want = anything()};
        if (value == NULL) continue;
        list[i].want = (Want){.use = NEEDED, .type = part_of_value(c, made.type, info, variant->values[i]), .what = "%N",
                              .name = &value->as.name};
        value        = value->next;
    }
    check_arguments(c, &made, list, given, want);
    if (given != variant->count) {
        Text text = {.pool = &c->pool};
        add_variant(&text, info, variant);
        if (has_brackets) add_text(&text, ", but gets %d here", given);
        else              add_text(&text, ", so they have to follow in brackets");
        report_text(c, node->as.name.start, node->as.name.length, &text);
        quiet(made.type);
    }
    return made.type;
}

/* `left.name`, but not in front of brackets. */
Type* get_field(Checker* c, const Node* node, Type* left, const Want* want) {
    const Token* name   = &node->as.name;
    bool         itself = is_kind(left, TYPE_STRUCT_ITSELF) || is_kind(left, TYPE_ENUM_ITSELF);
    note(c, name, NOTE_MEMBER, NULL, left);
    if (is_kind(left, TYPE_MODULE_ITSELF)) {
        Variable* variable = find_in_module(c, settled(left)->as.module, name);
        if (variable != NULL) note(c, name, NOTE_VARIABLE, variable, NULL);
        return variable != NULL ? value_of_variable(c, node, variable) : simple_type(TYPE_ERROR);
    }
    if (!itself) left = never_nil(c, node->left, finish(c, node->left, left, &ANY_VALUE), "using '.%N'", name);
    left = settled(left);
    if (is_lost(left)) return simple_type(TYPE_ERROR);
    if (left->kind == TYPE_UNKNOWN) return report_unknown(c, node->left, left);
    if (!itself && left->kind != TYPE_STRUCT && left->kind != TYPE_ENUM) {
        report(c, node->left, "Only structs have fields and methods, but this is %H", left);
        return simple_type(TYPE_ERROR);
    }

    TypeInfo*      info    = left->as.declared.info;
    Field*         field   = find_field(info, name);
    Function*      method  = find_method(info, name);
    const Variant* variant = find_variant(info->type, name);
    if (field != NULL && !itself)        note(c, name, NOTE_FIELD, field, NULL);
    else if (variant != NULL && itself)  note(c, name, NOTE_VARIANT, variant, NULL);
    else if (method != NULL)             note(c, name, NOTE_METHOD, method, NULL);
    else if (field != NULL)              note(c, name, NOTE_FIELD, field, NULL);
    else if (variant != NULL)            note(c, name, NOTE_VARIANT, variant, NULL);
    if (field != NULL && !itself) {
        set_field_place(node, info, field);
        return part_of_value(c, left, info, type_of_field(c, info, field));
    }
    if (variant != NULL && itself) return variant_value(c, node, info, variant, want);
    if (field != NULL) {
        report_token(c, name, "%N is the struct itself, and only its values have the field %N", shown(c, info), name);
    } else if (variant != NULL) {
        report_token(c, name, "%N is a variant, so it comes after the name of the enum: %N.%N", name, shown(c, info), name);
    } else if (method == NULL) {
        return no_member(c, info, name, itself);
    } else if (!can_use_method(c, method, name)) {
        return simple_type(TYPE_ERROR);
    } else if (itself && !method->has_self) {
        becomes_value(c, &method->code);
        return use_method(c, node, method, NULL).type;
    } else if (method->has_self) {
        report_token(c, name, "%N is a method, so it can only be called on a value, as in value.%N()", name, name);
    } else {
        report_token(c, name, is_enum(info) ? "%N has no self, so it belongs to the enum: %N.%N"
                                            : "%N has no self, so it belongs to the struct: %N.%N", name, shown(c, info), name);
    }
    return simple_type(TYPE_ERROR);
}

/* The type of a whole assignment to a place of type `type`. */
Type* type_after(Type* type, Type* value) {
    if (is_lost(value)) return simple_type(TYPE_ERROR);
    return is_not_nil(value) ? without_nil(type) : type;
}

Type* set_field(Checker* c, const Node* node, Type* left) {
    const Token* name  = &node->as.name;
    Want         want  = {.use = NEEDED, .type = simple_type(TYPE_ERROR), .what = "%N", .name = name};
    bool         itself = is_kind(left, TYPE_STRUCT_ITSELF) || is_kind(left, TYPE_ENUM_ITSELF);
    bool         in_module = is_kind(left, TYPE_MODULE_ITSELF);
    note(c, name, NOTE_MEMBER, NULL, left);
    if (!itself && !in_module) left = never_nil(c, node->left, finish(c, node->left, left, &ANY_VALUE), "using '.%N'", name);
    if (left->kind == TYPE_UNKNOWN) left = report_unknown(c, node->left, left);

    if (in_module) {
        const CheckedModule* module   = settled(left)->as.module;
        const Variable*      variable = find_in_module(c, module, name);
        if (variable != NULL) note(c, name, NOTE_VARIABLE, variable, NULL);
        if (variable != NULL) report_outside(c, name, variable, module);
    } else if (itself) {
        const TypeInfo* info = settled(left)->as.declared.info;
        report(c, node->left, is_enum(info) ? "%N is an enum, and what belongs to it can't be changed"
                                            : "%N is the struct itself, and only the fields of its values can be changed",
               shown(c, info));
    } else if (left->kind == TYPE_STRUCT) {
        TypeInfo* info  = left->as.declared.info;
        Field*      field = find_field(info, name);
        if (field != NULL) note(c, name, NOTE_FIELD, field, NULL);
        else               note(c, name, NOTE_METHOD, find_method(info, name), NULL);
        if (field != NULL) {
            set_field_place(node, info, field);
            want.type = part_of_value(c, left, info, type_of_field(c, info, field));
        } else if (find_method(info, name) != NULL) {
            report_token(c, name, "%N is a method, so it can't be changed", name);
        } else {
            report_token(c, name, "%N has no field called %N", shown(c, info), name);
        }
    } else if (!is_lost(left)) {
        report(c, node->left, "Only structs have fields, but this is %H", left);
    }
    Type* value = expression(c, node->as.value, &want);
    has_effect(c, node);
    return is_lost(want.type) || is_lost(value) ? simple_type(TYPE_ERROR) : type_after(want.type, value);
}

/* `Name { field: value, ... }`. */
Type* struct_value(Checker* c, const Node* node, Type* left, const Want* needed) {
    left             = settled(left);
    TypeInfo* info = left->kind == TYPE_STRUCT_ITSELF ? left->as.declared.info : NULL;
    u8          given[(UINT8_MAX + 1) / 8] = {0};
    if (info == NULL && !is_lost(left))
        report(c, node->left, "%N isn't a struct, so it can't create a value with { }", &node->left->as.name);
    if (info != NULL && info->node->as.has_semicolon) {
        report(c, node->left, "A %N can't be made with { }, only by the functions of %s", &info->name,
               info->naming.module != NULL ? info->naming.module->path : "its module");
        info = NULL;
        left = simple_type(TYPE_ERROR);
    }

    Made      made  = {0};
    Argument* list  = POOL_ARRAY(&c->pool, Argument, node->as.parts.count);
    int       count = 0;
    if (info != NULL) made = make_value(c, node, info);
    for (const Node* part = node->as.parts.first; part != NULL; part = part->next) {
        const Token* name  = &part->as.name;
        Field*       field = info != NULL ? find_field(info, name) : NULL;
        Want         want  = {.use = NEEDED, .type = simple_type(TYPE_ERROR), .what = "%N", .name = name};
        if (field != NULL) note(c, name, NOTE_FIELD, field, NULL);
        if (field != NULL) {
            int position = (int)(field - info->fields);
            if (given[position / 8] & (1 << position % 8)) report_token(c, name, "%N already has a value here", name);
            else                                           want.type = part_of_value(c, made.type, info, type_of_field(c, info, field));
            given[position / 8] |= (u8)(1 << position % 8);
            set_field_place(part, info, field);
        } else if (info != NULL) {
            report_token(c, name, "%N has no field called %N", shown(c, info), name);
        }
        list[count++] = (Argument){.node = part->as.value, .want = want};
    }
    check_arguments(c, &made, list, count, needed);
    if (info == NULL) return simple_type(TYPE_ERROR);

    Text missing       = {.pool = &c->pool};
    bool uses_defaults = false;
    for (int i = 0; i < info->field_count; i++) {
        const Field* field = &info->fields[i];
        if (given[i / 8] & (1 << i % 8)) continue;
        if (field->node->as.value == NULL) {
            add_text(&missing, missing.length > 0 ? ", %N" : "%N", &field->name);
        } else {
            uses_defaults = true;
        }
    }
    if (uses_defaults && (info->defaults.calls != NULL || info->defaults.calls_any || !info->defaults_checked))
        calls_code(c, node, &info->defaults);
    ((Node*)node)->as.has_all_fields = !uses_defaults;
    if (missing.length > 0) {
        report(c, node->left, "This %N needs a value for %s", shown(c, info), missing.chars);
        quiet(made.type);
    }
    return made.type;
}
