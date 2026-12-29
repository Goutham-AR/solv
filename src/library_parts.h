#ifndef SOLV_LIBRARY_PARTS_H
#define SOLV_LIBRARY_PARTS_H

/* What the functions of the standard library that are written in C share. See library.h. */

#include "library.h"
#include "vm.h"
#include "numbers.h"

typedef struct {
    const char* name;
    NativeFn    function;
} LibraryFunction;

/* The longest text that a string can hold, because its length is an int. */
#define STRING_LENGTH_MAX (INT32_MAX - 1)

/* The C functions of each module, which end with one whose name is NULL. */
extern const LibraryFunction files_functions[];
extern const LibraryFunction http_functions[];
extern const LibraryFunction net_functions[];
extern const LibraryFunction lists_functions[];
extern const LibraryFunction maps_functions[];
extern const LibraryFunction math_functions[];
extern const LibraryFunction strings_functions[];
extern const LibraryFunction system_functions[];
extern const LibraryFunction tasks_functions[];
extern const LibraryFunction time_functions[];

/*
 * The checker makes sure that each function gets the types that it is declared with.
 * Code that nothing has checked can still call it with others, see tests/unchecked.c,
 * so each one looks at them, too, and these stop the program if they are wrong.
 */
bool need_number(VM* vm, const char* function, Value value);
bool need_string(VM* vm, const char* function, Value value);
bool need_list(VM* vm, const char* function, Value value);
bool need_map(VM* vm, const char* function, Value value);
bool need_task(VM* vm, const char* function, Value value);
bool need_channel(VM* vm, const char* function, Value value);

/* Whether a number is whole, and if not, stops with an error that calls it `what`, as in "the position". */
bool need_whole(VM* vm, const char* function, const char* what, double number);

/* Adds a value to a list. Returns false after an error. */
bool list_add(VM* vm, ObjList* list, Value value);

/* A new string from text that may be shared. */
Value string_value(VM* vm, const char* chars, int length);

/* How many characters a string has, as len() counts them: bytes that don't continue another. */
int character_count(const char* chars, int length);

/* Where the character at `position` starts, or `length` past the last one. */
int byte_of_character(const char* chars, int length, int position);

#endif /* SOLV_LIBRARY_PARTS_H */
