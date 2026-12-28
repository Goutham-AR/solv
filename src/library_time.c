#define _POSIX_C_SOURCE 200809L /* for clock_gettime() and nanosleep() */
#include "library_parts.h"
#include "tasks.h"
#include <errno.h>
#include <math.h>
#include <time.h>

/* ── std.time ── */

static bool time_now(VM* vm, const Value* args, Value* result) {
    (void)vm;
    (void)args;
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    *result = NUMBER_VAL((double)now.tv_sec + (double)now.tv_nsec / 1e9);
    return true;
}

static bool time_sleep(VM* vm, const Value* args, Value* result) {
    if (!need_number(vm, "time.sleep", args[0])) return false;
    double seconds = AS_NUMBER(args[0]);
    if (!(seconds >= 0) || !isfinite(seconds)) {
        char text[NUMBER_TEXT_SIZE];
        format_number(seconds, text);
        return vm_error(vm, "time.sleep: %s seconds can't be waited, only 0 or more", text);
    }
    fflush(stdout); /* what was printed before shows while it waits */
    if (seconds > 1e12) seconds = 1e12; /* more than 30,000 years, and a time_t can hold it */
    *result = NIL_VAL;
    if (vm->tasks != NULL) return tasks_sleep(vm, seconds); /* the other tasks run meanwhile */
    struct timespec wait = {.tv_sec = (time_t)seconds, .tv_nsec = (long)((seconds - floor(seconds)) * 1e9)};
    while (nanosleep(&wait, &wait) != 0 && errno == EINTR) {} /* goes on after a signal */
    return true;
}

const LibraryFunction time_functions[] = {{"now", time_now}, {"sleep", time_sleep}, {NULL, NULL}};
