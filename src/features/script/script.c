#include "script.h"
#include "../enmode/enmode.h"
#include <fcntl.h>

#define SE_SCRIPT_BYTES (64 * 1024)
#define SE_SCRIPT_STEPS 100000
#define SE_NOTE_SCRIPT 2
#define SE_SCRIPT_MAGIC 0x53455348UL

typedef enum { NEXT, BREAK_LOOP, CONTINUE_LOOP, STOP, INVALID } SE_FLOW;

static BOOL listed(const char *word, const char *const names[])
{
    for (size_t i = 0; names[i]; i++) {
        if (!strcmp(word, names[i])) return LW_TRUE;
    }
    return LW_FALSE;
}

/* The command name must be literal. This also keeps expanded arguments
 * from choosing a control operator or turning data into an assignment. */
static SE_FLOW dispatch(SE_SCRIPT *s, const SE_SCRIPT_INST *inst, BOOL run,
                        size_t assignment, BOOL pipeline)
{
    SE_WORDS *w = &s->words;
    char *name = w->argv[0];
    if (pipeline) {
        s->status = se_mode_execute(s->command, s->status);
    } else if (assignment) {
        if (w->argc != 1 || assignment >= LW_CFG_SHELL_MAX_VARNAMELEN) return INVALID;
        if (!run) return NEXT;
        name[assignment] = 0;
        if (!se_script_set(s, name, name + assignment + 1)) return INVALID;
        s->status = 0;
    } else if (!strcmp(name, "[") || !strcmp(name, "test")) {
        if (*name == '[' && (w->argc < 2 || strcmp(w->argv[w->argc - 1], "]"))) return INVALID;
        if (!run) return NEXT;
        s->status = se_script_test(w->argc, w->argv);
        if (s->status == 2) return INVALID;
    } else if (!strcmp(name, "break") || !strcmp(name, "continue")) {
        if (inst->loop == SE_SCRIPT_NO_LOOP || w->argc != 1 || inst->op != SE_SCRIPT_CMD) {
            return INVALID;
        }
        if (!run) return NEXT;
        s->status = 0;
        return *name == 'b' ? BREAK_LOOP : CONTINUE_LOOP;
    } else if (!strcmp(name, "exit")) {
        if (w->argc > 2) return INVALID;
        if (!run) return NEXT;
        if (w->argc == 2) {
            const char *arg = w->argv[1];
            if (!*arg || arg[strspn(arg, "0123456789")]) return INVALID;
            long code = strtol(arg, NULL, 10);
            if (code > 255) return INVALID;
            s->status = (INT)code;
        }
        return STOP;
    } else if (!strcmp(name, ":") || !strcmp(name, "true") || !strcmp(name, "false")) {
        if (run) s->status = *name == 'f';
    } else {
        static const char *const reserved[] = {
            "if", "then", "elif", "else", "fi", "while", "until", "for", "do", "done",
            "case", "esac", "function", "{", "}", "[[", "]]", "!", "sh", "ensh", "enmode", NULL
        };
        if (listed(name, reserved) || !se_script_native(s->command, w, LW_FALSE)) return INVALID;
        if (!run) return NEXT;
        s->status = se_mode_execute(s->command, s->status);
    }
    return (s->status == 130 || se_mode_leaving()) ? STOP : NEXT;
}

/* Validate even untaken lists before starting the script. At runtime
 * expand only the selected pipeline, after the preceding one has run. */
static SE_FLOW expression(SE_SCRIPT *s, const SE_SCRIPT_INST *inst, BOOL execute)
{
    const char *p = inst->text;
    BOOL run = execute;
    for (;;) {
        BOOL invert = LW_FALSE;
        p += strspn(p, " \t");
        while (*p == '!' && (p[1] == ' ' || p[1] == '\t')) {
            invert = !invert;
            p++;
            p += strspn(p, " \t");
        }
        BOOL pipeline = LW_FALSE;
        size_t assignment;
        s->command[0] = 0;
        for (;;) {
            SE_WORDS *w = &s->words;
            assignment = se_assignment(p);
            if (!assignment && strcspn(p, "$\\\"'`=()<>^") < strcspn(p, " \t|&")) return INVALID;
            if (!se_script_words(run ? s : NULL, &p, w) || !w->argc) return INVALID;
            BOOL more = *p == '|' && p[1] != '|';
            if ((pipeline || more) && !se_script_native(s->command, w, pipeline)) return INVALID;
            if (!more) break;
            pipeline = LW_TRUE;
            p++;
            p += strspn(p, " \t");
        }
        if (pipeline) {
            /* Apply the same stage and path checks as interactive mode,
             * including when a parameter resolves to an empty path. */
            SE_MODE_PLAN plan;
            if (!se_mode_parse(&plan, s->command)) return INVALID;
        }
        if (!pipeline || run) {
            SE_FLOW flow = dispatch(s, inst, run, assignment, pipeline);
            if (flow != NEXT) return flow;
            if (run && invert) s->status = !s->status;
        }
        if (!*p) return NEXT;
        if (p[1] != *p) return INVALID;
        run = execute && (*p == '&' ? !s->status : s->status != 0);
        p += 2;
    }
}

static BOOL for_list(SE_SCRIPT *s, const char *p, SE_WORDS *list)
{
    if (!p || !strcmp(p, "\"$@\"")) {
        list->argc = s ? s->argc - 1 : 0;
        for (INT i = 0; i < list->argc; i++) list->argv[i] = s->argv[i + 1];
        return LW_TRUE;
    }
    return se_script_words(s, &p, list) && !*p;
}

static INT interpret(SE_SCRIPT *s)
{
    SE_SCRIPT_INST *op;
    for (size_t i = 0; i < s->plan.count; i++) {
        op = &s->plan.code[i];
        if (op->op == SE_SCRIPT_FOR) {
            if (!for_list(NULL, op->text, &s->words)) goto invalid;
        } else if (op->text && expression(s, op, LW_FALSE) != NEXT) {
            goto invalid;
        }
    }
    size_t pc = 0;
    unsigned steps = 0;
    while (pc < s->plan.count) {
        op = &s->plan.code[pc++];
        if (++steps > SE_SCRIPT_STEPS) {
            fprintf(stderr, "ensh: line %u: step limit exceeded\n", op->line);
            return 2;
        }
        switch (op->op) {
        case SE_SCRIPT_JUMP:
            pc = op->jump;
            break;
        case SE_SCRIPT_ZERO:
            s->status = 0;
            break;
        case SE_SCRIPT_BREAK:
        case SE_SCRIPT_CONTINUE:
            if (op->op == SE_SCRIPT_BREAK) s->loops[op->depth].active = LW_FALSE;
            s->status = 0;
            pc = op->jump;
            break;
        case SE_SCRIPT_FOR: {
            SE_LOOP *loop = &s->loops[op->depth];
            if (!loop->active) {
                if (!for_list(s, op->text, &loop->list)) goto invalid;
                loop->index = 0;
                loop->active = LW_TRUE;
            }
            if (loop->index == loop->list.argc) {
                if (!loop->index) s->status = 0;
                loop->active = LW_FALSE;
                pc = op->jump;
            } else if (!se_script_set(s, op->name, loop->list.argv[loop->index++])) {
                goto invalid;
            }
            break;
        }
        case SE_SCRIPT_CMD:
        case SE_SCRIPT_IF:
        case SE_SCRIPT_WHILE:
        case SE_SCRIPT_UNTIL: {
            INT previous = s->status;
            SE_FLOW flow = expression(s, op, LW_TRUE);
            if (flow == INVALID) goto invalid;
            if (flow == STOP) return s->status;
            if (flow == BREAK_LOOP || flow == CONTINUE_LOOP) {
                SE_SCRIPT_INST *head = &s->plan.code[op->loop];
                pc = op->loop;
                if (flow == BREAK_LOOP) {
                    s->loops[head->depth].active = LW_FALSE;
                    pc = head->jump;
                }
            } else if (op->op == SE_SCRIPT_IF) {
                if (s->status) pc = op->jump;
            } else if (op->op != SE_SCRIPT_CMD) {
                SE_LOOP *loop = &s->loops[op->depth];
                if ((s->status != 0) == (op->op == SE_SCRIPT_WHILE)) {
                    /* A loop returns the last body's status, or zero. */
                    s->status = loop->active ? previous : 0;
                    loop->active = LW_FALSE;
                    pc = op->jump;
                } else {
                    loop->active = LW_TRUE;
                }
            }
            break;
        }
        }
    }
    return s->status;
invalid:
    fprintf(stderr, "ensh: line %u: invalid expression, expansion or limit exceeded\n", op->line);
    return 2;
}

/* Require a complete regular file. Never execute a partial read or an
 * embedded NUL prefix. Avoid opening devices and waiting for FIFO writers. */
static INT load_script(SE_SCRIPT *s)
{
    const char *path = s->argv[0];
    struct stat info;
    if (stat(path, &info) || !S_ISREG(info.st_mode)) {
        fprintf(stderr, "ensh: cannot read regular file: %s\n", path);
        return 1;
    }
    INT fd = open(path, O_RDONLY | O_NONBLOCK);
    if (fd < 0) {
        perror(path);
        return 1;
    }
    INT result = 1;
    if (fstat(fd, &info) || !S_ISREG(info.st_mode) || info.st_size < 0) goto failed;
    if (info.st_size > SE_SCRIPT_BYTES) {
        result = 2;
        goto failed;
    }
    size_t size = (size_t)info.st_size;
    s->source = malloc(size + 1);
    if (!s->source) goto failed;
    size_t used = 0;
    while (used <= size) {
        ssize_t n = read(fd, s->source + used, size + 1 - used);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) goto failed;
        if (!n) break;
        used += (size_t)n;
    }
    if (used != size) goto failed;
    if (memchr(s->source, 0, used)) {
        result = 2;
        goto failed;
    }
    s->source[used] = 0;
    if (close(fd)) {
        perror(path);
        return 1;
    }
    return se_script_parse(&s->plan, s->source);
failed:
    close(fd);
    fprintf(stderr, "ensh: cannot load %s (expected text up to 64 KiB)\n", path);
    return result;
}

static void cleanup(PVOID data)
{
    SE_SCRIPT *s = data;
    free(s->plan.code);
    free(s->source);
    free(s);
}

INT se_ensh(INT argc, PCHAR argv[])
{
    if (argc == 2 && argv && argv[1] && !strcmp(argv[1], "--help")) {
        puts("Usage: ensh FILE [ARG ...]  (alias: sh)");
        puts("if CONDITION; then ...; elif CONDITION; then ...; else ...; fi");
        puts("while/until CONDITION; do ...; done     for NAME in WORDS; do ...; done");
        puts("test, [ ... ], !, &&, ||, pipes, break, continue, exit [0..255]");
        puts("NAME=value, $NAME, ${NAME}, $0, $1, $#, $?, $((...))");
        puts("Example: if [ -f \"$1\" ] && grep -q OK \"$1\"; then echo ready; fi");
        return 0;
    }
    if (argc < 2 || argc > LW_CFG_SHELL_MAX_PARAMNUM || !argv || !argv[1]) {
        fprintf(stderr, "Usage: ensh FILE [ARG ...]\n");
        return 2;
    }
    ULONG old = API_ThreadCurNotePad(SE_NOTE_SCRIPT);
    if (old == SE_SCRIPT_MAGIC) {
        fprintf(stderr, "ensh: recursive script invocation\n");
        return 2;
    }

    API_ThreadSafe();
    INT status = 1;
    SE_SCRIPT *s = calloc(1, sizeof(*s));
    if (!s || API_ThreadCleanupPush(cleanup, s) != ERROR_NONE) {
        free(s);
        fprintf(stderr, "ensh: cannot allocate script context\n");
    } else {
        s->argc = argc - 1;
        s->argv = argv + 1;
        if (API_ThreadSetNotePad(API_ThreadIdSelf(), SE_NOTE_SCRIPT, SE_SCRIPT_MAGIC) == ERROR_NONE) {
            status = load_script(s);
            API_ThreadUnsafe();
            if (!status) status = interpret(s);
            API_ThreadSafe();
            if (API_ThreadSetNotePad(API_ThreadIdSelf(), SE_NOTE_SCRIPT, old) != ERROR_NONE) status = 1;
        }
        API_ThreadCleanupPop(LW_TRUE);
    }
    API_ThreadUnsafe();
    return status;
}
