#include "enmode.h"
#include <fcntl.h>

/* The module API cannot enumerate TinyShell keywords. Keep completion
 * independent of execution: even asking for candidates never runs a command. */
static const char *const se_common_commands[] = {
    "cd", "chmod", "clear", "cmp", "cp", "date", "df", "encd", "enhelp",
    "enmode", "enrm", "ensh", "env", "exit", "free", "help", "hostname", "ifconfig",
    "insmod", "kill", "ll", "ln", "mkdir", "mount", "mv", "netstat",
    "ping", "rm", "rmdir", "rmmod", "route", "sh", "sleep", "sync", "top", "touch",
    "umount", "uname", "vars", "vi", "which", "who", NULL
};

typedef struct {
    const char *prefix;
    size_t length;
    size_t count;
    char common[SE_PATH_MAX];
    BOOL directory;
} SE_MATCHES;

/* Stream matches, retaining only the common prefix even for large directories. */
static void se_match(SE_MATCHES *m, const char *name)
{
    if (strncmp(name, m->prefix, m->length) || strlen(name) >= sizeof(m->common)) {
        return;
    }
    if (++m->count == 1) {
        strcpy(m->common, name);
        return;
    }
    if (m->count == 2) {
        printf("\n%s", m->common);
    }
    printf("  %s", name);
    size_t i = m->length;
    while (m->common[i] && m->common[i] == name[i]) {
        i++;
    }
    /* Two different UTF-8 characters can share leading bytes. */
    while (i > m->length && ((unsigned char)m->common[i] & 0xc0) == 0x80) {
        i--;
    }
    m->common[i] = '\0';
}

static BOOL se_safe_name(const char *name, char quote)
{
    /* TinyShell strips its variable markers even from quoted names.
     * Only double quotes preserve spaces through the formatter. */
    for (; *name; name++) {
        unsigned char byte = (unsigned char)*name;
        if (byte < ' ' || byte == 127 || byte >= 0xfe ||
            strchr("'\"\\$<>^", *name) || (*name == ' ' && quote != '"') ||
            (!quote && strchr(";|&", *name))) {
            return LW_FALSE;
        }
    }
    return LW_TRUE;
}

/* A leading ../ may pop a real directory, even below a link such as
 * /tmp. Never pop a link itself. Check the remaining path and all link
 * targets with enrm's physical resolver before enumerating anything. */
static BOOL se_completion_directory(const char *dir, char *physical)
{
    char absolute[SE_PATH_MAX];
    if (*dir == '/') {
        return se_enrmCompletionDir(dir, physical);
    }
    if (!getcwd(absolute, sizeof(absolute)) || absolute[0] != '/' ||
        strchr(absolute, '\\')) {
        return LW_FALSE;
    }
    while (dir[0] == '.') {
        size_t n = strcspn(dir, "/");
        if (n > 2 || (n == 2 && dir[1] != '.')) {
            break;
        }
        if (n == 2 && absolute[1]) {
            struct stat info;
            if (lstat(absolute, &info) || !S_ISDIR(info.st_mode)) {
                return LW_FALSE;
            }
            char *slash = strrchr(absolute, '/');
            slash[slash == absolute ? 1 : 0] = '\0';
        }
        dir += n;
        dir += strspn(dir, "/");
    }
    size_t used = strlen(absolute);
    size_t room = sizeof(absolute) - used;
    int n = snprintf(absolute + used, room, "/%s", dir);
    return n >= 0 && (size_t)n < room && se_enrmCompletionDir(absolute, physical);
}

static void se_match_path(SE_MATCHES *m, char *word, char quote)
{
    /* Check all parent components too. A leading '-' remains an option
     * after quote removal, even when it is followed by a slash. */
    if (word[0] == '-' || !se_safe_name(word, quote)) {
        return;
    }
    char *slash = strrchr(word, '/');
    const char *dir = ".";
    if (slash) {
        *slash = '\0';
        dir = slash == word ? "/" : word;
        m->prefix = slash + 1;
        m->length = strlen(m->prefix);
    }
    char physical[SE_PATH_MAX];
    if (!se_completion_directory(dir, physical)) {
        return;
    }
    dir = physical;
    /* Check before open: some device drivers may ignore O_DIRECTORY. */
    struct stat info;
    if (stat(dir, &info) != 0 || !S_ISDIR(info.st_mode)) {
        return;
    }
    int fd = open(dir, O_RDONLY | O_DIRECTORY | O_NONBLOCK);
    if (fd < 0) {
        return;
    }
    DIR *stream = fdopendir(fd);
    if (!stream) {
        close(fd);
        return;
    }
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(stream);
        if (!entry) {
            /* The SylixOS root filesystem can signal EOF with ENOENT. */
            if (errno && errno != ENOENT) {
                m->common[0] = '\0';
            }
            break;
        }
        const char *name = entry->d_name;
        /* Require ./ for option-like names in the current directory. */
        if ((slash || name[0] != '-') && (name[0] != '.' || m->prefix[0] == '.') &&
            name[strspn(name, ".")] && se_safe_name(name, quote)) {
            se_match(m, name);
        }
    }
    closedir(stream);
    if (m->count == 1 && m->common[0]) {
        char path[SE_PATH_MAX];
        int len = snprintf(path, sizeof(path), "%s%s%s", dir,
                           dir[strlen(dir) - 1] == '/' ? "" : "/", m->common);
        if (len < 0 || (size_t)len >= sizeof(path) || stat(path, &info)) {
            m->common[0] = '\0';
        } else {
            m->directory = S_ISDIR(info.st_mode);
        }
    }
}

/* Only the first argument of enmode selects a mode. */
static BOOL se_mode_argument(const char *stage, const char *word)
{
    const char *command = stage + strspn(stage, " \t");
    if (strncmp(command, "enmode", 6)) {
        return LW_FALSE;
    }
    const char *args = command + 6;
    return args < word && args + strspn(args, " \t") == word;
}

BOOL se_mode_complete(char *line, size_t *cursor)
{
    size_t pos = *cursor, stage = 0, start = 0;
    size_t length = strlen(line);
    BOOL command = LW_TRUE, pipeline = LW_FALSE, format_quoted = LW_FALSE;
    char quote = 0;
    char word[LW_CFG_SHELL_MAX_COMMANDLEN];

    /* Unlike the execution parser, allow an unfinished last word. */
    if (pos > length || length >= sizeof(word) || strpbrk(line, "\xfe\xff")) {
        return LW_FALSE;
    }
    for (size_t i = 0; i < pos; i++) {
        char c = line[i];
        /* __tshellStrFormat counts unescaped double quotes even inside
         * single quotes. The argument parser treats those as literals. */
        if (c == '"') {
            format_quoted = !format_quoted;
        }
        if (c == '\\') {
            i++;
        } else if (quote) {
            if (c == quote) {
                quote = 0;
            }
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == ' ' || c == '\t') {
            if (i != start) {
                command = LW_FALSE;
            }
            start = i + 1;
        } else if (strchr(";|&", c)) {
            BOOL pair = c != ';' && i + 1 < pos && line[i + 1] == c;
            if (c == '&' && !pair) {
                return LW_FALSE;
            }
            pipeline = c == '|' && !pair;
            format_quoted = LW_FALSE;
            command = LW_TRUE;
            i += pair;
            stage = start = i + 1;
        }
    }

    /* Only extend a word at its boundary. Don't duplicate a suffix or
     * reinterpret mixed quoting and variable expansion as literal paths. */
    /* TinyShell expands variables before formatting, even in single
     * quotes. Their values can introduce quotes anywhere in this stage. */
    if (format_quoted != (quote == '"') || memchr(line + stage, '$', pos - stage)) {
        return LW_FALSE;
    }
    size_t end = pos;
    if (quote && line[end]) {
        if (line[end] != quote) {
            return LW_FALSE;
        }
        end++;
    }
    if (line[end] && !strchr(" \t;|", line[end]) &&
        !(line[end] == '&' && line[end + 1] == '&')) {
        return LW_FALSE;
    }
    if (quote && line[start] == quote) {
        start++;
    }
    memcpy(word, line + start, pos - start);
    word[pos - start] = '\0';
    if (strpbrk(word, "'\"\\$") || (command && (quote || strchr(word, '=')))) {
        return LW_FALSE;
    }

    SE_MATCHES matches = {word, strlen(word), 0, "", LW_FALSE};
    if (command) {
        const char *next = line + pos + strspn(line + pos, " \t");
        if (next[0] == '|' && next[1] != '|') {
            pipeline = LW_TRUE;
        }
    }
    if (command && !strchr(word, '/')) {
        for (size_t i = 0; se_pipeline_commands[i]; i++) {
            se_match(&matches, se_pipeline_commands[i]);
        }
        if (!pipeline) {
            for (size_t i = 0; se_common_commands[i]; i++) {
                se_match(&matches, se_common_commands[i]);
            }
        }
    } else if (!command && !pipeline && se_mode_argument(line + stage, line + start)) {
        se_match(&matches, "on");
        se_match(&matches, "off");
        se_match(&matches, "status");
    } else if (!command || !pipeline) {
        se_match_path(&matches, word, quote);
    }

    BOOL listed = matches.count > 1;
    if (listed) {
        putchar('\n');
    }
    if (!matches.common[0]) {
        return listed;
    }
    const char *suffix = matches.common + matches.length;
    size_t add = strlen(suffix);
    char ending[3] = "";
    if (!listed) {
        if (matches.directory) {
            ending[0] = '/';
        } else if (!line[pos]) {
            ending[0] = quote ? quote : ' ';
            ending[1] = quote ? ' ' : '\0';
        }
    }
    size_t extra = strlen(ending);
    if (length + add + extra < sizeof(word)) {
        memmove(line + pos + add + extra, line + pos, length - pos + 1);
        memcpy(line + pos, suffix, add);
        memcpy(line + pos + add, ending, extra);
        *cursor += add + extra;
    }
    return listed;
}
