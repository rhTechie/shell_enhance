/*********************************************************************************************************
**
**                                    shell_enhance - enhanced shell commands
**
**  File      : encd.c
**  Purpose   : "encd" - an enhanced "cd" with a previous-directory slot.
**
**  Usage     : encd [path | -]
**
**    encd             change to the current user's home directory
**                     (falls back to "/" when the home lookup fails,
**                      matching the behaviour of the builtin "cd")
**    encd -           change back to the previous working directory and
**                     print the new absolute working directory
**    encd <path>      change to <path> (relative or absolute, no output)
**    encd ~           change to the current user's home directory
**    encd ~/sub/path  change to <home>/sub/path
**    encd -h|--help   show usage and return 0
**
**  Return codes:
**    0  success
**    1  chdir / home-lookup / locking failure
**    2  argument error (more than one argument, before any state change)
**
**  Notes:
**    - Shell keyword callbacks execute in the calling shell thread, so chdir()
**      changes the working directory of that shell only.
**    - The previous-directory state below is deliberately MODULE-GLOBAL.  It is
**      shared by every shell/thread that invokes this module: "encd -" history
**      is one slot for the whole module, not one slot per tty.  Two shells can
**      therefore overwrite each other's remembered directory.  This is
**      intentional and documented here.
**
*********************************************************************************************************/

#include "shell_enhance.h"

/*********************************************************************************************************
**  Previous-directory state (module-global, shared by all shells - see note above).
**  Protected by se_prev_lock.  Never hold se_prev_lock across chdir() or a
**  user-home lookup.
*********************************************************************************************************/
static CHAR se_prev_path[SE_PATH_MAX];
static BOOL se_prev_valid = LW_FALSE;

/*********************************************************************************************************
**  Function   : se_encdUsage
**  Description: print usage text.
*********************************************************************************************************/
static VOID se_encdUsage (FILE *pfileOut)
{
    fprintf(pfileOut, "Usage: encd [path | -]\n");
    fprintf(pfileOut, "  encd             change to the current user's home directory\n");
    fprintf(pfileOut, "  encd -           change to the previous working directory\n");
    fprintf(pfileOut, "  encd <path>      change to <path> ('~' and '~/' are expanded)\n");
    fprintf(pfileOut, "  encd -h|--help   show this help\n");
}
/*********************************************************************************************************
**  Function   : se_encdPrevLock
**  Description: acquire se_prev_lock.  Returns ERROR_NONE on success, -1 on failure
**               (an error has already been printed).
*********************************************************************************************************/
static INT se_encdPrevLock (VOID)
{
    ULONG ulError = API_SemaphoreMPend(se_prev_lock, LW_OPTION_WAIT_INFINITE);

    if (ulError != (ULONG)ERROR_NONE) {
        fprintf(stderr, "encd: failed to lock previous-directory state (error %lu)\n",
                (unsigned long)ulError);
        return (-1);
    }

    return (ERROR_NONE);
}
/*********************************************************************************************************
**  Function   : se_encdPrevUnlock
**  Description: release se_prev_lock.
*********************************************************************************************************/
static VOID se_encdPrevUnlock (VOID)
{
    (VOID)API_SemaphoreMPost(se_prev_lock);
}
/*********************************************************************************************************
**  Function   : se_encdHome
**  Description: fetch the current user's home directory.  pcHome must point to
**               a buffer of SE_PATH_MAX bytes.  Returns ERROR_NONE on success.
*********************************************************************************************************/
static INT se_encdHome (PCHAR pcHome)
{
    if (API_TShellGetUserHome(getuid(), pcHome, SE_PATH_MAX) != ERROR_NONE) {
        return (-1);
    }

    pcHome[SE_PATH_MAX - 1] = '\0';

    return (ERROR_NONE);
}
/*********************************************************************************************************
**  Function   : se_encd
**  Description: enhanced "cd" command.
**  Arguments  : argc, argv - standard command-line arguments.
**  Return     : 0 success, 1 failure, 2 argument error.
*********************************************************************************************************/
INT se_encd (INT argc, PCHAR argv[])
{
    INT      iArgC;
    INT      iLen;
    INT      iErrNo;
    BOOL     bFromPrev = LW_FALSE;
    BOOL     bShowPath = LW_FALSE;
    PCHAR    pcArg     = LW_NULL;
    CHAR     cOldPath[SE_PATH_MAX];
    CHAR     cNewPath[SE_PATH_MAX];
    CHAR     cDest[SE_PATH_MAX];

    /*
     * Defensive normalisation: a NULL argv or a non-positive argc is treated
     * as "no argument" (go to home).
     */
    if ((argv == LW_NULL) || (argc < 1)) {
        iArgC = 1;
    } else {
        iArgC = argc;
    }

    if (iArgC > 2) {
        se_encdUsage(stderr);
        return (2);
    }

    if (iArgC == 2) {
        pcArg = argv[1];

        if (pcArg == LW_NULL) {
            se_encdUsage(stderr);
            return (2);
        }
    }

    /*
     * Validate options before touching any state.
     */
    if (pcArg != LW_NULL) {
        if ((strcmp(pcArg, "-h") == 0) || (strcmp(pcArg, "--help") == 0)) {
            se_encdUsage(stdout);
            return (0);
        }

        if (strcmp(pcArg, "-") == 0) {
            bFromPrev = LW_TRUE;
            bShowPath = LW_TRUE;
        }
    }

    /*
     * Capture the old working directory FIRST (per-shell IO environment).
     */
    ioDefPathGet(cOldPath);
    cOldPath[SE_PATH_MAX - 1] = '\0';

    /*
     * Resolve the destination string.  The previous-directory slot is read and
     * released before chdir(); user-home lookup likewise happens unlocked.
     */
    if (iArgC == 1) {
        if (se_encdHome(cDest) != ERROR_NONE) {
            (VOID)snprintf(cDest, SE_PATH_MAX, "%s", "/");
        }

    } else if (bFromPrev) {
        if (se_encdPrevLock() != ERROR_NONE) {
            return (1);
        }

        if ((se_prev_valid != LW_TRUE) || (se_prev_path[0] == '\0')) {
            se_encdPrevUnlock();
            fprintf(stderr, "encd: no previous directory\n");
            return (1);
        }

        iLen = snprintf(cDest, SE_PATH_MAX, "%s", se_prev_path);

        se_encdPrevUnlock();

        if ((iLen < 0) || (iLen >= SE_PATH_MAX)) {
            fprintf(stderr, "encd: previous directory path too long\n");
            return (1);
        }

    } else if (pcArg[0] == '~') {
        if ((pcArg[1] == '\0') || (pcArg[1] == '/')) {
            if (se_encdHome(cDest) != ERROR_NONE) {
                fprintf(stderr, "encd: cannot get current user home directory\n");
                return (1);
            }

            if (pcArg[1] == '/') {
                PCHAR  pcTail     = &pcArg[1];
                size_t stHomeLen  = strlen(cDest);
                size_t stTailLen;

                if ((stHomeLen > 0) && (cDest[stHomeLen - 1] == '/')) {
                    pcTail++;                                           /*  avoid "//" after home      */
                }

                stTailLen = strlen(pcTail);

                if ((stHomeLen + stTailLen) >= (size_t)SE_PATH_MAX) {
                    fprintf(stderr, "encd: path too long: %s\n", pcArg);
                    return (1);
                }

                (VOID)snprintf(cDest + stHomeLen, (size_t)(SE_PATH_MAX - stHomeLen),
                               "%s", pcTail);
            }

        } else {
            fprintf(stderr, "encd: %s: ~user expansion is not supported\n", pcArg);
            return (1);
        }

    } else {
        iLen = snprintf(cDest, SE_PATH_MAX, "%s", pcArg);

        if ((iLen < 0) || (iLen >= SE_PATH_MAX)) {
            fprintf(stderr, "encd: path too long: %s\n", pcArg);
            return (1);
        }
    }

    /*
     * Perform the directory change.  On failure, previous-directory state is
     * left untouched and nothing is printed to stdout.
     */
    if (chdir(cDest) != 0) {
        iErrNo = errno;
        fprintf(stderr, "encd: %s: %s\n", cDest, strerror(iErrNo));
        return (1);
    }

    /*
     * Capture the new absolute working directory.
     */
    ioDefPathGet(cNewPath);
    cNewPath[SE_PATH_MAX - 1] = '\0';

    /*
     * Remember the old working directory for a future "encd -".
     */
    if (se_encdPrevLock() != ERROR_NONE) {
        return (1);
    }

    iLen = snprintf(se_prev_path, SE_PATH_MAX, "%s", cOldPath);

    if (iLen < 0) {
        se_prev_path[0]  = '\0';
        se_prev_valid    = LW_FALSE;
    } else {
        se_prev_path[SE_PATH_MAX - 1] = '\0';
        se_prev_valid = LW_TRUE;
    }

    se_encdPrevUnlock();

    /*
     * "encd -" is bash-like: print the new absolute working directory.  Plain
     * "encd <path>" stays quiet so that scripts are not disturbed.
     */
    if (bShowPath) {
        if (cNewPath[0] != '\0') {
            fprintf(stdout, "%s\n", cNewPath);
        } else {
            fprintf(stdout, "%s\n", cDest);
        }
    }

    return (0);
}
/*********************************************************************************************************
**  END
*********************************************************************************************************/
