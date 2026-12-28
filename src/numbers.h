#ifndef SOLV_NUMBERS_H
#define SOLV_NUMBERS_H

#include "common.h"
#include <stdio.h>

/* Numbers as text, which never depends on the locale. */

#define NUMBER_TEXT_SIZE 32 /* enough for any number, with the '\0' */

/*
 * Writes the shortest text that reads back as the same number. It has an exponent from
 * 1e21 on and below 1e-6. A whole number has no decimal point.
 */
void format_number(double number, char text[NUMBER_TEXT_SIZE]);
void print_number(FILE* out, double number);

typedef enum {
    NUMBER_FITS,
    NUMBER_TOO_LARGE,
    NUMBER_TOO_SMALL, /* it isn't 0, but too close to it */
} NumberProblem;

/* Reads the text of a TokenNumber. If it is too large or small, this is infinite or 0. */
double read_number(const char* start, int length, NumberProblem* problem);

#endif /* SOLV_NUMBERS_H */
