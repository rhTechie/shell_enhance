#include "shell_enhance.h"
#include <limits.h>

typedef struct se_find_entry {
    struct se_find_entry *next;
    size_t prefix_len;
    unsigned long depth;
    char name[];
} SE_FIND_ENTRY;

typedef struct {
    const char *name_pattern;
    mode_t type;
    unsigned long max_depth;
} SE_FIND_OPTIONS;

/* A worker interrupted by Ctrl-C must not leave cleanup referring to its stack. */
typedef struct {
    DIR *dir;
    SE_FIND_ENTRY *pending;
    char path[SE_PATH_MAX];
} SE_FIND_CONTEXT;

static VOID se_find_cleanup (PVOID data)
{
    SE_FIND_CONTEXT *ctx = data;

    if (ctx->dir != NULL) {
        closedir(ctx->dir);
    }
    while (ctx->pending != NULL) {
        SE_FIND_ENTRY *entry = ctx->pending;

        ctx->pending = entry->next;
        free(entry);
    }
    free(ctx);
}

static INT se_find_usage (FILE *output)
{
    return (fprintf(output,
                    "Usage: find [path ...] [-name pattern] [-type b|c|d|f|l|p|s]\n"
                    "            [-maxdepth N] [-print]\n"
                    "Search from path (default '.') and print matching paths.\n"
                    "-name matches the basename with *, ? and [...] wildcards.\n"
                    "Only an explicit directory path ending in / follows a final symlink.\n"
                    "-maxdepth 0 checks only the starting paths.\n") < 0);
}

static mode_t se_find_type (const char *arg)
{
    if (arg[0] == '\0' || arg[1] != '\0') {
        return (0);
    }

    switch (arg[0]) {
    case 'b': return (S_IFBLK);
    case 'c': return (S_IFCHR);
    case 'd': return (S_IFDIR);
    case 'f': return (S_IFREG);
    case 'l': return (S_IFLNK);
    case 'p': return (S_IFIFO);
    case 's': return (S_IFSOCK);
    default:  return (0);
    }
}

static INT se_find_parse (INT argc, PCHAR argv[], SE_FIND_OPTIONS *options)
{
    /*
     * -name and -type are single-use: a second occurrence of either is
     * rejected as an invalid or repeated option.  Repeated -maxdepth is
     * last-wins, matching GNU find.  -print may repeat and is a no-op.
     */
    for (INT i = 0; i < argc; i++) {
        const char *option = argv[i];

        if (strcmp(option, "-print") == 0) {
            continue;
        }

        if (i + 1 == argc) {
            if (strcmp(option, "-name") == 0 ||
                strcmp(option, "-type") == 0 ||
                strcmp(option, "-maxdepth") == 0) {
                fprintf(stderr, "find: option requires an argument: %s\n", option);
            } else {
                fprintf(stderr, "find: unknown expression: %s\n", option);
            }
            return (2);
        }

        const char *value = argv[++i];

        if (strcmp(option, "-name") == 0 && options->name_pattern == NULL) {
            options->name_pattern = value;
            continue;
        }

        if (strcmp(option, "-type") == 0 && options->type == 0) {
            options->type = se_find_type(value);
            if (options->type != 0) {
                continue;
            }
        }

        if (strcmp(option, "-maxdepth") == 0 && value[0] >= '0' && value[0] <= '9') {
            char *end;
            unsigned long depth;

            errno = 0;
            depth = strtoul(value, &end, 10);
            if (errno == 0 && *end == '\0') {
                options->max_depth = depth;
                continue;
            }
        }

        fprintf(stderr, "find: invalid or repeated option: %s\n", option);
        return (2);
    }

    return (0);
}

static INT se_find_error (const char *path, INT error)
{
    fprintf(stderr, "find: %s: %s\n", path, strerror(error == 0 ? EIO : error));
    return (1);
}

/* Match one byte. Return the next pattern position or NULL on mismatch. */
static const char *se_find_match_byte (const char *pattern, unsigned char byte)
{
    if (*pattern == '?') {
        return (pattern + 1);
    }
    if (*pattern == '[') {
        const char *p = pattern + 1;
        BOOL negate = (*p == '!' || *p == '^');
        BOOL matched = LW_FALSE;

        if (negate) {
            p++;
        }
        /* A leading ']' is a member. An unclosed '[' is a literal. */
        while (*p != '\0') {
            unsigned char low, high;

            if (*p == '\\' && p[1] != '\0') {
                p++;
            }
            low = high = (unsigned char)*p++;
            if (*p == '-' && p[1] != '\0' && p[1] != ']') {
                p++;
                if (*p == '\\' && p[1] != '\0') {
                    p++;
                }
                high = (unsigned char)*p++;
            }
            if (low <= byte && byte <= high) {
                matched = LW_TRUE;
            }
            if (*p == ']') {
                return (matched != negate ? p + 1 : NULL);
            }
        }
    }
    if (*pattern == '\\' && pattern[1] != '\0') {
        pattern++;
    }
    return ((unsigned char)*pattern == byte ? pattern + 1 : NULL);
}

/*
 * Base fnmatch recursively explores every split of successive stars. Keep
 * only the most recent star, since it can absorb any additional bytes that
 * an earlier star would consume. Stack usage is independent of the pattern.
 */
static BOOL se_find_matches (const char *pattern, const char *name)
{
    const char *retry = NULL;
    const char *start = NULL;

    while (*name != '\0') {
        const char *next;

        if (*pattern == '*') {
            retry = ++pattern;
            start = name;
            continue;
        }
        next = se_find_match_byte(pattern, (unsigned char)*name);
        if (next != NULL) {
            pattern = next;
            name++;
        } else if (retry != NULL) {
            pattern = retry;
            name = ++start;
        } else {
            return (LW_FALSE);
        }
    }
    while (*pattern == '*') {
        pattern++;
    }
    return (*pattern == '\0');
}

/* SylixOS _PathCondense maps backslashes to '/' and '...' to '..'. */
static BOOL se_find_valid_root (const char *path)
{
    if (*path == '\0' || strchr(path, '\\') != NULL) {
        return (LW_FALSE);
    }
    while (*path != '\0') {
        size_t length = strcspn(path, "/");

        if (length > 2 && strspn(path, ".") == length) {
            return (LW_FALSE);
        }
        path += length;
        if (*path == '/') {
            path++;
        }
    }
    return (LW_TRUE);
}

/* Snapshot names and close the directory before processing any children. */
static INT se_find_children (SE_FIND_CONTEXT *ctx, unsigned long depth)
{
    const char *path = ctx->path;
    SE_FIND_ENTRY **tail = &ctx->pending;
    size_t prefix_len = strlen(path);
    INT result = 0;
    INT status, saved_errno;

    /* Defer restarts during ownership changes, never across the whole walk. */
    API_ThreadSafe();
    ctx->dir = opendir(path);
    saved_errno = errno;
    API_ThreadUnsafe();
    if (ctx->dir == NULL) {
        return (se_find_error(path, saved_errno));
    }

    if (path[prefix_len - 1] != '/') {
        prefix_len++;
    }

    for (;;) {
        struct dirent *child;
        SE_FIND_ENTRY *entry;
        size_t name_len;

        errno = 0;
        child = readdir(ctx->dir);
        if (child == NULL) {
            /* SylixOS rootfs reports ENOENT at end of directory. */
            if (errno != 0 && errno != ENOENT) {
                result = se_find_error(path, errno);
            }
            break;
        }

        if (strcmp(child->d_name, ".") == 0 || strcmp(child->d_name, "..") == 0) {
            continue;
        }

        name_len = strlen(child->d_name);
        /* Base treats backslashes as separators and all-dot names as '..'. */
        if (name_len == 0 || strchr(child->d_name, '/') != NULL ||
            strchr(child->d_name, '\\') != NULL || strspn(child->d_name, ".") == name_len) {
            fprintf(stderr, "find: %s: unsupported directory entry '%s'\n", path, child->d_name);
            result = 1;
            continue;
        }

        if (prefix_len + name_len >= (size_t)SE_PATH_MAX) {
            fprintf(stderr, "find: %s: entry '%s' exceeds path length limit\n", path, child->d_name);
            result = 1;
            continue;
        }

        API_ThreadSafe();
        entry = malloc(sizeof(*entry) + name_len + 1);
        if (entry != NULL) {
            entry->prefix_len = prefix_len;
            entry->depth = depth;
            memcpy(entry->name, child->d_name, name_len + 1);
            /* Keep the older siblings reachable throughout the snapshot. */
            entry->next = *tail;
            *tail = entry;
            tail = &entry->next;
        }
        API_ThreadUnsafe();
        if (entry == NULL) {
            result = se_find_error(path, ENOMEM);
            break;
        }
    }

    API_ThreadSafe();
    status = closedir(ctx->dir);
    saved_errno = errno;
    ctx->dir = NULL;
    API_ThreadUnsafe();
    if (status != 0) {
        result = se_find_error(path, saved_errno);
    }

    return (result);
}

/* A write failure stops the whole search. A path error only skips this entry. */
static INT se_find_visit (SE_FIND_CONTEXT *ctx, unsigned long depth, const SE_FIND_OPTIONS *options)
{
    struct stat info;
    PCHAR path = ctx->path;
    size_t len = strlen(path);
    size_t end = len;
    BOOL selected, require_dir;
    const char *slash, *name;
    INT status, saved_errno;

    while (end > 1 && path[end - 1] == '/') {
        end--;
    }
    /* Ignore trailing slashes for the basename, keep them for display. */
    path[end] = '\0';
    slash = strrchr(path, '/');
    name = (slash == NULL || slash[1] == '\0') ? path : slash + 1;
    /* Base can condense "." to the symlink naming the current directory
     * (e.g. /apps). Dot components must still refer to directories. */
    require_dir = end != len || !strcmp(name, ".") || !strcmp(name, "..");
    /* Base stat/lstat acquire temporary descriptors and heap storage. */
    API_ThreadSafe();
    status = require_dir ? stat(path, &info) : lstat(path, &info);
    saved_errno = errno;
    API_ThreadUnsafe();
    if (status != 0) {
        path[end] = end == len ? '\0' : '/';
        return (se_find_error(path, saved_errno));
    }

    selected = options->type == 0 || (info.st_mode & S_IFMT) == options->type;
    if (selected && options->name_pattern != NULL) {
        selected = se_find_matches(options->name_pattern, name);
    }
    if (end != len) {
        path[end] = '/';
    }
    if (require_dir && !S_ISDIR(info.st_mode)) {
        return (se_find_error(path, ENOTDIR));
    }

    if (selected && puts(path) == EOF) {
        se_find_error("output", errno);
        return (-1);
    }
    if (S_ISDIR(info.st_mode) && depth < options->max_depth) {
        return (se_find_children(ctx, depth + 1));
    }
    return (0);
}

static INT se_find_walk (SE_FIND_CONTEXT *ctx, const SE_FIND_OPTIONS *options)
{
    unsigned long depth = 0;
    INT result = 0;

    for (;;) {
        INT status = se_find_visit(ctx, depth, options);

        if (status < 0) {
            return (status);
        }
        if (status != 0) {
            result = 1;
        }
        if (ctx->pending == NULL) {
            return (result);
        }

        /* Pending siblings share their ancestor prefix with the current path. */
        SE_FIND_ENTRY *entry = ctx->pending;
        depth = entry->depth;
        ctx->path[entry->prefix_len - 1] = '/';
        strcpy(ctx->path + entry->prefix_len, entry->name);
        API_ThreadSafe();
        ctx->pending = entry->next;
        free(entry);
        API_ThreadUnsafe();
    }
}

INT se_find (INT argc, PCHAR argv[])
{
    SE_FIND_OPTIONS options = {NULL, 0, ULONG_MAX};
    INT expression = 1;
    SE_FIND_CONTEXT *ctx;
    INT result = 0;

    if (argc == 2 && (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0)) {
        return (se_find_usage(stdout) || fflush(stdout) != 0);
    }

    while (expression < argc && argv[expression][0] != '-') {
        expression++;
    }

    if (expression < argc && se_find_parse(argc - expression, &argv[expression], &options) != 0) {
        (VOID)se_find_usage(stderr);
        return (2);
    }

    API_ThreadSafe();
    ctx = calloc(1, sizeof(*ctx));
    if (ctx == NULL) {
        API_ThreadUnsafe();
        return (se_find_error("allocation", ENOMEM));
    }
    if (API_ThreadCleanupPush(se_find_cleanup, ctx) != ERROR_NONE) {
        free(ctx);
        API_ThreadUnsafe();
        fprintf(stderr, "find: cannot register command cleanup\n");
        return (1);
    }
    API_ThreadUnsafe();

    /* With no explicit roots, make one pass starting at '.'. */
    for (INT i = expression == 1 ? 0 : 1; i < expression; i++) {
        const char *root = i == 0 ? "." : argv[i];
        size_t len = strlen(root);
        INT status;

        if (len >= (size_t)SE_PATH_MAX) {
            result = se_find_error(root, ENAMETOOLONG);
            continue;
        }
        if (!se_find_valid_root(root)) {
            result = se_find_error(root, EINVAL);
            continue;
        }
        memcpy(ctx->path, root, len + 1);
        status = se_find_walk(ctx, &options);
        if (status != 0) {
            result = 1;
            if (status < 0) {
                break;
            }
        }
    }

    API_ThreadSafe();
    API_ThreadCleanupPop(LW_TRUE);
    API_ThreadUnsafe();
    if (fflush(stdout) != 0) {
        return (se_find_error("output", errno));
    }
    return (result);
}

INT se_find_shell(INT argc, PCHAR argv[])
{
    return se_run_command(se_find, argc, argv, 1);
}
