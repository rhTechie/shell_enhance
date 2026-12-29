#define _GNU_SOURCE
#include "shell_enhance.h"

#include <assert.h>
#include <fcntl.h>
#include <setjmp.h>
#include <stdarg.h>

static unsigned cases;
static int reject_push;
static void (*cleanup)(void *);
static void *cleanup_arg;
static jmp_buf interrupted;
static int safe;
static int kill_pending, worker_active, worker_killed;
static int worker_fds[3];
static int restart_pending;
static jmp_buf restart;
static void *(*worker_entry)(void *);
static void *worker_arg;
static enum { NORMAL, STOP_AT_START, STOP_AT_OPEN, STOP_AT_CLOSE, FAIL_FDOPEN, FAIL_SETFL } action;
static FILE *owned_file;
static int opened_fd;

int __real_open(const char *name, int flags, ...);
int __real_fcntl(int fd, int cmd, ...);
FILE *__real_fdopen(int fd, const char *mode);
int __real_fclose(FILE *file);

int __wrap_open(const char *name, int flags, ...)
{
    assert(safe && (flags & O_NONBLOCK) && !(flags & O_CREAT));
    opened_fd = __real_open(name, flags);
    if (action == STOP_AT_OPEN) {
        assert(opened_fd >= 0);
        kill_pending = 1;
    }
    return opened_fd;
}

FILE *__wrap_fdopen(int fd, const char *mode)
{
    assert(safe && !owned_file && fd == opened_fd);
    if (action == FAIL_FDOPEN) {
        errno = EMFILE;
        return NULL;
    }
    owned_file = __real_fdopen(fd, mode);
    return owned_file;
}

int __wrap_fcntl(int fd, int cmd, ...)
{
    va_list args;
    int flags;

    if (cmd == F_GETFD || cmd == F_GETFL) {
        return __real_fcntl(fd, cmd);
    }
    assert(cmd == F_SETFL && fd == opened_fd);
    va_start(args, cmd);
    flags = va_arg(args, int);
    va_end(args);
    assert(!(flags & O_NONBLOCK));
    if (action == FAIL_SETFL) {
        action = NORMAL;
        errno = ENOTTY;
        return -1;
    }
    return __real_fcntl(fd, cmd, flags);
}

int __wrap_fclose(FILE *file)
{
    if (file == owned_file) {
        assert(safe);
        if (action == STOP_AT_CLOSE) {
            kill_pending = 1;
        }
        owned_file = NULL;
    }
    return __real_fclose(file);
}

int API_ThreadSafe(void)
{
    assert(!safe);
    safe = 1;
    return ERROR_NONE;
}

int API_ThreadUnsafe(void)
{
    assert(safe);
    safe = 0;
    if (kill_pending) {
        /* While the parent is joining, Ctrl-C deletes the worker. */
        assert(worker_active && !restart_pending && cleanup);
        assert((owned_file != NULL) == (action == STOP_AT_OPEN));
        kill_pending = 0;
        longjmp(interrupted, 1);
    }
    if (!worker_active && restart_pending) {
        /* A deferred restart may skip all shell cleanup callbacks. */
        assert(action == STOP_AT_START && !cleanup && !owned_file);
        longjmp(restart, 1);
    }
    return ERROR_NONE;
}

int API_ThreadCleanupPush(void (*func)(void *), void *data)
{
    assert(!cleanup && safe);
    if (reject_push) {
        return 1;
    }
    cleanup = func;
    cleanup_arg = data;
    return ERROR_NONE;
}

void API_ThreadCleanupPop(int run)
{
    assert(cleanup && run);
    cleanup(cleanup_arg);
    cleanup = NULL;
    cleanup_arg = NULL;
}

static unsigned long worker_note;

unsigned long API_ThreadCurNotePad(int slot)
{
    assert(slot == SE_NOTE_MODE);
    return worker_active ? worker_note : 0;
}

int API_ThreadSetNotePad(int thread, int slot, unsigned long value)
{
    assert(worker_active && thread == API_ThreadIdSelf() && slot == SE_NOTE_MODE);
    worker_note = value;
    return 0;
}

int API_ThreadAttrBuild(LW_CLASS_THREADATTR *attr, size_t size, int prio, int flags, void *arg)
{
    assert(safe && !worker_active && size == LW_CFG_SHELL_THREAD_STK_SIZE);
    assert(prio == LW_PRIO_T_SHELL && flags == (LW_CFG_SHELL_THREAD_OPTION | LW_OPTION_OBJECT_GLOBAL));
    attr->arg = arg;
    return ERROR_NONE;
}

int API_ThreadInit(const char *name, void *(*entry)(void *), LW_CLASS_THREADATTR *attr, void *id)
{
    assert(safe && name && entry && attr->arg && !id);
    worker_entry = entry;
    worker_arg = attr->arg;
    memset(worker_fds, 0, sizeof(worker_fds));
    return 2;
}

int API_IoTaskStdGet(int thread, int slot)
{
    assert(thread == API_ThreadIdSelf() && slot >= STD_IN && slot <= STD_ERR);
    return 30 + slot;
}

void API_IoTaskStdSet(int thread, int slot, int fd)
{
    assert(thread == 2 && slot >= STD_IN && slot <= STD_ERR);
    worker_fds[slot] = fd;
}

int API_IoPrivateEnv(void)
{
    assert(safe && worker_active);
    return 0;
}

int API_ThreadDelete(int *thread, void *result)
{
    (void)thread;
    (void)result;
    abort(); /* The simulated join always succeeds, even on worker death. */
}

/* Model the synchronous join with separate parent and worker state. Only
 * a Ctrl-C before the join lands on the parent as a deferred restart. */
int API_ThreadStartEx(int worker, int join, void **result)
{
    assert(safe && !worker_active && worker == 2 && join && !result);
    for (int i = STD_IN; i <= STD_ERR; i++) {
        assert(worker_fds[i] == 30 + i);
    }
    assert(!restart_pending && !kill_pending);
    if (action == STOP_AT_START) {
        restart_pending = LW_TRUE;
    }
    worker_note = 0;
    worker_active = 1;
    worker_killed = safe = 0;
    if (setjmp(interrupted) == 0) {
        worker_entry(worker_arg);
    } else {
        assert(!safe && worker_active);
        API_ThreadCleanupPop(LW_TRUE);
        worker_killed = 1;
    }
    assert(!safe && !cleanup && !owned_file && !kill_pending);
    assert(restart_pending == (action == STOP_AT_START));
    worker_active = 0;
    safe = 1;
    return ERROR_NONE;
}

/* Use separate streams to model TinyShell/enmode replacing the FILE slots. */
static void check(int line, char *argv[], const char *data, size_t size,
                  int status, const char *expected, size_t expected_size,
                  const char *diagnostic, FILE *sink)
{
    FILE *input = stdin;
    FILE *output = stdout;
    FILE *error = stderr;
    char *out = NULL, *err = NULL;
    size_t out_size = 0, err_size = 0;
    int argc = 0;
    int result;

    while (argv[argc]) {
        argc++;
    }
    stdin = fmemopen((void *)data, size, "r");
    stdout = sink ? sink : open_memstream(&out, &out_size);
    stderr = open_memstream(&err, &err_size);
    assert(stdin && stdout && stderr);

    result = se_grep(argc, argv);
    assert(!cleanup && !safe && !owned_file);
    assert(!feof(stdin) && !ferror(stdin));
    fclose(stdin);
    fclose(stdout);
    fclose(stderr);
    stdin = input;
    stdout = output;
    stderr = error;

    if (result != status ||
        (!sink && (out_size != expected_size || memcmp(out, expected, out_size) != 0)) ||
        (diagnostic ? strstr(err, diagnostic) == NULL : err_size != 0)) {
        fprintf(stderr, "grep_test.c line %d: status %d, output %zu bytes, stderr %s\n",
                line, result, out_size, err);
        abort();
    }
    free(out);
    free(err);
    cases++;
}

#define CHECK(data, status, out, err, ...) \
    check(__LINE__, (char *[]){"grep", __VA_ARGS__, NULL}, data, sizeof(data) - 1, \
          status, out, sizeof(out) - 1, err, NULL)

static void long_lines(void)
{
    static char text[1024 * 1024];
    char *printed = malloc(sizeof(text) + 1);
    assert(printed);
    memset(text, 'a', sizeof(text));
    text[sizeof(text) - 1] = 'B';
    memcpy(printed, text, sizeof(text));
    printed[sizeof(text)] = '\n';
    check(__LINE__, (char *[]){"grep", "-Fi", "AAAAAAb", NULL}, text, sizeof(text),
          0, printed, sizeof(text) + 1, NULL, NULL);
    check(__LINE__, (char *[]){"grep", "-ceaaaaaB", NULL}, text, sizeof(text),
          0, "1\n", 2, NULL, NULL);
    check(__LINE__, (char *[]){"grep", "-q", "aaaaaC", NULL}, text, sizeof(text),
          1, "", 0, NULL, NULL);
    free(printed);
}

static void file_operands(void)
{
    char name[] = "/tmp/se_grep_XXXXXX";
    char expected[128];
    int fd = mkstemp(name);
    assert(fd >= 0);
    assert(write(fd, "abc\nxyz", 7) == 7);
    assert(close(fd) == 0);
    snprintf(expected, sizeof(expected), "%s:1\n(standard input):0\n", name);
    check(__LINE__, (char *[]){"grep", "-c", "xyz", name, "-", NULL},
          "abc", 3, 0, expected, strlen(expected), NULL, NULL);
    assert(unlink(name) == 0);

    /* I/O errors dominate ordinary matches but -q stops at the first hit. */
    CHECK("hit", 2, "(standard input):hit\n", name, "hit", name, "-");
    CHECK("hit", 2, "(standard input):hit\n", name, "hit", "-", name);
    CHECK("hit", 0, "", name, "-q", "hit", name, "-");
    CHECK("hit", 0, "", NULL, "-q", "hit", "-", name);
    CHECK("", 2, "", "grep: .:", "hit", ".");
}

static void failed_output(void)
{
    /* Even a buffered write that failed only at flush must set status 2. */
    FILE *full = fopen("/dev/full", "w");
    assert(full);
    assert(setvbuf(full, NULL, _IOFBF, 4096) == 0);
    check(__LINE__, (char *[]){"grep", "hit", NULL}, "hit", 3, 2, "", 0, "output", full);
}

/* The writer stays open without sending a newline. Reading past the match
 * would return EAGAIN instead of blocking the test indefinitely. */
static void quiet_stream(const char *text, char *pattern)
{
    FILE *input = stdin;
    int fds[2];
    size_t length = strlen(text);

    assert(pipe(fds) == 0);
    assert(__real_fcntl(fds[0], F_SETFL, O_NONBLOCK) == 0);
    assert(write(fds[1], text, length) == (ssize_t)length);
    stdin = __real_fdopen(fds[0], "r");
    assert(stdin);
    assert(se_grep_shell(3, (char *[]){"grep", "-qi", pattern}) == 0);
    assert(!safe && !cleanup && !worker_killed);
    assert(fclose(stdin) == 0 && close(fds[1]) == 0);
    stdin = input;
    cases++;
}

/* Jump out of a blocked worker, then release its resources at the join. */
static ssize_t interrupt_read(void *cookie, char *bytes, size_t size)
{
    int *calls = cookie;

    assert(!safe && worker_active);
    if ((*calls)++ == 0) {
        assert(size >= 512);
        memset(bytes, 'a', 511);
        bytes[511] = '\n';
        return 512;
    }
    longjmp(interrupted, 1);
}

static void interrupted_stdin(void)
{
    FILE *input = stdin;
    int calls = 0;
    cookie_io_functions_t io = {.read = interrupt_read};

    stdin = fopencookie(&calls, "r", io);
    assert(stdin);
    assert(se_grep_shell(5, (char *[]){"grep", "-e", "xyz", "-e", "abc"}) == 130);
    assert(worker_killed && !safe);
    assert(fclose(stdin) == 0); /* grep borrowed this stream. */
    stdin = input;
    cases++;
}

static ssize_t interrupt_write(void *cookie, const char *bytes, size_t size)
{
    int *fd = cookie;

    assert(!safe && worker_active && bytes && size && fcntl(*fd, F_GETFD) >= 0);
    longjmp(interrupted, 1);
}

static void interrupted_file(void)
{
    FILE *output = stdout;
    cookie_io_functions_t io = {.write = interrupt_write};
    char name[] = "/tmp/se_grep_restart_XXXXXX";
    int fd = mkstemp(name);

    assert(fd >= 0);
    assert(write(fd, "hit\n", 4) == 4);
    assert(close(fd) == 0); /* open in grep reuses the first free descriptor. */
    stdout = fopencookie(&fd, "w", io);
    assert(stdout && setvbuf(stdout, NULL, _IONBF, 0) == 0);
    assert(se_grep_shell(3, (char *[]){"grep", "hit", name}) == 130);
    assert(worker_killed && !safe);
    assert(fcntl(fd, F_GETFD) == -1 && errno == EBADF);
    assert(fclose(stdout) == 0);
    stdout = output;
    assert(unlink(name) == 0);
    cases++;
}

static void interrupted_ownership(char *name)
{
    opened_fd = -1;
    if (action == STOP_AT_START) {
        if (!setjmp(restart)) {
            se_grep_shell(3, (char *[]){"grep", "hit", name});
            abort();
        }
        assert(!worker_killed && restart_pending);
        restart_pending = 0;
    } else {
        assert(se_grep_shell(3, (char *[]){"grep", "hit", name}) == 130);
        assert(worker_killed);
    }
    assert(!safe && !worker_active && !kill_pending && !owned_file && !cleanup);
    assert(opened_fd >= 0 && fcntl(opened_fd, F_GETFD) == -1 && errno == EBADF);
    cases++;
}

static int pipeline_grep(void *name)
{
    assert(worker_active);
    return se_grep_shell(3, (char *[]){"grep", "hit", name});
}

static void descriptor_tests(void)
{
    char name[] = "/tmp/se_grep_fd_XXXXXX";
    int fd = mkstemp(name);
    assert(fd >= 0 && close(fd) == 0);
    action = STOP_AT_START;
    interrupted_ownership(name);
    action = STOP_AT_OPEN;
    interrupted_ownership(name);
    action = STOP_AT_CLOSE;
    interrupted_ownership(name);
    action = NORMAL;
    assert(se_grep_shell(3, (char *[]){"grep", "hit", name}) == 1);
    assert(!worker_killed && !safe && !cleanup && !owned_file);
    cases++;
    /* An enmode stage reuses the joined worker and remains interruptible. */
    action = STOP_AT_OPEN;
    assert(se_run_worker("enmode", pipeline_grep, name) == 130);
    assert(worker_killed && !safe && !cleanup && !owned_file);
    assert(fcntl(opened_fd, F_GETFD) == -1 && errno == EBADF);
    cases++;
    action = FAIL_FDOPEN;
    CHECK("", 2, "", name, "hit", name);
    assert(opened_fd >= 0 && fcntl(opened_fd, F_GETFD) == -1 && errno == EBADF);
    action = NORMAL;
    assert(unlink(name) == 0);

    /* A character driver may not implement F_SETFL but still return EOF. */
    action = FAIL_SETFL;
    CHECK("", 1, "0\n", NULL, "-c", "hit", "/dev/null");
    assert(action == NORMAL);
    assert(opened_fd >= 0 && fcntl(opened_fd, F_GETFD) == -1 && errno == EBADF);
    CHECK("hit", 0, "/dev/null:0\n(standard input):1\n", NULL, "-c", "hit", "/dev/null", "-");

    assert(mkfifo(name, 0600) == 0);
    opened_fd = -1;
    alarm(3);
    CHECK("", 2, "", "use standard input for FIFOs", "hit", name);
    alarm(0);
    assert(opened_fd == -1); /* No transient FIFO reader. */
    assert(unlink(name) == 0);
}

int main(void)
{
    CHECK("", 1, "0\n", NULL, "-c", "");
    CHECK("\nabc\n\n", 0, "1:\n2:abc\n3:\n", NULL, "-n", "");
    CHECK("abc\n", 1, "", NULL, "-v", "-ex", "-e", "");
    CHECK("\nabc\nxyz", 0, "\nxyz\n", NULL, "-v", "abc");
    CHECK("a\nb\nc", 0, "2:b\n", NULL, "-vneA", "-e", "c", "-i");
    CHECK("a\nb\nc", 1, "0\n", NULL, "-c", "ab", "-"); /* No cross-line match. */
    CHECK("AaaAB\nAaAB\n", 0, "1:AaaAB\n", NULL, "-in", "aAaab");
    CHECK("abababac\nzz", 0, "1\n", NULL, "-c", "ababac");
    CHECK("a.b\naxb\n", 0, "a.b\n", NULL, "-F", "a.b");
    CHECK("abc\n-i\n", 0, "-i\n", NULL, "--", "-i");
    CHECK("a\0b\377Z", 0, "a\0b\377Z\n", NULL, "-i", "\377z");
    CHECK("a\nb\nc\n", 0, "", NULL, "-qcv", "-ea", "-eb");
    CHECK("a\nb\n", 1, "", NULL, "-qv", "-ea", "-eb");
    CHECK("", 1, "", NULL, "-q", "");
    CHECK("\n", 0, "", NULL, "-q", "");
    CHECK("a\n", 1, "", NULL, "-qv", "");
    CHECK("prefix-hit", 1, "", NULL, "-qv", "hit");
    CHECK("prefix", 0, "", NULL, "-qv", "hit");
    quiet_stream("prefix-HIT", "hit");
    quiet_stream("x", "");
    CHECK("xyz", 0, "(standard input):1\n(standard input):0\n", NULL, "-c", "xyz", "-", "-");
    CHECK("", 2, "", "requires a pattern", "-e");
    CHECK("", 2, "", "pattern is required", "--");
    CHECK("", 2, "", "unsupported option", "-z");
    long_lines();
    file_operands();
    failed_output();
    reject_push = 1;
    CHECK("hit", 2, "", "cannot register command cleanup", "hit");
    reject_push = 0;
    interrupted_stdin();
    interrupted_file();
    descriptor_tests();
    CHECK("hit", 0, "hit\n", NULL, "hit");
    printf("grep: %u cases passed\n", cases);
    return 0;
}
