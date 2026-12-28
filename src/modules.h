#ifndef SOLV_MODULES_H
#define SOLV_MODULES_H

#include "common.h"
#include "memory.h"
#include "pool.h"
#include <sys/types.h>

/* Which file it is, whatever path leads to it. */
typedef struct {
    dev_t device;
    ino_t number;
} FileId;

bool same_file(const FileId* a, const FileId* b);

/* Finds the id of a file. Returns false if there is none. */
bool find_file(const char* path, FileId* id);

/* The folder of a file as it is written in front of the names in it, as in "games/", or "". */
char* folder_of(Heap* heap, const char* path);

/* A copy of a string, which the caller has to give to free_string(). */
char* copy_text(Heap* heap, const char* text);
void  free_text(Heap* heap, char* text);

/*
 * Reads the file of the module `name`, as in "games.chess", from a folder. Returns its
 * text, which belongs to the caller, or NULL after writing the reason to `problem`.
 * `path` gets the path of the file, also if there is none.
 */
char* read_module(Heap* heap, const char* folder, const char* name, Text* path, FileId* id, Text* problem);

#endif /* SOLV_MODULES_H */
