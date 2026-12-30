#ifndef SE_SCRIPT_PARSE_H
#define SE_SCRIPT_PARSE_H

#include "shell_enhance.h"

#define SE_SCRIPT_MAX_DEPTH 16
#define SE_SCRIPT_MAX_OPS   2048
#define SE_SCRIPT_NO_LOOP   ((size_t)-1)

typedef enum {
    SE_SCRIPT_CMD,
    SE_SCRIPT_IF,
    SE_SCRIPT_WHILE,
    SE_SCRIPT_UNTIL,
    SE_SCRIPT_FOR,
    SE_SCRIPT_JUMP,
    SE_SCRIPT_BREAK,
    SE_SCRIPT_CONTINUE,
    SE_SCRIPT_ZERO
} SE_SCRIPT_OP;

typedef struct {
    SE_SCRIPT_OP op;
    char *text;       /* Command/condition, or FOR list (NULL for implicit "$@"). */
    char *name;       /* FOR variable. */
    size_t jump;      /* Absolute pc for jumps, failed conditions and loop exit. */
    size_t loop;      /* Nearest enclosing loop header, or SE_SCRIPT_NO_LOOP. */
    unsigned line;
    unsigned depth;   /* Nesting level. Only loop heads, BREAK and CONTINUE index loop state. */
} SE_SCRIPT_INST;

typedef struct {
    SE_SCRIPT_INST *code;
    size_t count;
} SE_SCRIPT_PLAN;

/* Parse in place. Keep text alive until execution finishes, then free(plan->code).
 * Returns 0 on success, 1 on allocation failure, 2 on syntax/limit errors. */
INT se_script_parse(SE_SCRIPT_PLAN *plan, char *text);

#endif
