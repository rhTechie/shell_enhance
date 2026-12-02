/*********************************************************************************************************
**
**                                    shell_enhance - enhanced shell commands
**
**  File      : cd.c
**  Purpose   : "cd" keyword wrapper.
**
**  When enhanced mode is OFF the wrapper reproduces the builtin "cd" command
**  (SylixOS ttinyShellFsCmd.c: __tshellFsCmdCd) byte for byte: same argument
**  handling, messages and return codes. Successful changes also update the
**  session's previous directory.
**  When enhanced mode is ON the wrapper dispatches to the enhanced
**  implementation se_encd() (encd.c).
**
**  The wrapper never performs keyword lookup itself; it calls se_encd()
**  directly, so no recursion into the shell command dispatcher can occur.
**
*********************************************************************************************************/

#include "shell_enhance.h"

/*********************************************************************************************************
**  Function   : se_cd_builtin
**  Description: faithful copy of the builtin "cd" (__tshellFsCmdCd).
**  Return     : 0 on success, negative error code on failure.
*********************************************************************************************************/
static INT se_cd_builtin (INT argc, PCHAR argv[])
{
    INT     iError;
    INT     iErrNo;
    CHAR    cPath[MAX_FILENAME_LENGTH];

    if (argc > 2) {
        fprintf(stderr, "arguments error!\n");
        return  (-ERROR_TSHELL_EPARAM);
    }

    if (argc == 1) {
        if (API_TShellGetUserHome(getuid(), cPath,
                                  MAX_FILENAME_LENGTH) == ERROR_NONE) {
            iError = se_cd_change(cPath);

        } else {
            iError = se_cd_change(PX_STR_ROOT);
        }

    } else {
        PCHAR   pcTail;

        if (argv[1][0] == '~') {
            pcTail = &argv[1][1];

            if (API_TShellGetUserHome(getuid(), cPath,
                                      MAX_FILENAME_LENGTH) < ERROR_NONE) {
                fprintf(stderr, "can not get current user home directory!\n");
                return  (-ERROR_TSHELL_EUSER);
            }
            lib_strlcat(cPath, pcTail, MAX_FILENAME_LENGTH);
            iError = se_cd_change(cPath);

        } else {
            iError = se_cd_change(argv[1]);
        }
    }

    if (iError) {
        iErrNo = errno;
        if (iErrNo == EACCES) {
            fprintf(stderr, "insufficient permissions.\n");
        } else if (iErrNo == ENOTDIR) {
            fprintf(stderr, "not a directory!\n");
        } else {
            fprintf(stderr, "cd: error: %s\n", lib_strerror(iErrNo));
        }

        return  (iError);
    }

    return  (ERROR_NONE);
}

/*********************************************************************************************************
**  Function   : se_cd_wrapper
**  Description: registered "cd" shell keyword handler.
**  Return     : se_encd() result in enhanced mode, builtin result otherwise.
*********************************************************************************************************/
INT se_cd_wrapper (INT argc, PCHAR argv[])
{
    if (se_mode_on()) {
        return  (se_encd(argc, argv));
    }

    return  (se_cd_builtin(argc, argv));
}
