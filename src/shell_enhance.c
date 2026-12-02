#define __SYLIXOS_KERNEL
#include "shell_enhance.h"

/*
 * shell_enhance: registers the "encd", "enrm", "enhelp", "enmode", "cd" and
 * "rm" shell keywords.
 *
 * The Base provides no public keyword lookup/delete API.  The loader reuses a
 * module loaded again from the same resolved path, so the static re-entry
 * guard below makes a repeated module_init() of this instance harmless.
 * Do not load renamed copies: each copy would register the same keywords.
 * Update by uploading a new file and rebooting, then loading it.
 */

LW_OBJECT_HANDLE se_prev_lock   = LW_OBJECT_HANDLE_INVALID;
LW_OBJECT_HANDLE se_delete_lock = LW_OBJECT_HANDLE_INVALID;

static BOOL command_registered = LW_FALSE;

#define SE_COMMAND_COUNT  6

#define SE_MUTEX_OPTION   (LW_OPTION_WAIT_PRIORITY  | \
                           LW_OPTION_INHERIT_PRIORITY | \
                           LW_OPTION_DELETE_SAFE      | \
                           LW_OPTION_OBJECT_GLOBAL)

/*
 * Shell usage metadata is best effort only.  Failure here must not prevent
 * the keyword itself from being registered.
 */
static VOID se_add_shell_metadata(VOID)
{
    API_TShellFormatAdd("encd", " [dir | - | --help]");
    API_TShellFormatAdd("enrm", " [-r] [-f] [-v] [--allow-top] <path> ...");
    API_TShellFormatAdd("enhelp", "");
    API_TShellFormatAdd("enmode", " [on | off | status]");
    API_TShellFormatAdd("cd", " path");
    API_TShellFormatAdd("rm", " [-f] file name");

    API_TShellHelpAdd("encd", "change directory; '-' returns to previous directory; no arg goes home\n");
    API_TShellHelpAdd("enrm", "remove files/directories; -r recursive, -f force, -v verbose, --allow-top\n");
    API_TShellHelpAdd("enhelp", "show shell_enhance command help\n");
    API_TShellHelpAdd("enmode", "enter/leave enhanced mode; cd/rm become enhanced in mode\n");
    API_TShellHelpAdd("cd", "change directory; in enhanced mode '-' returns to previous directory\n");
    API_TShellHelpAdd("rm", "remove a file; in enhanced mode supports -r/-v/--allow-top and multiple paths\n");
}

/*
 * Register the keywords in a fixed order and report how many succeeded.
 */
static INT se_register_commands(VOID)
{
    INT registered = 0;

    if (API_TShellKeywordAdd("encd", se_encd) == ERROR_NONE) {
        registered++;
    }
    if (API_TShellKeywordAdd("enrm", se_enrm) == ERROR_NONE) {
        registered++;
    }
    if (API_TShellKeywordAdd("enhelp", se_enhelp) == ERROR_NONE) {
        registered++;
    }
    if (API_TShellKeywordAdd("enmode", se_enmode) == ERROR_NONE) {
        registered++;
    }
    if (API_TShellKeywordAdd("cd", se_cd_wrapper) == ERROR_NONE) {
        registered++;
    }
    if (API_TShellKeywordAdd("rm", se_rm_wrapper) == ERROR_NONE) {
        registered++;
    }

    se_add_shell_metadata();

    return registered;
}

INT module_init(VOID)
{
    INT registered;

    if (command_registered) {
        /* Same module instance loaded again; nothing left to do. */
        return LW_INIT_RET_UNLOAD_DISALLOW;
    }

    se_prev_lock = API_SemaphoreMCreate("se_prev_lock", LW_PRIO_DEF_CEILING,
                                        SE_MUTEX_OPTION, LW_NULL);
    if (se_prev_lock == LW_OBJECT_HANDLE_INVALID) {
        printf("shell_enhance: cannot create se_prev_lock\n");
        return LW_INIT_RET_ERROR;
    }

    se_delete_lock = API_SemaphoreMCreate("se_delete_lock", LW_PRIO_DEF_CEILING,
                                          SE_MUTEX_OPTION, LW_NULL);
    if (se_delete_lock == LW_OBJECT_HANDLE_INVALID) {
        printf("shell_enhance: cannot create se_delete_lock\n");
        API_SemaphoreMDelete(&se_prev_lock);
        return LW_INIT_RET_ERROR;
    }

    registered = se_register_commands();

    if (registered <= 0) {
        printf("shell_enhance: cannot register shell keywords\n");
        API_SemaphoreMDelete(&se_delete_lock);
        API_SemaphoreMDelete(&se_prev_lock);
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
         * callback continues to own these mutexes and this module code
         * until system restart.
         */
        return;
    }

    if (se_delete_lock != LW_OBJECT_HANDLE_INVALID) {
        API_SemaphoreMDelete(&se_delete_lock);
    }
    if (se_prev_lock != LW_OBJECT_HANDLE_INVALID) {
        API_SemaphoreMDelete(&se_prev_lock);
    }
}
