#include "shell_enhance.h"
#include <assert.h>

INT se_script_test(INT argc, PCHAR argv[]);

#define CHECK(expected, ...) do {                                      \
    char *args[] = { __VA_ARGS__ };                                    \
    assert(se_script_test(sizeof(args) / sizeof(args[0]), args) == (expected)); \
} while (0)

static void check_files(void)
{
    char temp[] = "/tmp/se-test.XXXXXX";
    char link[sizeof(temp) + 8];
    int fd = mkstemp(temp);
    assert(fd >= 0);
    snprintf(link, sizeof(link), "%s.link", temp);
    CHECK(0, "[", "-e", temp, "]");
    CHECK(0, "test", "-f", temp);
    CHECK(1, "test", "-d", temp);
    CHECK(1, "test", "-s", temp);
    CHECK(0, "test", "-d", "/tmp");
    CHECK(1, "test", "-e", "");
    CHECK(0, "test", "-r", temp, "-a", "-w", temp);
    CHECK(1, "test", "-x", temp);
    assert(write(fd, "x", 1) == 1);
    assert(close(fd) == 0);
    assert(symlink(temp, link) == 0);
    CHECK(0, "test", "-L", link, "-a", "-s", link);
    CHECK(0, "test", "-f", link);
    assert(unlink(temp) == 0);
    CHECK(0, "test", "-h", link);
    CHECK(1, "test", "-e", link);
    assert(unlink(link) == 0);
    assert(mkfifo(link, 0600) == 0);
    CHECK(0, "test", "-p", link);
    assert(unlink(link) == 0);
}

static void check_nesting(void)
{
    char *args[LW_CFG_SHELL_MAX_PARAMNUM] = {"test"};
    int depth = (LW_CFG_SHELL_MAX_PARAMNUM - 2) / 2;
    for (int i = 1; i <= depth; ++i) {
        args[i] = "(";
        args[depth + 1 + i] = ")";
    }
    args[depth + 1] = "x";
    assert(se_script_test(depth * 2 + 2, args) == 0);
    for (int i = 1; i < LW_CFG_SHELL_MAX_PARAMNUM; ++i) args[i] = "(";
    assert(se_script_test(LW_CFG_SHELL_MAX_PARAMNUM, args) == 2);
    assert(se_script_test(LW_CFG_SHELL_MAX_PARAMNUM + 1, args) == 2);
}

int main(void)
{
    CHECK(1, "test");
    CHECK(1, "[", "]");
    CHECK(1, "test", "");
    CHECK(0, "test", "!");
    CHECK(0, "[", "-n", "]");
    CHECK(0, "test", "-n", "two words");
    CHECK(0, "test", "-z", "");
    CHECK(0, "test", "!", "=", "!");
    CHECK(0, "test", "(", "!", "=", "!", ")");
    CHECK(0, "test", "!", "-eq", "=", "foo");
    CHECK(0, "test", "!", "-eq", "=", "-a", "-a", "y");
    CHECK(1, "test", "!", "!", "=", "=", "-a", "-a", "y");
    CHECK(0, "test", "!", "-z", "-a", "-a", "y");
    CHECK(1, "test", "!", "-n", "-o", "-a", "y");
    CHECK(0, "test", "(", "!", "-eq", "=", "-a", ")", "-a", "y");
    CHECK(0, "test", "!", "(", "-eq", "=", "-a", ")");
    CHECK(0, "test", "!", "(", "!=", "=", "-a", ")", "-a", "y");
    CHECK(1, "test", "!", "(", "-o", "=", "-o", ")");
    CHECK(1, "test", "!", "-a");
    CHECK(1, "test", "!", "-o");
    CHECK(1, "test", "!", "(");
    CHECK(1, "test", "!", ")");
    CHECK(1, "test", "!", "!");
    CHECK(0, "test", "!", "");
    CHECK(1, "test", "(", "!", "-a", ")");
    CHECK(1, "test", "!", "-o", "-a", "y");
    CHECK(1, "test", "!", "=", "=", "=");
    CHECK(0, "[", "!", "=", "=", "abc", "-a", "-n", "x", "]");
    CHECK(0, "test", "-n", "-eq", "-a", "1", "-eq", "1");
    CHECK(1, "test", "-z", "==", "x");
    CHECK(0, "test", "", "!=", "a");
    CHECK(0, "test", "a", "<", "b", "-a", "z", ">", "y");
    CHECK(0, "[", "+008", "-eq", "8", "]");
    CHECK(1, "test", "-0", "-ne", "0");
    CHECK(0, "test", "-10", "-lt", "-9");
    CHECK(0, "test", "-1", "-le", "-1");
    CHECK(0, "test", "9223372036854775807", "-gt", "-9223372036854775808");
    CHECK(1, "test", "9", "-ge", "10");
    CHECK(2, "test", "9223372036854775808", "-eq", "0");
    CHECK(2, "test", "-9223372036854775809", "-gt", "0");
    CHECK(2, "test", "1", "-eq", "1x");
    CHECK(2, "test", "", "-eq", "0");
    CHECK(2, "test", " +7", "-lt", "1");
    CHECK(2, "test", "!", "1", "-le", "+");
    CHECK(0, "test", "x", "-o", "", "-a", "");
    CHECK(1, "test", "(", "x", "-o", "", ")", "-a", "");
    CHECK(0, "[", "!", "(", "-n", "", "-o", "!", "-z", "", ")", "]");
    CHECK(0, "test", "!", "!", "x");
    CHECK(2, "[", "x");
    CHECK(2, "test", "-Q", "x");
    CHECK(2, "test", "(", "x");
    CHECK(2, "test", "x", ")");
    CHECK(2, "test", "(", ")");
    CHECK(2, "test", "x", "-a");
    CHECK(2, "test", "x", "-o", "-a", "x");
    check_files();
    check_nesting();
    puts("predicate tests passed");
    return 0;
}
