#include "../../src/features/enmode/enmode.h"
#include <assert.h>
#include <fcntl.h>
#include <setjmp.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdarg.h>
#include <termios.h>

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
static int expect_sleep_worker;
static void *worker_arg;

static unsigned long worker_note, mode_note;
static int background;

int API_ThreadGetName(int thread, char *name)
{
    assert(thread == API_ThreadIdSelf());
    strcpy(name, background ? "t_tshellbg" : "t_tshell");
    return 0;
}

/* Model a SylixOS tty. The editor must keep unrelated flags intact and
 * restore the original line discipline before calling the shell. */
#define TTY_OPTIONS (OPT_LINE | OPT_ECHO | OPT_ABORT | OPT_MON_TRAP | 2)
static int options = TTY_OPTIONS;
static char control[NCCS] = {3};
static int tty;
static int hangups;

int API_ThreadExit(void *result)
{
    assert(!result && tty && options == TTY_OPTIONS && !se_mode_on());
    hangups++;
    return 0;
}

int __wrap_isatty(int fd)
{
    return tty && (fd == STD_IN || fd == STD_OUT);
}

int __wrap_ioctl(int fd, unsigned long request, ...)
{
    va_list ap;
    va_start(ap, request);
    assert(fd == STD_IN && tty);
    if (request == FIOGETOPTIONS) {
        *va_arg(ap, int *) = options;
    } else if (request == FIOGETCC) {
        memcpy(va_arg(ap, char *), control, sizeof(control));
    } else if (request == FIOSETCC) {
        memcpy(control, va_arg(ap, char *), sizeof(control));
    } else {
        assert(request == FIOSETOPTIONS);
        options = va_arg(ap, int);
        assert(options == 2 || options == TTY_OPTIONS);
    }
    va_end(ap);
    return 0;
}

unsigned long API_ThreadCurNotePad(int slot)
{
    assert(slot == SE_NOTE_MODE);
    return in_worker ? worker_note : mode_note;
}

int API_ThreadSetNotePad(int thread, int slot, unsigned long value)
{
    assert(thread == API_ThreadIdSelf() && slot == SE_NOTE_MODE);
    if (in_worker) {
        worker_note = value;
    } else {
        mode_note = value;
    }
    return 0;
}

int API_TShellGetUserName(uid_t uid, char *name, size_t size)
{
    assert(uid == getuid() && size > strlen("tester"));
    strcpy(name, "tester");
    return 0;
}

int API_ThreadAttrBuild(LW_CLASS_THREADATTR *attr, size_t size, int prio, int flags, void *arg)
{
    assert(!in_worker && safe == (expect_sleep_worker ? 1 : 2) && size && prio && flags);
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
    int parent_safe = safe;
    assert(!in_worker && safe == (expect_sleep_worker ? 1 : 2) && thread == 2 && join && !result);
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
    safe = parent_safe;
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
    assert(options == TTY_OPTIONS);
    assert(control[0] == 3);
    if (!strcmp(command, "change-tty")) {
        options = 0;
        control[0] = 0;
    }
    if (tty && !in_worker) {
        assert(se_mode_on());
    }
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
    if (!strncmp(command, "sleep ", 6)) {
        assert(in_worker == expect_sleep_worker);
        if (!strcmp(command, "sleep 6")) {
            longjmp(killed, 1);
        }
    }
    if (!strcmp(command, "find stop")) {
        return 130;
    }
    if (!strcmp(command, "enmode") || !strncmp(command, "enmode ", 7)) {
        char *arg = strchr(command, ' ');
        char *argv[] = {"enmode", arg ? arg + 1 : NULL, NULL};
        return se_enmode(arg ? 2 : 1, argv);
    }
    if (!strcmp(command, "echo interrupt")) {
        assert(fputs("partial\n", stdout) >= 0);
        assert(in_worker);
        longjmp(killed, 1);
    } else if (!strcmp(command, "echo source")) {
        assert(task_fd[STD_OUT] != 1);
        assert(write(task_fd[STD_OUT], "ok\n", 3) == 3);
    } else if (!strcmp(command, "echo 3") && in_worker) {
        assert(fputs("3\n", stdout) >= 0);
    } else if (!strncmp(command, "grep ", 5) && in_worker) {
        char line[16];
        assert(task_fd[STD_IN] != 0);
        assert(fgets(line, sizeof(line), stdin));
        if (!strcmp(command, "grep 3")) {
            assert(!strcmp(line, "3\n"));
            return 0;
        }
        assert(!strcmp(line, "ok\n"));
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

static void check_with_status(const char *expr, int previous, int status,
                              const char *calls, const char *reason)
{
    FILE *in = stdin, *out = stdout, *err = stderr;
    char *diagnostic = NULL;
    size_t size;

    stderr = open_memstream(&diagnostic, &size);
    assert(stderr);
    trace[0] = '\0';
    optind = 4;
    optreset = 0;
    int rc = se_mode_execute(expr, previous);
    assert(fclose(stderr) == 0);
    stderr = err;
    if (rc != status || strcmp(trace, calls) ||
        (reason ? !strstr(diagnostic, reason) : size != 0)) {
        fprintf(stderr, "enmode '%s': rc=%d, calls=%s, stderr=%s\n",
                expr, rc, trace, diagnostic);
        abort();
    }
    assert(!copy_threads && !in_worker && !safe && optind == 4 && optreset == 0);
    assert(stdin == in && stdout == out && task_fd[0] == 0 && task_fd[1] == 1);
    free(diagnostic);
    cases++;
}

static void check(const char *expr, int status, const char *calls, const char *reason)
{
    check_with_status(expr, 0, status, calls, reason);
}

static void session(int argc, const char *input, const char *calls, const char *expected)
{
    int saved_in = dup(STD_IN), saved_out = dup(STD_OUT);
    FILE *keys = tmpfile(), *display = tmpfile();
    assert(saved_in >= 0 && saved_out >= 0 && keys && display);
    assert(fputs(input, keys) >= 0 && fflush(stdout) == 0);
    rewind(keys);
    assert(dup2(fileno(keys), STD_IN) == STD_IN);
    assert(dup2(fileno(display), STD_OUT) == STD_OUT);
    char *args[] = {"enmode", argc == 2 ? "on" : NULL, NULL};
    trace[0] = '\0';
    tty = 1;
    assert(!se_mode_on());
    assert(se_enmode(argc, args) == 0);
    tty = 0;
    assert(!se_mode_on() && !safe && !in_worker && !copy_threads);
    assert(options == TTY_OPTIONS && fflush(stdout) == 0);
    assert(dup2(saved_in, STD_IN) == STD_IN && dup2(saved_out, STD_OUT) == STD_OUT);
    close(saved_in);
    close(saved_out);
    rewind(display);
    char output[8192];
    size_t bytes = fread(output, 1, sizeof(output) - 1, display);
    output[bytes] = '\0';
    if (strcmp(trace, calls) || !strstr(output, "[ENH tester@") ||
        (expected && !strstr(output, expected))) {
        fprintf(stderr, "enmode interactive: calls=%s, expected=%s, output=%s\n",
                trace, calls, output);
        abort();
    }
    fclose(display);
    fclose(keys);
    cases++;
}

static void interactive(const char *input, const char *calls, const char *expected)
{
    session(1, input, calls, expected);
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

    /* A status longer than "$?" must not silently truncate a command. */
    memset(line, 'a', sizeof(line));
    strcpy(line + LW_CFG_SHELL_MAX_COMMANDLEN - 3, "$?");
    check_with_status(line, 130, 2, "", "line too long");

    memset(line, 'a', LW_CFG_SHELL_MAX_VARNAMELEN);
    strcpy(line + LW_CFG_SHELL_MAX_VARNAMELEN, "=v;");
    check(line, 2, "", "assignment name");
    strcpy(line + LW_CFG_SHELL_MAX_VARNAMELEN - 1, "=v");
    char expression[sizeof(line) + 1];
    snprintf(expression, sizeof(expression), "%s;", line);
    check(expression, 0, line, NULL);
    strcpy(line, "x");
    for (int i = 1; i < LW_CFG_SHELL_MAX_PARAMNUM; i++) {
        strcat(line, " x");
    }
    snprintf(expression, sizeof(expression), "%s;", line);
    check(expression, 0, line, NULL);
    strcat(line, " x;");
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
    check("A=1 || ls ${SOURCE | grep ok", 2, "", "invalid path");
    check("A=1 && ls ${} | grep ok", 2, "", "invalid path");
    check("A=1; cat '' | grep ok", 2, "", "invalid path");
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

static void native_tests(void)
{
    /* Simple commands retain their original spelling and TinyShell semantics.
     * Only a pipeline should use the line-oriented cat and ls sources. */
    static const char *commands[] = {
        "", "  ", "  uname  -a   ", "ls /boot", "ls -l /apps", "cat", "cat a b",
        "vi /tmp/test", "ifconfig", "ps", "grep -n word a", "cd -", "rm -rv a b",
        "echo 'x; y | z && a || b'", "echo \"x; y | z && a || b\"", "echo x\\;y",
        "  # comment; skipped | grep ignored", "echo x\\|y", "echo ok \\&& hi",
        "echo value > /tmp/result", "sleep 1 &", "sleep 1 ^", "sleep 1 >/tmp/log", "exit",
        "ll /boot", "uname extra"
    };
    for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); i++) {
        check(commands[i], 0, commands[i], NULL);
    }
    check("ls /boot; cat a b", 0, "ls /boot/cat a b", NULL);
    check("ll /boot; uname -a", 0, "ll /boot/uname -a", NULL);
    check("ok; ll /boot | grep x", 2, "", "unsupported pipeline command");
    check("uname extra | grep -q operand && ok", 2, "", "unsupported pipeline command");
    check("echo source | ll", 2, "", "unsupported pipeline command");
    check("echo source | uname", 2, "", "unsupported pipeline command");
    expect_sleep_worker = 1;
    check("sleep 1; ok", 0, "sleep 1/ok", NULL);
    check("sleep 6 || skipped; skipped", 130, "sleep 6", NULL);
    expect_sleep_worker = 0;
    check("ok; # ignored; skipped", 0, "ok", NULL);
    check("ok && # ignored; skipped", 2, "", "missing command");
}

static void rejected_activation(void)
{
    char *args[] = {"enmode", "on", NULL};
    FILE *saved = stderr;
    char *diagnostic = NULL;
    size_t size;
    stderr = open_memstream(&diagnostic, &size);
    assert(stderr);
    assert(se_enmode(2, args) == 1 && !se_mode_on());
    assert(fclose(stderr) == 0);
    stderr = saved;
    assert(strstr(diagnostic, "interactive terminal") && !mode_note);
    free(diagnostic);
    cases++;
}

static void interactive_tests(void)
{
    rejected_activation();  /* Main shell without a terminal. */
    tty = 1;
    background = 1;
    rejected_activation();  /* A non-shell thread sharing the shell's terminal. */
    background = 0;
    tty = 0;

    session(2, "ech\tsource|gr\tok\nenmode off\nskipped\n", "echo source/grep ok/enmode off", NULL);
    interactive("enmode off; echo ignored\n", "enmode off", NULL);
    interactive("change-tty\nok\n\004", "change-tty/ok", NULL);
    interactive("echo fi\\\nrst; echo se\\\ncond\n\004", "echo first/echo second", NULL);
    interactive("echo skipped\003ech\thi\033[1;5D\n\004", "echo hi", "^C");
    interactive("echo skipped\003echo $?\n\004", "echo 130", NULL);
    interactive("fail && exit; ok\nfail; echo $?\n\004", "fail/ok/fail/echo 3", NULL);
    interactive("echo source|grep no\necho $?\n\004", "echo source/grep no/echo 1", NULL);
    /* TinyShell suppresses expansion in double quotes. A backslash
     * alone does not protect the dollar during its variable pass. */
    interactive("fail\necho ${?} $? \"$? ${?}\" \\$?\n\004", "fail/echo 3 3 \"$? ${?}\" \\3", NULL);
    interactive("fail && skipped; echo $? | grep ${?} && echo $?\n\004",
                "fail/echo 3/grep 3/echo 0", NULL);
    interactive("ech x\033[D\033[D\t\n\033[A\n\004", "echo x/echo x", NULL);
    interactive("enmode status\nenmode on\nenmode\nskipped\n",
                "enmode status/enmode on/enmode", "enhanced mode: ON");
    interactive("echo partial", "", NULL);
    interactive("echo unfinished; " __TTINY_SHELL_FORCE_ABORT "\n", "", NULL);
    interactive("echo unfinished; next\033[D" __TTINY_SHELL_FORCE_ABORT "\n", "", NULL);
    interactive("echo unfinished; \033" __TTINY_SHELL_FORCE_ABORT "\n", "", NULL);
    assert(hangups == 3);
    interactive("a\nb\nc\n\033[A\033[A\n", "a/b/c/b", NULL);
    interactive("a\nb\ndraft\033[A\033[A\033[B\033[B\n", "a/b/draft", NULL);
    interactive("a\nb\nc\nd\ne\nf\ng\nh\ni\n\033[A\033[A\033[A\033[A\033[A\033[A\033[A\033[A\033[A\n",
                "a/b/c/d/e/f/g/h/i/b", NULL);
    interactive("\033[A\n\004", "", NULL);  /* New session has no history. */
    char overlong[LW_CFG_SHELL_MAX_COMMANDLEN + 64];
    memset(overlong, 'x', sizeof(overlong));
    char *suffix = overlong + LW_CFG_SHELL_MAX_COMMANDLEN;
    strcpy(suffix, "\necho $?\n");
    interactive(overlong, "echo 2", "line too long");
    strcpy(suffix, "\\\nskipped\\\nstill skipped\necho $?\n");
    interactive(overlong, "echo 2", "line too long");
    strcpy(suffix, __TTINY_SHELL_FORCE_ABORT "\n");
    interactive(overlong, "", NULL);
    assert(hangups == 4);
}

int main(void)
{
    static const char *invalid[] = {
        ";", "x;;y", "a; |b", "x&&", "x||", "x | ", "x; x&y", "x; echo hi^",
        "x; echo x\\&", "x; echo \\", "x; echo '", "x; echo \"", "x\nz",
        "x; A=1 B=2", "x; A=1\tB=2", "x; A=1\\ B=2", "x; A=\"1 2\" cmd",
        "x; =42", "x; bad-key=42", "x; echo hi|cat", "x; cat a b|grep ok",
        "x; echo hi | bad; x", "x || bad|grep ok", "x; A=1|grep ok"
    };
    native_tests();
    interactive_tests();
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        check(invalid[i], 2, "", "enmode:");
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
        se_mode_execute("echo source|grep ok; done", 0);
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
    printf("enmode: %u cases passed\n", cases);
    return 0;
}
