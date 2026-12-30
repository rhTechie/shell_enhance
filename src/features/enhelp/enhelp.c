/*********************************************************************************************************
**
**                                    shell_enhance - enhanced shell commands
**
**  File      : enhelp.c
**  Purpose   : "enhelp" - show help for the shell_enhance command set.
**
**  Usage     : enhelp
**
**  Return codes:
**    0  always
**
**  Notes:
**    - Help text is intentionally ASCII only so it renders on any console.
**
*********************************************************************************************************/

#define __SYLIXOS_KERNEL
#include "shell_enhance.h"
#include "features/rm/enrm_help.h"

INT se_enhelp(INT argc, PCHAR argv[])
{
    (VOID)argc;
    (VOID)argv;

    puts("shell_enhance commands:");
    puts("  encd [dir|-]");
    puts("      change directory; '-' returns to previous directory; no arg goes home");
    puts("  enrm [-r] [-f] [-v] [--allow-top] <path> ...");
    puts("      remove files and directories");
    fputs(SE_ENRM_ALLOW_TOP_HELP, stdout);
    puts("  enhelp");
    puts("      show shell_enhance command help");
    puts("  enmode [on|off|status]");
    puts("      enter/leave enhanced mode; cd/rm become enhanced in mode");
    puts("  ensh FILE [ARG ...]  (alias: sh)");
    puts("      run a script with if, test, for, while and until (ensh --help)");
    puts("  find [path ...] [-name pattern] [-type type] [-maxdepth N] [-print]");
    puts("      find filesystem entries (find --help)");
    puts("  grep [options] pattern [file ...]");
    puts("      filter lines from files or standard input (grep --help)");
    puts("");
    puts("In enmode, type commands directly. Tab completes commands and paths.");
    puts("  A=1; B=2");
    puts("  find /apps/ -type f | grep -q .ko && echo found || echo missing");
    puts("Pipes use /tmp for finite output. Supported commands:");
    puts("  cat FILE, dmesg, echo, find, grep, ls, lsmod, ps, pwd");
    puts("Type enmode off or press Ctrl-D to return to TinyShell.");
    puts("In enhanced mode, the built-in 'cd' and 'rm' commands use the encd and");
    puts("enrm semantics described above.");

    return 0;
}
