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
**    1  chdir / home-lookup / session state failure
**    2  argument error (more than one argument, before any state change)
**
**  Notes:
**    - Shell keyword callbacks execute in the calling shell thread, so chdir()
**      changes the working directory of that shell only.
**    - Each shell thread owns its previous-directory slot. Both cd and encd
**      update that slot, and changing the mode leaves the history available.
**
*********************************************************************************************************/

#include "shell_enhance.h"
#include <pthread.h>

static pthread_key_t se_prev_key;
static BOOL se_prev_key_ready = LW_FALSE;

INT se_cd_history_init (VOID)
{
    INT iError = pthread_key_create(&se_prev_key, free);

    if (iError == ERROR_NONE) {
        se_prev_key_ready = LW_TRUE;
    }

    return (iError);
}

VOID se_cd_history_destroy (VOID)
{
    if (se_prev_key_ready) {
        (VOID)pthread_key_delete(se_prev_key);
        se_prev_key_ready = LW_FALSE;
    }
}

/*
 * Reserve storage before chdir() so the commit on success cannot fail.
 * Base cd() and chdir() have the same implementation.
 */
INT se_cd_change (CPCHAR pcPath)
{
    PCHAR pcPrev = pthread_getspecific(se_prev_key);
    CHAR  cOldPath[SE_PATH_MAX];
    INT   iError;

    if (pcPrev == LW_NULL) {
        pcPrev = malloc(SE_PATH_MAX);
        if (pcPrev == LW_NULL) {
            errno = ENOMEM;
            return (-1);
        }
        pcPrev[0] = '\0';

        iError = pthread_setspecific(se_prev_key, pcPrev);
        if (iError != ERROR_NONE) {
            free(pcPrev);
            errno = iError;
            return (-1);
        }
    }

    ioDefPathGet(cOldPath);
    cOldPath[SE_PATH_MAX - 1] = '\0';

    iError = chdir(pcPath);
    if (iError == ERROR_NONE) {
        memcpy(pcPrev, cOldPath, strlen(cOldPath) + 1);
    }

    return (iError);
}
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
    PCHAR    pcArg     = LW_NULL;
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
        }
    }

    if (iArgC == 1) {
        if (se_encdHome(cDest) != ERROR_NONE) {
            (VOID)snprintf(cDest, SE_PATH_MAX, "%s", "/");
        }

    } else if (bFromPrev) {
        CPCHAR pcPrev = pthread_getspecific(se_prev_key);

        if ((pcPrev == LW_NULL) || (pcPrev[0] == '\0')) {
            fprintf(stderr, "encd: no previous directory\n");
            return (1);
        }

        strcpy(cDest, pcPrev);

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
    if (se_cd_change(cDest) != ERROR_NONE) {
        iErrNo = errno;
        fprintf(stderr, "encd: %s: %s\n", cDest, strerror(iErrNo));
        return (1);
    }

    /*
     * "encd -" is bash-like: print the new absolute working directory.  Plain
     * "encd <path>" stays quiet so that scripts are not disturbed.
     */
    if (bFromPrev) {
        CHAR cNewPath[SE_PATH_MAX];

        ioDefPathGet(cNewPath);
        cNewPath[SE_PATH_MAX - 1] = '\0';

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
