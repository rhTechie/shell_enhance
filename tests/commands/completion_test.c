#include "../../src/features/enmode/enmode.h"
#include <assert.h>

static unsigned cases;
static int safe;

/* SylixOS can retain the link spelling after chdir. Linux getcwd returns
 * the physical path, so supply the logical path for those cases only. */
#undef getcwd
static char logical_cwd[SE_PATH_MAX];

char *test_getcwd(char *buf, size_t size)
{
    if (!logical_cwd[0]) {
        return getcwd(buf, size);
    }
    assert(buf && strlen(logical_cwd) < size);
    return strcpy(buf, logical_cwd);
}

int API_ThreadSafe(void)
{
    return safe++;
}

int API_ThreadUnsafe(void)
{
    assert(safe > 0);
    return --safe;
}

int API_TShellVarGetRt(const char *name, char *value, int size)
{
    (void)name;
    (void)value;
    (void)size;
    return -1;
}

/* Tab may extend the text before the cursor. Keep the entire tail intact. */
static void check(const char *prefix, const char *tail, const char *completed)
{
    char line[LW_CFG_SHELL_MAX_COMMANDLEN];
    size_t cursor = strlen(prefix);
    size_t expected = strlen(completed);

    assert(cursor + strlen(tail) < sizeof(line));
    assert(expected + strlen(tail) < sizeof(line));
    strcpy(line, prefix);
    strcat(line, tail);
    FILE *saved = stdout;
    char *candidates = NULL;
    size_t size;
    stdout = open_memstream(&candidates, &size);
    assert(stdout);
    BOOL listed = se_mode_complete(line, &cursor);
    assert(fclose(stdout) == 0);
    stdout = saved;
    assert(listed == (size != 0));
    assert(!memchr(candidates, 0xfe, size) && !memchr(candidates, 0xff, size));
    if (!strcmp(prefix, "cat rep")) {
        assert(strstr(candidates, "report.log") && strstr(candidates, "reply.log"));
    }
    free(candidates);
    assert(!safe);
    if (cursor != expected || strncmp(line, completed, expected) ||
        strcmp(line + expected, tail)) {
        fprintf(stderr, "Tab after [%s] before [%s]: expected [%s%s] at %zu, got [%s] at %zu\n",
                prefix, tail, completed, tail, expected, line, cursor);
        abort();
    }
    cases++;
}

static void boundaries(void)
{
    char tail[LW_CFG_SHELL_MAX_COMMANDLEN];

    /* Include the untouched tail and the terminating NUL in the space check. */
    memset(tail, 'x', sizeof(tail));
    tail[0] = ' ';
    tail[sizeof(tail) - sizeof("echo")] = '\0';
    check("ech", tail, "echo");
    tail[sizeof(tail) - sizeof("echo")] = 'x';
    tail[sizeof(tail) - sizeof("ech")] = '\0';
    check("ech", tail, "ech");

    char line[LW_CFG_SHELL_MAX_COMMANDLEN];
    memset(line, ' ', sizeof(line));
    strcpy(line + sizeof(line) - sizeof("ech"), "ech");
    check(line, "", line);
}

static void path_context(void)
{
    /* TinyShell uses 0xfe/0xff as internal markers. Neither a candidate
     * nor a user-supplied parent directory may contain these bytes. */
    check("rm mark1", "", "rm mark1");
    check("rm \"mark2", "", "rm \"mark2");
    check("rm mark", "", "rm mark");
    check("rm parent\376/i", "", "rm parent\376/i");
    check("rm \"parent\377/i", "\" tail", "rm \"parent\377/i");

    /* A double quote inside a prior single-quoted argument changes the
     * formatter's quote state. It could collapse the two spaces below. */
    check("rm '\"' \"a  ", "", "rm '\"' \"a  ");
    check("rm -f 'x\"y' \"a  ", "", "rm -f 'x\"y' \"a  ");
    check("rm -f '${V}' \"a  ", "", "rm -f '${V}' \"a  ");
    check("rm $V docs/re", "", "rm $V docs/re");
    check("rm \\$V docs/re", "", "rm \\$V docs/re");
    check("echo $V && rm \"a  ", "", "echo $V && rm \"a  b\" ");
    check("echo $V | gre", "", "echo $V | grep ");
    check("rm docs/re", "&tail", "rm docs/re");
    check("rm docs/re", "&&echo", "rm docs/readme");
    check("rm x&ech", "", "rm x&ech");
    check("rm 'x\"y' \"sub  dir/i", "\" tail", "rm 'x\"y' \"sub  dir/i");
    check("rm \"sub  dir/i", "\"suffix", "rm \"sub  dir/i");
    check("rm 'xy' \"sub  dir/i", "\" tail", "rm 'xy' \"sub  dir/item");
    check("echo 'x\"y'; rm \"a  ", "", "echo 'x\"y'; rm \"a  b\" ");
    check("rm x\\\"y \"a  ", "", "rm x\\\"y \"a  b\" ");

    /* link/.. resolves to docs on the host, but removing components
     * lexically would name the current directory and a different file. */
    FILE *reader = fopen("reader", "wx");
    assert(reader && fclose(reader) == 0);
    assert(mkdir("docs/nested", 0700) == 0);
    assert(symlink("docs/nested", "link") == 0);
    assert(symlink("link/..", "via") == 0);
    assert(symlink("via", "chain") == 0);
    check("rm via/rea", "", "rm via/rea");
    check("rm chain/rea", "", "rm chain/rea");
    check("rm ./chain/rea", "", "rm ./chain/rea");
    check("rm link/../rea", "", "rm link/../rea");
    check("rm ./link//../rea", "", "rm ./link//../rea");
    check("rm link/./../rea", " tail", "rm link/./../rea");
    check("rm docs/../rea", "", "rm docs/../rea");
    check("rm docs//rea", "", "rm docs//readme ");
    check("rm docs/./rea", "", "rm docs/./readme ");
    char root[SE_PATH_MAX];
    assert(getcwd(root, sizeof(root)));
    char path[SE_PATH_MAX];
    int count = snprintf(path, sizeof(path), "%s/link/..", root);
    assert(count > 0 && (size_t)count < sizeof(path));
    assert(symlink(path, "absolute") == 0);
    check("rm absolute/rea", "", "rm absolute/rea");
    assert(unlink("absolute") == 0);
    assert(strlen(root) + sizeof("/link/child") <= sizeof(logical_cwd));
    strcpy(logical_cwd, root);
    strcat(logical_cwd, "/chain");
    assert(chdir("chain") == 0);
    check("rm rea", "", "rm rea");
    check("rm ./rea", "", "rm ./rea");
    assert(chdir(root) == 0);
    assert(unlink("chain") == 0 && unlink("via") == 0);
    strcpy(logical_cwd, root);
    strcat(logical_cwd, "/link");
    assert(chdir("link") == 0);
    check("rm ../rea", "", "rm ../rea");
    assert(mkdir("child", 0700) == 0 && chdir("child") == 0);
    strcat(logical_cwd, "/child");
    check("rm ../chi", "", "rm ../child/");
    check("rm ../../rea", "", "rm ../../rea");
    logical_cwd[0] = '\0';
    check("rm ../../rea", "", "rm ../../readme ");
    check("rm ../chi", "", "rm ../child/");
    assert(chdir(root) == 0 && rmdir("link/child") == 0);
    assert(chdir("docs") == 0);
    check("rm ../rea", "", "rm ../reader ");
    check("rm ./../rea", "", "rm ./../reader ");
    assert(chdir("..") == 0);
    assert(unlink("link") == 0 && rmdir("docs/nested") == 0);
    assert(unlink("reader") == 0);
}

int main(void)
{
    char dir[] = "/tmp/se_completion_XXXXXX";
    char *cwd = getcwd(NULL, 0);
    assert(cwd && mkdtemp(dir) && chdir(dir) == 0);
    /* A bare candidate must never turn into a command option, even
     * when it is the only visible entry or the user opened quotes. */
    FILE *option = fopen("-r", "wx");
    assert(option && fclose(option) == 0);
    check("rm /tmp/tree ", "", "rm /tmp/tree ");
    check("rm -", "", "rm -");
    check("rm \"", "", "rm \"");
    check("rm ./-", "", "rm ./-r ");
    assert(unlink("-r") == 0);
    option = fopen("\376-r", "wx");
    assert(option && fclose(option) == 0);
    check("rm tree ", "", "rm tree ");
    assert(unlink("\376-r") == 0);
    assert(mkdir("-dir", 0700) == 0 && mkdir("sub  dir", 0700) == 0);
    assert(mkdir("parent\376", 0700) == 0 && mkdir("parent\377", 0700) == 0);
    assert(mkdir("docs", 0700) == 0);
    const char *files[] = {"docs/readme", "report.log", "reply.log",
                           "mark1\376suffix", "mark2\377suffix",
                           "parent\376/item", "parent\377/item",
                           "-dir/item", "a b", "a  b", "sub  dir/item",
                           "two words", "z;echo", "a中", "a丰"};
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
        FILE *file = fopen(files[i], "wx");
        assert(file && fclose(file) == 0);
    }

    check("ech", "", "echo ");
    check("  fin", "", "  find ");
    check("enh", "", "enhelp ");
    check("enmode st", "", "enmode status ");
    check("enmode of", "", "enmode off ");
    check("una", "", "uname ");
    check("ll", "", "ll ");
    check("echo ok | una", "", "echo ok | una");
    check("echo ok | ll", "", "echo ok | ll");
    check("una", " | grep ok", "una");
    check("ll", " | grep ok", "ll");
    check("echo ok|gre", "", "echo ok|grep ");
    check("echo ok | enhe", "", "echo ok | enhe");
    check("enhe", " | grep ok", "enhe");
    check("echo ok && fin", "", "echo ok && find ");
    check("pwd||ech", "", "pwd||echo ");
    check("A=1;enh", "", "A=1;enhelp ");
    check("echo 'a; b' \"c && d\" | gre", "", "echo 'a; b' \"c && d\" | grep ");
    check("echo 'a|gre", "", "echo 'a|gre");
    check("echo \"a;fin", "", "echo \"a;fin");
    check("echo a\\;gre", "", "echo a\\;gre");
    check("no_such_command", "", "no_such_command");
    check("echo ok | gre", " -n ok", "echo ok | grep");
    check("fin", "|grep ok", "find");

    check("ls do", "", "ls docs/");
    check("cat docs/re", "", "cat docs/readme ");
    check("cat ./docs/re", "|grep ok", "cat ./docs/readme");
    check("grep ok docs/re", " reply.log", "grep ok docs/readme");
    check("cat re", "", "cat rep");
    check("cat rep", "", "cat rep");
    check("cat docs/no", "", "cat docs/no");
    check("cat missing/re", "", "cat missing/re");
    check("cat \"two", "", "cat \"two words\" ");
    check("rm -dir/i", "", "rm -dir/i");
    check("rm ./-dir/i", "", "rm ./-dir/item ");
    check("rm 'a  b", "", "rm 'a  b");
    check("rm 'a  ", "", "rm 'a  ");
    check("rm 'sub  dir/i", "'", "rm 'sub  dir/i");
    check("rm \"a  b", "", "rm \"a  b\" ");
    check("rm \"sub  dir/i", "", "rm \"sub  dir/item\" ");
    check("cat z", "", "cat z");
    check("cat a", "", "cat a");
    char absolute[SE_PATH_MAX], expected[SE_PATH_MAX];
    snprintf(absolute, sizeof(absolute), "cat %s/docs/re", dir);
    snprintf(expected, sizeof(expected), "cat %s/docs/readme ", dir);
    check(absolute, "", expected);
    boundaries();
    path_context();

    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
        assert(unlink(files[i]) == 0);
    }
    assert(rmdir("-dir") == 0 && rmdir("sub  dir") == 0);
    assert(rmdir("parent\376") == 0 && rmdir("parent\377") == 0);
    assert(rmdir("docs") == 0 && chdir(cwd) == 0 && rmdir(dir) == 0);
    free(cwd);
    printf("enmode completion: %u cases passed\n", cases);
    return 0;
}
