/*********************************************************************************************************
**
**                                    shell_enhance - enhanced shell commands
**
**  File      : rm.c
**  Purpose   : "rm" keyword wrapper.
**
**  When enhanced mode is OFF the wrapper reproduces the builtin "rm" command
**  (SylixOS ttinyShellFsCmd.c: __tshellFsCmdRm) byte for byte: only a single
**  "-f" option and one operand are accepted, a busy target is refused, and
**  the same messages/return codes are produced.  When enhanced mode is ON the
**  wrapper dispatches to the enhanced implementation se_enrm() (enrm.c),
**  which supports -r / -f / -v, multiple paths and safety guards.
**
**  The wrapper never performs keyword lookup itself; it calls se_enrm()
**  directly, so no recursion into the shell command dispatcher can occur.
**
*********************************************************************************************************/

#include "shell_enhance.h"

/*********************************************************************************************************
**  Function   : se_rm_builtin
**  Description: faithful copy of the builtin "rm" (__tshellFsCmdRm).
**  Return     : 0 on success, negative error code on failure.
*********************************************************************************************************/
static INT se_rm_builtin (INT argc, PCHAR argv[])
{
    INT     iError;
    PCHAR   pcFile;
    BOOL    bForce = LW_FALSE;
    BOOL    bBusy  = LW_FALSE;

    if (argc == 2) {
        pcFile = argv[1];

    } else if (argc > 2) {
        if (lib_strcmp(argv[1], "-f")) {
            fprintf(stderr, "option error!\n");
            return  (-ERROR_TSHELL_EPARAM);
        }
        bForce = LW_TRUE;
        pcFile = argv[2];

    } else {
        fprintf(stderr, "arguments error!\n");
        return  (-ERROR_TSHELL_EPARAM);
    }

    if (!bForce) {
        fisbusy(pcFile, &bBusy);
        if (bBusy) {
            fprintf(stderr, "the target file is being used!\n");
            return  (PX_ERROR);
        }
    }

    iError = unlink(pcFile);
    if (iError) {
        if (API_GetLastError() == ENOENT) {
            fprintf(stderr, "file does not exist!\n");
        } else {
            fprintf(stderr, "can not remove this file, error: %s\n", lib_strerror(errno));
        }
    }

    return  (iError);
}

/*********************************************************************************************************
**  Function   : se_rm_wrapper
**  Description: registered "rm" shell keyword handler.
**  Return     : se_enrm() result in enhanced mode, builtin result otherwise.
*********************************************************************************************************/
INT se_rm_wrapper (INT argc, PCHAR argv[])
{
    if (se_mode_on()) {
        return  (se_enrm(argc, argv));
    }

    return  (se_rm_builtin(argc, argv));
}
