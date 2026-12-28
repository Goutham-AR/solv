#ifndef SOLV_FLOW_H
#define SOLV_FLOW_H

#include "common.h"
#include "ast.h"
#include "pool.h"

/*
 * What the checker knows about variables at the point of the program that it has
 * reached: which of them aren't nil there, although their type is a 'T?'.
 *
 * All changes of that are recorded. For an `if`, the checker goes through one side,
 * takes what that has changed as an Outcome, undoes it, goes through the other side,
 * and then applies what both have in common.
 */

/*
 * The code of a function, of a field's default, or of the top level. What the code
 * around it knows about a variable counts in here only if that never gets a new
 * value, because this can run at any later time.
 */
typedef struct Body {
    bool               is_top_level;
    const struct Body* around; /* NULL if this isn't checked where it is written, so that nothing is known */
    const struct Body* outer;  /* that the checker goes back to after this one */
    int                mark;
} Body;

/* A variable as the program defines it. */
typedef struct {
    const char* name;              /* its place in the source */
    int         new_values;        /* how many assignments to it there are */
    bool        changed_elsewhere; /* one of them is in another function than the definition */
    bool        is_open;           /* later lines in the REPL can change it, too, also by a function that this calls */
    bool        starts_not_nil;    /* its first value isn't nil. Only the checker can tell. */
    const Body* not_nil_in;        /* the code that knows that it isn't nil now, or NULL */
    const Node* loop;              /* the one because of which that was forgotten, or NULL. Only for messages. */
    int         stamp;             /* these are only used to combine outcomes */
    const Body* first;
    const Body* second;
} Tracked;

/* A name that code can use at some point. */
typedef struct {
    Token    name;
    Tracked* variable;
    int      function; /* that defines it */
} Visible;

typedef struct {
    const char* place;
    Tracked*    variable;
} NewValue;

typedef struct {
    Tracked*    variable;
    const Body* before;
    const Body* after;
} Change;

/* What is different after some code. */
typedef struct {
    bool    reached; /* false if the code never gets to its end */
    Change* changes;
    int     count;
} Outcome;

typedef struct {
    Heap*       heap;
    Pool*       pool;
    bool        is_line;    /* the program is a line of the REPL, which sees those before it and is seen by later ones */
    Visible*    earlier;    /* what the lines before this one define at the top level */
    int         earlier_count;
    int         earlier_capacity;
    Tracked**   variables;  /* in the order of the source */
    int         variable_count;
    int         variable_capacity;
    NewValue*   new_values; /* in the order of the source, too */
    int         new_value_count;
    int         new_value_capacity;
    Change*     changes;    /* all since the start of the program that weren't undone */
    int         change_count;
    int         change_capacity;
    const Body* here;
    Body        top_level;
    int         stamp;
} Flow;

void flow_init(Flow* flow, Heap* heap, Pool* pool);
void flow_free(Flow* flow);

/*
 * Goes through a program to find which variables get new values, and where. What was
 * known after the last one is forgotten. `is_line` tells that it is a line of the REPL.
 */
void flow_start(Flow* flow, const Node* program, bool is_line);

/* The variable defined at `name`, or NULL if that isn't in the source. */
Tracked* flow_find(const Flow* flow, const Token* name);

/* The checker goes on in other code. `is_inside` tells that this is where the code is written. */
void flow_enter(Flow* flow, Body* body, bool is_inside);
void flow_leave(Flow* flow); /* undoes all changes since flow_enter() */

/* Whether it is known not to be nil when the code at `place` runs. */
bool flow_not_nil(const Flow* flow, const Tracked* variable, const char* place);

/* From now on, it is known not to be nil, or that isn't known any longer. */
void flow_set(Flow* flow, Tracked* variable, bool not_nil);

/*
 * Nothing is known any longer about the variables that get a new value in this part
 * of the source. `loop` is the reason if checks before a loop don't count in it, or NULL.
 */
void flow_forget(Flow* flow, const char* start, const char* end, const Node* loop);

/* Whether the variable gets a new value in this part of the source. */
bool flow_changes(const Flow* flow, const Tracked* variable, const char* start, const char* end);

int     flow_mark(const Flow* flow);
void    flow_undo(Flow* flow, int mark);
Outcome flow_since(Flow* flow, int mark);        /* what has changed since then */
Outcome flow_take(Flow* flow, int mark);         /* the same, and undoes it */
void    flow_apply(Flow* flow, Outcome* outcome); /* and frees it */
void    flow_drop(Flow* flow, Outcome* outcome);  /* only frees it */

/* What is known if either has happened. Both must have started at the same point, and are freed. */
Outcome flow_join(Flow* flow, Outcome* a, Outcome* b);

#endif /* SOLV_FLOW_H */
