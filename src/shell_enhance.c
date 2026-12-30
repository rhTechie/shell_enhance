#define __SYLIXOS_KERNEL
#include "shell_enhance.h"
#include "features/rm/enrm_help.h"

/*
 * shell_enhance registers its commands and the enhanced cd and rm wrappers.
 *
 * The Base provides no public keyword lookup/delete API.  The loader reuses a
 * module loaded again from the same resolved path, so the static re-entry
 * guard below makes a repeated module_init() of this instance harmless.
 * Do not load renamed copies: each copy would register the same keywords.
 * Update by uploading a new file and rebooting, then loading it.
 */

LW_OBJECT_HANDLE se_delete_lock = LW_OBJECT_HANDLE_INVALID;

static BOOL command_registered = LW_FALSE;

static const struct {
    CPCHAR name;
    INT (*handler)(INT argc, PCHAR argv[]);
    CPCHAR format;
    CPCHAR help;
} se_commands[] = {
    { "encd", se_encd, " [dir | - | --help]",
      "change directory; '-' returns to previous directory; no arg goes home\n" },
    { "enrm", se_enrm, " [-r] [-f] [-v] [--allow-top] <path> ...",
      "Remove files and directories.\n\n" SE_ENRM_ALLOW_TOP_HELP },
    { "enhelp", se_enhelp, "", "show shell_enhance command help\n" },
    { "enmode", se_enmode, " [on | off | status]",
      "Toggle enhanced input with Tab, pipes, ;, &&, || and enhanced cd/rm. See enhelp.\n" },
    { "ensh", se_ensh, " FILE [ARG ...]",
      "Run a shell script with conditions and loops. See ensh --help.\n" },
    { "sh", se_ensh, " FILE [ARG ...]",
      "Alias for ensh. See ensh --help.\n" },
    { "cd", se_cd_wrapper, " path",
      "change directory; in enhanced mode '-' returns to previous directory\n" },
    { "rm", se_rm_wrapper, " [-f] file name",
      "Remove a file. Enhanced mode supports multiple paths and enrm options.\n\n"
      SE_ENRM_ALLOW_TOP_HELP },
    { "find", se_find_shell, " [path ...] [-name pattern] [-type type] [-maxdepth N] [-print]",
      "Find filesystem entries by name, type or depth. See find --help.\n" },
    { "grep", se_grep_shell, " [options] pattern [file ...]",
      "Filter lines from files or standard input. See grep --help.\n" },
};

#define SE_COMMAND_COUNT  ((INT)(sizeof(se_commands) / sizeof(se_commands[0])))

#define SE_MUTEX_OPTION   (LW_OPTION_WAIT_PRIORITY  | \
                           LW_OPTION_INHERIT_PRIORITY | \
                           LW_OPTION_DELETE_SAFE      | \
                           LW_OPTION_OBJECT_GLOBAL)

/*
 * Register the keywords in a fixed order and report how many succeeded.
 */
static INT se_register_commands(VOID)
{
    INT registered = 0;
    INT i;

    for (i = 0; i < SE_COMMAND_COUNT; i++) {
        if (API_TShellKeywordAdd(se_commands[i].name, se_commands[i].handler) == ERROR_NONE) {
            registered++;
            /* Metadata is optional. Only attach it to installed handlers. */
            API_TShellFormatAdd(se_commands[i].name, se_commands[i].format);
            API_TShellHelpAdd(se_commands[i].name, se_commands[i].help);
        } else {
            printf("shell_enhance: cannot register %s\n", se_commands[i].name);
        }
    }

    return registered;
}

INT module_init(VOID)
{
    INT registered;

    if (command_registered) {
        /* Same module instance loaded again; nothing left to do. */
        return LW_INIT_RET_UNLOAD_DISALLOW;
    }

    if (se_cd_history_init() != ERROR_NONE) {
        printf("shell_enhance: cannot initialize directory history\n");
        return LW_INIT_RET_ERROR;
    }

    se_delete_lock = API_SemaphoreMCreate("se_delete_lock", LW_PRIO_DEF_CEILING,
                                          SE_MUTEX_OPTION, LW_NULL);
    if (se_delete_lock == LW_OBJECT_HANDLE_INVALID) {
        printf("shell_enhance: cannot create se_delete_lock\n");
        se_cd_history_destroy();
        return LW_INIT_RET_ERROR;
    }

    registered = se_register_commands();

    if (registered <= 0) {
        printf("shell_enhance: cannot register shell keywords\n");
        API_SemaphoreMDelete(&se_delete_lock);
        se_cd_history_destroy();
        return LW_INIT_RET_ERROR;
    }

    command_registered = LW_TRUE;

    if (registered < SE_COMMAND_COUNT) {
        printf("shell_enhance: warning: only %d of %d shell keywords registered\n",
               registered, SE_COMMAND_COUNT);
    }

    /*
     * Never return a load-failure code after a keyword registration
     * succeeded: that would unload code still referenced by the shell.
     */
    return LW_INIT_RET_UNLOAD_DISALLOW;
}

VOID module_exit(VOID)
{
    if (command_registered) {
        /* Normal unload is refused by the loader.  A registered shell
         * callback continues to use module state and code
         * until system restart.
         */
        return;
    }

    if (se_delete_lock != LW_OBJECT_HANDLE_INVALID) {
        API_SemaphoreMDelete(&se_delete_lock);
    }
    se_cd_history_destroy();
}
