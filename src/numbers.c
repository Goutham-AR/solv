#include "numbers.h"
#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* As many digits as any number needs to be told from all others. */
#define DIGITS_MAX 17

/* The largest whole number up to which each has its own double. */
#define WHOLE_MAX 9007199254740992.0

/* 0.d1d2d3... * 10^point */
typedef struct {
    char digits[DIGITS_MAX + 1];
    int  count;
    int  point;
} Decimal;

/* The decimal with this many digits that is closest to a number above 0. */
static Decimal closest_decimal(double number, int count) {
    char text[40];
    snprintf(text, sizeof(text), "%.*e", count - 1, number);
    Decimal     decimal = {.count = 0};
    const char* at      = text;
    for (; *at != 'e'; at++) { /* the character between the digits depends on the locale */
        if (*at >= '0' && *at <= '9') decimal.digits[decimal.count++] = *at;
    }
    decimal.point = atoi(at + 1) + 1;
    return decimal;
}

/* The next larger one with the same number of digits. */
static void next_decimal(Decimal* decimal) {
    int last = decimal->count - 1;
    while (last >= 0 && decimal->digits[last] == '9') decimal->digits[last--] = '0';
    if (last >= 0) {
        decimal->digits[last]++;
    } else {
        decimal->digits[0] = '1';
        decimal->point++;
    }
}

static bool reads_back(const Decimal* decimal, double number) {
    char text[40];
    snprintf(text, sizeof(text), "%.*se%d", decimal->count, decimal->digits, decimal->point - decimal->count);
    return strtod(text, NULL) == number; /* without a decimal point, because that depends on the locale */
}

/*
 * The shortest decimal that reads back as a number above 0. If there are several, it is
 * the closest one.
 *
 * If 15 digits or fewer are enough, the closest decimal with 15 digits is the shortest one
 * followed by zeros. Only the numbers below DBL_MIN are too far apart for that.
 */
static Decimal shortest_decimal(double number) {
    Decimal decimal;
    for (int count = number < DBL_MIN ? 1 : DBL_DIG;; count++) {
        decimal = closest_decimal(number, count);
        if (count == DIGITS_MAX || reads_back(&decimal, number)) break;
        /*
         * The next double above a power of 2 is twice as far away as the one below. So the
         * closest decimal can be below and too far away, when one above is near enough.
         */
        next_decimal(&decimal);
        if (reads_back(&decimal, number)) break;
    }
    while (decimal.count > 1 && decimal.digits[decimal.count - 1] == '0') decimal.count--;
    return decimal;
}

void format_number(double number, char text[NUMBER_TEXT_SIZE]) {
    if (isnan(number)) {
        strcpy(text, "nan");
        return;
    }
    if (number == floor(number) && fabs(number) <= WHOLE_MAX) {
        snprintf(text, NUMBER_TEXT_SIZE, "%.0f", number);
        return;
    }
    if (number < 0) *text++ = '-';
    if (isinf(number)) {
        strcpy(text, "inf");
        return;
    }
    Decimal     decimal = shortest_decimal(fabs(number));
    const char* digits  = decimal.digits;
    int         count   = decimal.count, point = decimal.point;
    if (point > 21 || point < -5) {
        *text++ = *digits;
        if (count > 1) *text++ = '.';
        memcpy(text, digits + 1, (size_t)count - 1);
        text += count - 1;
        *text++ = 'e';
        /*
         * The exponent of a double has at most 3 digits. Written by hand, because gcc can't
         * tell that from snprintf's "%d" and warns that it could be cut off.
         */
        int exponent = point - 1;
        if (exponent < 0) *text++ = '-';
        char backwards[12]; /* any int */
        int  length = 0;
        do {
            backwards[length++] = (char)('0' + abs(exponent % 10));
            exponent /= 10;
        } while (exponent != 0);
        while (length > 0) *text++ = backwards[--length];
        *text = '\0';
        return;
    }
    if (point <= 0) {
        *text++ = '0';
        *text++ = '.';
        for (; point < 0; point++) *text++ = '0';
        point = count; /* no other decimal point */
    }
    for (int i = 0; i < count || i < point; i++) {
        if (i == point) *text++ = '.';
        *text++ = i < count ? digits[i] : '0';
    }
    *text = '\0';
}

void print_number(FILE* out, double number) {
    char text[NUMBER_TEXT_SIZE];
    format_number(number, text);
    fputs(text, out);
}

/* More digits than these only tell whether the number is a little larger. */
#define READ_MAX 800

/* Far more than any number has, but small enough to calculate with. */
#define EXPONENT_MAX 100000000L

/* The number after an 'e'. */
static long read_exponent(const char* at, const char* end) {
    bool negative = *at == '-';
    if (*at == '-' || *at == '+') at++;
    long exponent = 0;
    for (; at < end; at++) {
        if (exponent < EXPONENT_MAX) exponent = exponent * 10 + (*at - '0');
    }
    return negative ? -exponent : exponent;
}

double read_number(const char* start, int length, NumberProblem* problem) {
    const char* at          = start;
    const char* end         = start + length;
    char        text[READ_MAX + 32];
    int         count       = 0;
    long        exponent    = 0;
    bool        after_point = false;
    bool        has_rest    = false;
    for (; at < end && *at != 'e' && *at != 'E'; at++) {
        if (*at == '.') {
            after_point = true;
            continue;
        }
        if (after_point) exponent--;
        if (count == 0 && *at == '0') continue;
        if (count < READ_MAX) {
            text[count++] = *at;
        } else {
            exponent++;
            if (*at != '0') has_rest = true;
        }
    }
    *problem = NUMBER_FITS;
    if (count == 0) return 0;
    if (at < end) exponent += read_exponent(at + 1, end);
    if (has_rest) {
        text[count++] = '1';
        exponent--;
    }
    snprintf(text + count, sizeof(text) - (size_t)count, "e%ld", exponent);
    double number = strtod(text, NULL);
    if (number == 0)   *problem = NUMBER_TOO_SMALL;
    if (isinf(number)) *problem = NUMBER_TOO_LARGE;
    return number;
}
