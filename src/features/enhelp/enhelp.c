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
    puts("  find [path ...] [-name pattern] [-type type] [-maxdepth N] [-print]");
    puts("      find filesystem entries (find --help)");
    puts("  grep [options] pattern [file ...]");
    puts("      filter lines from files or standard input (grep --help)");
    puts("  ensh 'command [| command] [; command | && command | || command]'");
    puts("      run assignments and commands with |, ;, && and || (ensh --help)");
    puts("      example: ensh 'A=1; B=2'");
    puts("");
    puts("In enhanced mode, the built-in 'cd' and 'rm' commands use the encd and");
    puts("enrm semantics described above.");

    return 0;
}
