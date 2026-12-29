#include "shell_enhance.h"
#include <assert.h>
#include <fcntl.h>
#include <setjmp.h>

static unsigned cases;
static int safe_depth, fail_push;
static void (*cleanup)(void *);
static void *cleanup_arg;
static jmp_buf restart;
static int interrupt_read, interrupt_print;
static int open_dir_fd;

int API_ThreadSafe(void)
{
    safe_depth++;
    return 0;
}

int API_ThreadUnsafe(void)
{
    assert(safe_depth > 0);
    safe_depth--;
    errno = EINTR; /* The caller must save filesystem errors before dropping protection. */
    return 0;
}

int API_ThreadCleanupPush(void (*func)(void *), void *data)
{
    assert(!cleanup && func && data && safe_depth);
    if (fail_push) {
        return 1;
    }
    cleanup = func;
    cleanup_arg = data;
    return 0;
}

void API_ThreadCleanupPop(int run)
{
    assert(cleanup && run);
    cleanup(cleanup_arg);
    cleanup = NULL;
    cleanup_arg = NULL;
}

/* Model SylixOS lstat(".") when the shell cwd is a directory link. */
int __real_lstat(const char *path, struct stat *info);
int __wrap_lstat(const char *path, struct stat *info)
{
    assert(safe_depth == 1);
    int status = __real_lstat(path, info);
    if (!status && (!strcmp(path, ".") || !strcmp(path, "link/."))) {
        info->st_mode = S_IFLNK;
    }
    return status;
}

int __real_stat(const char *path, struct stat *info);
int __wrap_stat(const char *path, struct stat *info)
{
    assert(safe_depth == 1);
    return __real_stat(path, info);
}

/* Run the joined worker in this process with its own simulated thread state. */
enum { DIRECT, JOIN, NESTED, INTERRUPT, NESTED_INTERRUPT, FAIL_NOTE,
       FAIL_CWD, FAIL_ATTR, FAIL_INIT, FAIL_START, FAIL_ENV };
static int scenario, worker_fds[3], deleted, worker_calls;
static int in_worker;
static void *(*worker_entry)(void *);
static void *worker_arg;
static char **borrowed_argv;
static const char *shell_cwd;

static unsigned long worker_note;

unsigned long API_ThreadCurNotePad(int slot)
{
    assert(slot == SE_NOTE_MODE);
    return in_worker ? worker_note : 0;
}

int API_ThreadSetNotePad(int thread, int slot, unsigned long value)
{
    assert(in_worker && thread == API_ThreadIdSelf() && slot == SE_NOTE_MODE);
    if (scenario == FAIL_NOTE) {
        return 1;
    }
    worker_note = value;
    return 0;
}

int API_ThreadAttrBuild(LW_CLASS_THREADATTR *attr, size_t size, int prio, int flags, void *arg)
{
    assert(!in_worker && scenario != FAIL_CWD);
    assert(safe_depth && size == LW_CFG_SHELL_THREAD_STK_SIZE && prio == LW_PRIO_T_SHELL);
    assert(flags == (LW_CFG_SHELL_THREAD_OPTION | LW_OPTION_OBJECT_GLOBAL));
    attr->arg = arg;
    return scenario == FAIL_ATTR;
}

int API_ThreadInit(const char *name, void *(*entry)(void *), LW_CLASS_THREADATTR *attr, void *id)
{
    assert(safe_depth && name && entry && attr->arg && !id && scenario != FAIL_ATTR);
    worker_entry = entry;
    worker_arg = attr->arg;
    memset(worker_fds, 0, sizeof(worker_fds));
    return scenario == FAIL_INIT ? LW_OBJECT_HANDLE_INVALID : 2;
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
    assert(in_worker && safe_depth);
    worker_calls++;
    /* Worker starts elsewhere. Only the wrapper's chdir can restore the cwd. */
    assert(chdir("sub") == 0);
    return scenario == FAIL_ENV ? -1 : 0;
}

/* A stage invoking find must keep the shell's original argv alive. */
static int nested_find(int argc, char **argv)
{
    char cwd[SE_PATH_MAX];
    assert(in_worker && !safe_depth);
    assert(argc == 3 && argv == borrowed_argv);
    assert(getcwd(cwd, sizeof(cwd)) && strcmp(cwd, shell_cwd) == 0);
    return se_find_shell(argc, argv);
}

int API_ThreadStartEx(int worker, int join, void **result)
{
    assert(safe_depth == 1 && worker == 2 && join && !result);
    for (int i = STD_IN; i <= STD_ERR; i++) {
        assert(worker_fds[i] == 30 + i);
    }
    if (scenario == FAIL_START) {
        return 1;
    }
    worker_note = 0;
    in_worker = 1;
    safe_depth = 0;
    interrupt_print = scenario == INTERRUPT || scenario == NESTED_INTERRUPT;
    if (setjmp(restart) == 0) {
        worker_entry(worker_arg);
    } else {
        API_ThreadCleanupPop(1);
    }
    interrupt_print = 0;
    assert(!safe_depth && !cleanup && chdir(shell_cwd) == 0);
    in_worker = 0;
    safe_depth = 1;
    return 0;
}

int API_ThreadDelete(int *worker, void *result)
{
    assert(safe_depth && *worker == 2 && !result);
    deleted++;
    return 0;
}

struct dirent *__real_readdir(DIR *dir);
int __real_puts(const char *s);

struct dirent *__wrap_readdir(DIR *dir)
{
    assert(!safe_depth);
    if (interrupt_read && --interrupt_read == 0) {
        open_dir_fd = dirfd(dir);
        assert(open_dir_fd >= 0);
        longjmp(restart, 1);
    }
    return __real_readdir(dir);
}

int __wrap_puts(const char *s)
{
    assert(!safe_depth);
    if (interrupt_print) {
        longjmp(restart, 1);
    }
    return __real_puts(s);
}

/* Discard the walk's stack before executing the registered callback. */
static void interrupt_walk(int read_count)
{
    char *args[] = {"find", ".", "-type", "f", NULL};

    open_dir_fd = -1;
    interrupt_read = read_count;
    interrupt_print = !read_count;
    if (setjmp(restart) == 0) {
        se_find(4, args);
        abort();
    }
    interrupt_print = 0;
    API_ThreadCleanupPop(1);
    if (read_count) {
        assert(fcntl(open_dir_fd, F_GETFD) == -1 && errno == EBADF);
    }
    cases++;
}

static void check(int line, int expected, const char *output, char **args)
{
    int argc = 0;
    FILE *out = stdout, *err = stderr;
    char *actual = NULL, *diagnostic = NULL;
    size_t length, error_length;

    while (args[argc] != NULL) {
        argc++;
    }

    stdout = open_memstream(&actual, &length);
    stderr = open_memstream(&diagnostic, &error_length);
    assert(stdout && stderr);
    int rc;
    if (scenario == DIRECT) {
        rc = se_find(argc, args);
    } else {
        borrowed_argv = args;
        worker_calls = deleted = 0;
        if (scenario == NESTED || scenario == NESTED_INTERRUPT) {
            rc = se_run_command(nested_find, argc, args, 1);
        } else {
            rc = se_find_shell(argc, args);
        }
        assert(!in_worker);
        assert(worker_calls == (scenario == JOIN || scenario == NESTED ||
                                scenario == INTERRUPT || scenario == NESTED_INTERRUPT ||
                                scenario == FAIL_ENV));
        assert(deleted == (scenario == FAIL_START));
        borrowed_argv = NULL;
    }
    assert(!cleanup && !safe_depth);
    assert(fclose(stdout) == 0 && fclose(stderr) == 0);
    stdout = out;
    stderr = err;

    if (rc != expected || strcmp(output, actual) != 0 ||
        (rc == 0 || rc == 130 ? error_length != 0 : !strstr(diagnostic, "find:"))) {
        fprintf(stderr, "find_test.c line %d: rc=%d, stdout=%s, stderr=%s\n",
                line, rc, actual, diagnostic);
        abort();
    }
    if (!strcmp(args[1], "broken/") || !strcmp(args[1], "absent")) {
        assert(strstr(diagnostic, strerror(ENOENT)));
    }
    free(actual);
    free(diagnostic);
    cases++;
}

#define CHECK(rc, out, ...) \
    check(__LINE__, rc, out, (char *[]){"find", __VA_ARGS__, NULL})

static void touch(const char *name)
{
    FILE *file = fopen(name, "wx");
    assert(file != NULL && fclose(file) == 0);
}

/* Force immediate and delayed failures, including while siblings are pending. */
static void output_error(int buffered)
{
    FILE *out = stdout, *err = stderr;
    char *diagnostic = NULL;
    size_t length;
    char *args[] = {"find", ".", "absent", "-type", "f", NULL};

    stdout = fopen("/dev/full", "w");
    stderr = open_memstream(&diagnostic, &length);
    assert(stdout && stderr);
    if (!buffered) {
        assert(setvbuf(stdout, NULL, _IONBF, 0) == 0);
    }
    assert(se_find(5, args) == 1);
    fclose(stdout);
    fclose(stderr);
    stdout = out;
    stderr = err;
    assert(strstr(diagnostic, "find: output:"));
    if (!buffered) {
        assert(!strstr(diagnostic, "absent"));
    }
    free(diagnostic);
    cases++;
}

int main(void)
{
    char dir[] = "/tmp/find_test.XXXXXX";
    char *cwd = getcwd(NULL, 0);
    char path[SE_PATH_MAX + 1];
    char name[129], pattern[196];

    assert(cwd && mkdtemp(dir) && chdir(dir) == 0);
    assert(mkdir("sub", 0700) == 0);
    touch("sub/b.txt");
    touch("a.txt");
    touch(".hidden");
    assert(symlink("sub", "link") == 0);
    assert(symlink("missing", "broken") == 0);
    assert(symlink("..", "sub/up") == 0);

    shell_cwd = dir;
    scenario = JOIN;
    CHECK(0, "./a.txt\n", "-name", "a.txt");
    CHECK(2, "", "-type", "bad");
    scenario = NESTED;
    CHECK(0, "./a.txt\n", "-name", "a.txt");
    CHECK(2, "", "-type", "bad");
    scenario = INTERRUPT;
    CHECK(130, "", "-name", "a.txt");
    scenario = NESTED_INTERRUPT;
    CHECK(130, "", "-name", "a.txt");
    scenario = FAIL_NOTE;
    CHECK(1, "", "-name", "a.txt");
    /* A deleted working directory makes getcwd fail before launching. */
    scenario = FAIL_CWD;
    assert(mkdir("gone", 0700) == 0 && chdir("gone") == 0 && rmdir("../gone") == 0);
    CHECK(1, "", "-name", "a.txt");
    assert(chdir(shell_cwd) == 0);
    for (scenario = FAIL_ATTR; scenario <= FAIL_ENV; scenario++) {
        CHECK(1, "", "-name", "a.txt");
    }
    scenario = DIRECT;

    CHECK(0, ".\n", "-maxdepth", "0");
    CHECK(0, "./a.txt\n", "-name", "a.txt");
    CHECK(0, "link/./b.txt\n", "link/.", "-name", "b.txt");
    CHECK(0, ".\n./sub\n", "-type", "d", "-maxdepth", "0", "-maxdepth", "1");
    CHECK(0, "a.txt\nsub/\n", "a.txt", "sub/", "-maxdepth", "0", "-print", "-print");
    CHECK(0, "./sub/b.txt\n", "-name", "[!a]?[t-x]xt", "-type", "f");
    CHECK(0, "./.hidden\n", "-name", "**hidden");
    CHECK(0, "", "-name", "sub/*");
    CHECK(0, "link\nbroken\n", "link", "broken", "-type", "l");
    CHECK(0, "link//b.txt\n", "link//", "-name", "*.txt");
    CHECK(0, "link/\n", "link/", "-name", "link", "-type", "d");
    CHECK(0, "sub/up\n", "sub", "-type", "l");
    CHECK(1, "", "broken/");
    CHECK(1, "", "a.txt/");
    CHECK(1, "sub\n", "absent", "sub", "-maxdepth", "0");

    CHECK(2, "", "sub", "-name");
    CHECK(2, "", "-unknown");
    CHECK(2, "", "-name", "*", "-name", "a");
    CHECK(2, "", "-type", "l", "-type", "d");
    CHECK(2, "", "-type", "file");
    CHECK(2, "", "-maxdepth", "-1");
    CHECK(2, "", "-maxdepth", "1a");
    CHECK(2, "", "-maxdepth", "9999999999999999999999");

    touch("]");
    touch("[x");
    touch("*");
    CHECK(0, "]\n", "]", "-name", "[]]");
    CHECK(0, "[x\n", "[x", "-name", "[x");
    CHECK(0, "*\n", "*", "-name", "\\*");

    memset(name, 'a', sizeof(name) - 1);
    name[sizeof(name) - 1] = '\0';
    touch(name);
    for (int i = 0; i < 96; i++) {
        memcpy(pattern + 2 * i, "*a", 2);
    }
    strcpy(pattern + 192, "*b");
    CHECK(0, "", name, "-name", pattern);

    memset(path, '/', sizeof(path));
    memcpy(path, "sub", 3);
    path[SE_PATH_MAX] = '\0';
    CHECK(1, "", path, "-maxdepth", "0");
    path[SE_PATH_MAX - 1] = '\0';
    CHECK(1, "", path, "-type", "f");

    output_error(0);
    output_error(1);
    fail_push = 1;
    CHECK(1, "", ".");
    fail_push = 0;
    interrupt_walk(6); /* At least three children already queued. */
    interrupt_walk(0); /* First regular file, with its siblings still pending. */
    CHECK(0, "./a.txt\n", ".", "-name", "a.txt");

    touch("...");
    touch("a\\b");
    CHECK(1, "", "...");
    CHECK(1, "", "a\\b");
    CHECK(1, "./a.txt\n", ".", "-name", "a.txt");

    const char *files[] = {"sub/up", "sub/b.txt", "a.txt", ".hidden", "link",
                           "broken", "]", "[x", "*", name, "...", "a\\b"};
    for (size_t i = 0; i < sizeof(files) / sizeof(*files); i++) {
        assert(unlink(files[i]) == 0);
    }
    assert(rmdir("sub") == 0 && chdir(cwd) == 0 && rmdir(dir) == 0);
    free(cwd);
    printf("find: %u cases passed\n", cases);
    return 0;
}
