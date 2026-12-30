#include "shell_enhance.h"

static BOOL se_decimal(const char *word, long long *value)
{
    const char *digits = word + (*word == '-' || *word == '+');
    char *end;

    if (*digits < '0' || *digits > '9') {
        return LW_FALSE;
    }
    errno = 0;
    *value = strtoll(word, &end, 10);
    return !errno && !*end;
}

/* Predicates return boolean values until the final conversion to shell
 * status. Distinguish an unrecognized operator from a bad operand. */
enum { SE_NOT_OPERATOR = -1, SE_BAD_NUMBER = -2 };

static INT se_binary(const char *left, const char *op, const char *right)
{
    if (!strcmp(op, "=") || !strcmp(op, "==")) return !strcmp(left, right);
    if (!strcmp(op, "!=")) return strcmp(left, right) != 0;
    if (!strcmp(op, "<"))  return strcmp(left, right) < 0;
    if (!strcmp(op, ">"))  return strcmp(left, right) > 0;

    if (strcmp(op, "-eq") && strcmp(op, "-ne") && strcmp(op, "-lt") &&
        strcmp(op, "-le") && strcmp(op, "-gt") && strcmp(op, "-ge")) {
        return SE_NOT_OPERATOR;
    }
    long long a, b;
    if (!se_decimal(left, &a) || !se_decimal(right, &b)) {
        return SE_BAD_NUMBER;
    }
    if (!strcmp(op, "-eq")) return a == b;
    if (!strcmp(op, "-ne")) return a != b;
    if (!strcmp(op, "-lt")) return a < b;
    if (!strcmp(op, "-le")) return a <= b;
    if (!strcmp(op, "-gt")) return a > b;
    return a >= b;
}

static INT se_unary(const char *op, const char *word)
{
    struct stat info;

    if (op[0] != '-' || !op[1] || op[2]) {
        return SE_NOT_OPERATOR;
    }
    switch (op[1]) {
    case 'n': return *word != '\0';
    case 'z': return *word == '\0';
    case 'r': return *word && access(word, R_OK) == 0;
    case 'w': return *word && access(word, W_OK) == 0;
    case 'x': return *word && access(word, X_OK) == 0;
    case 'h':
    case 'L': return *word && lstat(word, &info) == 0 && S_ISLNK(info.st_mode);
    case 'e': return *word && stat(word, &info) == 0;
    case 's': return *word && stat(word, &info) == 0 && info.st_size > 0;
    case 'd': return *word && stat(word, &info) == 0 && S_ISDIR(info.st_mode);
    case 'f': return *word && stat(word, &info) == 0 && S_ISREG(info.st_mode);
    case 'b': return *word && stat(word, &info) == 0 && S_ISBLK(info.st_mode);
    case 'c': return *word && stat(word, &info) == 0 && S_ISCHR(info.st_mode);
    case 'p': return *word && stat(word, &info) == 0 && S_ISFIFO(info.st_mode);
    case 'S': return *word && stat(word, &info) == 0 && S_ISSOCK(info.st_mode);
    default:  return SE_NOT_OPERATOR;
    }
}

/* Accumulate ORs of AND terms. Each '(' occupies one slot instead of
 * recursing on the shell thread's kernel stack. */
typedef struct {
    unsigned char any;
    unsigned char term;
    unsigned char invert;
} SE_TEST_GROUP;

/* Check a potential operand count without mistaking the final operand
 * itself for a logical operator. A connector needs a following term. */
static BOOL term_end(INT argc, PCHAR argv[], INT end, INT depth)
{
    while (end < argc && depth && !strcmp(argv[end], ")")) {
        end++;
        depth--;
    }
    if (end >= argc) return end == argc && !depth;
    return end + 1 + depth < argc && (!strcmp(argv[end], "-a") || !strcmp(argv[end], "-o"));
}

INT se_script_test(INT argc, PCHAR argv[])
{
    SE_TEST_GROUP groups[LW_CFG_SHELL_MAX_PARAMNUM];
    SE_TEST_GROUP *group = groups;

    if (argc < 1 || argc > LW_CFG_SHELL_MAX_PARAMNUM) {
        goto syntax;
    }
    if (!strcmp(argv[0], "[")) {
        if (argc < 2 || strcmp(argv[argc - 1], "]")) {
            fprintf(stderr, "test: missing ]\n");
            return 2;
        }
        argc--;
    }
    if (argc == 1) return 1;
    if (argc == 2) return !*argv[1];

    *group = (SE_TEST_GROUP){.term = 1};
    for (INT i = 1; i < argc;) {
        const char *word = argv[i];
        INT depth = (INT)(group - groups);
        BOOL single = term_end(argc, argv, i + 1, depth);
        BOOL pair = term_end(argc, argv, i + 2, depth);
        BOOL triple = term_end(argc, argv, i + 3, depth);
        BOOL bang = !strcmp(word, "!");
        BOOL open = !strcmp(word, "(");

        /* Let the next iteration consume a complete parenthesized
         * comparison before considering a shorter ! left op right form. */
        BOOL grouped_compare = i + 5 < argc && !strcmp(argv[i + 1], "(") &&
                               !strcmp(argv[i + 5], ")") && term_end(argc, argv, i + 6, depth);
        if (bang && i + 1 < argc && (!strcmp(argv[i + 1], "!") || grouped_compare)) {
            group->invert = !group->invert;
            i++;
            continue;
        }
        /* Prefer a complete negated or grouped comparison to one with
         * literal "!" or "(" on the left. The expanded operands can
         * themselves look like operators, as in ! "-eq" = "-a" -a y. */
        BOOL negated = bang && term_end(argc, argv, i + 4, depth);
        BOOL nested = open && i + 4 < argc && !strcmp(argv[i + 4], ")") &&
                      term_end(argc, argv, i + 5, depth);
        INT value = SE_NOT_OPERATOR;
        if (negated || nested) {
            value = se_binary(argv[i + 1], argv[i + 2], argv[i + 3]);
        }
        if (value != SE_NOT_OPERATOR) {
            if (negated) group->invert = !group->invert;
            i += negated ? 4 : 5;
        } else if (triple && (value = se_binary(word, argv[i + 1], argv[i + 2])) != SE_NOT_OPERATOR) {
            i += 3;
        } else if (pair && (value = se_unary(word, argv[i + 1])) != SE_NOT_OPERATOR) {
            i += 2;
        } else if (bang && (!single || pair || triple)) {
            group->invert = !group->invert;
            i++;
            continue;
        } else if (open && (!single || (i + 2 < argc && !strcmp(argv[i + 2], ")")))) {
            *++group = (SE_TEST_GROUP){.term = 1};
            i++;
            continue;
        } else if (single) {
            /* A single string remains data even when it is -a, -o or ). */
            value = *word != '\0';
            i++;
        } else {
            goto syntax;
        }
        if (value == SE_BAD_NUMBER) {
            fprintf(stderr, "test: expected a signed decimal integer\n");
            return 2;
        }

        for (;;) {
            group->term &= value != group->invert;
            group->invert = 0;
            if (i == argc) {
                if (group != groups) goto syntax;
                return !(group->any || group->term);
            }
            const char *next = argv[i++];
            if (!strcmp(next, "-a")) break;
            if (!strcmp(next, "-o")) {
                group->any |= group->term;
                group->term = 1;
                break;
            }
            if (strcmp(next, ")") || group == groups) goto syntax;
            value = group->any || group->term;
            group--;
        }
    }
syntax:
    fprintf(stderr, "test: invalid expression\n");
    return 2;
}
