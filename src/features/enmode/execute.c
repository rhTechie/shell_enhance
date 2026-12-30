#include "enmode.h"

#define SE_MODE_TEMP_PATH "/tmp/enmode.XXXXXX"

typedef struct {
    FILE *stream;
    char path[sizeof(SE_MODE_TEMP_PATH)];
} SE_MODE_TEMP;

static VOID se_mode_close(SE_MODE_TEMP *temp)
{
    if (temp->stream != NULL) {
        FILE *file = temp->stream;

        temp->stream = NULL;
        fclose(file);
    }
    if (temp->path[0] != '\0') {
        if (unlink(temp->path) != 0) {
            fprintf(stderr, "enmode: cannot unlink %s: %s\n",
                    temp->path, strerror(errno));
        }
        temp->path[0] = '\0';
    }
}

static BOOL se_mode_open(SE_MODE_TEMP *temp)
{
    INT fd;

    strcpy(temp->path, SE_MODE_TEMP_PATH);
    fd = mkstemp(temp->path);
    if (fd < 0) {
        temp->path[0] = '\0';
        return LW_FALSE;
    }
    temp->stream = fdopen(fd, "w+");
    if (temp->stream == NULL) {
        INT saved_error = errno;

        close(fd);
        errno = saved_error;
        return LW_FALSE;
    }

    /* Some SylixOS filesystems refuse to unlink an open file. */
    if (unlink(temp->path) == 0) {
        temp->path[0] = '\0';
    }
    return LW_TRUE;
}

static INT se_native_call(PVOID arg)
{
    const char *command = arg;
    INT status;
    INT saved_optind = optind;
    INT saved_optreset = optreset;

    optind = 1;
    optreset = 1;
    status = API_TShellExec(command);
    optind = saved_optind;
    optreset = saved_optreset;
    if (status == -ERROR_TSHELL_CMDNOTFUND) {
        fprintf(stderr, "enmode: command not found: %s\n", command);
        return 127;
    }
    if (status < 0) {
        fprintf(stderr, "enmode: command failed (%d): %s\n", status, command);
        return 1;
    }
    return status;
}

static INT se_native(const char *command)
{
    /* TinyShell restarts the whole shell on Ctrl-C during a synchronous
     * sleep. Join a worker for this stateless foreground command only.
     * Leave native redirections and background execution on the shell. */
    const char *name = command + strspn(command, " \t");
    if (!strncmp(name, "sleep", 5) && (name[5] == ' ' || name[5] == '\t') &&
        !strpbrk(name, "&^<>")) {
        INT rc = se_run_worker("sleep", se_native_call, (PVOID)command);
        return rc < 0 ? 1 : rc;
    }
    return se_native_call((PVOID)command);
}

/* TinyShell normally updates $? when a keyword returns. enmode owns
 * several input lines within one such call. Expand only this parameter
 * immediately before dispatch, leaving other variables to TinyShell. */
static INT se_mode_exec(const char *command, INT previous)
{
    char expanded[LW_CFG_SHELL_MAX_COMMANDLEN];
    size_t used = 0;
    BOOL quoted = LW_FALSE;
    BOOL escaped = LW_FALSE;

    if (!strstr(command, "$?") && !strstr(command, "${?}")) {
        return se_native(command);
    }
    for (const char *p = command; *p; p++) {
        if (*p == '"' && !escaped) {
            quoted = !quoted;
        }
        escaped = *p == '\\' && !escaped;
        if (!quoted && *p == '$') {
            size_t token = 0;
            if (!strncmp(p, "${?}", 4)) {
                token = 4;
            } else if (p[1] == '?' && strchr("+-*/%!&|~^()<>=,;: \"\\}\r\n\t", p[2])) {
                token = 2;
            }
            if (token) {
                size_t left = sizeof(expanded) - used;
                int n = snprintf(expanded + used, left, "%d", previous);
                if (n < 0 || (size_t)n >= left) {
                    goto too_long;
                }
                used += (size_t)n;
                p += token - 1;
                continue;
            }
        }
        if (used == sizeof(expanded) - 1) {
            goto too_long;
        }
        expanded[used++] = *p;
    }
    expanded[used] = '\0';
    return se_native(expanded);

too_long:
    fprintf(stderr, "enmode: line too long after expanding $?\n");
    return 2;
}

typedef struct {
    const char *command;
    FILE *input;
    SE_MODE_TEMP *output;
    SE_CAPTURE *capture;
    INT last_status;
    SE_COMMAND_KIND kind;
    SE_SOURCE source;
} SE_STAGE_IO;

static INT se_mode_stage(PVOID arg)
{
    SE_STAGE_IO *stage = arg;
    LW_OBJECT_HANDLE thread = API_ThreadIdSelf();

    /* Publish the entire transfer to the parent before allowing a pending
     * worker deletion. The shell will finish it even if we never run exec. */
    if (stage->output) {
        API_ThreadSafe();
        BOOL ready = se_mode_open(stage->output) &&
                     se_capture_start(stage->capture, stage->output->stream);
        INT error = errno;
        API_ThreadUnsafe();
        if (!ready) {
            fprintf(stderr, "enmode: cannot start pipeline temporary file transfer: %s\n",
                    strerror(error));
            return -1;
        }
    }

    /* This thread runs exactly one stage. Redirect its stdio slots as well
     * as fd 0/1 (used by native commands). The shell keeps its own terminal even while
     * printing the Ctrl-C diagnostic. Only the parent closes the streams. */
    if (stage->input) {
        stdin = stage->input;
        API_IoTaskStdSet(thread, STD_IN, fileno(stdin));
    }
    if (stage->output) {
        stdout = stage->capture->writer;
        API_IoTaskStdSet(thread, STD_OUT, fileno(stdout));
    }
    if (stage->kind != SE_NATIVE) {
        return se_source_run(&stage->source, stage->kind, stage->command);
    }
    return se_mode_exec(stage->command, stage->last_status);
}

static INT se_mode_pipeline(const SE_MODE_PLAN *plan, size_t first, size_t last, INT previous)
{
    SE_MODE_TEMP files[2] = {0};
    SE_CAPTURE capture = {0};
    INT status = 0;

    /* Keep assignments, cd and other non-pipeline commands in this session. */
    if (first == last) {
        return se_mode_exec(plan->line + plan->stages[first].offset, previous);
    }

    /* Protect the complete lifetime of parent-owned resources. A delayed
     * shell restart must never need to run a cleanup handler. Ctrl-C while
     * joining a stage or the copy thread still targets that thread. */
    API_ThreadSafe();
    for (size_t index = first; index <= last; index++) {
        SE_MODE_TEMP *input = &files[index % 2];
        SE_MODE_TEMP *output = &files[(index + 1) % 2];
        const SE_MODE_STAGE *entry = &plan->stages[index];
        SE_STAGE_IO stage = {
            .command = plan->line + entry->offset, .kind = entry->kind,
            .last_status = previous,
            .input = input->stream, .output = index < last ? output : NULL,
            .capture = &capture, .source = {-1, NULL}
        };
        int error;

        status = se_run_worker("enmode", se_mode_stage, &stage);
        int source_error = se_source_close(&stage.source);
        se_mode_close(input);
        error = se_capture_finish(&capture);
        if (status == 130 || error == EINTR) {
            status = 130;
            break;
        }
        if (source_error) {
            fprintf(stderr, "enmode: cannot close input: %s\n", strerror(source_error));
        }
        if (status < 0 || source_error) {
            status = 1;
            break;
        }
        if (error || (output->stream && fseek(output->stream, 0, SEEK_SET) != 0)) {
            fprintf(stderr, "enmode: pipeline transfer failed: %s\n", strerror(error ? error : errno));
            status = 1;
            break;
        }
    }
    se_mode_close(&files[0]);
    se_mode_close(&files[1]);
    API_ThreadUnsafe();
    return status;
}

/* Preserve the original line for the native parser, including redirections,
 * background markers and quoted/escaped operator characters. */
static BOOL se_compound(const char *line)
{
    char quote = 0;

    line += strspn(line, " \t");
    if (*line == '#') {
        return LW_FALSE;
    }
    for (; *line; line++) {
        if (*line == '\\' && line[1]) {
            line++;
        } else if (quote) {
            if (*line == quote) {
                quote = 0;
            }
        } else if (*line == '\'' || *line == '"') {
            quote = *line;
        } else if (*line == '|' || *line == ';' || (*line == '&' && line[1] == '&')) {
            return LW_TRUE;
        }
    }
    return LW_FALSE;
}

INT se_mode_execute(const char *line, INT status)
{
    SE_MODE_PLAN plan;
    SE_MODE_OPERATOR previous = SE_MODE_SEQUENCE;
    size_t first = 0;

    if (strlen(line) >= sizeof(plan.line) || strpbrk(line, "\r\n")) {
        fprintf(stderr, "enmode: expected one TinyShell line\n");
        return 2;
    }
    if (!se_compound(line)) {
        return se_mode_exec(line, status);
    }
    if (!se_mode_parse(&plan, line)) {
        return 2;
    }
    while (first < plan.count) {
        size_t last = first;
        while (plan.stages[last].next == SE_MODE_PIPE) {
            last++;
        }
        if (previous == SE_MODE_SEQUENCE ||
            (previous == SE_MODE_AND && status == 0) ||
            (previous == SE_MODE_OR && status != 0)) {
            status = se_mode_pipeline(&plan, first, last, status);
            if (status == 130 || se_mode_leaving()) {
                break;
            }
        }
        previous = plan.stages[last].next;
        first = last + 1;
    }
    return status;
}
