#define _POSIX_C_SOURCE 200809L /* for clock_gettime() and getpid() */
#include "library_parts.h"
#include <math.h>
#include <time.h>
#include <unistd.h>

/* ── std.math ── */

#define ONE_NUMBER(name, expression)                                          \
    static bool math_##name(VM* vm, const Value* args, Value* result) {       \
        if (!need_number(vm, "math." #name, args[0])) return false;          \
        double x = AS_NUMBER(args[0]);                                        \
        *result  = NUMBER_VAL(expression);                                    \
        return true;                                                          \
    }

ONE_NUMBER(sqrt,  sqrt(x))
ONE_NUMBER(floor, floor(x))
ONE_NUMBER(round, round(x)) /* halves away from 0, as in 3 for 2.5 and -3 for -2.5 */
ONE_NUMBER(abs,   fabs(x))
ONE_NUMBER(sin,   sin(x))
ONE_NUMBER(cos,   cos(x))
ONE_NUMBER(log,   log(x))

static bool two_numbers(VM* vm, const char* function, const Value* args) {
    return need_number(vm, function, args[0]) && need_number(vm, function, args[1]);
}

static bool math_pow(VM* vm, const Value* args, Value* result) {
    if (!two_numbers(vm, "math.pow", args)) return false;
    *result = NUMBER_VAL(pow(AS_NUMBER(args[0]), AS_NUMBER(args[1])));
    return true;
}

/* Unlike fmin() and fmax(), these give "not a number" if either one is, as + and * do. */
static bool math_min(VM* vm, const Value* args, Value* result) {
    if (!two_numbers(vm, "math.min", args)) return false;
    double a = AS_NUMBER(args[0]), b = AS_NUMBER(args[1]);
    *result  = NUMBER_VAL(a != a || b != b ? a + b : a < b || (a == b && signbit(a)) ? a : b);
    return true;
}

static bool math_max(VM* vm, const Value* args, Value* result) {
    if (!two_numbers(vm, "math.max", args)) return false;
    double a = AS_NUMBER(args[0]), b = AS_NUMBER(args[1]);
    *result  = NUMBER_VAL(a != a || b != b ? a + b : a > b || (a == b && !signbit(a)) ? a : b);
    return true;
}

/* xoshiro256**, started from the time and the process, see https://prng.di.unimi.it */
static uint64_t state[4];

static uint64_t rotate(uint64_t x, int k) { return (x << k) | (x >> (64 - k)); }

static uint64_t next_random(void) {
    uint64_t result = rotate(state[1] * 5, 7) * 9;
    uint64_t t      = state[1] << 17;
    state[2] ^= state[0];
    state[3] ^= state[1];
    state[1] ^= state[2];
    state[0] ^= state[3];
    state[2] ^= t;
    state[3] = rotate(state[3], 45);
    return result;
}

/* splitmix64, which turns any number into a good start */
static uint64_t mixed(uint64_t* seed) {
    uint64_t z = (*seed += 0x9E3779B97F4A7C15u);
    z          = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9u;
    z          = (z ^ (z >> 27)) * 0x94D049BB133111EBu;
    return z ^ (z >> 31);
}

static bool math_random(VM* vm, const Value* args, Value* result) {
    (void)vm;
    (void)args;
    static bool started = false;
    if (!started) {
        struct timespec now;
        clock_gettime(CLOCK_REALTIME, &now);
        uint64_t seed = (uint64_t)now.tv_sec * 1000000000u + (uint64_t)now.tv_nsec + ((uint64_t)getpid() << 32);
        for (int i = 0; i < 4; i++) state[i] = mixed(&seed);
        started = true;
    }
    *result = NUMBER_VAL((double)(next_random() >> 11) * 0x1.0p-53); /* 53 bits: from 0 to 1, without 1 */
    return true;
}

const LibraryFunction math_functions[] = {
    {"sqrt", math_sqrt}, {"pow", math_pow}, {"floor", math_floor}, {"round", math_round},
    {"abs", math_abs},   {"min", math_min}, {"max", math_max},     {"sin", math_sin},
    {"cos", math_cos},   {"log", math_log}, {"random", math_random}, {NULL, NULL},
};
