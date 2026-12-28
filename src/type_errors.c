#include "type_errors.h"
#include <string.h>

void type_error_list_add(Heap* heap, TypeErrorList* list, TypeError error) {
    if (list->count == list->capacity) {
        int old        = list->capacity;
        list->capacity = GROW_CAPACITY(old);
        list->items    = GROW_ARRAY(heap, TypeError, list->items, old, list->capacity);
    }
    error.number               = list->count;
    list->items[list->count++] = error;
}

void type_error_list_free(Heap* heap, TypeErrorList* list) {
    FREE_ARRAY(heap, TypeError, list->items, list->capacity);
    *list = (TypeErrorList){0};
}

static int compare_errors(const void* left, const void* right) {
    const TypeError* a = left;
    const TypeError* b = right;
    if (a->start != b->start) return a->start < b->start ? -1 : 1;
    return a->number - b->number;
}

#define TAB "    " /* printed for a tab, so that the marks are in the same column with any tab size */

/*
 * Prints the characters from `start` to `end`, or with `mark` that in place of each.
 * All bytes of a character in UTF-8 but the first look like 10xxxxxx.
 */
static void print_part(const char* start, const char* end, char mark) {
    for (const char* c = start; c < end; c++) {
        bool is_start = ((unsigned char)*c & 0xC0) != 0x80;
        if (*c == '\t') {
            for (const char* space = TAB; *space != '\0'; space++) fputc(mark != '\0' ? mark : *space, stderr);
        } else if (mark == '\0') {
            fputc(*c, stderr);
        } else if (is_start) {
            fputc(mark, stderr);
        }
    }
}

/* Prints the line that the marked part starts on, and '^' below that part. */
static void print_marked(const TypeError* error, const char* line) {
    const char* line_end = line + strcspn(line, "\n");
    const char* end      = error->start + error->length;
    while (line_end > error->start && strchr(" \t\r", line_end[-1]) != NULL) line_end--;
    if (end > line_end) end = line_end;

    fprintf(stderr, "    ");
    print_part(line, line_end, '\0');
    fprintf(stderr, "\n    ");
    print_part(line, error->start, ' ');
    if (end > error->start) print_part(error->start, end, '^');
    else                    fputc('^', stderr);
    fputc('\n', stderr);
}

void type_error_list_print(TypeErrorList* list, const char* source, const char* path, const Reporter* reporter) {
    if (list->count == 0) return;
    qsort(list->items, (size_t)list->count, sizeof(TypeError), compare_errors);

    int         number = 1;
    const char* line   = source;
    const char* here   = source;
    for (int i = 0; i < list->count; i++) {
        const TypeError* error = &list->items[i];
        const TypeError* last  = i > 0 ? error - 1 : NULL;
        if (last != NULL && last->start == error->start && strcmp(last->message, error->message) == 0) continue;
        for (; here < error->start; here++) {
            if (*here != '\n') continue;
            number++;
            line = here + 1;
        }
        if (reporter != NULL) {
            reporter->type_error(reporter->context, source, path, error, number);
            continue;
        }
        fprintf(stderr, "[line %d", number);
        if (path != NULL) fprintf(stderr, " of %s", path);
        fprintf(stderr, "] %s\n", error->message);
        print_marked(error, line);
    }
}
