#include "input.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* What was read and not taken yet is from `start` to `end`. */
static struct {
    char*  data;
    size_t start;
    size_t end;
    size_t capacity;
    bool   at_end;
} input;

#define READ_SIZE ((size_t)64 * 1024)

bool input_has_line(void) {
    if (input.at_end) return true;
    return input.start < input.end && memchr(input.data + input.start, '\n', input.end - input.start) != NULL;
}

bool input_take_line(const char** line, size_t* length) {
    if (input.start == input.end) return false; /* at the end */
    const char* first   = input.data + input.start;
    const char* newline = memchr(first, '\n', input.end - input.start);
    size_t      size    = newline != NULL ? (size_t)(newline - first) + 1 : input.end - input.start;
    *line               = first;
    *length             = size;
    input.start += size;
    return true;
}

void input_read(void) {
    if (input.at_end) return;
    if (isatty(1)) fflush(stdout); /* a prompt shows before this waits, as with the reading in C's stdio */
    /* What was taken makes room. A line that is taken stays valid until here. */
    if (input.start > 0) memmove(input.data, input.data + input.start, input.end - input.start);
    input.end -= input.start;
    input.start = 0;
    if (input.capacity - input.end < READ_SIZE) {
        size_t capacity = input.capacity < READ_SIZE ? 2 * READ_SIZE : input.capacity * 2;
        char*  data     = realloc(input.data, capacity);
        if (data == NULL) {
            fprintf(stderr, "Out of memory\n");
            exit(74);
        }
        input.data     = data;
        input.capacity = capacity;
    }
    ssize_t count;
    do {
        count = read(0, input.data + input.end, input.capacity - input.end);
    } while (count < 0 && errno == EINTR);
    if (count <= 0) input.at_end = true; /* an error ends the input, as it does for getline() */
    else            input.end += (size_t)count;
}

bool input_read_line(const char** line, size_t* length) {
    while (!input_has_line()) input_read();
    return input_take_line(line, length);
}

void input_free(void) {
    free(input.data);
    input.data     = NULL;
    input.capacity = 0;
    input.start    = 0;
    input.end      = 0;
}
