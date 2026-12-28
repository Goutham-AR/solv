#define _POSIX_C_SOURCE 200809L /* for open_memstream() */
#include "library_parts.h"
#include <stdlib.h>
#include <string.h>

/* ── std.strings ── All positions count characters, as len() does. */

/* What trim() takes away, and to_number() allows around the number. */
static bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; }

static bool is_digit(char c) { return c >= '0' && c <= '9'; }

static bool strings_from(VM* vm, const Value* args, Value* result) {
    if (IS_STRING(args[0])) {
        *result = args[0];
        return true;
    }
    char*  text   = NULL;
    size_t length = 0;
    FILE*  out    = open_memstream(&text, &length);
    if (out == NULL) return vm_error(vm, "strings.from: there is no memory left");
    value_print(out, args[0]);
    fclose(out);
    if (length > INT32_MAX - 1) {
        free(text);
        return vm_error(vm, "strings.from: the text would be too long");
    }
    *result = string_value(vm, text, (int)length);
    free(text);
    return true;
}

/* The digits of a number literal, as in 12, 1.5 or 2.5e-7, from `i`. Returns where they end, or -1. */
static int literal_end(const char* chars, int length, int i) {
    int start = i;
    while (i < length && is_digit(chars[i])) i++;
    if (i == start) return -1;
    if (i < length && chars[i] == '.') {
        int after = ++i;
        while (i < length && is_digit(chars[i])) i++;
        if (i == after) return -1;
    }
    if (i < length && (chars[i] == 'e' || chars[i] == 'E')) {
        i++;
        if (i < length && (chars[i] == '+' || chars[i] == '-')) i++;
        int after = i;
        while (i < length && is_digit(chars[i])) i++;
        if (i == after) return -1;
    }
    return i;
}

static bool strings_to_number(VM* vm, const Value* args, Value* result) {
    if (!need_string(vm, "strings.to_number", args[0])) return false;
    const ObjString* s      = AS_STRING(args[0]);
    int              start  = 0, end = s->length;
    while (start < end && is_space(s->chars[start])) start++;
    while (end > start && is_space(s->chars[end - 1])) end--;
    bool negative = start < end && s->chars[start] == '-';
    int  digits   = start + negative;
    *result       = NIL_VAL;
    if (literal_end(s->chars, end, digits) != end) return true;

    NumberProblem problem;
    double        number       = read_number(s->chars + digits, end - digits, &problem);
    bool          has_exponent = memchr(s->chars + digits, 'e', (size_t)(end - digits)) != NULL ||
                        memchr(s->chars + digits, 'E', (size_t)(end - digits)) != NULL;
    /* As in a program, where such a number is an error. */
    if (has_exponent && problem != NUMBER_FITS) return true;
    *result = NUMBER_VAL(negative ? -number : number);
    return true;
}

/* Where `part` is in `s` from byte `from` on, as a byte, or -1. */
static int find_bytes(const ObjString* s, int from, const ObjString* part) {
    if (part->length == 0) return from;
    for (int i = from; i + part->length <= s->length; i++) {
        if (memcmp(s->chars + i, part->chars, (size_t)part->length) == 0) return i;
    }
    return -1;
}

static bool strings_split(VM* vm, const Value* args, Value* result) {
    if (!need_string(vm, "strings.split", args[0]) || !need_string(vm, "strings.split", args[1])) return false;
    const ObjString* s         = AS_STRING(args[0]);
    const ObjString* separator = AS_STRING(args[1]);
    if (separator->length == 0) return vm_error(vm, "strings.split: the separator is empty, so it would be everywhere");
    ObjList* list = new_list(&vm->heap);
    if (!vm_keep(vm, OBJ_VAL(list))) return false;
    int start = 0;
    while (true) {
        int found = find_bytes(s, start, separator);
        int end   = found == -1 ? s->length : found;
        list_add(vm, list, string_value(vm, s->chars + start, end - start)); /* the list keeps it from the garbage collection */
        if (found == -1) break;
        start = found + separator->length;
    }
    vm_let_go(vm, 1);
    *result = OBJ_VAL(list);
    return true;
}

static bool strings_join(VM* vm, const Value* args, Value* result) {
    if (!need_list(vm, "strings.join", args[0]) || !need_string(vm, "strings.join", args[1])) return false;
    const ValueArray* parts     = &AS_LIST(args[0])->items;
    const ObjString*  separator = AS_STRING(args[1]);
    size_t            length    = 0;
    for (int i = 0; i < parts->count; i++) {
        if (!need_string(vm, "strings.join", parts->values[i])) return false;
        length += (size_t)AS_STRING(parts->values[i])->length + (i > 0 ? (size_t)separator->length : 0);
    }
    if (length > INT32_MAX - 1) return vm_error(vm, "strings.join: the text would be too long");
    char* chars = ALLOCATE(&vm->heap, char, length + 1);
    char* end   = chars;
    for (int i = 0; i < parts->count; i++) {
        if (i > 0) end = (char*)memcpy(end, separator->chars, (size_t)separator->length) + separator->length;
        const ObjString* part = AS_STRING(parts->values[i]);
        end                   = (char*)memcpy(end, part->chars, (size_t)part->length) + part->length;
    }
    *end    = '\0';
    *result = OBJ_VAL(take_string(&vm->heap, chars, (int)length));
    return true;
}

static bool strings_trim(VM* vm, const Value* args, Value* result) {
    if (!need_string(vm, "strings.trim", args[0])) return false;
    const ObjString* s     = AS_STRING(args[0]);
    int              start = 0, end = s->length;
    while (start < end && is_space(s->chars[start])) start++;
    while (end > start && is_space(s->chars[end - 1])) end--;
    *result = string_value(vm, s->chars + start, end - start);
    return true;
}

/* Only the letters A to Z have another case here. */
static bool change_case(VM* vm, const char* function, Value value, Value* result, bool upper) {
    if (!need_string(vm, function, value)) return false;
    const ObjString* s     = AS_STRING(value);
    char*            chars = ALLOCATE(&vm->heap, char, s->length + 1);
    for (int i = 0; i <= s->length; i++) {
        char c   = s->chars[i];
        chars[i] = upper && c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : !upper && c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
    }
    *result = OBJ_VAL(take_string(&vm->heap, chars, s->length));
    return true;
}

static bool strings_upper(VM* vm, const Value* args, Value* result) { return change_case(vm, "strings.upper", args[0], result, true); }
static bool strings_lower(VM* vm, const Value* args, Value* result) { return change_case(vm, "strings.lower", args[0], result, false); }

static bool strings_find(VM* vm, const Value* args, Value* result) {
    if (!need_string(vm, "strings.find", args[0]) || !need_string(vm, "strings.find", args[1])) return false;
    const ObjString* s     = AS_STRING(args[0]);
    int              found = find_bytes(s, 0, AS_STRING(args[1]));
    *result = found == -1 ? NIL_VAL : NUMBER_VAL(character_count(s->chars, found));
    return true;
}

static bool strings_replace(VM* vm, const Value* args, Value* result) {
    for (int i = 0; i < 3; i++) {
        if (!need_string(vm, "strings.replace", args[i])) return false;
    }
    const ObjString* s   = AS_STRING(args[0]);
    const ObjString* old = AS_STRING(args[1]);
    const ObjString* new = AS_STRING(args[2]);
    if (old->length == 0) return vm_error(vm, "strings.replace: the text to replace is empty, so it would be everywhere");
    size_t count = 0;
    for (int at = 0, found; (found = find_bytes(s, at, old)) != -1; at = found + old->length) count++;
    size_t length = (size_t)s->length + count * (size_t)new->length - count * (size_t)old->length;
    if (length > INT32_MAX - 1) return vm_error(vm, "strings.replace: the text would be too long");

    char* chars = ALLOCATE(&vm->heap, char, length + 1);
    char* end   = chars;
    int   at    = 0;
    for (int found; (found = find_bytes(s, at, old)) != -1; at = found + old->length) {
        end = (char*)memcpy(end, s->chars + at, (size_t)(found - at)) + (found - at);
        end = (char*)memcpy(end, new->chars, (size_t)new->length) + new->length;
    }
    end  = (char*)memcpy(end, s->chars + at, (size_t)(s->length - at)) + (s->length - at);
    *end = '\0';
    *result = OBJ_VAL(take_string(&vm->heap, chars, (int)length));
    return true;
}

static bool strings_slice(VM* vm, const Value* args, Value* result) {
    const char* name = "strings.slice";
    if (!need_string(vm, name, args[0]) || !need_number(vm, name, args[1]) || !need_number(vm, name, args[2])) return false;
    double start = AS_NUMBER(args[1]), end = AS_NUMBER(args[2]);
    if (!need_whole(vm, name, "the start", start) || !need_whole(vm, name, "the end", end)) return false;
    const ObjString* s     = AS_STRING(args[0]);
    int              count = character_count(s->chars, s->length);
    /* Clamped to the string, and to the start. */
    start = start < 0 ? 0 : start > count ? count : start;
    end   = end < start ? start : end > count ? count : end;
    int from = byte_of_character(s->chars, s->length, (int)start);
    int to   = from + byte_of_character(s->chars + from, s->length - from, (int)(end - start));
    *result  = string_value(vm, s->chars + from, to - from);
    return true;
}

const LibraryFunction strings_functions[] = {
    {"from", strings_from},   {"to_number", strings_to_number}, {"split", strings_split},
    {"join", strings_join},   {"trim", strings_trim},           {"upper", strings_upper},
    {"lower", strings_lower}, {"find", strings_find},           {"replace", strings_replace},
    {"slice", strings_slice}, {NULL, NULL},
};
