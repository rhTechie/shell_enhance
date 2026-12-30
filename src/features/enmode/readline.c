#include "enmode.h"
#include <limits.h>
#include <sys/ioctl.h>
#ifdef __SYLIXOS_KERNEL
#include <shell/ttinyShell/ttinyShellLib.h> /* __TTINY_SHELL_FORCE_ABORT */
#endif

/* Paths and hostnames can contain bytes with terminal side effects. */
static void se_prompt_text(char *text)
{
    for (; *text; text++) {
        if ((unsigned char)*text < ' ' || *text == 127) {
            *text = '?';
        }
    }
}

static void se_prompt(void)
{
    char user[SE_PATH_MAX], host[HOST_NAME_MAX + 1], cwd[SE_PATH_MAX];
    if (API_TShellGetUserName(getuid(), user, sizeof(user)) != ERROR_NONE) {
        strcpy(user, "unknown");
    }
    user[sizeof(user) - 1] = '\0';
    if (gethostname(host, sizeof(host)) < 0) {
        strcpy(host, "unknown");
    }
    host[sizeof(host) - 1] = '\0';
    if (!getcwd(cwd, sizeof(cwd))) {
        strcpy(cwd, "?");
    }
    se_prompt_text(user);
    se_prompt_text(host);
    se_prompt_text(cwd);
    printf("[ENH %s@%s:%s]%c ", user, host, cwd, geteuid() ? '$' : '#');
}

static void se_remember(SE_MODE_HISTORY *history, const char *line)
{
    const size_t capacity = sizeof(history->lines) / sizeof(history->lines[0]);

    if (!line[strspn(line, " \t")] ||
        (history->count && !strcmp(history->lines[history->count - 1], line))) {
        return;
    }
    if (history->count == capacity) {
        memmove(history->lines, history->lines + 1,
                (capacity - 1) * sizeof(history->lines[0]));
        history->count--;
    }
    strcpy(history->lines[history->count++], line);
}

/* Return a line (1), an editor event, end of input (0) or a read failure (-1).
 * Keep all editing state local to the calling shell. */
static INT se_edit(char *line, const SE_MODE_HISTORY *history)
{
    char draft[LW_CFG_SHELL_MAX_COMMANDLEN] = "";
    size_t index = history->count;
    size_t pos = 0, length = 0;
    int escape = 0;
    BOOL overflow = LW_FALSE;
    BOOL discard_next = LW_FALSE;
    static const unsigned char hangup[] = __TTINY_SHELL_FORCE_ABORT;
    size_t matched = 0;

    line[0] = '\0';
    se_prompt();
    for (;;) {
        unsigned char c;
        fflush(stdout);
        ssize_t n = read(STD_IN, &c, 1);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0) {
            return -1;
        }
        if (!n || c == 4) {
            putchar('\n');
            return 0;
        }
        /* The SylixOS Telnet server writes a sentinel followed by LF on
         * disconnect. Detect it in the input stream, before cursor editing,
         * escape handling or truncation can hide it. Never submit that LF. */
        matched = c == hangup[matched] ? matched + 1 : (c == hangup[0]);
        if (matched == sizeof(hangup) - 1) {
            line[0] = '\0';
            return SE_MODE_HANGUP;
        }
        if (c == 3 || c == '\r' || c == '\n') {
            if (c == 3) {
                fputs("^C", stdout);
                line[0] = '\0';
            } else if (overflow) {
                /* Never execute a truncated command, even on a long paste. */
                if (discard_next) {
                    discard_next = LW_FALSE;
                    fputs("\n> ", stdout);
                    continue;
                }
                puts("\nenmode: line too long, discarded");
                line[0] = '\0';
                return SE_MODE_OVERFLOW;
            } else if (length && line[length - 1] == '\\') {
                /* Join as TinyShell does, before parsing operators. Redraw
                 * the joined input so it can still be edited as one line. */
                line[--length] = '\0';
                pos = length;
                escape = 0;
                printf("\n> %s", line);
                continue;
            }
            putchar('\n');
            return c == 3 ? SE_MODE_CANCEL : 1;
        }
        if (overflow) {
            discard_next = c == '\\';
            continue;
        }

        size_t old = pos;
        if (escape) {
            if (escape == 1 && (c == '[' || c == 'O')) {
                escape = 2;
                continue;
            }
            /* Consume the entire CSI sequence, including modifiers such
             * as Ctrl-Left (ESC [ 1 ; 5 D). Only decode simple keys. */
            if (escape >= 2 && c >= 0x20 && c < 0x40) {
                escape = escape == 2 && c >= '0' && c <= '9' ? c : 3;
                continue;
            }
            int key = escape;
            escape = 0;
            if (key == 1 || key == 3 || (key != 2 && c != '~')) {
                continue;
            }
            if (c == 'D' && pos) {
                pos--;
            } else if (c == 'C' && pos < length) {
                pos++;
            } else if (c == 'H' || (c == '~' && key == '1')) {
                pos = 0;
            } else if (c == 'F' || (c == '~' && key == '4')) {
                pos = length;
            } else if (c == '~' && key == '3' && pos < length) {
                memmove(line + pos, line + pos + 1, length - pos);
            } else if (c == 'A' || c == 'B') {
                if ((c == 'A' && !index) || (c == 'B' && index == history->count)) {
                    continue;
                }
                if (index == history->count) {
                    strcpy(draft, line);
                }
                index = c == 'A' ? index - 1 : index + 1;
                strcpy(line, index == history->count ? draft : history->lines[index]);
                pos = strlen(line);
                if (old) {
                    printf("\033[%uD", (unsigned)old);
                }
                old = 0;
            } else {
                continue;
            }
        } else if (c == 27) {
            escape = 1;
            continue;
        } else if (c == '\t') {
            if (se_mode_complete(line, &pos)) {
                se_prompt();
                old = 0;
            }
        } else if (c == '\b' || c == 127) {
            if (!pos) {
                continue;
            }
            memmove(line + pos - 1, line + pos, length - pos + 1);
            pos--;
        } else if (c == 21) { /* Ctrl-U */
            line[0] = '\0';
            pos = 0;
        } else if (c >= ' ') {
            if (length >= LW_CFG_SHELL_MAX_COMMANDLEN - 1) {
                overflow = LW_TRUE;
                discard_next = c == '\\';
                putchar('\a');
                continue;
            }
            memmove(line + pos + 1, line + pos, length - pos + 1);
            line[pos++] = (char)c;
        } else {
            continue;
        }

        /* Echo only the changed tail. In the common append case this is
         * just the typed byte or the completed suffix. */
        size_t before = length;
        length = strlen(line);
        if (pos < old) {
            printf("\033[%uD", (unsigned)(old - pos));
            old = pos;
        }
        fputs(line + old, stdout);
        if (length < before) {
            fputs("\033[K", stdout);
        }
        if (pos < length) {
            printf("\033[%uD", (unsigned)(length - pos));
        }
    }
}

INT se_mode_readline(char *line, SE_MODE_HISTORY *history)
{
    int saved;
    if (!isatty(STD_IN) || !isatty(STD_OUT) ||
        ioctl(STD_IN, FIOGETOPTIONS, &saved) < 0) {
        fprintf(stderr, "enmode: requires an interactive terminal\n");
        return -1;
    }
    /* Handle Ctrl-C locally while editing. Restore native interruption
     * and line mode before invoking any command, including stdin readers. */
    int editing = saved & ~(OPT_ECHO | OPT_LINE | OPT_ABORT | OPT_MON_TRAP);
    if (ioctl(STD_IN, FIOSETOPTIONS, editing) < 0) {
        perror("enmode: cannot enter edit mode");
        return -1;
    }
    INT result = se_edit(line, history);
    int error = errno;
    fflush(stdout);
    if (ioctl(STD_IN, FIOSETOPTIONS, saved) < 0) {
        perror("enmode: cannot restore terminal");
        return -1;
    }
    if (result < 0) {
        fprintf(stderr, "enmode: read: %s\n", strerror(error));
    } else if (result == 1) {
        se_remember(history, line);
    }
    return result;
}
