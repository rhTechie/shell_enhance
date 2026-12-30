#include "enmode.h"
#include <sys/ioctl.h>
#include <termios.h>

/* Keep the loop on the calling thread so cwd, credentials and shell variables
 * remain in the original session. Do not touch TinyShell's prompt or start
 * another reader on this tty. */
#define SE_MODE_STOPPING (SE_MODE_MAGIC + 1)

BOOL se_mode_on(VOID)
{
    return API_ThreadCurNotePad(SE_NOTE_MODE) == SE_MODE_MAGIC;
}

BOOL se_mode_leaving(VOID)
{
    return API_ThreadCurNotePad(SE_NOTE_MODE) == SE_MODE_STOPPING;
}

static BOOL se_interactive_shell(VOID)
{
    char name[LW_CFG_OBJECT_NAME_SIZE];

    /* A background command inherits the tty. It must never compete with
     * the foreground TinyShell for input. */
    return isatty(STD_IN) && isatty(STD_OUT) &&
           API_ThreadGetName(API_ThreadIdSelf(), name) == ERROR_NONE &&
           !strcmp(name, "t_tshell");
}

static INT se_mode_session(VOID)
{
    SE_MODE_HISTORY history = {0};
    char line[LW_CFG_SHELL_MAX_COMMANDLEN];
    INT status = 0;
    BOOL hangup = LW_FALSE;
    INT options;
    char control[NCCS];

    if (!se_interactive_shell()) {
        fprintf(stderr, "enmode: start directly at an interactive terminal\n");
        return 1;
    }
    if (ioctl(STD_IN, FIOGETOPTIONS, &options) < 0 ||
        ioctl(STD_IN, FIOGETCC, control) < 0) {
        perror("enmode: cannot read terminal settings");
        return 1;
    }
    if (API_ThreadSetNotePad(API_ThreadIdSelf(), SE_NOTE_MODE, SE_MODE_MAGIC) != ERROR_NONE) {
        fprintf(stderr, "enmode: cannot set session state\n");
        return 1;
    }
    puts("shell_enhance: enhanced mode ON");
    puts("cd -> enhanced cd (cd - supported)");
    puts("rm -> enhanced rm (-r/-f/-v/--allow-top)");
    puts("Tab completes commands and paths. Type 'enmode off' to leave.");
    INT last = 0;
    while (se_mode_on()) {
        INT result = se_mode_readline(line, &history);
        if (result == SE_MODE_HANGUP) {
            hangup = LW_TRUE;
            break;
        }
        if (result <= 0) {
            status = result < 0 ? 1 : 0;
            break;
        }
        if (result == SE_MODE_CANCEL) {
            last = 130;
        } else if (result == SE_MODE_OVERFLOW) {
            last = 2;
        } else if (line[strspn(line, " \t")]) {
            last = se_mode_execute(line, last);
            /* Match the outer TinyShell loop after a native program
             * has read stdin or changed its terminal settings. */
            fpurge(stdin);
            if (ioctl(STD_IN, FIOSETOPTIONS, options) < 0 ||
                ioctl(STD_IN, FIOSETCC, control) < 0) {
                perror("enmode: cannot restore terminal");
                status = 1;
                break;
            }
        }
    }
    if (API_ThreadSetNotePad(API_ThreadIdSelf(), SE_NOTE_MODE, 0) != ERROR_NONE) {
        fprintf(stderr, "enmode: cannot clear session state\n");
        return 1;
    }
    if (hangup) {
        /* As in TinyShell, finish this disconnected shell thread. */
        API_ThreadExit(NULL);
        return 0;
    }
    puts("shell_enhance: enhanced mode OFF");
    puts("cd/rm restored to builtin behavior");
    return status;
}

INT se_enmode(INT argc, PCHAR argv[])
{
    BOOL active = se_mode_on();
    if (argc < 1 || argc > 2 || !argv || (argc == 2 && !argv[1])) {
        goto usage;
    }
    const char *action = argc == 2 ? argv[1] : (active ? "off" : "on");
    if (!strcmp(action, "status")) {
        printf("enhanced mode: %s\n", active ? "ON" : "OFF");
        if (active) {
            puts("prompt marker: active");
        }
        return 0;
    }
    if (!strcmp(action, "on")) {
        if (active) {
            puts("shell_enhance: enhanced mode already ON");
            return 0;
        }
        /* A script invoked inside this session may issue off and on
         * before returning. Never recurse into another interactive loop. */
        return se_mode_leaving() ? 1 : se_mode_session();
    }
    if (!strcmp(action, "off")) {
        if (!active) {
            puts("shell_enhance: enhanced mode already OFF");
            return 0;
        }
        if (API_ThreadSetNotePad(API_ThreadIdSelf(), SE_NOTE_MODE, SE_MODE_STOPPING) != ERROR_NONE) {
            fprintf(stderr, "enmode: cannot stop session\n");
            return 1;
        }
        return 0;
    }
usage:
    fprintf(stderr, "Usage: enmode [on | off | status]\n");
    return 2;
}
