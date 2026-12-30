#include "script.h"

#define NAME_START "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_"
#define DIGITS "0123456789"

size_t se_assignment(const char *word)
{
    size_t n = strspn(word, NAME_START DIGITS);
    return n && strchr(NAME_START, *word) && word[n] == '=' ? n : 0;
}

static SE_VARIABLE *lookup(SE_SCRIPT *s, const char *name)
{
    for (size_t i = 0; i < s->count; i++) {
        if (!strcmp(s->vars[i].name, name)) {
            return &s->vars[i];
        }
    }
    return NULL;
}

BOOL se_script_set(SE_SCRIPT *s, const char *name, const char *value)
{
    SE_VARIABLE *v = lookup(s, name);
    if (strlen(name) >= sizeof(v->name) || strlen(value) >= sizeof(v->value)) {
        return LW_FALSE;
    }
    if (!v) {
        if (s->count == SE_SCRIPT_VARS) {
            return LW_FALSE;
        }
        v = &s->vars[s->count++];
        strcpy(v->name, name);
    }
    strcpy(v->value, value);
    return LW_TRUE;
}

/* Return temporary storage. Local assignments never change TinyShell's
 * variables and each invocation has its own positional arguments. */
const char *se_script_value(SE_SCRIPT *s, const char *name)
{
    if (!strcmp(name, "#") || !strcmp(name, "?")) {
        snprintf(s->value, sizeof(s->value), "%d", *name == '#' ? s->argc - 1 : s->status);
        return s->value;
    }
    if (*name >= '0' && *name <= '9') {
        size_t index = 0;
        for (; *name; name++) {
            index = index * 10 + (*name - '0');
            if (index >= (size_t)s->argc) {
                return "";
            }
        }
        return s->argv[index];
    }
    SE_VARIABLE *v = lookup(s, name);
    if (v) {
        return v->value;
    }
    INT n = API_TShellVarGetRt(name, s->value, sizeof(s->value));
    if (n <= 0) {
        return "";
    }
    if (n >= SE_SCRIPT_LINE) {
        return NULL;
    }
    s->value[n] = 0;
    return s->value;
}

static const char *expand(SE_SCRIPT *s, const char **cursor)
{
    const char *p = *cursor;
    if (*p == '(') {
        long long value;
        if (p[1] != '(') {
            return NULL;
        }
        *cursor = p + 2;
        if (!se_script_arith(s, cursor, &value)) {
            return NULL;
        }
        if (!s) return "";
        snprintf(s->value, sizeof(s->value), "%lld", value);
        return s->value;
    }
    BOOL braces = *p == '{';
    p += braces;
    size_t len;
    if (*p == '?' || *p == '#') {
        len = 1;
    } else if (*p >= '0' && *p <= '9') {
        len = braces ? strspn(p, DIGITS) : 1;
    } else {
        len = strspn(p, NAME_START DIGITS);
    }
    if (!len && !braces && (!*p || strchr(" \t\"'|&", *p))) {
        return "$";
    }
    char name[LW_CFG_SHELL_MAX_VARNAMELEN];
    if (!len || len >= sizeof(name) || (braces && p[len] != '}')) {
        return NULL;
    }
    memcpy(name, p, len);
    name[len] = 0;
    *cursor = p + len + braces;
    return s ? se_script_value(s, name) : "";
}

/* Only the source can supply operators. Keep each expanded word intact,
 * including empty strings. Do not re-tokenize a parameter's contents. */
BOOL se_script_words(SE_SCRIPT *s, const char **cursor, SE_WORDS *words)
{
    const char *p = *cursor;
    size_t used = 0;
    words->argc = 0;
    for (;;) {
        p += strspn(p, " \t");
        if (!*p || *p == '|' || *p == '&') {
            *cursor = p;
            return LW_TRUE;
        }
        if (words->argc == LW_CFG_SHELL_MAX_PARAMNUM || used >= sizeof(words->data)) {
            return LW_FALSE;
        }
        words->argv[words->argc++] = words->data + used;
        size_t start = used;
        BOOL parameter = LW_FALSE;
        char quote = 0;
        while (*p && (quote || !strchr(" \t|&", *p))) {
            char c = *p++;
            if (c == quote) {
                quote = 0;
                continue;
            }
            if (!quote && (c == '\'' || c == '"')) {
                quote = c;
                continue;
            }
            if (quote != '\'' && c == '$') {
                parameter = LW_TRUE;
                const char *value = expand(s, &p);
                if (!value || strlen(value) >= sizeof(words->data) - used) {
                    return LW_FALSE;
                }
                size_t n = strlen(value);
                memcpy(words->data + used, value, n);
                used += n;
                continue;
            }
            if (quote != '\'' && c == '`') {
                return LW_FALSE;
            }
            if (quote != '\'' && c == '\\' && (!quote || strchr("$`\\\"", *p))) {
                if (!*p) {
                    return LW_FALSE;
                }
                c = *p++;
            }
            if (used >= sizeof(words->data) - 1) {
                return LW_FALSE;
            }
            words->data[used++] = c;
        }
        if (quote) {
            return LW_FALSE;
        }
        /* For preflight, distinguish an unknown path from a literal empty
         * word without adding bytes to an otherwise complete argument. */
        if (!s && parameter && used == start) {
            if (used >= sizeof(words->data) - 1) return LW_FALSE;
            words->data[used++] = 'x';
        }
        words->data[used++] = 0;
    }
}

static BOOL append(char *command, size_t *used, char c)
{
    if (*used >= SE_SCRIPT_LINE - 1) {
        return LW_FALSE;
    }
    command[(*used)++] = c;
    return LW_TRUE;
}

/* TinyShell expands dollars outside double quotes and recognizes redirects
 * even inside quotes. Reject arguments that cannot round-trip safely. */
BOOL se_script_native(char *command, const SE_WORDS *words, BOOL pipeline)
{
    /* TinyShell may prepend exec when a filename matches the keyword.
     * Leave room for that extra argument in every native stage. */
    if (words->argc >= LW_CFG_SHELL_MAX_PARAMNUM) {
        return LW_FALSE;
    }
    size_t used = strlen(command);
    if (pipeline && !append(command, &used, '|')) {
        return LW_FALSE;
    }
    for (INT i = 0; i < words->argc; i++) {
        const char *p = words->argv[i];
        BOOL quote = !*p || strpbrk(p, " \t$\\\"'|&;^#") != NULL;
        if ((!i && quote) || (i && !append(command, &used, ' ')) ||
            (quote && !append(command, &used, '"'))) {
            return LW_FALSE;
        }
        for (; *p; p++) {
            if (strchr("<>\r\n", *p) || (unsigned char)*p >= 0xfe ||
                ((*p == '\\' || *p == '"') && !append(command, &used, '\\')) ||
                !append(command, &used, *p)) {
                return LW_FALSE;
            }
        }
        if (quote && !append(command, &used, '"')) {
            return LW_FALSE;
        }
    }
    command[used] = 0;
    return LW_TRUE;
}
