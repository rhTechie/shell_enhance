#include "parse.h"

/* Compile without recursion. A block holds indices because the instruction
 * vector can move as it grows. Unresolved exits form a list via jump. */
typedef enum {
    NEED_THEN, NEED_DO, IF_BODY, ELSE_BODY, LOOP_BODY
} SE_PHASE;

typedef struct {
    SE_PHASE phase;
    size_t head;
    size_t exits;
} SE_BLOCK;

typedef struct {
    SE_SCRIPT_PLAN *plan;
    size_t capacity;
    unsigned line;
    unsigned depth;
    SE_BLOCK stack[SE_SCRIPT_MAX_DEPTH];
} SE_PARSER;

static INT syntax(SE_PARSER *p, const char *why)
{
    fprintf(stderr, "ensh: line %u: %s\n", p->line, why);
    return 2;
}

static size_t enclosing_loop(SE_PARSER *p)
{
    for (unsigned i = p->depth; i; i--) {
        if (p->stack[i - 1].phase == LOOP_BODY) {
            return p->stack[i - 1].head;
        }
    }
    return SE_SCRIPT_NO_LOOP;
}

static INT emit(SE_PARSER *p, SE_SCRIPT_OP op, char *text, char *name, size_t jump)
{
    SE_SCRIPT_PLAN *plan = p->plan;
    if (plan->count == p->capacity) {
        if (p->capacity == SE_SCRIPT_MAX_OPS) {
            return syntax(p, "too many instructions");
        }
        size_t capacity = p->capacity ? 2 * p->capacity : 32;
        SE_SCRIPT_INST *code = realloc(plan->code, capacity * sizeof(*code));
        if (!code) {
            fprintf(stderr, "ensh: line %u: out of memory\n", p->line);
            return 1;
        }
        plan->code = code;
        p->capacity = capacity;
    }
    size_t loop = enclosing_loop(p);
    unsigned depth = p->depth;
    if (op == SE_SCRIPT_BREAK || op == SE_SCRIPT_CONTINUE) {
        if (loop == SE_SCRIPT_NO_LOOP) {
            return syntax(p, "break or continue outside a loop");
        }
        depth = plan->code[loop].depth;
        if (op == SE_SCRIPT_BREAK) {
            SE_BLOCK *owner = &p->stack[depth];
            jump = owner->exits;
            owner->exits = plan->count;
        } else {
            jump = loop;
        }
    }
    plan->code[plan->count++] = (SE_SCRIPT_INST){
        op, text, name, jump, loop, p->line, depth
    };
    return 0;
}

static char *skip_space(char *s)
{
    return s + strspn(s, " \t");
}

/* Return the rest of the statement only if the entire first word matches. */
static char *after(char *s, const char *word)
{
    size_t n = strlen(word);
    return !strncmp(s, word, n) && (!s[n] || s[n] == ' ' || s[n] == '\t')
           ? skip_space(s + n) : NULL;
}

static INT start_block(SE_PARSER *p, SE_SCRIPT_OP op, char *text)
{
    char *name = NULL;
    if (p->depth == SE_SCRIPT_MAX_DEPTH) {
        return syntax(p, "nesting too deep");
    }
    if (op == SE_SCRIPT_FOR) {
        name = text;
        size_t n = strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_");
        if (!n || (*name >= '0' && *name <= '9') || n >= LW_CFG_SHELL_MAX_VARNAMELEN ||
            (name[n] && name[n] != ' ' && name[n] != '\t')) {
            return syntax(p, "invalid for variable");
        }
        text = NULL; /* for name; do ... iterates over the positional arguments. */
        if (name[n]) {
            name[n] = 0;
            text = after(skip_space(name + n + 1), "in");
            if (!text) {
                return syntax(p, "expected 'in' after for variable");
            }
        }
    } else if (!*text) {
        return syntax(p, "missing condition");
    }
    SE_BLOCK block = {op == SE_SCRIPT_IF ? NEED_THEN : NEED_DO,
                      p->plan->count, SE_SCRIPT_NO_LOOP};
    INT result = emit(p, op, text, name, 0);
    if (!result) {
        p->stack[p->depth++] = block;
    }
    return result;
}

static INT statement(SE_PARSER *p, char *s, BOOL semicolon)
{
    SE_SCRIPT_PLAN *plan = p->plan;
    char *rest;

    /* then, else and do can introduce another statement on the same line. */
    while (*s) {
        SE_BLOCK *b = p->depth ? &p->stack[p->depth - 1] : NULL;
        if (b && (b->phase == NEED_THEN || b->phase == NEED_DO)) {
            BOOL branch = b->phase == NEED_THEN;
            s = after(s, branch ? "then" : "do");
            if (!s) {
                return syntax(p, branch ? "expected 'then'" : "expected 'do'");
            }
            b->phase = branch ? IF_BODY : LOOP_BODY;
            continue;
        }
        if ((rest = after(s, "if"))) {
            return start_block(p, SE_SCRIPT_IF, rest);
        }
        if ((rest = after(s, "while"))) {
            return start_block(p, SE_SCRIPT_WHILE, rest);
        }
        if ((rest = after(s, "until"))) {
            return start_block(p, SE_SCRIPT_UNTIL, rest);
        }
        if ((rest = after(s, "for"))) {
            return start_block(p, SE_SCRIPT_FOR, rest);
        }
        if (after(s, "then") || after(s, "do")) {
            return syntax(p, "unexpected 'then' or 'do'");
        }
        char *condition = after(s, "elif");
        if (condition || (rest = after(s, "else"))) {
            if (!b || b->phase != IF_BODY || plan->count == b->head + 1) {
                return syntax(p, "unexpected 'elif' or 'else'");
            }
            size_t skip = plan->count;
            INT result = emit(p, SE_SCRIPT_JUMP, NULL, NULL, b->exits);
            if (result) {
                return result;
            }
            b->exits = skip;
            plan->code[b->head].jump = plan->count;
            if (condition) {
                if (!*condition) {
                    return syntax(p, "missing elif condition");
                }
                b->phase = NEED_THEN;
                b->head = plan->count;
                result = emit(p, SE_SCRIPT_IF, condition, NULL, 0);
                if (!result) {
                    plan->code[b->head].depth = p->depth - 1;
                }
                return result;
            }
            b->phase = ELSE_BODY;
            b->head = skip;
            s = rest;
            continue;
        }
        if ((rest = after(s, "fi")) || (rest = after(s, "done"))) {
            BOOL loop = *s == 'd';
            if (*rest || !b || (b->phase == LOOP_BODY) != loop) {
                return syntax(p, "unexpected 'fi' or 'done'");
            }
            if (plan->count == b->head + 1) {
                return syntax(p, "empty body");
            }
            if (b->phase != ELSE_BODY) {
                /* A non-matching if without else has status zero. */
                INT result = emit(p, SE_SCRIPT_JUMP, NULL, NULL,
                                  loop ? b->head : plan->count + 2);
                if (result) {
                    return result;
                }
                plan->code[b->head].jump = plan->count;
                if (!loop) {
                    result = emit(p, SE_SCRIPT_ZERO, NULL, NULL, 0);
                    if (result) {
                        return result;
                    }
                }
            }
            while (b->exits != SE_SCRIPT_NO_LOOP) {
                SE_SCRIPT_INST *exit_op = &plan->code[b->exits];
                b->exits = exit_op->jump;
                exit_op->jump = plan->count;
            }
            p->depth--;
            return 0;
        }
        if (!strcmp(s, "break") || !strcmp(s, "continue")) {
            return emit(p, *s == 'b' ? SE_SCRIPT_BREAK : SE_SCRIPT_CONTINUE,
                        NULL, NULL, 0);
        }
        return emit(p, SE_SCRIPT_CMD, s, NULL, 0);
    }
    return semicolon ? syntax(p, "unexpected ';'") : 0;
}

/* Compact backslash continuations in place, leaving quotes and escapes for
 * the word parser. Keep significant whitespace (e.g. an escaped final space). */
static INT scan(SE_PARSER *p, char *read_at)
{
    unsigned line = 1;
    while (*read_at) {
        char *start = read_at;
        char *write_at = start;
        char *end = start;
        char quote = 0;
        BOOL boundary = LW_TRUE;
        p->line = line;
        while (*read_at) {
            char c = *read_at;
            if (!quote && boundary && c == '#') {
                read_at += strcspn(read_at, "\r\n");
                break;
            }
            if (c == '\n' || c == '\r' || (!quote && c == ';')) {
                break;
            }
            read_at++;
            if (c == '\\' && quote != '\'') {
                if (!*read_at) {
                    return syntax(p, "trailing escape");
                }
                if (*read_at == '\n' || *read_at == '\r') {
                    if (*read_at++ == '\r' && *read_at == '\n') {
                        read_at++;
                    }
                    line++;
                    continue;
                }
                *write_at++ = c;
                *write_at++ = *read_at++;
                boundary = LW_FALSE;
            } else {
                if (c == quote) {
                    quote = 0;
                } else if (!quote && (c == '\'' || c == '"')) {
                    quote = c;
                }
                *write_at++ = c;
                boundary = !quote && (c == ' ' || c == '\t' || c == '|' || c == '&');
            }
            if (!boundary || c == '|' || c == '&') {
                end = write_at;
            }
        }
        if (quote) {
            return syntax(p, "unterminated quote");
        }
        BOOL semicolon = *read_at == ';';
        if (*read_at && !semicolon) {
            line++;
            if (*read_at == '\r' && read_at[1] == '\n') {
                read_at++;
            }
        }
        if (*read_at) {
            read_at++;
        }
        *end = 0;
        start = skip_space(start);
        if (strlen(start) >= LW_CFG_SHELL_MAX_COMMANDLEN) {
            return syntax(p, "statement too long");
        }
        INT result = statement(p, start, semicolon);
        if (result) {
            return result;
        }
    }
    if (p->depth) {
        SE_BLOCK *b = &p->stack[p->depth - 1];
        p->line = p->plan->code[b->head].line;
        return syntax(p, b->phase == LOOP_BODY || b->phase == NEED_DO
                         ? "unterminated loop" : "unterminated if");
    }
    return 0;
}

INT se_script_parse(SE_SCRIPT_PLAN *plan, char *text)
{
    SE_PARSER p = {.plan = plan};
    *plan = (SE_SCRIPT_PLAN){0};
    INT result = scan(&p, text);
    if (result) {
        free(plan->code);
        *plan = (SE_SCRIPT_PLAN){0};
    }
    return result;
}
