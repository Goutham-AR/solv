/*
 * Prints numbers and reads them back, a million of them random: all sizes there are,
 * small whole numbers and decimals, and the ones around powers of 2 and 10. Then again
 * with a locale whose numbers have a ',', which must not change anything.
 */
#include "numbers.h"
#include <float.h>
#include <locale.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failed = 0;

static void report(const char* what, double number, const char* text) {
    if (failed++ < 20) printf("FAIL %s: %a is printed as '%s'\n", what, number, text);
}

static double read_text(const char* text) {
    bool          negative = *text == '-';
    NumberProblem problem;
    double        number = read_number(text + negative, (int)strlen(text + negative), &problem);
    return negative ? -number : number;
}

static bool same(double a, double b) { return memcmp(&a, &b, sizeof(double)) == 0; }

/* ── Single numbers ── */

static void check_text(double number, const char* expected) {
    char text[NUMBER_TEXT_SIZE];
    format_number(number, text);
    if (strcmp(text, expected) != 0) {
        failed++;
        printf("FAIL %a is printed as '%s' and not as '%s'\n", number, text, expected);
    }
}

static void check_value(const char* text, double expected, NumberProblem expected_problem) {
    NumberProblem problem;
    double        number = read_number(text, (int)strlen(text), &problem);
    if (!same(number, expected) || problem != expected_problem) {
        failed++;
        printf("FAIL '%.40s' is read as %a, with problem %d\n", text, number, problem);
    }
}

static void check_examples(void) {
    check_text(0, "0");
    check_text(-0.0, "-0");
    check_text(1, "1");
    check_text(-42, "-42");
    check_text(1234567.25, "1234567.25");
    check_text(0.1, "0.1");
    check_text(0.1 + 0.2, "0.30000000000000004");
    check_text(9007199254740991, "9007199254740991");
    check_text(9007199254740992, "9007199254740992");
    check_text(1152921504606846976, "1152921504606847000");
    check_text(999999999999999868928.0, "999999999999999900000");
    check_text(1e21, "1e21");
    check_text(-1.5e21, "-1.5e21");
    check_text(1e-6, "0.000001");
    check_text(1.5e-6, "0.0000015");
    check_text(9.99e-7, "9.99e-7");
    check_text(2.5e-7, "2.5e-7");
    check_text(DBL_MAX, "1.7976931348623157e308");
    check_text(DBL_MIN, "2.2250738585072014e-308");
    check_text(5e-324, "5e-324");
    /* The 16 digits closest to these are below them, and there the next number is only half as far away. */
    check_text(ldexp(1, -44), "5.684341886080802e-14");
    check_text(ldexp(1, -1017), "7.120236347223045e-307");
    check_text(9.5367431640625e-7, "9.5367431640625e-7");
    check_text(INFINITY, "inf");
    check_text(-INFINITY, "-inf");
    check_text(NAN, "nan");
    check_text(-NAN, "nan");

    check_value("0", 0, NUMBER_FITS);
    check_value("007", 7, NUMBER_FITS);
    check_value("2.50", 2.5, NUMBER_FITS);
    check_value("1e21", 1e21, NUMBER_FITS);
    check_value("2.5E-7", 2.5e-7, NUMBER_FITS);
    check_value("1e+3", 1000, NUMBER_FITS);
    check_value("0.0e999", 0, NUMBER_FITS);
    check_value("000000e-99999999999999999999", 0, NUMBER_FITS);
    check_value("1e309", INFINITY, NUMBER_TOO_LARGE);
    check_value("1.7976931348623159e308", INFINITY, NUMBER_TOO_LARGE);
    check_value("1e99999999999999999999", INFINITY, NUMBER_TOO_LARGE);
    check_value("2e-324", 0, NUMBER_TOO_SMALL);
    check_value("1e-99999999999999999999", 0, NUMBER_TOO_SMALL);
    check_value("3e-324", 5e-324, NUMBER_FITS);
}

/* Numbers with more digits than strtod() may get at once, or than any double has. */
static void check_long_literals(void) {
    static char text[60000];
    int         half = snprintf(text, sizeof(text), "9007199254740993"); /* just between two doubles */
    check_value(text, 9007199254740992, NUMBER_FITS);
    text[half] = '.';
    memset(text + half + 1, '0', 50000);
    strcpy(text + half + 1 + 50000, "1"); /* now it is nearer to the upper one */
    check_value(text, 9007199254740994, NUMBER_FITS);

    text[0] = '1';
    memset(text + 1, '0', 30000);
    strcpy(text + 30001, "e-30000");
    check_value(text, 1, NUMBER_FITS);
    strcpy(text, "0.");
    memset(text + 2, '0', 30000);
    strcpy(text + 30002, "25e30001");
    check_value(text, 2.5, NUMBER_FITS);
    memset(text, '9', 400);
    text[400] = '\0';
    check_value(text, INFINITY, NUMBER_TOO_LARGE);
}

/* ── Random numbers ── */

static uint64_t state = 0x9E3779B97F4A7C15u;

static uint64_t next_random(void) { /* xorshift64* */
    state ^= state >> 12;
    state ^= state << 25;
    state ^= state >> 27;
    return state * 0x2545F4914F6CDD1Du;
}

static double from_bits(uint64_t bits) {
    double number;
    memcpy(&number, &bits, sizeof(number));
    return number;
}

/* Whether `digits` digits are enough for a text that reads back as the number, tried without numbers.c. */
static bool is_enough(double number, int digits) {
    char text[40];
    snprintf(text, sizeof(text), "%.*e", digits - 1, number);
    if (strtod(text, NULL) == number) return true;
    char*  e    = strchr(text, 'e');
    double unit = pow(10, atoi(e + 1) - digits + 1); /* one more in the last digit is enough of a change to test */
    snprintf(text, sizeof(text), "%.*e", digits - 1, number + (number > 0 ? unit : -unit) * 0.75);
    return strtod(text, NULL) == number;
}

static void check_random(double number) {
    char text[NUMBER_TEXT_SIZE];
    format_number(number, text);
    if (!same(read_text(text), number)) report("it doesn't read back", number, text);

    /* The digits, without those that only tell how large it is */
    int         digits    = 0, zeros = 0;
    const char* e         = strchr(text, 'e');
    bool        has_point = strchr(text, '.') != NULL;
    double      size      = fabs(number);
    for (const char* c = text; *c != '\0' && c != e; c++) {
        if (strchr("-.0123456789", *c) == NULL) report("a wrong character", number, text);
        if (*c == '-' || *c == '.' || (*c == '0' && digits == 0)) continue;
        digits++;
        zeros = *c == '0' ? zeros + 1 : 0;
    }
    digits -= zeros;
    if (has_point && (zeros > 0 || text[strlen(text) - 1] == '.')) report("zeros at the end", number, text);
    if ((e != NULL) != (size != 0 && (size >= 1e21 || size < 1e-6))) report("the exponent", number, text);
    if (e == NULL && has_point == (number == floor(number))) report("the decimal point", number, text);
    if (strchr(text, '+') != NULL) report("a '+'", number, text);
    if (digits > 1 && size >= DBL_MIN && size < 1e300 && is_enough(number, digits - 1)) report("too many digits", number, text);
}

static void check_million(void) {
    for (int i = 0; i < 1000000; i++) {
        uint64_t random = next_random();
        double   number;
        switch (i % 10) {
        case 0: case 1: case 2: case 3: /* any of them, so most are very small or very large */
            number = from_bits(random);
            break;
        case 4: /* the smallest ones, which have fewer digits */
            number = from_bits(random >> 12 >> next_random() % 52);
            break;
        case 5: /* the largest ones */
            number = from_bits(random % ((uint64_t)8 << 52) + ((uint64_t)2039 << 52));
            break;
        case 6: { /* around powers of 2, where the distance to the next number changes */
            number = ldexp(1, (int)(random % 2098) - 1074);
            uint64_t bits;
            memcpy(&bits, &number, sizeof(bits));
            number = from_bits(bits + next_random() % 5 - (bits > 2 ? 2 : 0));
            break;
        }
        case 7: { /* around powers of 10, and where the exponent starts */
            char text[32];
            snprintf(text, sizeof(text), "%de%d", (int)(random % 9) + 1, (int)(random >> 8) % 40 - 12);
            uint64_t bits;
            number = strtod(text, NULL);
            memcpy(&bits, &number, sizeof(bits));
            number = from_bits(bits + next_random() % 5 - 2);
            break;
        }
        case 8: /* whole numbers of every length */
            number = (double)(random >> next_random() % 64);
            break;
        default: /* decimals as people write them */
            number = (double)(int64_t)(random % 200000000) / pow(10, (double)(random >> 40) - floor((double)(random >> 40) / 9) * 9);
            break;
        }
        if (isfinite(number)) check_random(i % 3 == 0 ? -number : number);
    }
}

int main(void) {
    check_examples();
    check_long_literals();
    check_million();

    /* None of this may be there: then there is nothing to try. */
    const char* const locales[] = {"de_DE.UTF-8", "fr_FR.UTF-8", "de_DE", "fr_FR", "ps_AF.UTF-8"};
    bool              found     = false;
    for (size_t i = 0; i < sizeof(locales) / sizeof(locales[0]); i++) {
        if (setlocale(LC_ALL, locales[i]) == NULL || strcmp(localeconv()->decimal_point, ".") == 0) continue;
        found = true;
        check_examples();
        check_long_literals();
        for (int k = 0; k < 100000; k++) {
            double number = from_bits(next_random());
            char   text[NUMBER_TEXT_SIZE];
            format_number(number, text);
            if (isfinite(number) && !same(read_text(text), number)) report("another locale", number, text);
        }
    }
    printf(found ? "tried other locales, too\n" : "no locale with another decimal point is there\n");
    printf("%d failed\n", failed);
    return failed > 0;
}
