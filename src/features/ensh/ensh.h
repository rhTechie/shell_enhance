#ifndef SE_ENSH_H
#define SE_ENSH_H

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
    SE_ENSH_END,
    SE_ENSH_PIPE,
    SE_ENSH_SEQUENCE,
    SE_ENSH_AND,
    SE_ENSH_OR
} SE_ENSH_OPERATOR;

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
    SE_ENSH_OPERATOR next;
} SE_ENSH_STAGE;

typedef struct {
    char line[LW_CFG_SHELL_MAX_COMMANDLEN];
    size_t count;
    SE_ENSH_STAGE stages[(LW_CFG_SHELL_MAX_COMMANDLEN + 1) / 2];
} SE_ENSH_PLAN;

BOOL se_ensh_parse(SE_ENSH_PLAN *plan, const char *expression);

#endif
