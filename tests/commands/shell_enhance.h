#ifndef SHELL_ENHANCE_H
#define SHELL_ENHANCE_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>

#ifdef SE_TEST_LOGICAL_CWD
char *test_getcwd(char *buf, size_t size);
#define getcwd test_getcwd
#endif

typedef void *PVOID;
typedef int INT;
typedef int BOOL;
typedef char *PCHAR;
typedef const char *CPCHAR;
typedef unsigned long ULONG;
typedef void VOID;
#define LW_TRUE 1
#define LW_FALSE 0
#define SE_PATH_MAX 513
#define SE_MAX_DEPTH 128
BOOL se_enrmCompletionDir(CPCHAR absolute, PCHAR physical);
/* Completion uses enrm's path walker only. Never enter deletion code. */
#define API_SemaphoreMPend(lock, timeout) (abort(), 1UL)
#define API_SemaphoreMPost(lock) abort()
#define fisbusy(path, busy) abort()
INT se_find(INT argc, PCHAR argv[]);
INT se_grep(INT argc, PCHAR argv[]);
INT se_grep_shell(INT argc, PCHAR argv[]);
INT se_run_worker(const char *name, INT (*run)(PVOID), PVOID data);
INT se_run_command(INT (*command)(INT, PCHAR []), INT argc, PCHAR argv[], INT failure);
INT se_ensh(INT argc, PCHAR argv[]);
INT se_enmode(INT argc, PCHAR argv[]);
BOOL se_mode_on(void);
int API_TShellGetUserName(uid_t uid, char *name, size_t size);

#define LW_CFG_SHELL_MAX_COMMANDLEN 512
#define LW_CFG_SHELL_MAX_PARAMNUM 128
#define LW_CFG_SHELL_MAX_VARNAMELEN 64
#define ERROR_NONE 0
#define ERROR_TSHELL_CMDNOTFUND 10
#define STD_IN 0
#define STD_OUT 1
#define FIOGETOPTIONS 0x7001
#define FIOSETOPTIONS 0x7002
#define FIOGETCC 0x7003
#define FIOSETCC 0x7004
#include <stdio_ext.h>
#define fpurge __fpurge
#define OPT_ECHO 1
#define OPT_MON_TRAP 16
#define OPT_ABORT 32
#define OPT_LINE 64
typedef int LW_OBJECT_HANDLE;
extern int optreset;
#define API_ThreadIdSelf() 1
#define LW_CFG_OBJECT_NAME_SIZE 64
#define __TTINY_SHELL_FORCE_ABORT "`${@_force_\x82\x93\xa4\xe0_abort_@}$`"
int API_ThreadExit(void *result);
int API_ThreadGetName(int thread, char *name);
int API_IoTaskStdGet(int thread, int slot);
void API_IoTaskStdSet(int thread, int slot, int fd);
int API_ThreadSafe(void);
int API_ThreadUnsafe(void);
int API_ThreadCleanupPush(void (*func)(void *), void *data);
void API_ThreadCleanupPop(int run);
int API_TShellExec(const char *command);
int API_TShellVarGetRt(const char *name, char *value, int size);

#define LW_NULL NULL
#define STD_ERR 2
#define LW_CFG_SHELL_THREAD_STK_SIZE 65536
#define LW_PRIO_T_SHELL 150
#define LW_CFG_SHELL_THREAD_OPTION 3
#define LW_OPTION_OBJECT_GLOBAL 4
#define LW_OBJECT_HANDLE_INVALID 0
typedef char CHAR;
typedef struct { void *arg; } LW_CLASS_THREADATTR;
#define SE_NOTE_MODE 1
#define SE_MODE_MAGIC 0x53454D4FUL
int API_ThreadSetNotePad(int thread, int slot, unsigned long value);
unsigned long API_ThreadCurNotePad(int slot);
int API_IoPrivateEnv(void);
int API_ThreadAttrBuild(LW_CLASS_THREADATTR *, size_t, int, int, void *);
int API_ThreadInit(const char *, void *(*)(void *), LW_CLASS_THREADATTR *, void *);
int API_ThreadStartEx(int, int, void **);
int API_ThreadDelete(int *, void *);
int se_find_shell(int argc, char *argv[]);
#endif
