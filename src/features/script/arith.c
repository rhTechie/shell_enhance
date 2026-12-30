#include "script.h"
#include <limits.h>

/* One frame per parenthesized expression. Finish products before folding
 * them into the sum, preserving left associativity at both precedence levels. */
typedef struct {
    long long sum;
    long long product;
    char add;
    char multiply;
    BOOL negative;
} SE_ARITH;

static BOOL decimal(char c)
{
    return c >= '0' && c <= '9';
}

static BOOL variable(SE_SCRIPT *s, const char **cursor, long long *value)
{
    const char *p = *cursor;
    BOOL dollar = *p == '$';
    if (dollar) p++;
    BOOL braces = dollar && *p == '{';
    if (braces) p++;
    const char *start = p;
    if (dollar && (*p == '?' || *p == '#')) {
        p++;
    } else if (dollar && decimal(*p)) {
        p++;
        while (braces && decimal(*p)) p++;
    } else {
        p += strspn(p, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789");
    }

    char name[LW_CFG_SHELL_MAX_VARNAMELEN];
    size_t n = p - start;
    if (!n || n >= sizeof(name) || (braces && *p != '}')) return LW_FALSE;
    *cursor = p + braces;
    *value = 0;
    if (!s) return LW_TRUE;

    memcpy(name, start, n);
    name[n] = 0;
    const char *word = se_script_value(s, name);
    if (!word) return LW_FALSE;
    if (!*word) return LW_TRUE;
    if (!decimal(word[*word == '-' || *word == '+'])) return LW_FALSE;
    char *end;
    errno = 0;
    *value = strtoll(word, &end, 10);
    return !errno && !*end;
}

static BOOL product(SE_ARITH *frame, long long value)
{
    long long *term = &frame->product;
    switch (frame->multiply) {
    case '*':
        return !__builtin_mul_overflow(*term, value, term);
    case '/':
    case '%':
        if (!value || (*term == LLONG_MIN && value == -1)) return LW_FALSE;
        *term = frame->multiply == '/' ? *term / value : *term % value;
        break;
    default:
        *term = value;
        break;
    }
    return LW_TRUE;
}

BOOL se_script_arith(SE_SCRIPT *s, const char **cursor, long long *result)
{
    SE_ARITH stack[SE_SCRIPT_MAX_DEPTH + 1] = {0};
    SE_ARITH *frame = stack;
    const char *p = *cursor;
    for (;;) {
        long long value = 0;
        p += strspn(p, " \t");
        frame->negative = LW_FALSE;
        while (*p == '+' || *p == '-') {
            if (*p++ == '-') frame->negative = !frame->negative;
            p += strspn(p, " \t");
        }
        if (*p == '(') {
            if (frame == stack + SE_SCRIPT_MAX_DEPTH) return LW_FALSE;
            *++frame = (SE_ARITH){0};
            p++;
            continue;
        }
        if (decimal(*p)) {
            /* Accumulate negative literals directly so LLONG_MIN is valid. */
            do {
                int digit = *p++ - '0';
                if (s && (__builtin_mul_overflow(value, 10, &value) ||
                          __builtin_add_overflow(value, frame->negative ? -digit : digit, &value))) {
                    return LW_FALSE;
                }
            } while (decimal(*p));
            frame->negative = LW_FALSE;
        } else if (!variable(s, &p, &value)) {
            return LW_FALSE;
        }

        for (;;) {
            if (frame->negative && __builtin_sub_overflow(0, value, &value)) return LW_FALSE;
            if (s && !product(frame, value)) return LW_FALSE;
            p += strspn(p, " \t");
            if (*p == '*' || *p == '/' || *p == '%') {
                frame->multiply = *p++;
                break;
            }
            if (frame->add == '-') {
                if (__builtin_sub_overflow(frame->sum, frame->product, &frame->sum)) return LW_FALSE;
            } else {
                if (__builtin_add_overflow(frame->sum, frame->product, &frame->sum)) return LW_FALSE;
            }
            if (*p == '+' || *p == '-') {
                frame->add = *p++;
                frame->multiply = 0;
                break;
            }
            if (*p != ')') return LW_FALSE;
            p++;
            if (frame == stack) {
                if (*p != ')') return LW_FALSE;
                *result = frame->sum;
                *cursor = p + 1;
                return LW_TRUE;
            }
            value = frame->sum;
            frame--;
        }
    }
}
