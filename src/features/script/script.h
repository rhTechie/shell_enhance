#ifndef SE_SCRIPT_H
#define SE_SCRIPT_H

#include "parse.h"

#define SE_SCRIPT_VARS 64
#define SE_SCRIPT_LINE LW_CFG_SHELL_MAX_COMMANDLEN

typedef struct {
    char data[SE_SCRIPT_LINE];
    char *argv[LW_CFG_SHELL_MAX_PARAMNUM];
    INT argc;
} SE_WORDS;

typedef struct {
    char name[LW_CFG_SHELL_MAX_VARNAMELEN];
    char value[SE_SCRIPT_LINE];
} SE_VARIABLE;

typedef struct {
    BOOL active;
    INT index;
    SE_WORDS list;
} SE_LOOP;

typedef struct {
    char *source;
    SE_SCRIPT_PLAN plan;
    INT argc;
    char **argv;
    INT status;
    SE_LOOP loops[SE_SCRIPT_MAX_DEPTH];
    SE_VARIABLE vars[SE_SCRIPT_VARS];
    size_t count;
    char value[SE_SCRIPT_LINE + 1];
    SE_WORDS words;
    char command[SE_SCRIPT_LINE];
} SE_SCRIPT;

INT se_script_test(INT argc, PCHAR argv[]);
BOOL se_script_arith(SE_SCRIPT *s, const char **cursor, long long *result);
const char *se_script_value(SE_SCRIPT *s, const char *name);
BOOL se_script_set(SE_SCRIPT *s, const char *name, const char *value);
/* A null context checks syntax without looking up variables. */
BOOL se_script_words(SE_SCRIPT *s, const char **cursor, SE_WORDS *words);
size_t se_assignment(const char *word);
BOOL se_script_native(char *command, const SE_WORDS *words, BOOL pipeline);

#endif
