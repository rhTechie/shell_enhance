#include <shell_enhance.h>

#define SE_WORKER_MAGIC 0x5345574BUL  /* SEWK */

/* TinyShell restarts its own thread on Ctrl-C unless it is joining another
 * thread. A delayed restart can skip a cleanup callback while unwinding the
 * shell. Join one worker directly so Ctrl-C deletes that worker instead.
 * Only the parent owns the job, argv and any pipeline descriptors. */
typedef struct {
    const char *name;
    INT (*run)(PVOID);
    PVOID data;
    CHAR cwd[SE_PATH_MAX];
    INT result;
} SE_JOB;

static PVOID se_worker_entry(PVOID data)
{
    SE_JOB *job = data;

    /* Slot 1 belongs to this module. Only tag a fresh worker, never the
     * shell, whose enhanced-mode marker occupies the same slot. */
    if (API_ThreadSetNotePad(API_ThreadIdSelf(), SE_NOTE_MODE, SE_WORKER_MAGIC) != ERROR_NONE) {
        fprintf(stderr, "%s: cannot mark command thread\n", job->name);
        job->result = -1;
        return NULL;
    }
    API_ThreadSafe();
    BOOL ready = API_IoPrivateEnv() == 0 && chdir(job->cwd) == 0;
    INT error = errno;
    API_ThreadUnsafe();
    if (!ready) {
        fprintf(stderr, "%s: cannot enter %s: %s\n", job->name, job->cwd, strerror(error));
        job->result = -1;
    } else {
        job->result = job->run(job->data);
    }
    return NULL;
}

INT se_run_worker(const char *name, INT (*run)(PVOID), PVOID data)
{
    LW_CLASS_THREADATTR attr;
    LW_OBJECT_HANDLE worker;
    LW_OBJECT_HANDLE shell = API_ThreadIdSelf();
    SE_JOB job = {name, run, data, "", 130};

    /* A pipeline stage may itself invoke find or grep. A second join
     * would leave the innermost command out of reach of TinyShell. */
    if (API_ThreadCurNotePad(SE_NOTE_MODE) == SE_WORKER_MAGIC) {
        return run(data);
    }

    API_ThreadSafe();
    if (!getcwd(job.cwd, sizeof(job.cwd))) {
        INT error = errno;
        API_ThreadUnsafe();
        fprintf(stderr, "%s: cannot get working directory: %s\n", name, strerror(error));
        return -1;
    }
    if (API_ThreadAttrBuild(&attr, LW_CFG_SHELL_THREAD_STK_SIZE, LW_PRIO_T_SHELL,
                            LW_CFG_SHELL_THREAD_OPTION | LW_OPTION_OBJECT_GLOBAL, &job) != ERROR_NONE) {
        API_ThreadUnsafe();
        fprintf(stderr, "%s: cannot configure command thread\n", name);
        return -1;
    }
    worker = API_ThreadInit("t_se_cmd", se_worker_entry, &attr, LW_NULL);
    if (worker != LW_OBJECT_HANDLE_INVALID) {
        for (INT fd = STD_IN; fd <= STD_ERR; fd++) {
            API_IoTaskStdSet(worker, fd, API_IoTaskStdGet(shell, fd));
        }
        if (API_ThreadStartEx(worker, LW_TRUE, LW_NULL) == ERROR_NONE) {
            API_ThreadUnsafe();
            return job.result;
        }
        API_ThreadDelete(&worker, LW_NULL);
    }
    API_ThreadUnsafe();
    fprintf(stderr, "%s: cannot start command thread\n", name);
    return -1;
}

typedef struct {
    INT (*command)(INT, PCHAR []);
    INT argc;
    PCHAR *argv;
} SE_INVOCATION;

static INT se_invoke(PVOID data)
{
    SE_INVOCATION *call = data;
    return call->command(call->argc, call->argv);
}

INT se_run_command(INT (*command)(INT, PCHAR []), INT argc, PCHAR argv[], INT failure)
{
    SE_INVOCATION call = {command, argc, argv};
    INT status = se_run_worker(argv[0], se_invoke, &call);
    return status < 0 ? failure : status;
}
