#include "ensh.h"

#define SE_ENSH_TEMP_PATH "/tmp/ensh.XXXXXX"

typedef struct {
    FILE *stream;
    char path[sizeof(SE_ENSH_TEMP_PATH)];
} SE_ENSH_TEMP;

static VOID se_ensh_close(SE_ENSH_TEMP *temp)
{
    if (temp->stream != NULL) {
        FILE *file = temp->stream;

        temp->stream = NULL;
        fclose(file);
    }
    if (temp->path[0] != '\0') {
        if (unlink(temp->path) != 0) {
            fprintf(stderr, "ensh: cannot unlink %s: %s\n",
                    temp->path, strerror(errno));
        }
        temp->path[0] = '\0';
    }
}

static BOOL se_ensh_open(SE_ENSH_TEMP *temp)
{
    INT fd;

    strcpy(temp->path, SE_ENSH_TEMP_PATH);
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

static INT se_ensh_exec(const char *command)
{
    INT status;
    INT saved_optind = optind;
    INT saved_optreset = optreset;

    optind = 1;
    optreset = 1;
    status = API_TShellExec(command);
    optind = saved_optind;
    optreset = saved_optreset;
    if (status == -ERROR_TSHELL_CMDNOTFUND) {
        fprintf(stderr, "ensh: command not found: %s\n", command);
        return 127;
    }
    if (status < 0) {
        fprintf(stderr, "ensh: command failed (%d): %s\n", status, command);
        return 1;
    }
    return status;
}

typedef struct {
    const char *command;
    FILE *input;
    SE_ENSH_TEMP *output;
    SE_CAPTURE *capture;
    SE_COMMAND_KIND kind;
    SE_SOURCE source;
} SE_STAGE_IO;

static INT se_ensh_stage(PVOID arg)
{
    SE_STAGE_IO *stage = arg;
    LW_OBJECT_HANDLE thread = API_ThreadIdSelf();

    /* Publish the entire transfer to the parent before allowing a pending
     * worker deletion. The shell will finish it even if we never run exec. */
    if (stage->output) {
        API_ThreadSafe();
        BOOL ready = se_ensh_open(stage->output) &&
                     se_capture_start(stage->capture, stage->output->stream);
        INT error = errno;
        API_ThreadUnsafe();
        if (!ready) {
            fprintf(stderr, "ensh: cannot start pipeline temporary file transfer: %s\n",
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
    return se_ensh_exec(stage->command);
}

static INT se_ensh_pipeline(const SE_ENSH_PLAN *plan, size_t first, size_t last)
{
    SE_ENSH_TEMP files[2] = {0};
    SE_CAPTURE capture = {0};
    INT status = 0;

    /* Keep assignments, cd and other non-pipeline commands in this session. */
    if (first == last && plan->stages[first].kind == SE_NATIVE) {
        return se_ensh_exec(plan->line + plan->stages[first].offset);
    }

    /* Protect the complete lifetime of parent-owned resources. A delayed
     * shell restart must never need to run a cleanup handler. Ctrl-C while
     * joining a stage or the copy thread still targets that thread. */
    API_ThreadSafe();
    for (size_t index = first; index <= last; index++) {
        SE_ENSH_TEMP *input = &files[index % 2];
        SE_ENSH_TEMP *output = &files[(index + 1) % 2];
        const SE_ENSH_STAGE *entry = &plan->stages[index];
        SE_STAGE_IO stage = {
            .command = plan->line + entry->offset, .kind = entry->kind,
            .input = input->stream, .output = index < last ? output : NULL,
            .capture = &capture, .source = {-1, NULL}
        };
        int error;

        status = se_run_worker("ensh", se_ensh_stage, &stage);
        int source_error = se_source_close(&stage.source);
        se_ensh_close(input);
        error = se_capture_finish(&capture);
        if (status == 130 || error == EINTR) {
            status = 130;
            break;
        }
        if (source_error) {
            fprintf(stderr, "ensh: cannot close input: %s\n", strerror(source_error));
        }
        if (status < 0 || source_error) {
            status = 1;
            break;
        }
        if (error || (output->stream && fseek(output->stream, 0, SEEK_SET) != 0)) {
            fprintf(stderr, "ensh: pipeline transfer failed: %s\n", strerror(error ? error : errno));
            status = 1;
            break;
        }
    }
    se_ensh_close(&files[0]);
    se_ensh_close(&files[1]);
    API_ThreadUnsafe();
    return status;
}

static INT se_ensh_run(const SE_ENSH_PLAN *plan)
{
    SE_ENSH_OPERATOR previous = SE_ENSH_SEQUENCE;
    size_t first = 0;
    INT status = 0;

    /* A skipped pipeline leaves status untouched. Its trailing operator
     * still controls the next pipeline (left-associative && and ||). */
    while (first < plan->count) {
        size_t last = first;

        while (plan->stages[last].next == SE_ENSH_PIPE) {
            last++;
        }
        if (previous == SE_ENSH_SEQUENCE ||
            (previous == SE_ENSH_AND && status == 0) ||
            (previous == SE_ENSH_OR && status != 0)) {
            status = se_ensh_pipeline(plan, first, last);
            if (status == 130) {
                return status;
            }
        }
        previous = plan->stages[last].next;
        first = last + 1;
    }
    return status;
}

INT se_ensh(INT argc, PCHAR argv[])
{
    SE_ENSH_PLAN plan;

    if (argc == 2 && strcmp(argv[1], "--help") == 0) {
        puts("Usage: ensh 'command [ | command ] [ ; command | && command | || command ] ...'");
        puts("  ensh 'LIC_SERVER_IP=10.13.104.221; LIC_SERVER_PORT=18000'");
        puts("  ensh 'find /apps/ -type f | grep -q .ko && echo found || echo missing'");
        puts("Use ';' between assignments. Quote values with spaces, e.g. ensh 'A=\"a b\"'.");
        puts("Pipelines run first, then && and || left to right. ';' continues unless interrupted (130).");
        puts("Pipeline commands: cat FILE, dmesg, echo, find, grep, ls, ps, pwd.");
        puts("Finite output only (/tmp). cat FILE rejects FIFOs. ls [PATH] prints one name per line.");
        puts("Avoid < and > (handled by TinyShell). No background markers or nested ensh.");
        return 0;
    }
    if (argc != 2) {
        fprintf(stderr, "ensh: pass one quoted command expression (see ensh --help)\n");
        return 2;
    }

    return se_ensh_parse(&plan, argv[1]) ? se_ensh_run(&plan) : 2;
}
