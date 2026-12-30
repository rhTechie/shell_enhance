#include "enmode.h"

static BOOL se_syntax_error(size_t stage, const char *reason)
{
    fprintf(stderr, "enmode: invalid command expression at stage %u: %s\n",
            (unsigned)stage, reason);
    return LW_FALSE;
}

/* TinyShell splits at unquoted spaces even after a backslash. Reject that
 * ambiguous spelling, especially for assignments where Base drops word 2. */
static const char *se_word_end(const char *p)
{
    char quote = '\0';

    while (*p) {
        if (*p == '\\') {
            if (!p[1] || (!quote && (p[1] == ' ' || p[1] == '\t'))) {
                return NULL;
            }
            p += 2;
            continue;
        }
        if (quote) {
            if (*p == quote) {
                quote = '\0';
            }
        } else if (*p == '\'' || *p == '"') {
            quote = *p;
        } else if (strchr(" \t;|&", *p)) {
            break;
        }
        p++;
    }
    return quote ? NULL : p;
}

static SE_MODE_OPERATOR se_operator(const char **cursor)
{
    const char *p = *cursor;

    if (*p == '\0') {
        return SE_MODE_END;
    }
    if (*p == ';') {
        *cursor = p + 1;
        return SE_MODE_SEQUENCE;
    }
    if (p[1] == *p) {
        *cursor = p + 2;
        return *p == '|' ? SE_MODE_OR : SE_MODE_AND;
    }
    *cursor = p + 1;
    return SE_MODE_PIPE;  /* The caller rejects standalone '&'. */
}

/* A NULL output validates syntax only. Expand at execution time, after
 * preceding assignments have run. Like TinyShell, double
 * quotes suppress expansion. Never interpret characters from a variable
 * as another command, an escape or a redirection. */
BOOL se_source_path(const char *command, char *path)
{
    const char *operand = strchr(command, ' ');
    const char *word = operand ? operand + 1 : ".";
    char quote = 0;
    size_t used = 0;

    while (*word) {
        char c = *word++;

        if (c == '\\') {
            c = *word++;
            if (c == 'n') {
                c = '\n';
            } else if (c == 'r') {
                c = '\r';
            }
        } else if (c == quote || (!quote && (c == '\'' || c == '"'))) {
            quote = quote ? 0 : c;
            continue;
        } else if (c == '$' && quote != '"') {
            char name[LW_CFG_SHELL_MAX_VARNAMELEN];
            BOOL braces = *word == '{';
            if (braces) {
                word++;
            }
            size_t len = strspn(word, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_");
            if (!len || len >= sizeof(name) || (braces && word[len] != '}')) {
                return LW_FALSE;
            }
            if (!path) {
                word += len + braces;
                used++; /* A resolved variable contributes at least one byte. */
                continue;
            }
            memcpy(name, word, len);
            name[len] = 0;
            word += len + braces;
            /* VarGetRt returns the copied length even on truncation. */
            char value[SE_PATH_MAX + 1];
            int n = API_TShellVarGetRt(name, value, sizeof(value));
            if (n <= 0 || (size_t)n >= SE_PATH_MAX - used) {
                return LW_FALSE;
            }
            memcpy(path + used, value, (size_t)n);
            used += (size_t)n;
            continue;
        }
        if (used >= SE_PATH_MAX - 1) {
            return LW_FALSE;
        }
        if (path) {
            path[used] = c;
        }
        used++;
    }
    if (path) {
        path[used] = 0;
    }
    return used != 0;
}

/* Keep native ll (owns a DIR across cancellation) and external uname
 * (TinyShell combines stderr with stdout) outside pipeline workers. */
const char *const se_pipeline_commands[] = {
    "cat", "dmesg", "echo", "find", "grep", "ls", "lsmod", "ps", "pwd", NULL
};

static BOOL se_check_stage(const char *command, size_t words, BOOL pipeline, size_t stage,
                           SE_MODE_STAGE *entry)
{
    size_t len = strcspn(command, " ");
    const char *equals = memchr(command, '=', len);

    if (equals != NULL) {
        /* Use Base's name alphabet, including digits at the start. Leave
         * quotes and variable expansion to the native assignment handler. */
        size_t name_len = (size_t)(equals - command);
        if (!name_len || name_len >= LW_CFG_SHELL_MAX_VARNAMELEN ||
            strspn(command, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") != name_len) {
            return se_syntax_error(stage, "invalid assignment name");
        }
        if (words != 1) {
            return se_syntax_error(stage, "assignment with extra tokens is not supported; "
                                          "separate assignments with ';'");
        }
    }
    if (!pipeline) {
        return LW_TRUE;
    }
    if (len == 3 && !strncmp(command, "cat", len)) {
        entry->kind = SE_CAT;
        return words == 2 || se_syntax_error(stage, "cat requires a file operand (exactly one)");
    }
    if (len == 2 && !strncmp(command, "ls", len)) {
        entry->kind = SE_LS;
        return words <= 2 || se_syntax_error(stage, "ls accepts at most one path");
    }
    for (size_t i = 0; se_pipeline_commands[i]; i++) {
        const char *name = se_pipeline_commands[i];
        if (len == strlen(name) && !strncmp(command, name, len)) {
            return LW_TRUE;
        }
    }
    fprintf(stderr, "enmode: unsupported pipeline command at stage %u: %.*s\n",
            (unsigned)stage, (int)len, command);
    return LW_FALSE;
}

/* Parse every stage before running any of them, including skipped branches.
 * Keep the original quoting for API_TShellExec. Only separators and unquoted
 * whitespace are normalized. Each additional stage needs a separator and a word. */
BOOL se_mode_parse(SE_MODE_PLAN *plan, const char *expression)
{
    const char *cursor = expression;
    char *out = plan->line;
    SE_MODE_OPERATOR previous = SE_MODE_END;

    plan->count = 0;
    if (strlen(expression) >= sizeof(plan->line) || strchr(expression, '\r') ||
        strchr(expression, '\n')) {
        return se_syntax_error(1, "expected one TinyShell line");
    }
    for (;;) {
        size_t stage = plan->count + 1;
        size_t words = 0;
        char *command = out;
        SE_MODE_OPERATOR next;

        cursor += strspn(cursor, " \t");
        if (!*cursor || *cursor == '#') {
            /* Treat a comment at a command boundary like end of input.
             * Never execute a delimiter appearing inside that comment. */
            return previous == SE_MODE_SEQUENCE ||
                   se_syntax_error(stage, "missing command");
        }
        while (*cursor && !strchr(";|&", *cursor)) {
            const char *end = se_word_end(cursor);
            if (!end) {
                return se_syntax_error(stage, "unclosed quote or invalid escape");
            }
            if (++words > LW_CFG_SHELL_MAX_PARAMNUM) {
                return se_syntax_error(stage, "too many arguments");
            }
            if (words > 1) {
                *out++ = ' ';
            }
            memcpy(out, cursor, (size_t)(end - cursor));
            out += end - cursor;
            cursor = end + strspn(end, " \t");
        }
        if (!words) {
            return se_syntax_error(stage, "missing command");
        }
        /* Base interprets a raw final marker even when it is escaped. */
        if (out[-1] == '^' || out[-1] == '&' || (*cursor == '&' && cursor[1] != '&')) {
            return se_syntax_error(stage, "background execution is not supported");
        }
        next = se_operator(&cursor);
        *out++ = '\0';
        SE_MODE_STAGE entry = {(unsigned short)(command - plan->line), SE_NATIVE, next};
        if (!se_check_stage(command, words, previous == SE_MODE_PIPE || next == SE_MODE_PIPE,
                            stage, &entry)) {
            return LW_FALSE;
        }
        if (entry.kind != SE_NATIVE && !se_source_path(command, NULL)) {
            return se_syntax_error(stage, "invalid path or variable");
        }
        plan->stages[plan->count++] = entry;
        if (next == SE_MODE_END) {
            return LW_TRUE;
        }
        previous = next;
    }
}
