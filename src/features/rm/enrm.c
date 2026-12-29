/*********************************************************************************************************
**
**                                    shell_enhance - enhanced shell commands
**
**  File      : enrm.c
**  Purpose   : "enrm" - a safer recursive "rm" for the SylixOS tiny shell.
**
**  Usage     : enrm [-r] [-f] [-v] [--allow-top] [--] path ...
**
**    -r, -R, --recursive   remove directories and their contents recursively;
**                          without it a directory is rejected
**    -f, --force           ignore ENOENT only (missing paths); every other
**                          error is still reported and counted as a failure
**    -v, --verbose         print "removed '<path>'" for each entry removed
**        --allow-top       allow removing an entry whose parent directory is "/"
**    -h, --help            show usage and return 0
**    --                    end option parsing (remaining arguments are paths)
**
**  Return codes:
**    0  all requested paths were removed (or were already absent with -f)
**    1  at least one operational error occurred
**    2  argument/usage error, returned before any filesystem change
**
**  Safety notes:
**    - The PARENT is resolved physically with a readlink() component walk
**      (POSIX semantics: intermediate symlinks and '..' are resolved against
**      the real filesystem).  The literal basename is appended afterwards, so
**      a symlink in the final position is unlinked, never followed.  This
**      intentionally differs from Base _PathCondense()'s lexical '..'
**      handling: with l -> /, "/apps/l/../victim" denotes "/victim".
**    - Operands, readlink() targets, and recursive directory-entry names
**      containing '\' are rejected.  _PathCondense() treats both '/' and '\'
**      as separators and rewrites '\' to '/', so accepting such a path would
**      let the kernel re-interpret it after these guards.
**    - Components of three or more dots are rejected.  _PathCondense()
**      interprets them as '..'.
**    - "/" is never removable.  An entry directly below "/" requires
**      --allow-top.
**    - The current working directory and any ancestor of it are never removed.
**      Protection is both lexical and physical (st_dev/st_ino); the cwd is
**      first resolved to a physical path with a readlink() component walk so
**      ancestors hidden behind symlinks are caught as well.
**    - Every entry is examined with lstat(); only a real directory is
**      recursed into, everything else (including symlinks) is unlinked.
**      A trailing '/' requires the final entry itself to be a directory.
**    - One path buffer is allocated per se_enrm() invocation and shared by
**      all recursion levels, so recursive frames stay small.
**    - Directory children are snapshotted on the heap and the DIR is closed
**      before recursion, so at most one directory handle is open at a time.
**    - Concurrent invocations are serialized with se_delete_lock.
**
**  Notes:
**    - Shell callbacks execute in the calling shell thread.
**    - No fd-relative (openat) operations are used; a hostile process that can
**      replace a directory component between lstat() and unlink()/opendir()
**      could redirect the operation (classic TOCTOU).  This matches the
**      capability of the rest of the SylixOS shell utilities.
**
*********************************************************************************************************/

#include "shell_enhance.h"
#include "enrm_help.h"

/*********************************************************************************************************
**  Internal result codes for path canonicalisation.
*********************************************************************************************************/
#define SE_CANON_OK       0
#define SE_CANON_ERROR    1
#define SE_CANON_SKIP     2

/*********************************************************************************************************
**  Snapshot node used while draining a directory.  Children are collected
**  before anything is deleted so the directory is not modified during readdir,
**  and the DIR handle can be closed before recursion.
*********************************************************************************************************/
typedef struct se_enrm_node {
    struct se_enrm_node *next;
    char                 name[];
} SE_ENRM_NODE;

/*********************************************************************************************************
**  Function   : se_enrmUsage
**  Description: print usage text to the requested stream.
*********************************************************************************************************/
static VOID se_enrmUsage (FILE *pfileOut)
{
    fprintf(pfileOut, "Usage: enrm [-r] [-f] [-v] [--allow-top] [--] path ...\n");
    fprintf(pfileOut, "  -r, -R, --recursive  remove directories and their contents recursively\n");
    fprintf(pfileOut, "  -f, --force          ignore missing paths; report all other errors\n");
    fprintf(pfileOut, "  -v, --verbose        print each path that is removed\n");
    fprintf(pfileOut, "  -h, --help           show this help\n");
    fputs(SE_ENRM_ALLOW_TOP_HELP, pfileOut);
}

static BOOL se_enrmExtraDots (CPCHAR pcComponent)
{
    size_t stDots = 0;

    while (pcComponent[stDots] == '.') {
        stDots++;
    }

    return (stDots > 2 && (pcComponent[stDots] == '\0' || pcComponent[stDots] == '/'));
}
/*********************************************************************************************************
**  Function   : se_enrmPhysPath
**  Description: Resolve an absolute directory path by walking one
**               component at a time and expanding every symbolic link with
**               readlink().  The Base's path resolver is lexical only, so an
**               intermediate symlink in the cwd string would otherwise hide
**               the real (physical) ancestors of the working directory.
**
**               pcIn       - absolute input path
**               pcOut      - output buffer for the resolved physical path
**               stOutSize  - size of pcOut
**               bCompleting - reject any remaining '..' during completion
**
**  Return     : 0 success, -1 failure (errno reflects the reason).
**
**  Note       : Non-recursive; all work buffers are on the stack.
*********************************************************************************************************/
static INT se_enrmPhysPath (CPCHAR pcIn, PCHAR pcOut, size_t stOutSize, BOOL bCompleting)
{
    struct stat statCheck;
    CHAR        cCur[SE_PATH_MAX];                                      /* resolved physical prefix */
    CHAR        cQueue[SE_PATH_MAX];                                    /* input still to process   */
    CHAR        cLink[SE_PATH_MAX];                                     /* readlink() result        */
    CHAR        cNew[SE_PATH_MAX];                                      /* candidate / new queue    */
    size_t      stInLen;
    size_t      stCurLen;
    size_t      stCompLen;
    size_t      stCandLen;
    size_t      stLinkLen;
    size_t      stRemLen;
    size_t      stPos;
    ssize_t     stRet;
    ULONG       ulIter;
    ULONG       ulLinks;
    PCHAR       pcComp;
    PCHAR       pcRemainder;
    PCHAR       pcSlash;

    if ((pcIn == LW_NULL) || (pcOut == LW_NULL) ||
        (stOutSize == 0) || (pcIn[0] != '/')) {
        errno = EINVAL;
        return (-1);
    }

    stInLen = strlen(pcIn);

    if (stInLen >= (size_t)SE_PATH_MAX) {
        errno = ENAMETOOLONG;
        return (-1);
    }

    memcpy(cQueue, pcIn, stInLen + 1);

    cCur[0] = '/';
    cCur[1] = '\0';

    stPos   = 0;
    ulIter  = 0;
    ulLinks = 0;

    for (;;) {
        ulIter++;

        if (ulIter > 1024ul) {                                          /* hard iteration bound     */
            errno = ELOOP;
            return (-1);
        }

        while (cQueue[stPos] == '/') {                                  /* skip separators          */
            stPos++;
        }

        if (cQueue[stPos] == '\0') {                                    /* no components left       */
            break;
        }

        pcComp = &cQueue[stPos];

        stCompLen = 0;
        while ((pcComp[stCompLen] != '\0') && (pcComp[stCompLen] != '/')) {
            stCompLen++;
        }

        if (stCompLen >= (size_t)SE_PATH_MAX) {                         /* component too long       */
            errno = ENAMETOOLONG;
            return (-1);
        }

        if (se_enrmExtraDots(pcComp)) {
            errno = EINVAL;
            return (-1);
        }

        if ((stCompLen == 1) && (pcComp[0] == '.')) {
            stPos += stCompLen;
            continue;
        }

        if ((stCompLen == 2) && (pcComp[0] == '.') && (pcComp[1] == '.')) {
            /* Base condenses each link target before following further
             * links. A physical walk can then reach a different parent. */
            if (bCompleting) {
                errno = EINVAL;
                return (-1);
            }
            /*
             * Pop the last component of the physical prefix.  cCur never
             * contains symlinks or ".." components, so this is a plain
             * textual pop; root stays root.
             */
            stCurLen = strlen(cCur);

            if (stCurLen > 1) {
                pcSlash = strrchr(cCur, '/');

                if (pcSlash == cCur) {
                    cCur[1] = '\0';                                     /* "/x" -> "/"              */
                } else if (pcSlash != LW_NULL) {
                    *pcSlash = '\0';
                }
            }

            stPos += stCompLen;
            continue;
        }

        /*
         * Candidate = cCur + "/" + component.  cCur is physically resolved, so
         * only the new final component can be a symbolic link.
         */
        if ((cCur[0] == '/') && (cCur[1] == '\0')) {
            stCandLen = 1 + stCompLen;

            if ((stCandLen + 1) > (size_t)SE_PATH_MAX) {
                errno = ENAMETOOLONG;
                return (-1);
            }

            cNew[0] = '/';
            memcpy(&cNew[1], pcComp, stCompLen);
            cNew[stCandLen] = '\0';

        } else {
            stCurLen  = strlen(cCur);
            stCandLen = stCurLen + 1 + stCompLen;

            if ((stCandLen + 1) > (size_t)SE_PATH_MAX) {
                errno = ENAMETOOLONG;
                return (-1);
            }

            memcpy(cNew, cCur, stCurLen);
            cNew[stCurLen] = '/';
            memcpy(&cNew[stCurLen + 1], pcComp, stCompLen);
            cNew[stCandLen] = '\0';
        }

        if (lstat(cNew, &statCheck) != 0) {
            return (-1);                                                /* cwd components must exist */
        }

        if (S_ISLNK(statCheck.st_mode)) {
            ulLinks++;

            if (ulLinks > 32ul) {
                errno = ELOOP;
                return (-1);
            }

            stRet = readlink(cNew, cLink, (size_t)(SE_PATH_MAX - 1));

            if (stRet < 0) {
                return (-1);
            }

            if (stRet >= (ssize_t)(SE_PATH_MAX - 1)) {                  /* link target truncated     */
                errno = ENAMETOOLONG;
                return (-1);
            }

            stLinkLen = (size_t)stRet;
            cLink[stLinkLen] = '\0';

            /*
             * Rootfs stores symlink targets verbatim, but every path API
             * re-runs _PathCondense(), which treats '\' as a separator and
             * rewrites it to '/'.  A target containing '\' would therefore
             * make the text path validated here differ from the path the
             * kernel later executes.  Fail closed, exactly like an operand
             * containing '\'.
             */
            if (strchr(cLink, '\\') != LW_NULL) {
                errno = EINVAL;
                return (-1);
            }

            pcRemainder = &cQueue[stPos + stCompLen];                   /* starts at '/' or '\0'    */
            stRemLen    = strlen(pcRemainder);

            if ((stLinkLen + stRemLen + 1) > (size_t)SE_PATH_MAX) {
                errno = ENAMETOOLONG;
                return (-1);
            }

            /*
             * New queue = link target + remaining components.  Build it in
             * cNew first: pcRemainder points into cQueue, so copying directly
             * into cQueue could overlap.
             */
            memcpy(cNew, cLink, stLinkLen);
            memcpy(&cNew[stLinkLen], pcRemainder, stRemLen + 1);

            if (cLink[0] == '/') {                                      /* absolute link resets root */
                cCur[0] = '/';
                cCur[1] = '\0';
            }
                                                                        /* relative: keep cCur as dir*/
            memcpy(cQueue, cNew, stLinkLen + stRemLen + 1);
            stPos = 0;
            continue;
        }

        if (!S_ISDIR(statCheck.st_mode)) {
            errno = ENOTDIR;
            return (-1);
        }

        stCandLen = strlen(cNew);
        memcpy(cCur, cNew, stCandLen + 1);
        stPos += stCompLen;
    }

    stCurLen = strlen(cCur);

    if ((stCurLen + 1) > stOutSize) {
        errno = ENAMETOOLONG;
        return (-1);
    }

    memcpy(pcOut, cCur, stCurLen + 1);

    return (0);
}

/* Completion handles safe leading ../ before this walk. Reject all
 * remaining backtracking, including inside nested link targets. */
BOOL se_enrmCompletionDir (CPCHAR pcAbsolute, PCHAR pcPhysical)
{
    return se_enrmPhysPath(pcAbsolute, pcPhysical, SE_PATH_MAX, LW_TRUE) == 0;
}

/*********************************************************************************************************
**  Function   : se_enrmCanon
**  Description: Build the target path from a user supplied operand.
**
**               Operands containing '\' are rejected immediately because
**               _PathCondense() treats both '/' and '\' as separators and
**               would rewrite the path after the safety checks.
**
**               The PARENT is resolved physically with se_enrmPhysPath(): an
**               absolute lexical parent is built and every intermediate
**               symlink plus '..' is resolved with POSIX semantics.  The final
**               component is appended verbatim so a symlink there is never
**               followed.  Trailing '/' characters are stripped before the
**               basename is extracted, and their directory constraint is
**               passed to the removal step.  The physical parent walk differs
**               from Base _PathCondense()'s lexical '..' handling.
**
**               Root/top-level guards and the lexical cwd fast path run on the
**               resulting physical target.  Finally, a directory target is
**               compared physically (st_dev/st_ino) with the cwd, itself
**               resolved to a physical path with the same readlink() walk, so
**               physical ancestors hidden behind symlinks are caught.
**
**               pcDst  - output buffer (SE_PATH_MAX bytes), also the walk buffer
**               pcWork - scratch buffer (SE_PATH_MAX bytes)
**               pcSrc  - operand as typed by the user
**               pbRequireDir - output flag for an operand ending in '/'
**
**  Return     : SE_CANON_OK    path built in pcDst
**               SE_CANON_ERROR failure, message already printed
**               SE_CANON_SKIP  missing path ignored because of --force
*********************************************************************************************************/
static INT se_enrmCanon (PCHAR pcDst, PCHAR pcWork, CPCHAR pcSrc,
                         BOOL bAllowTop, BOOL bForce, BOOL *pbRequireDir)
{
    struct stat stCheck;
    CHAR        cLexCwd[SE_PATH_MAX];
    CHAR        cAbsParent[SE_PATH_MAX];
    CHAR        cPhysCwd[SE_PATH_MAX];
    size_t      stLen;
    size_t      stBaseLen;
    size_t      stParentLen;
    size_t      stCwdLen;
    size_t      stNeed;
    size_t      i;
    CPCHAR      pcBase;
    CPCHAR      pcParent;
    PCHAR       pcSlash;
    dev_t       tDev;
    ino_t       tIno;
    BOOL        bParentRoot;
    BOOL        bFirstCwd;
    BOOL        bDirTarget;
    INT         iErrNo;

    /*
     * _PathCondense() (ioPath.c) treats both '/' and '\' as separators and
     * rewrites every '\' to '/'.  The kernel would therefore re-interpret
     * such an operand AFTER these guards, so reject it outright instead of
     * validating one spelling and executing another.
     */
    if (strchr(pcSrc, '\\') != LW_NULL) {
        fprintf(stderr, "enrm: %s: backslash path separators are not supported (use '/')\n",
                pcSrc);
        return (SE_CANON_ERROR);
    }

    stLen = strlen(pcSrc);

    if (stLen == 0) {
        fprintf(stderr, "enrm: empty path\n");
        return (SE_CANON_ERROR);
    }

    if (stLen >= (size_t)SE_PATH_MAX) {
        fprintf(stderr, "enrm: %s: path too long\n", pcSrc);
        return (SE_CANON_ERROR);
    }

    memcpy(pcWork, pcSrc, stLen + 1);

    /*
     * Keep the directory constraint separately so lstat() sees the literal
     * final entry.  A path consisting only of slashes is the root directory.
     */
    *pbRequireDir = (pcWork[stLen - 1] == '/');
    while ((stLen > 0) && (pcWork[stLen - 1] == '/')) {
        stLen--;
    }

    if (stLen == 0) {
        fprintf(stderr, "enrm: %s: refusing to remove the root directory\n", pcSrc);
        return (SE_CANON_ERROR);
    }

    pcWork[stLen] = '\0';

    /*
     * Locate the final component.  'i' is the index of the first character of
     * the basename; i == 0 means there is no '/' at all.
     */
    i = stLen;
    while ((i > 0) && (pcWork[i - 1] != '/')) {
        i--;
    }

    if (i > 0) {
        pcBase    = &pcWork[i];
        stBaseLen = stLen - i;

        if (i == 1) {
            /*
             * Parent is "/".  Use the literal so that the basename starting at
             * pcWork[1] is not destroyed.
             */
            pcParent = "/";
        } else {
            pcWork[i - 1] = '\0';
            pcParent      = pcWork;
        }
    } else {
        pcBase    = pcWork;
        stBaseLen = stLen;
        pcParent  = ".";
    }

    if ((stBaseLen == 0) || (pcBase[0] == '\0') ||
        (strcmp(pcBase, ".") == 0) || (strcmp(pcBase, "..") == 0)) {
        fprintf(stderr, "enrm: %s: refusing to remove '.' or '..'\n", pcSrc);
        return (SE_CANON_ERROR);
    }

    if (se_enrmExtraDots(pcBase)) {
        fprintf(stderr, "enrm: %s: unsupported all-dot path component\n", pcSrc);
        return (SE_CANON_ERROR);
    }

    /*
     * Snapshot the lexical cwd early.  pcWork holds the mutable operand copy,
     * so a separate buffer is used; this snapshot also feeds the lexical cwd
     * comparisons later.
     */
    if (getcwd(cLexCwd, (size_t)SE_PATH_MAX) == LW_NULL) {
        iErrNo = errno;

        if (iErrNo != 0) {
            fprintf(stderr, "enrm: %s: cannot get current directory: %s\n",
                    pcSrc, strerror(iErrNo));
        } else {
            fprintf(stderr, "enrm: %s: cannot get current directory\n", pcSrc);
        }

        return (SE_CANON_ERROR);
    }

    /*
     * Build an absolute lexical parent, then resolve it PHYSICALLY.
     *
     * The parent is resolved with se_enrmPhysPath() (POSIX semantics:
     * intermediate symbolic links and '..' are resolved against the real
     * filesystem).  Only the parent is resolved; the final component is
     * appended literally afterwards so a symlink there is unlinked, never
     * followed.
     *
     * This intentionally differs from Base _PathCondense()'s lexical '..'
     * handling.  For example, with l -> /, "/apps/l/../victim" resolves the
     * parent to "/" and operates on "/victim", not lexically condensed
     * "/apps/victim".
     */
    if (pcParent[0] == '/') {
        iErrNo = snprintf(cAbsParent, sizeof(cAbsParent), "%s", pcParent);

    } else {
        iErrNo = snprintf(cAbsParent, sizeof(cAbsParent), "%s/%s",
                          cLexCwd, pcParent);
    }

    if ((iErrNo < 0) || ((size_t)iErrNo >= sizeof(cAbsParent))) {
        fprintf(stderr, "enrm: %s: path too long\n", pcSrc);
        return (SE_CANON_ERROR);
    }

    errno = 0;

    if (se_enrmPhysPath(cAbsParent, pcDst, (size_t)SE_PATH_MAX, LW_FALSE) != 0) {
        iErrNo = errno;

        if (bForce && (iErrNo == ENOENT)) {
            return (SE_CANON_SKIP);
        }

        if (iErrNo != 0) {
            fprintf(stderr, "enrm: %s: %s\n", pcSrc, strerror(iErrNo));
        } else {
            fprintf(stderr, "enrm: %s: cannot resolve parent directory\n", pcSrc);
        }

        return (SE_CANON_ERROR);
    }

    stParentLen = strlen(pcDst);

    if (stParentLen == 0) {
        fprintf(stderr, "enrm: %s: cannot resolve parent directory\n", pcSrc);
        return (SE_CANON_ERROR);
    }

    bParentRoot = ((stParentLen == 1) && (pcDst[0] == '/'));

    /*
     * Length check before appending: parent + optional '/' + basename + NUL.
     */
    stNeed = stParentLen + stBaseLen + 1;
    if (pcDst[stParentLen - 1] != '/') {
        stNeed++;
    }

    if (stNeed > (size_t)SE_PATH_MAX) {
        fprintf(stderr, "enrm: %s: path too long\n", pcSrc);
        return (SE_CANON_ERROR);
    }

    if (pcDst[stParentLen - 1] != '/') {
        pcDst[stParentLen++] = '/';
    }

    memcpy(&pcDst[stParentLen], pcBase, stBaseLen + 1);

    /*
     * Defensive: the final physical target must not contain a backslash.
     * se_enrmPhysPath() rejects such symlink targets and the operand itself
     * was rejected earlier, so this should be unreachable; keep it as a
     * fail-closed assertion against future resolver changes.
     */
    if (strchr(pcDst, '\\') != LW_NULL) {
        fprintf(stderr, "enrm: %s: resolved path contains a backslash\n", pcDst);
        return (SE_CANON_ERROR);
    }

    /*
     * Defensive: the canonical target must never be the root directory.
     */
    if (strcmp(pcDst, "/") == 0) {
        fprintf(stderr, "enrm: %s: refusing to remove the root directory\n", pcDst);
        return (SE_CANON_ERROR);
    }

    if (bParentRoot && !bAllowTop) {
        fprintf(stderr, "enrm: %s: refusing to remove an entry directly under / "
                        "(use --allow-top)\n", pcDst);
        return (SE_CANON_ERROR);
    }

    /*
     * Lexical fast-path check: never remove the shell's lexical working
     * directory or one of its lexical ancestors.  The physical check below
     * catches aliases this comparison cannot see.
     */
    stCwdLen = strlen(cLexCwd);
    stLen    = strlen(pcDst);

    if (strcmp(cLexCwd, pcDst) == 0) {
        fprintf(stderr, "enrm: %s: refusing to remove the current working directory\n",
                pcDst);
        return (SE_CANON_ERROR);
    }

    if ((stCwdLen > stLen) &&
        (strncmp(cLexCwd, pcDst, stLen) == 0) &&
        (cLexCwd[stLen] == '/')) {
        fprintf(stderr, "enrm: %s: refusing to remove an ancestor of the current "
                        "working directory\n", pcDst);
        return (SE_CANON_ERROR);
    }

    /*
     * Resolve the cwd to a physical path by walking its components and
     * expanding symlinks with readlink().  The lexical getcwd() string
     * cannot reveal ancestors behind a symlink: for example, with
     * cwd "/s/deep/sub" where /s/deep -> real/a, the physical grandparent
     * "/s/real" is not a lexical prefix of getcwd().  Fail closed.
     */
    if (se_enrmPhysPath(cLexCwd, cPhysCwd, (size_t)SE_PATH_MAX, LW_FALSE) != 0) {
        fprintf(stderr, "enrm: %s: cannot resolve current directory physically\n",
                pcDst);
        return (SE_CANON_ERROR);
    }

    /*
     * Physical identity check (symlinked cwd).
     *
     * Compare the target against the PHYSICAL cwd and every ancestor obtained
     * by truncating that physical path.  stat() follows symlinks, so any real
     * ancestor of the working directory is caught even when the symlink
     * target path is not itself a lexical prefix of getcwd().  The target is
     * examined with lstat(); only a directory target is compared.
     */
    bDirTarget = LW_FALSE;

    if ((lstat(pcDst, &stCheck) == 0) && S_ISDIR(stCheck.st_mode)) {
        tDev       = stCheck.st_dev;
        tIno       = stCheck.st_ino;
        bDirTarget = LW_TRUE;
    }

    if (bDirTarget) {
        memcpy(pcWork, cPhysCwd, strlen(cPhysCwd) + 1);
        bFirstCwd = LW_TRUE;

        for (;;) {
            if ((stat(pcWork, &stCheck) == 0) &&
                (stCheck.st_dev == tDev) &&
                (stCheck.st_ino == tIno)) {
                if (bFirstCwd) {
                    fprintf(stderr, "enrm: %s: refusing to remove the current "
                                    "working directory\n", pcDst);
                } else {
                    fprintf(stderr, "enrm: %s: refusing to remove an ancestor of "
                                    "the current working directory\n", pcDst);
                }

                return (SE_CANON_ERROR);
            }

            bFirstCwd = LW_FALSE;
            pcSlash   = strrchr(pcWork, '/');

            if (pcSlash == LW_NULL) {
                break;
            }

            if (pcSlash == pcWork) {
                if (pcWork[1] == '\0') {                                /* already "/" */
                    break;
                }
                pcWork[1] = '\0';                                       /* "/x" -> "/" */
            } else {
                *pcSlash = '\0';
            }
        }
    }

    return (SE_CANON_OK);
}
/*********************************************************************************************************
**  Function   : se_enrmRemove
**  Description: Remove one filesystem entry, recursing into directories when
**               allowed.  pcPath is the shared walk buffer.
**
**  Return     : 0 success, 1 failure.
*********************************************************************************************************/
static INT se_enrmRemove (PCHAR pcPath, struct stat *pstat, INT iDepth,
                          BOOL bRequireDir, BOOL bRecursive, BOOL bForce, BOOL bVerbose)
{
    DIR           *pdir;
    struct dirent *pde;
    SE_ENRM_NODE  *phead = LW_NULL;
    SE_ENRM_NODE  *ptail = LW_NULL;
    SE_ENRM_NODE  *pnode;
    SE_ENRM_NODE  *pnext;
    size_t         stBaseLen;
    size_t         stNameLen;
    size_t         stNeed;
    INT            iErrNo;
    INT            iEofErr;
    INT            iResult = 0;
    BOOL           bBusy;
    BOOL           bOOM;

    /*
     * Every path API re-runs _PathCondense(), which treats '\' as a separator
     * and rewrites it to '/'.  A directory entry name returned by an external
     * filesystem (NFS, a mounted YAFFS image, ...) can legally contain '\'
     * even though the local VFS cannot create such a name.  If such a name
     * were appended to pcPath, the kernel would execute a different path than
     * the one checked here and could delete outside the target tree.  Refuse
     * before lstat/opendir/unlink/rmdir; this covers the top-level target and
     * every recursive child.
     */
    if (strchr(pcPath, '\\') != LW_NULL) {
        fprintf(stderr, "enrm: %s: refusing path containing '\\'\n", pcPath);
        return (1);
    }

    /*
     * pstat is a single heap buffer owned by se_enrm() and shared by every
     * recursion level.  The mode is consumed before any recursive call, so a
     * child clobbering the buffer is harmless.  This keeps the recursive frame
     * small (no per-frame struct stat or path array on the shell stack).
     */
    if (lstat(pcPath, pstat) != 0) {
        iErrNo = errno;

        if (bForce && (iErrNo == ENOENT)) {
            return (0);
        }

        fprintf(stderr, "enrm: %s: %s\n", pcPath, strerror(iErrNo));
        return (1);
    }

    if (!S_ISDIR(pstat->st_mode)) {
        if (bRequireDir) {
            fprintf(stderr, "enrm: %s/: %s\n", pcPath, strerror(ENOTDIR));
            return (1);
        }

        /*
         * Never traverse a symlink or a non-directory: unlink the entry itself.
         * Mirror the builtin "rm" and refuse to unlink a busy regular file
         * unless --force was given.
         */
        if (!bForce && S_ISREG(pstat->st_mode)) {
            bBusy = LW_FALSE;
            (VOID)fisbusy(pcPath, &bBusy);

            if (bBusy) {
                fprintf(stderr, "enrm: %s: the target file is being used!\n", pcPath);
                return (1);
            }
        }

        if (unlink(pcPath) != 0) {
            iErrNo = errno;

            if (bForce && (iErrNo == ENOENT)) {
                return (0);
            }

            fprintf(stderr, "enrm: %s: %s\n", pcPath, strerror(iErrNo));
            return (1);
        }

        if (bVerbose) {
            printf("removed '%s'\n", pcPath);
        }

        return (0);
    }

    /*
     * It is a real directory.  Removing it requires -r.
     */
    if (!bRecursive) {
        fprintf(stderr, "enrm: %s: is a directory (use -r)\n", pcPath);
        return (1);
    }

    if (iDepth >= SE_MAX_DEPTH) {
        fprintf(stderr, "enrm: %s: maximum directory depth (%d) exceeded\n",
                pcPath, (INT)SE_MAX_DEPTH);
        return (1);
    }

    pdir = opendir(pcPath);
    if (pdir == LW_NULL) {
        iErrNo = errno;

        if (bForce && (iErrNo == ENOENT)) {
            return (0);
        }

        fprintf(stderr, "enrm: %s: %s\n", pcPath, strerror(iErrNo));
        return (1);
    }

    /*
     * Snapshot the children before deleting anything.  Some Base filesystems
     * (e.g. rootfs) index directory entries by position, so deleting during
     * readdir() can skip entries.  Snapshotting also lets us close the DIR
     * before recursing, keeping at most one directory handle open at a time.
     */
    iEofErr = 0;
    bOOM    = LW_FALSE;

    for (;;) {
        errno = 0;
        pde   = readdir(pdir);

        if (pde == LW_NULL) {
            iEofErr = errno;                                            /* capture immediately */
            break;
        }

        if ((strcmp(pde->d_name, ".") == 0) ||
            (strcmp(pde->d_name, "..") == 0)) {
            continue;
        }

        stNameLen = strlen(pde->d_name);
        pnode     = (SE_ENRM_NODE *)malloc(sizeof(SE_ENRM_NODE) + stNameLen + 1);

        if (pnode == LW_NULL) {
            bOOM = LW_TRUE;
            break;
        }

        memcpy(pnode->name, pde->d_name, stNameLen + 1);
        pnode->next = LW_NULL;

        if (ptail == LW_NULL) {
            phead = pnode;
        } else {
            ptail->next = pnode;
        }
        ptail = pnode;
    }

    if (bOOM) {
        while (phead != LW_NULL) {
            pnext = phead->next;
            free(phead);
            phead = pnext;
        }

        (VOID)closedir(pdir);
        fprintf(stderr, "enrm: %s: out of memory\n", pcPath);
        return (1);
    }

    /*
     * Normal EOF is reported by this Base either as errno == 0 or as ENOENT
     * (rootfs sets ENOENT when the list is exhausted).  Anything else is a
     * real readdir failure.
     */
    if ((iEofErr != 0) && (iEofErr != ENOENT)) {
        iErrNo = iEofErr;

        while (phead != LW_NULL) {
            pnext = phead->next;
            free(phead);
            phead = pnext;
        }

        (VOID)closedir(pdir);
        fprintf(stderr, "enrm: %s: %s\n", pcPath, strerror(iErrNo));
        return (1);
    }

    stBaseLen = strlen(pcPath);

    /*
     * Close the directory before recursing: only one DIR is open at a time.
     * If it cannot be closed, do not recurse (that would risk leaking handles)
     * and do not rmdir; report the failure for this subtree.
     */
    if (closedir(pdir) != 0) {
        iErrNo = errno;

        while (phead != LW_NULL) {
            pnext = phead->next;
            free(phead);
            phead = pnext;
        }

        if (iErrNo != 0) {
            fprintf(stderr, "enrm: %s: %s\n", pcPath, strerror(iErrNo));
        } else {
            fprintf(stderr, "enrm: %s: cannot close directory\n", pcPath);
        }

        return (1);
    }

    for (pnode = phead; pnode != LW_NULL; pnode = pnext) {
        pnext     = pnode->next;
        stNameLen = strlen(pnode->name);

        /*
         * Append "/name" in place.  On overflow, report and skip the entry so
         * the rest of the tree is still processed.
         */
        stNeed = stBaseLen + 1 + stNameLen + 1;

        if (se_enrmExtraDots(pnode->name)) {
            fprintf(stderr, "enrm: %s/%s: unsupported all-dot path component\n",
                    pcPath, pnode->name);
            iResult = 1;

        } else if (stNeed > (size_t)SE_PATH_MAX) {
            fprintf(stderr, "enrm: %s/%s: path too long\n", pcPath, pnode->name);
            iResult = 1;

        } else {
            pcPath[stBaseLen] = '/';
            memcpy(&pcPath[stBaseLen + 1], pnode->name, stNameLen + 1);

            if (se_enrmRemove(pcPath, pstat, iDepth + 1, LW_FALSE, bRecursive,
                              bForce, bVerbose) != 0) {
                iResult = 1;
            }

            pcPath[stBaseLen] = '\0';
        }

        free(pnode);
    }

    phead = LW_NULL;

    if (rmdir(pcPath) != 0) {
        iErrNo = errno;

        /*
         * ENOENT + --force means the directory is already gone: stay quiet and
         * leave iResult untouched so an earlier child failure is preserved.
         */
        if (!(bForce && (iErrNo == ENOENT))) {
            fprintf(stderr, "enrm: %s: %s\n", pcPath, strerror(iErrNo));
            iResult = 1;
        }

    } else if (bVerbose) {
        printf("removed '%s'\n", pcPath);
    }

    return (iResult);
}
/*********************************************************************************************************
**  Function   : se_enrm
**  Description: enhanced "rm" command.
**  Arguments  : argc, argv - standard command-line arguments.
**  Return     : 0 success, 1 operational failure, 2 argument error.
*********************************************************************************************************/
INT se_enrm (INT argc, PCHAR argv[])
{
    PCHAR        pcPath     = LW_NULL;
    PCHAR        pcWork     = LW_NULL;
    struct stat *pstat      = LW_NULL;
    PCHAR        pcArg;
    PCHAR        pcOpt;
    INT          i;
    INT          iResult    = 0;
    INT          iCanon;
    BOOL         bRecursive = LW_FALSE;
    BOOL         bForce     = LW_FALSE;
    BOOL         bVerbose   = LW_FALSE;
    BOOL         bAllowTop  = LW_FALSE;
    BOOL         bHelp      = LW_FALSE;
    BOOL         bEndOpts   = LW_FALSE;
    BOOL         bHavePath  = LW_FALSE;
    BOOL         bRequireDir;

    /*
     * Serialize concurrent deletions.  Every return path below posts the lock.
     */
    if (API_SemaphoreMPend(se_delete_lock, LW_OPTION_WAIT_INFINITE) != (ULONG)ERROR_NONE) {
        fprintf(stderr, "enrm: failed to acquire the delete lock\n");
        return (1);
    }

    /*
     * One shared walk buffer plus one scratch buffer for the whole invocation.
     * Recursive frames never allocate path storage.
     */
    pcPath = (PCHAR)malloc((size_t)SE_PATH_MAX);
    pcWork = (PCHAR)malloc((size_t)SE_PATH_MAX);
    pstat  = (struct stat *)malloc(sizeof(struct stat));

    if ((pcPath == LW_NULL) || (pcWork == LW_NULL) || (pstat == LW_NULL)) {
        fprintf(stderr, "enrm: out of memory\n");
        iResult = 1;
        goto __exit;
    }

    /*
     * Pass 1: validate every option before touching the filesystem.
     */
    if ((argv != LW_NULL) && (argc > 0)) {
        for (i = 1; i < argc; i++) {
            pcArg = argv[i];

            if (pcArg == LW_NULL) {
                fprintf(stderr, "enrm: invalid argument list\n");
                iResult = 2;
                goto __exit;
            }

            if (!bEndOpts && (pcArg[0] == '-') && (pcArg[1] != '\0')) {
                if (strcmp(pcArg, "--") == 0) {
                    bEndOpts = LW_TRUE;
                    continue;
                }

                if (pcArg[1] == '-') {                                  /* long option  */
                    if (strcmp(pcArg, "--recursive") == 0) {
                        bRecursive = LW_TRUE;

                    } else if (strcmp(pcArg, "--force") == 0) {
                        bForce = LW_TRUE;

                    } else if (strcmp(pcArg, "--verbose") == 0) {
                        bVerbose = LW_TRUE;

                    } else if (strcmp(pcArg, "--allow-top") == 0) {
                        bAllowTop = LW_TRUE;

                    } else if (strcmp(pcArg, "--help") == 0) {
                        bHelp = LW_TRUE;

                    } else {
                        fprintf(stderr, "enrm: unknown option '%s'\n", pcArg);
                        se_enrmUsage(stderr);
                        iResult = 2;
                        goto __exit;
                    }

                } else {                                                /* short options */
                    for (pcOpt = &pcArg[1]; *pcOpt != '\0'; pcOpt++) {
                        switch (*pcOpt) {
                        case 'r':
                        case 'R':
                            bRecursive = LW_TRUE;
                            break;

                        case 'f':
                            bForce = LW_TRUE;
                            break;

                        case 'v':
                            bVerbose = LW_TRUE;
                            break;

                        case 'h':
                            bHelp = LW_TRUE;
                            break;

                        default:
                            fprintf(stderr, "enrm: unknown option '-%c'\n", *pcOpt);
                            se_enrmUsage(stderr);
                            iResult = 2;
                            goto __exit;
                        }
                    }
                }

            } else {
                bHavePath = LW_TRUE;
            }
        }
    }

    if (bHelp) {
        se_enrmUsage(stdout);
        iResult = 0;
        goto __exit;
    }

    if (!bHavePath) {
        fprintf(stderr, "enrm: missing operand\n");
        se_enrmUsage(stderr);
        iResult = 2;
        goto __exit;
    }

    /*
     * Pass 2: process the operands.  Pass 1 proved that every option-looking
     * token before "--" is valid, so option tokens can simply be skipped here.
     */
    bEndOpts = LW_FALSE;

    for (i = 1; i < argc; i++) {
        pcArg = argv[i];

        if (!bEndOpts && (pcArg[0] == '-') && (pcArg[1] != '\0')) {
            if (strcmp(pcArg, "--") == 0) {
                bEndOpts = LW_TRUE;
            }
            continue;
        }

        iCanon = se_enrmCanon(pcPath, pcWork, pcArg, bAllowTop, bForce, &bRequireDir);

        if (iCanon == SE_CANON_SKIP) {
            continue;
        }

        if (iCanon != SE_CANON_OK) {
            iResult = 1;
            continue;
        }

        if (se_enrmRemove(pcPath, pstat, 0, bRequireDir, bRecursive, bForce, bVerbose) != 0) {
            iResult = 1;
        }
    }

__exit:
    if (pcPath != LW_NULL) {
        free(pcPath);
    }

    if (pcWork != LW_NULL) {
        free(pcWork);
    }

    if (pstat != LW_NULL) {
        free(pstat);
    }

    (VOID)API_SemaphoreMPost(se_delete_lock);

    return (iResult);
}
/*********************************************************************************************************
**  END
*********************************************************************************************************/
