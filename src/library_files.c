#define _POSIX_C_SOURCE 200809L /* for the functions that read a folder */
#include "library_parts.h"
#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* ── std.files ── Each C function gives back what went wrong, or nil. The rest is in std/files.slv. */

/* What went wrong, in plain words, as a string. */
static Value problem(VM* vm, const char* format, const char* path) {
    char text[64 + 2 * 4096];
    snprintf(text, sizeof text, format, path);
    return string_value(vm, text, (int)strlen(text));
}

/*
 * Whether a path can be given to the system, which ends it at the first \u{0}. After
 * true, `result` is what is wrong with it, or nil. It is set either way: call_value()
 * passes one that isn't initialized, and the functions below look at it next.
 */
static bool usable_path(VM* vm, const char* function, Value value, Value* result) {
    if (!need_string(vm, function, value)) return false;
    const ObjString* path = AS_STRING(value);
    *result               = NIL_VAL;
    if (strlen(path->chars) != (size_t)path->length) {
        *result = problem(vm, "The path \"%s...\" has the character \\u{0} in it, which no path can have", path->chars);
    } else if (path->length > 4096) {
        *result = problem(vm, "The path %.40s... is longer than 4096 bytes, which is too long", path->chars);
    } else if (path->length == 0) {
        *result = problem(vm, "The path is empty%s", "");
    } else {
        return true;
    }
    return true;
}

/*
 * Why the system couldn't do something with a path. `doing` is as in "read", and
 * `missing` is what to say if there is nothing at the path, as in "There is no file %s".
 */
static Value system_problem(VM* vm, int error, const char* doing, const char* missing, const char* path) {
    char format[128];
    switch (error) {
    case ENOENT:       return problem(vm, missing, path);
    case ENOTDIR:      return problem(vm, "A part of the path %s is a file and not a folder", path);
    case EISDIR:       return problem(vm, "%s is a folder and not a file", path);
    case EACCES:
    case EPERM:        snprintf(format, sizeof format, "There is no permission to %s %%s", doing); break;
    case ENOTEMPTY:
    case EEXIST:       return problem(vm, "The folder %s isn't empty", path);
    case ENOSPC:       return problem(vm, "There is no space left for %s", path);
    case EROFS:        return problem(vm, "%s is on a disk that can only be read", path);
    case ENAMETOOLONG: return problem(vm, "The path %s is too long", path);
    default:           snprintf(format, sizeof format, "%%s can't be %s: %s", doing, strerror(error)); break;
    }
    return problem(vm, format, path);
}

/* read_file(path, into: [string]) -> string? */
static bool files_read_file(VM* vm, const Value* args, Value* result) {
    if (!usable_path(vm, "files.read", args[0], result) || !need_list(vm, "files.read", args[1])) return false;
    if (IS_STRING(*result)) return true;
    const char* path = AS_CSTRING(args[0]);
    *result          = NIL_VAL;
    FILE* file       = fopen(path, "rb");
    if (file == NULL) {
        *result = system_problem(vm, errno, "read", "There is no file %s", path);
        return true;
    }
    struct stat info;
    if (fstat(fileno(file), &info) == 0 && S_ISDIR(info.st_mode)) {
        fclose(file);
        *result = system_problem(vm, EISDIR, "read", "", path);
        return true;
    }
    /* Read in pieces, because the size of some files, such as those of devices, isn't known. */
    size_t length = 0, capacity = 4096;
    char*  chars  = malloc(capacity);
    while (chars != NULL) {
        length += fread(chars + length, 1, capacity - length, file);
        if (length < capacity || length > STRING_LENGTH_MAX) break;
        char* larger = realloc(chars, capacity * 2);
        if (larger == NULL) free(chars);
        chars    = larger;
        capacity = capacity * 2;
    }
    int error = ferror(file) ? errno : 0;
    fclose(file);
    if (chars == NULL || length > STRING_LENGTH_MAX) {
        *result = problem(vm, "%s is too large: a string can hold less than 2 GB", path);
    } else if (error != 0) {
        *result = system_problem(vm, error, "read", "There is no file %s", path);
    } else {
        Value text = string_value(vm, chars, (int)length); /* the list keeps it from the garbage collection */
        list_add(vm, AS_LIST(args[1]), text);
    }
    free(chars);
    return true;
}

/* write_file(path, text, at_end: bool) -> string? */
static bool files_write_file(VM* vm, const Value* args, Value* result) {
    if (!usable_path(vm, "files.write", args[0], result) || !need_string(vm, "files.write", args[1])) return false;
    if (IS_STRING(*result)) return true;
    const char*      path = AS_CSTRING(args[0]);
    const ObjString* text = AS_STRING(args[1]);
    *result               = NIL_VAL;
    FILE* file            = fopen(path, IS_BOOL(args[2]) && AS_BOOL(args[2]) ? "ab" : "wb");
    if (file == NULL) {
        *result = system_problem(vm, errno, "write", "There is no folder to put %s in", path);
        return true;
    }
    size_t written = fwrite(text->chars, 1, (size_t)text->length, file);
    int    error   = written < (size_t)text->length ? errno : 0;
    if (fclose(file) != 0 && error == 0) error = errno;
    if (error != 0) *result = system_problem(vm, error, "write", "There is no folder to put %s in", path);
    return true;
}

static bool files_exists(VM* vm, const Value* args, Value* result) {
    Value problem_text = NIL_VAL;
    if (!usable_path(vm, "files.exists", args[0], &problem_text)) return false;
    struct stat info;
    *result = BOOL_VAL(IS_NIL(problem_text) && stat(AS_CSTRING(args[0]), &info) == 0);
    return true;
}

/* delete_file(path) -> string?, which deletes a file or an empty folder */
static bool files_delete_file(VM* vm, const Value* args, Value* result) {
    if (!usable_path(vm, "files.delete", args[0], result)) return false;
    if (IS_STRING(*result)) return true;
    const char* path = AS_CSTRING(args[0]);
    *result          = remove(path) == 0 ? NIL_VAL : system_problem(vm, errno, "delete", "There is no file or folder %s", path);
    return true;
}

static int compare_names(const void* a, const void* b) {
    return strcmp(AS_CSTRING(*(const Value*)a), AS_CSTRING(*(const Value*)b));
}

/* list_folder(path, into: [string]) -> string? */
static bool files_list_folder(VM* vm, const Value* args, Value* result) {
    if (!usable_path(vm, "files.list", args[0], result) || !need_list(vm, "files.list", args[1])) return false;
    if (IS_STRING(*result)) return true;
    const char* path    = AS_CSTRING(args[0]);
    DIR*        entries = opendir(path);
    *result             = NIL_VAL;
    if (entries == NULL) {
        *result = errno == ENOTDIR ? problem(vm, "%s is a file and not a folder", path) 
                                  : system_problem(vm, errno, "read", "There is no folder %s", path);
        return true;
    }
    ObjList* list = AS_LIST(args[1]);
    for (struct dirent* entry = readdir(entries); entry != NULL; entry = readdir(entries)) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
        list_add(vm, list, string_value(vm, entry->d_name, (int)strlen(entry->d_name)));
    }
    closedir(entries);
    /* In the order of their bytes, which is that of the code points, as `<` has it. */
    if (list->items.count > 0) qsort(list->items.values, (size_t)list->items.count, sizeof(Value), compare_names);
    return true;
}

const LibraryFunction files_functions[] = {
    {"read_file", files_read_file},     {"write_file", files_write_file},   {"exists", files_exists},
    {"delete_file", files_delete_file}, {"list_folder", files_list_folder}, {NULL, NULL},
};
