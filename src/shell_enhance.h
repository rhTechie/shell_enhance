#ifndef SHELL_ENHANCE_H
#define SHELL_ENHANCE_H

#define __SYLIXOS_KERNEL
#include <SylixOS.h>
#include <module.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>

#define SE_PATH_MAX   (MAX_FILENAME_LENGTH)
#define SE_MAX_DEPTH  (128)

#define SE_NOTE_MODE  1
#define SE_NOTE_PS_LO 2
#define SE_NOTE_PS_HI 3

#define SE_MODE_MAGIC 0x53454D4FUL   /* 'SEMO' */

#define SE_PS_COLOR_SIZE 12

typedef struct {
    uid_t uid;
    gid_t gid;
    CHAR  user[MAX_FILENAME_LENGTH];
    CHAR  ps_color[SE_PS_COLOR_SIZE];
    CHAR  dir_color[SE_PS_COLOR_SIZE];
    CHAR  nor_color[SE_PS_COLOR_SIZE];
} SE_TSHELL_PROMPT_CTX;

extern LW_OBJECT_HANDLE se_delete_lock;

INT se_cd_history_init(VOID);
VOID se_cd_history_destroy(VOID);
INT se_cd_change(CPCHAR path);
INT se_encd(INT argc, PCHAR argv[]);
INT se_enrm(INT argc, PCHAR argv[]);
INT se_enhelp(INT argc, PCHAR argv[]);
INT se_enmode(INT argc, PCHAR argv[]);
INT se_find(INT argc, PCHAR argv[]);
INT se_find_shell(INT argc, PCHAR argv[]);
INT se_grep(INT argc, PCHAR argv[]);
INT se_grep_shell(INT argc, PCHAR argv[]);
INT se_run_worker(const char *name, INT (*run)(PVOID), PVOID data);
INT se_run_command(INT (*command)(INT, PCHAR []), INT argc, PCHAR argv[], INT failure);
INT se_ensh(INT argc, PCHAR argv[]);
INT se_cd_wrapper(INT argc, PCHAR argv[]);
INT se_rm_wrapper(INT argc, PCHAR argv[]);

BOOL se_mode_on(VOID);

#endif
