#define _POSIX_C_SOURCE 200809L /* for the functions that read a folder */
#include "modules.h"
#include <dirent.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#define ENDING ".slv"

bool same_file(const FileId* a, const FileId* b) { return a->device == b->device && a->number == b->number; }

bool find_file(const char* path, FileId* id) {
    struct stat file;
    if (stat(path, &file) != 0) return false;
    *id = (FileId){.device = file.st_dev, .number = file.st_ino};
    return true;
}

static char* copy_part(Heap* heap, const char* text, size_t length) {
    char* copy = ALLOCATE(heap, char, length + 1);
    memcpy(copy, text, length);
    copy[length] = '\0';
    return copy;
}

char* copy_text(Heap* heap, const char* text) { return copy_part(heap, text, strlen(text)); }
void  free_text(Heap* heap, char* text)       { FREE_ARRAY(heap, char, text, text != NULL ? strlen(text) + 1 : 0); }

char* folder_of(Heap* heap, const char* path) {
    const char* end = strrchr(path, '/');
    return copy_part(heap, path, end != NULL ? (size_t)(end - path) + 1 : 0);
}

/*
 * Looks for a name in a folder. Returns whether it is there exactly like that. If
 * not, `other` gets one that differs only in upper and lower case, if there is one.
 * Opening the file wouldn't tell, because on a Mac that ignores the case.
 */
static bool is_in_folder(const char* folder, const char* name, Text* other) {
    DIR* entries = opendir(folder[0] != '\0' ? folder : ".");
    if (entries == NULL) return false;
    bool found = false;
    for (struct dirent* entry = readdir(entries); entry != NULL && !found; entry = readdir(entries)) {
        found = strcmp(entry->d_name, name) == 0;
        if (!found && other->length == 0 && strcasecmp(entry->d_name, name) == 0) text_add_string(other, entry->d_name);
    }
    closedir(entries);
    return found;
}

/* Reads a whole file, or returns NULL. */
static char* read_file(Heap* heap, const char* path, size_t size) {
    FILE* file = fopen(path, "r");
    if (file == NULL) return NULL;
    char*  text  = ALLOCATE(heap, char, size + 1);
    size_t count = fread(text, 1, size, file);
    bool   ok    = ferror(file) == 0;
    fclose(file);
    memset(text + count, '\0', size + 1 - count);
    if (ok && strlen(text) < size) { /* it has a '\0', where a program ends */
        char* shorter = copy_text(heap, text);
        FREE_ARRAY(heap, char, text, size + 1);
        return shorter;
    }
    if (ok) return text;
    FREE_ARRAY(heap, char, text, size + 1);
    return NULL;
}

char* read_module(Heap* heap, const char* folder, const char* name, Text* path, FileId* id, Text* problem) {
    /* The path of the file that is looked for, whose parts are then compared one by one. */
    text_add_string(path, folder);
    for (const char* c = name; *c != '\0'; c++) text_add(path, *c == '.' ? "/" : c, 1);
    text_add_string(path, ENDING);

    Text inside = {.pool = path->pool}; /* the folder that the next part must be in */
    text_add_string(&inside, folder);
    for (const char* start = path->chars + strlen(folder); start != NULL;) {
        const char* end    = strchr(start, '/');
        Text        part   = {.pool = path->pool}, other = {.pool = path->pool};
        text_add(&part, start, end != NULL ? (int)(end - start) : (int)strlen(start));
        if (!is_in_folder(inside.chars, part.chars, &other)) {
            if (other.length > 0) {
                text_add_string(problem, end != NULL ? "There is no folder " : "There is no file ");
                text_add_string(problem, inside.chars);
                text_add_string(problem, part.chars);
                text_add_string(problem, ", but there is ");
                text_add_string(problem, inside.chars);
                text_add_string(problem, other.chars);
                text_add_string(problem, ". Upper and lower case have to be the same");
            } else {
                text_add_string(problem, "There is no file ");
                text_add_string(problem, path->chars);
            }
            return NULL;
        }
        text_add_string(&inside, part.chars);
        text_add_string(&inside, "/");
        start = end != NULL ? end + 1 : NULL;
    }

    struct stat file;
    char*       text = NULL;
    bool        ok   = stat(path->chars, &file) == 0 && S_ISREG(file.st_mode);
    if (ok) text = read_file(heap, path->chars, (size_t)file.st_size);
    if (text == NULL) {
        text_add_string(problem, path->chars);
        text_add_string(problem, ok ? " can't be read" : " is not a file");
        return NULL;
    }
    *id = (FileId){.device = file.st_dev, .number = file.st_ino};
    return text;
}
