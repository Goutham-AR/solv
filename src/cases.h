#ifndef SOLV_CASES_H
#define SOLV_CASES_H

#include "common.h"
#include "ast.h"
#include "pool.h"
#include "types.h"

/*
 * Which values the arms of a match cover. The patterns must fit the type, and an arm
 * with a condition isn't added, because it may not take a value that its pattern fits.
 */
typedef struct {
    Heap*        heap;
    TypeMaker*   types;
    Type*        type;  /* of the value that is matched */
    const Node** rows;  /* the patterns that were added */
    int          count;
    int          capacity;
    struct Step* steps; /* the way to a value that isn't covered */
    int          step_count;
    int          step_capacity;
    int          work;     /* how much was done so far */
    bool         gave_up;  /* there are too many cases inside each other to tell */
} Cases;

void cases_init(Cases* cases, Heap* heap, TypeMaker* types, Type* type);
void cases_free(Cases* cases);
void cases_add(Cases* cases, const Node* pattern);
void cases_add_nil(Cases* cases);

/*
 * Whether there is a value that the pattern fits, but none of those that were added.
 * If `nil` isn't NULL, it is a part of the pattern, and nil stands in its place.
 */
bool cases_reach(Cases* cases, const Node* pattern, const Node* nil);

/*
 * Whether there is a value that no pattern fits. If so, `example` gets a pattern for
 * some of these values. It is "_" if only that or a name can cover the rest.
 */
bool cases_missing(Cases* cases, Text* example);

/* Whether a range has no number in it at all. */
bool is_empty_range(const Node* pattern);

/* The variant of an enum type with a name, or NULL. */
const Variant* find_variant(Type* type, const Token* name);

#endif /* SOLV_CASES_H */
