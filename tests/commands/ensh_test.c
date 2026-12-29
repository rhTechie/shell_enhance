#include "shell_enhance.h"
#include <assert.h>
#include <fcntl.h>
#include <setjmp.h>
#include <pthread.h>
#include <semaphore.h>

int optreset;
static int task_fd[] = {0, 1, 2};
static int fail_open;
static char trace[1024];
static unsigned cases;
static int safe, inject, writes;
static jmp_buf restart, killed;
static int restart_pending, kill_pending;
static void *(*worker_entry)(void *);
static int in_worker, fail_stage, pending_at, copy_threads;
static void *worker_arg;

static unsigned long worker_note;

unsigned long API_ThreadCurNotePad(int slot)
{
    assert(slot == SE_NOTE_MODE);
    return in_worker ? worker_note : 0;
}

int API_ThreadSetNotePad(int thread, int slot, unsigned long value)
{
    assert(in_worker && thread == API_ThreadIdSelf() && slot == SE_NOTE_MODE);
    worker_note = value;
    return 0;
}

int API_ThreadAttrBuild(LW_CLASS_THREADATTR *attr, size_t size, int prio, int flags, void *arg)
{
    assert(!in_worker && safe == 2 && size && prio && flags);
    attr->arg = arg;
    return 0;
}

int API_ThreadInit(const char *name, void *(*entry)(void *), LW_CLASS_THREADATTR *attr, void *id)
{
    assert(name && entry && attr->arg && !id);
    worker_entry = entry;
    worker_arg = attr->arg;
    return 2;
}

int API_ThreadStartEx(int thread, int join, void **result)
{
    assert(!in_worker && safe == 2 && thread == 2 && join && !result);
    if (fail_stage) {
        return 1;
    }
    /* Stdio and getopt are local to each SylixOS thread. */
    FILE *in = stdin, *out = stdout;
    int index = optind, reset = optreset;
    if (pending_at == 3) {
        restart_pending = 1;
    }
    worker_note = 0;
    in_worker = 1;
    safe = 0;
    if (!setjmp(killed)) {
        worker_entry(worker_arg);
    }
    assert(!safe);
    stdin = in;
    stdout = out;
    task_fd[0] = 0;
    task_fd[1] = 1;
    optind = index;
    optreset = reset;
    in_worker = 0;
    safe = 2;
    return 0;
}

int API_ThreadDelete(int *thread, void *result)
{
    assert(fail_stage && *thread == 2 && !result);
    return 0;
}

int API_IoPrivateEnv(void)
{
    assert(in_worker);
    return 0;
}

int __real_pthread_create(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
int __wrap_pthread_create(pthread_t *id, const pthread_attr_t *attr, void *(*entry)(void *), void *arg)
{
    assert(in_worker && safe);
    int rc = __real_pthread_create(id, attr, entry, arg);
    if (!rc) {
        copy_threads++;
        if (pending_at == 2) {
            kill_pending = 1;
        }
    }
    return rc;
}

/* Simulate Base killing the worker with a NULL exit status while the
 * parent joins it. Block a temporary-file write until join begins. */
static sem_t joining;
static int interrupt_join;
int __real_pthread_join(pthread_t worker, void **result);

int __wrap_pthread_join(pthread_t worker, void **result)
{
    if (interrupt_join) {
        assert(sem_post(&joining) == 0);
    }
    int rc = __real_pthread_join(worker, result);
    if (!rc) {
        copy_threads--;
    }
    return rc;
}

static int count_fds(void)
{
    DIR *dir = opendir("/proc/self/fd");
    int count = 0;
    assert(dir);
    while (readdir(dir)) {
        count++;
    }
    assert(closedir(dir) == 0);
    return count;
}

int API_ThreadSafe(void)
{
    return safe++;
}

int API_ThreadUnsafe(void)
{
    assert(safe > 0);
    if (!--safe && in_worker && kill_pending) {
        kill_pending = 0;
        longjmp(killed, 1);
    }
    if (!safe && !in_worker && restart_pending) {
        /* Base may skip handlers on recursive restart. No parent resource
         * may still depend on one, even while the request remains set. */
        assert(!copy_threads);
        longjmp(restart, 1);
    }
    return safe;
}

/* Simulate an interrupted short write, optionally followed by a full disk. */
ssize_t __real_write(int fd, const void *buf, size_t size);
ssize_t __wrap_write(int fd, const void *buf, size_t size)
{
    struct stat info;
    if ((inject || interrupt_join) && fstat(fd, &info) == 0 && S_ISREG(info.st_mode)) {
        if (interrupt_join) {
            assert(sem_wait(&joining) == 0);
            pthread_exit(NULL);
        }
        if (++writes == 1) {
            errno = EINTR;
            return -1;
        }
        if (writes == 2 && size > 2) {
            size = 2;
        } else if (inject == 2 && writes > 2) {
            errno = ENOSPC;
            return -1;
        }
    }
    return __real_write(fd, buf, size);
}

int API_IoTaskStdGet(int thread, int slot)
{
    assert(thread == 1);
    return task_fd[slot];
}

void API_IoTaskStdSet(int thread, int slot, int fd)
{
    if (in_worker) {
        assert(thread == API_ThreadIdSelf());
        task_fd[slot] = fd;
    } else {
        assert(thread == 2 && slot == fd);
    }
}

/* Interrupt after the real descriptor is allocated, before the caller
 * sees the return value, or during a real directory walk. */
enum { NO_FAULT, AT_OPEN, AT_FDOPENDIR, AT_READDIR, FAIL_DIR };
static int source_fault, source_fd;
static const char *variable;

int API_TShellVarGetRt(const char *name, char *value, int size)
{
    if (strcmp(name, "SOURCE") || !variable) {
        return -1;
    }
    snprintf(value, (size_t)size, "%s", variable);
    return (int)strlen(value);
}

/* Never use a real device to test a driver with open side effects. */
static int source_opens;
int __real_stat(const char *path, struct stat *info);
int __wrap_stat(const char *path, struct stat *info)
{
    assert(in_worker && safe);
    if (!strcmp(path, "fake-device/ok")) {
        memset(info, 0, sizeof(*info));
        info->st_mode = S_IFCHR;
        return 0;
    }
    return __real_stat(path, info);
}

int __real_open(const char *path, int flags, ...);
int __wrap_open(const char *path, int flags, ...)
{
    assert(in_worker && safe && (flags & O_NONBLOCK) && !(flags & O_CREAT));
    assert(strcmp(path, "fake-device/ok"));
    if (!strcmp(path, ".")) {
        assert(flags & O_DIRECTORY);
    }
    source_opens++;
    source_fd = __real_open(path, flags);
    if (source_fault == AT_OPEN) {
        assert(source_fd >= 0);
        kill_pending = 1;
    }
    return source_fd;
}

DIR *__real_fdopendir(int fd);
DIR *__wrap_fdopendir(int fd)
{
    assert(in_worker && safe && fd == source_fd);
    if (source_fault == FAIL_DIR) {
        errno = ENOMEM;
        return NULL;
    }
    DIR *dir = __real_fdopendir(fd);
    if (source_fault == AT_FDOPENDIR) {
        assert(dir);
        kill_pending = 1;
    }
    return dir;
}

struct dirent *__real_readdir(DIR *dir);
struct dirent *__wrap_readdir(DIR *dir)
{
    struct dirent *entry = __real_readdir(dir);
    if (in_worker && source_fault == AT_READDIR) {
        assert(safe && dirfd(dir) == source_fd && entry);
        kill_pending = 1;
    }
    return entry;
}

/* Fail creation of the second intermediate file after the first producer. */
int __real_mkstemp(char *path);
int __wrap_mkstemp(char *path)
{
    if (fail_open && --fail_open == 0) {
        errno = ENOSPC;
        return -1;
    }
    assert(in_worker && safe);
    if (pending_at == 1) {
        kill_pending = 1;
    }
    return __real_mkstemp(path);
}

int API_TShellExec(const char *command)
{
    assert(optind == 1 && optreset == 1);
    optind = 7;
    optreset = 0;
    assert(fileno(stdin) == task_fd[STD_IN] && fileno(stdout) == task_fd[STD_OUT]);
    assert(strlen(trace) + strlen(command) + 2 <= sizeof(trace));
    if (trace[0]) {
        strcat(trace, "/");
    }
    strcat(trace, command);

    assert(!safe);
    if (!strcmp(command, "find stop")) {
        return 130;
    }
    assert(strncmp(command, "cat ", 4) && strncmp(command, "ls ", 3));
    if (!strcmp(command, "echo interrupt")) {
        assert(fputs("partial\n", stdout) >= 0);
        assert(in_worker);
        longjmp(killed, 1);
    } else if (!strcmp(command, "echo source")) {
        assert(task_fd[STD_OUT] != 1);
        assert(write(task_fd[STD_OUT], "ok\n", 3) == 3);
    } else if (!strncmp(command, "grep ", 5)) {
        char line[16];
        assert(task_fd[STD_IN] != 0);
        assert(fgets(line, sizeof(line), stdin) && !strcmp(line, "ok\n"));
        if (task_fd[STD_OUT] != 1) {
            assert(fputs(line, stdout) >= 0);
        }
        return strcmp(command, "grep ok") != 0;
    } else if (!strcmp(command, "fail")) {
        return 3;
    } else if (!strcmp(command, "missing")) {
        return -ERROR_TSHELL_CMDNOTFUND;
    } else if (!strcmp(command, "error")) {
        return -99;
    }
    return 0;
}

static void check(const char *expr, int status, const char *calls, const char *reason)
{
    char *args[] = {"ensh", (char *)expr, NULL};
    FILE *in = stdin, *out = stdout, *err = stderr;
    char *diagnostic = NULL;
    size_t size;

    stderr = open_memstream(&diagnostic, &size);
    assert(stderr);
    trace[0] = '\0';
    optind = 4;
    optreset = 0;
    int rc = se_ensh(expr ? 2 : 1, args);
    assert(fclose(stderr) == 0);
    stderr = err;
    if (rc != status || strcmp(trace, calls) ||
        (reason ? !strstr(diagnostic, reason) : size != 0)) {
        fprintf(stderr, "ensh '%s': rc=%d, calls=%s, stderr=%s\n",
                expr ? expr : "", rc, trace, diagnostic);
        abort();
    }
    assert(!copy_threads && !in_worker && !safe && optind == 4 && optreset == 0);
    assert(stdin == in && stdout == out && task_fd[0] == 0 && task_fd[1] == 1);
    free(diagnostic);
    cases++;
}

static void boundaries(void)
{
    char line[LW_CFG_SHELL_MAX_COMMANDLEN + 1];
    memset(line, 'a', sizeof(line));
    line[sizeof(line) - 1] = '\0';
    check(line, 2, "", "one TinyShell line");
    line[sizeof(line) - 2] = '\0';
    check(line, 0, line, NULL);
    for (size_t i = 1; i < sizeof(line) - 2; i += 2) {
        line[i] = ';';
    }
    char calls[sizeof(line)];
    strcpy(calls, line);
    for (size_t i = 1; calls[i]; i += 2) {
        calls[i] = '/';
    }
    check(line, 0, calls, NULL);

    memset(line, 'a', LW_CFG_SHELL_MAX_VARNAMELEN);
    strcpy(line + LW_CFG_SHELL_MAX_VARNAMELEN, "=v");
    check(line, 2, "", "assignment name");
    strcpy(line + LW_CFG_SHELL_MAX_VARNAMELEN - 1, "=v");
    check(line, 0, line, NULL);
    strcpy(line, "x");
    for (int i = 1; i < LW_CFG_SHELL_MAX_PARAMNUM; i++) {
        strcat(line, " x");
    }
    check(line, 0, line, NULL);
    strcat(line, " x");
    check(line, 2, "", "too many arguments");
}

static void source_tests(void)
{
    char dir[] = "/tmp/se_source_XXXXXX";
    char *cwd = getcwd(NULL, 0);
    assert(cwd && mkdtemp(dir) && chdir(dir) == 0);
    int before = count_fds();
    FILE *file = fopen("ok", "wx");
    assert(file && fputs("ok", file) >= 0 && !fclose(file));
    check("ls | grep ok", 0, "grep ok", NULL);
    source_opens = 0;
    check("ls ./ok | grep ok", 0, "grep ok", NULL);
    check("ls fake-device/ok | grep ok", 0, "grep ok", NULL);
    assert(source_opens == 0);
    check("cat ok | grep ok", 0, "grep ok", NULL);
    check("cat . | grep ok && done", 1, "", "cat .");
    check("ls missing | grep ok || recover", 0, "recover", "ls missing");
    check("x; ls one two | grep ok", 2, "", "one path");
    assert(rename("ok", "two words") == 0);
    check("cat \"two words\" | grep ok", 0, "grep ok", NULL);
    variable = "two words";
    check("cat ${SOURCE} | grep ok", 0, "grep ok", NULL);
    check("cat $SOURCE | grep ok", 0, "grep ok", NULL);
    variable = NULL;
    check("cat $SOURCE | grep ok", 1, "", "invalid path");
    check("A=1; cat ${BAD-NAME} | grep ok", 2, "", "invalid path");
    check("A=1 || ls ${SOURCE", 2, "", "invalid path");
    check("A=1 && ls ${}", 2, "", "invalid path");
    check("A=1; cat ''", 2, "", "invalid path");
    check("x || cat $UNDEFINED | grep ok", 0, "x", NULL);
    assert(mkfifo("fifo", 0600) == 0);
    source_opens = 0;
    alarm(5);
    check("cat fifo | grep ok && done", 1, "", "FIFO");
    assert(source_opens == 0);
    for (source_fault = AT_OPEN; source_fault <= AT_READDIR; source_fault++) {
        const char *expr = source_fault == AT_OPEN ? "cat \"two words\"|grep ok || recover; done"
                                                   : "ls .|grep ok || recover; done";
        source_fd = -1;
        check(expr, 130, "", NULL);
        assert(!kill_pending && source_fd >= 0);
        assert(fcntl(source_fd, F_GETFD) < 0 && errno == EBADF);
        assert(count_fds() == before);
    }
    alarm(0);
    source_fault = FAIL_DIR;
    check("ls .|grep ok", 1, "", "ls .");
    source_fault = NO_FAULT;
    assert(unlink("fifo") == 0 && unlink("two words") == 0);
    file = fopen("big", "wx");
    assert(file);
    for (int i = 0; i < 65536; i++) {
        assert(fputs("x\n", file) >= 0);
    }
    assert(!fclose(file));
    inject = 2;
    writes = 0;
    check("cat big|grep -c x && done", 1, "", "pipeline transfer failed");
    assert(writes == 3);
    writes = 0;
    check("cat big|grep -c x && done || recover", 0, "recover", "pipeline transfer failed");
    inject = 0;
    assert(count_fds() == before);
    assert(unlink("big") == 0 && chdir(cwd) == 0 && rmdir(dir) == 0);
    free(cwd);
}

int main(void)
{
    static const char *invalid[] = {
        "", " ", ";", "x;;y", "a; |b", "x&&", "x||", "x | ", "x&y", "echo hi^",
        "echo x\\&", "echo \\", "x; echo '", "x; echo \"", "x\nz", "x; ensh echo",
        "x; A=1 B=2", "x; A=1\tB=2", "x; A=1\\ B=2", "x; A=\"1 2\" cmd",
        "x; =42", "x; bad-key=42", "x; echo hi|cat", "x; cat a b|grep ok",
        "x; echo hi | bad; x", "x || bad|grep ok", "x; A=1|grep ok"
    };
    check(NULL, 2, "", "one quoted");
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        check(invalid[i], 2, "", "ensh:");
    }
    check("LIC_SERVER_IP=10.13.104.221; LIC_SERVER_PORT=18000", 0,
          "LIC_SERVER_IP=10.13.104.221/LIC_SERVER_PORT=18000", NULL);
    check(" A=\"x ; | &&  y\" ; B='a b'; C=; echo  A=1\tB=2; ", 0,
          "A=\"x ; | &&  y\"/B='a b'/C=/echo A=1 B=2", NULL);
    check("echo a\\;b;echo \"x\\\";z\"", 0, "echo a\\;b/echo \"x\\\";z\"", NULL);
    check("fail && x || y && z", 0, "fail/y/z", NULL);
    check("ok || x && fail", 3, "ok/fail", NULL);
    check("missing", 127, "missing", "command not found");
    check("error || ok", 0, "error/ok", "command failed");
    check("fail && echo source|grep ok || done", 0, "fail/done", NULL);
    check("echo source|grep ok|grep ok|grep no && x || y;echo source|grep ok", 0,
          "echo source/grep ok/grep ok/grep no/y/echo source/grep ok", NULL);
    fail_open = 2;
    check("echo source|grep ok|grep ok || y", 0, "echo source/y", "temporary file");
    check("find stop|grep ok || recover; done", 130, "find stop", NULL);

    inject = 1;
    check("echo source|grep ok", 0, "echo source/grep ok", NULL);
    assert(writes == 3);
    source_tests();
    int before = count_fds();
    assert(sem_init(&joining, 0, 0) == 0);
    interrupt_join = 1;
    check("echo source|grep ok || recover; done", 130, "echo source", NULL);
    interrupt_join = 0;
    assert(sem_destroy(&joining) == 0);
    assert(count_fds() == before);
    check("echo interrupt|grep ok || recover; done", 130, "echo interrupt", NULL);
    for (pending_at = 1; pending_at <= 2; pending_at++) {
        check("echo source|grep ok || recover; done", 130, "", NULL);
        assert(!kill_pending && !copy_threads && count_fds() == before);
    }
    pending_at = 3;
    trace[0] = 0;
    if (!setjmp(restart)) {
        char *args[] = {"ensh", "echo source|grep ok; done", NULL};
        se_ensh(2, args);
        abort();
    }
    assert(restart_pending && !safe && !strcmp(trace, "echo source/grep ok"));
    assert(!copy_threads && count_fds() == before);
    restart_pending = 0;
    cases++;
    pending_at = 0;
    fail_stage = 1;
    check("echo source|grep ok || recover", 0, "recover", "cannot start command thread");
    fail_stage = 0;
    assert(count_fds() == before);
    check("echo source|grep ok", 0, "echo source/grep ok", NULL);
    check("x;y", 0, "x/y", NULL);
    boundaries();
    printf("ensh: %u cases passed\n", cases);
    return 0;
}
