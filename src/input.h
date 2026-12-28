#ifndef SOLV_INPUT_H
#define SOLV_INPUT_H

#include "common.h"

/*
 * Standard input, which system.ask and the REPL read line by line. They share what was read,
 * and the tasks can wait for more without stopping all others, see tasks.c.
 */

/* Whether input_take_line() has something to give: a whole line, or the end of the input. */
bool input_has_line(void);

/*
 * Takes the next line out of what was read, with its '\n' if it has one, as getline() does.
 * Returns false at the end of the input. The line stays valid until the next input_read().
 */
bool input_take_line(const char** line, size_t* length);

/* Reads what standard input has, and waits until it has something or has ended. */
void input_read(void);

/* Reads until there is a line or the end, and takes it. */
bool input_read_line(const char** line, size_t* length);

void input_free(void);

#endif /* SOLV_INPUT_H */
