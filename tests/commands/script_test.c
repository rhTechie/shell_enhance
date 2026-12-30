#include "../../src/features/enmode/enmode.h"
#include "../../src/features/script/script.h"
#include <assert.h>

static char path[] = "/tmp/ensh.XXXXXX";
static char trace[1024];
static unsigned cases;
static int safe;
static unsigned long notes[8];
static void (*cleanup)(void *);
static void *cleanup_arg;
static int reject_cleanup;

int API_ThreadCleanupPush(void (*func)(void *), void *data)
{
    assert(!cleanup && func && safe);
    if (reject_cleanup) {
        return 1;
    }
    cleanup = func;
    cleanup_arg = data;
    return 0;
}

void API_ThreadCleanupPop(int run)
{
    assert(cleanup);
    if (run) {
        cleanup(cleanup_arg);
    }
    cleanup = NULL;
    cleanup_arg = NULL;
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

unsigned long API_ThreadCurNotePad(int slot)
{
    assert((size_t)slot < sizeof(notes) / sizeof(notes[0]));
    return notes[slot];
}

int API_ThreadSetNotePad(int thread, int slot, unsigned long value)
{
    assert(thread == API_ThreadIdSelf());
    assert((size_t)slot < sizeof(notes) / sizeof(notes[0]));
    notes[slot] = value;
    return 0;
}

int API_TShellVarGetRt(const char *name, char *value, int size)
{
    if (strcmp(name, "GLOBAL")) {
        return -1;
    }
    snprintf(value, (size_t)size, "outer");
    return (int)strlen(value);
}

BOOL se_mode_leaving(void)
{
    return LW_FALSE;
}

/* Trace only the native dispatch boundary. Control flow, predicates,
 * assignments and expansion all run in the production interpreter. */
INT se_mode_execute(const char *line, INT status)
{
    (void)status;
    size_t used = strlen(trace);
    int n = snprintf(trace + used, sizeof(trace) - used, "%s%s", used ? "/" : "", line);
    assert(n > 0 && (size_t)n < sizeof(trace) - used);
    if (!strcmp(line, "interrupt")) {
        return 130;
    }
    if (!strcmp(line, "fail")) {
        return 7;
    }
    if (!strcmp(line, "echo sample|grep -q missing")) {
        return 1;
    }
    if (!strcmp(line, "recurse")) {
        char *args[] = {"ensh", path, NULL};
        assert(!used);
        return se_ensh(2, args);
    }
    return 0;
}

static void run_case(const char *text, size_t len, int status, const char *expected,
                     BOOL expect_diagnostic)
{
    if (text) {
        FILE *file = fopen(path, "wb");
        assert(file && fwrite(text, 1, len, file) == len && fclose(file) == 0);
    }
    char *args[] = {"ensh", path, "two words", "3", "; fail && b", NULL};
    unsigned long before[sizeof(notes) / sizeof(notes[0])];
    memcpy(before, notes, sizeof(notes));
    char *diagnostic = NULL;
    size_t size;
    FILE *saved = stderr;
    stderr = open_memstream(&diagnostic, &size);
    assert(stderr);
    trace[0] = 0;
    int rc = se_ensh(5, args);
    assert(fclose(stderr) == 0);
    stderr = saved;
    if (rc != status || strcmp(trace, expected) || expect_diagnostic != (size != 0)) {
        fprintf(stderr, "script %u: %.*s\nexpected %d {%s}, got %d {%s}\n%s",
                cases + 1, (int)(len > 512 ? 512 : len), text ? text : "",
                status, expected, rc, trace, diagnostic);
        abort();
    }
    free(diagnostic);
    assert(!safe && !cleanup);
    assert(!memcmp(before, notes, sizeof(notes)));
    cases++;
}

static void check_bytes(const char *text, size_t len, int status, const char *expected)
{
    run_case(text, len, status, expected, status == 2 || !text || reject_cleanup);
}

static void check(const char *text, int status, const char *expected)
{
    check_bytes(text, strlen(text), status, expected);
}

static void branches(void)
{
    check("", 0, "");
    check("#!/bin/sh\r\n\t# a; fail\r\n a # fail; b\r\nb", 0, "a/b");
    check("if test x = \\\r\nx; then a; fi", 0, "a");
    check("if fail; then a; elif [ 3 -ge 2 ] && ! test -z yes; then b; else c; fi; d",
          0, "fail/b/d");
    check("if a\nthen\nif fail; then b; else c; fi\nelif d; then e; fi", 0, "a/fail/c");
    check("if fail; then a; else [ $? -eq 7 ] && b; fi", 0, "fail/b");
    check("if fail; then a; fi", 0, "fail");
    check("if a; then fail; fi", 7, "a/fail");
    check("a || b && fail && c || [ $? -eq 7 ] && d", 0, "a/fail/d");
    check("false && a || true && : && b", 0, "b");
    check("! fail && ! a || b", 0, "fail/a/b");
    check("fail; exit; b", 7, "fail");
    check("if a; then exit 42; fi; b", 42, "a");
    check("fail && exit 5; b", 0, "fail/b");
    check("exit 255; b", 255, "");
    run_case("exit 2; b", strlen("exit 2; b"), 2, "", LW_FALSE);
    check("exit 256; b", 2, "");
    check("exit wrong; b", 2, "");
    check("interrupt || b; c", 130, "interrupt");
    check("if ! interrupt; then b; else c; fi; d", 130, "interrupt");
    check("recurse", 2, "recurse");
    check("if echo sample | grep -q sample; then a; fi", 0, "echo sample|grep -q sample/a");
    check("if echo sample | grep -q missing; then a; else b; fi",
          0, "echo sample|grep -q missing/b");
    check("f='x y'; cat \"$f\" | grep x", 0, "cat \"x y\"|grep x");
    check("f=; cat \"$f\" | grep x; a", 2, "");
    check("x=-eq; [ ! \"$x\" = foo ] && a", 0, "a");
    check("x='='; if [ ! \"$x\" = abc ]; then a; fi", 0, "a");
    check("for x in -a -o '(' ')' '!'; do if [ ! \"$x\" ]; then exit 8; else a; fi; done",
          0, "a/a/a/a/a");
    check("x=-eq; [ ! \"$x\" = -a -a y ] && a", 0, "a");
    check("for x in -eq '!='; do [ ! ( \"$x\" = -a ) ] && a; done", 0, "a/a");
    check("if [ bad -eq 0 ]; then a; else b; fi", 2, "");
    check("[ 1 = 1 || b; c", 2, "");
}

static void variables(void)
{
    check("[ -f \"$0\" ] && [ $# -eq 3 ] && [ \"$1\" = 'two words' ] && "
          "[ \"${2}\" = 3 ] && [ \"$3\" = '; fail && b' ] && a", 0, "a");
    check("x=\"a; b # c && d || e\"; y='a; b # c && d || e'; test \"$x\" = \"$y\" && a", 0, "a");
    check("x=one; y='${x}'; test \"$y\" = '${x}' && test \"${x}2\" = one2 && a", 0, "a");
    check("test \"$GLOBAL\" = outer && GLOBAL=local; test \"$GLOBAL\" = local && a", 0, "a");
    check("test \"$GLOBAL\" = outer && test -z \"$x\" && a", 0, "a");
    check("x=; [ -z \"$x\" ] && [ -z \"$9\" ] && a", 0, "a");
    check("a \"$1\" \"$3\" '$?' ''", 0, "a \"two words\" \"; fail && b\" \"$?\" \"\"");
    check("x='>file'; a \"$x\"; b", 2, "");
    check("x=5; y=$((x + 6 / 2 * 3 - 7 % 4)); [ \"$y\" -eq 11 ] && a", 0, "a");
    check("x=5; test $((-(x + $2) * 2)) -eq -16 && a", 0, "a");
    check("test $((-9223372036854775808)) -lt 0", 0, "");
    check("x=$((9223372036854775807 + 1)); b", 2, "");
    check("x=$((-9223372036854775808 / -1)); b", 2, "");
    check("x=$((-9223372036854775808 % -1)); b", 2, "");
    check("x=$((9223372036854775807 * 2)); b", 2, "");
    check("x=not_a_number; x=$((x + 1)); b", 2, "");
    check("test yes || x=$((3 / 0)); a", 0, "a");
    check("x=$((3 / 0)); b", 2, "");
    check("x=$((1 + )); b", 2, "");
    check("x=$((999999999999999999999999 + 1)); b", 2, "");
}

static void loops(void)
{
    check("x=0; while [ $x -lt 3 ]; do x=$((x + 1)); "
          "if [ $x -eq 2 ]; then continue; fi; a; done; test $x -eq 3", 0, "a/a");
    check("x=0; until [ $x -eq 2 ]; do x=$((x + 1)); b; done", 0, "b/b");
    check("while fail; do a; done", 0, "fail");
    check("x=1; while [ $x -eq 1 ]; do x=0; fail; done", 7, "fail");
    check("for i in; do a; done; b", 0, "b");
    check("for i; do if [ \"$i\" = \"$1\" ]; then a; else b; fi; done", 0, "a/b/b");
    check("for i in \"$@\"; do test \"$i\" = \"$1\" && continue; "
          "test \"$i\" = \"$3\" && break; a; done; b", 0, "a/b");
    check("x=before; for i in a \"two words\" $x; do x=after; "
          "if [ \"$i\" = 'two words' ]; then continue; fi; a; done; test \"$i\" = before", 0, "a/a");
    check("for i in 1 2; do for j in 1 2 3 4; do "
          "if [ $j -eq 1 ]; then continue; elif [ $j -eq 3 ]; then break; fi; a; "
          "done; b; done; c", 0, "a/b/a/b/c");
    check("for i in 1 2; do if [ $i -eq 2 ]; then exit 6; fi; a; done; b", 6, "a");
    check("for i in 1 2; do fail; done", 7, "fail/fail");
}

static void invalid(void)
{
    /* A malformed block at EOF or in an untaken branch must prevent even
     * the first command from running. */
    const char *bad[] = {
        "a; if b; then c", "a; then b", "a; if b; c; fi", "a; if b; then fi",
        "a; if b; then c; else d; else e; fi", "a; if b; then c; else d; elif e; then f; fi",
        "a; if fail; then while b; do c; fi", "a; while b; do c", "a; until b; do done",
        "a; done", "a; for 1x in b; do c; done", "a; break", "a; continue",
        "a; true && break", "a; sh script", "a; ensh script", "a; enmode",
        "a; true || !; exit 0", "a; ! && b", "a; if !; then b; fi",
        "a; cat \"\" | grep x; b", "a; ls '' | grep x",
        "a; b 'unterminated", "a; b \"unterminated", "a; b &&", "a; b ||",
        "a; b | grep foo", "a; b &", "a; b $(c)", "a; b ${missing"
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        check(bad[i], 2, "");
    }
    check_bytes("a\0b", 3, 2, "");
}

static void limits(void)
{
    char buf[65537];
    char expected[LW_CFG_SHELL_MAX_COMMANDLEN];
    /* $y expands to nothing. The source and quoted native line both fit
     * exactly, without space for an extra preflight placeholder. */
    char word[LW_CFG_SHELL_MAX_COMMANDLEN - 7];
    memset(word, '#', sizeof(word));
    word[0] = 'x';
    word[sizeof(word) - 1] = 0;
    sprintf(buf, "y=; echo %s$y", word);
    sprintf(expected, "echo \"%s\"", word);
    check(buf, 0, expected);
    sprintf(buf, "y=x; echo %s$y", word);
    check(buf, 2, "");
    /* Every native stage must leave one argument slot for TinyShell's exec. */
    const char *prefixes[] = {"echo", "grep x|echo"};
    for (size_t i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++) {
        strcpy(buf, prefixes[i]);
        for (int j = 1; j < LW_CFG_SHELL_MAX_PARAMNUM - 1; j++) strcat(buf, " x");
        check(buf, 0, buf);
        strcat(buf, " x");
        check(buf, 2, "");
    }
    strcpy(buf, "echo");
    for (int i = 1; i < LW_CFG_SHELL_MAX_PARAMNUM; i++) strcat(buf, " x");
    strcat(buf, "|grep x");
    check(buf, 2, "");
    for (int depth = SE_SCRIPT_MAX_DEPTH; depth <= SE_SCRIPT_MAX_DEPTH + 1; depth++) {
        char *p = buf;
        for (int i = 0; i < depth; i++) {
            p += sprintf(p, "if test yes; then ");
        }
        p += sprintf(p, "a;");
        for (int i = 0; i < depth; i++) {
            p += sprintf(p, " fi;");
        }
        if (depth == SE_SCRIPT_MAX_DEPTH) {
            check(buf, 0, "a");
        } else {
            check(buf, 2, "");
        }
    }
    for (int i = 0; i <= SE_SCRIPT_MAX_OPS; i++) {
        memcpy(buf + i * 4, "x=1\n", 4);
    }
    check_bytes(buf, SE_SCRIPT_MAX_OPS * 4, 0, "");
    check_bytes(buf, (SE_SCRIPT_MAX_OPS + 1) * 4, 2, "");

    char *p = buf;
    for (int i = 0; i < SE_SCRIPT_VARS; i++) {
        p += sprintf(p, "name%d=1\n", i);
    }
    strcpy(p, "name0=2; test $name0 = 2");
    check(buf, 0, "");
    strcpy(p, "extra=1; a");
    check(buf, 2, "");

    memset(buf, 'x', sizeof(buf));
    buf[1] = '=';
    check_bytes(buf, LW_CFG_SHELL_MAX_COMMANDLEN - 1, 0, "");
    strcpy(buf + LW_CFG_SHELL_MAX_COMMANDLEN - 1, "\na $x$x");
    check(buf, 2, "");
    memset(buf, 'x', sizeof(buf));
    memcpy(buf, "a\n", 2);
    check_bytes(buf, 2 + LW_CFG_SHELL_MAX_COMMANDLEN, 2, "");
    memcpy(buf, "a\n#", 3);
    check_bytes(buf, 65536, 0, "a");
    check_bytes(buf, 65537, 2, "");
    check("while test yes; do x=1; done; b", 2, "");
}

static void invocation(void)
{
    /* The script must leave existing terminal state and thread notes intact. */
    notes[SE_NOTE_MODE] = SE_MODE_MAGIC;
    notes[2] = 0x1234;
    check("recurse", 2, "recurse");
    check("if", 2, "");
    reject_cleanup = 1;
    check("a", 1, "");
    reject_cleanup = 0;
    check("a", 0, "a");

    FILE *file = fopen(path, "w");
    assert(file && fputs("test \"${10}\" = ten && test $# = 10", file) >= 0 && !fclose(file));
    char *args[] = {"sh", path, "one", "", "", "", "", "", "", "", "", "ten", NULL};
    assert(se_ensh(12, args) == 0 && !safe && !cleanup);
    cases++;
}

int main(void)
{
    int fd = mkstemp(path);
    assert(fd >= 0 && !close(fd));
    alarm(20);
    branches();
    variables();
    loops();
    invalid();
    limits();
    invocation();
    assert(!unlink(path));
    check_bytes(NULL, 0, 1, "");
    assert(!mkfifo(path, 0600));
    check_bytes(NULL, 0, 1, "");
    assert(!unlink(path));
    alarm(0);
    printf("ensh: %u cases passed\n", cases);
    return 0;
}
