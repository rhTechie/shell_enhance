#ifndef SE_MODE_H
#define SE_MODE_H

#include "shell_enhance.h"
#include <pthread.h>

typedef struct {
    FILE *writer;
    pthread_t worker;
    int reader;
    int destination;
    int error;
} SE_CAPTURE;

BOOL se_capture_start(SE_CAPTURE *capture, FILE *destination);
int se_capture_finish(SE_CAPTURE *capture);

typedef enum {
    SE_MODE_END,
    SE_MODE_PIPE,
    SE_MODE_SEQUENCE,
    SE_MODE_AND,
    SE_MODE_OR
} SE_MODE_OPERATOR;

/* A worker may be deleted immediately after acquiring a resource.
 * These handles live in the joining parent's frame. */
typedef struct {
    int fd;
    DIR *dir;
} SE_SOURCE;

typedef enum {
    SE_NATIVE,
    SE_CAT,
    SE_LS
} SE_COMMAND_KIND;

BOOL se_source_path(const char *command, char *path);
INT se_source_run(SE_SOURCE *source, SE_COMMAND_KIND kind, const char *command);
int se_source_close(SE_SOURCE *source);

typedef struct {
    unsigned short offset;
    unsigned char kind;
    SE_MODE_OPERATOR next;
} SE_MODE_STAGE;

typedef struct {
    char line[LW_CFG_SHELL_MAX_COMMANDLEN];
    size_t count;
    SE_MODE_STAGE stages[(LW_CFG_SHELL_MAX_COMMANDLEN + 1) / 2];
} SE_MODE_PLAN;

BOOL se_mode_parse(SE_MODE_PLAN *plan, const char *expression);
extern const char *const se_pipeline_commands[];
/* Complete in a LW_CFG_SHELL_MAX_COMMANDLEN buffer. True if candidates
 * were printed and the editor must repeat its prompt. */
BOOL se_mode_complete(char *line, size_t *cursor);
typedef struct {
    char lines[8][LW_CFG_SHELL_MAX_COMMANDLEN];
    size_t count;
} SE_MODE_HISTORY;

#define SE_MODE_CANCEL 2
#define SE_MODE_OVERFLOW 3
#define SE_MODE_HANGUP 4
INT se_mode_readline(char *line, SE_MODE_HISTORY *history);
INT se_mode_execute(const char *line, INT status);
BOOL se_mode_leaving(VOID);

#endif
