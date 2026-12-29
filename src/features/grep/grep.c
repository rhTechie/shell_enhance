#include "shell_enhance.h"

#include <ctype.h>
#include <fcntl.h>

typedef struct {
    const char *text;
    size_t length;
    size_t *prefix;
    size_t matched;
} SE_GREP_PATTERN;

typedef struct {
    unsigned char *bytes;
    size_t capacity;
    size_t length;
    BOOL matched;
} SE_GREP_LINE;

typedef struct {
    SE_GREP_PATTERN *patterns;
    size_t pattern_count;
    BOOL empty_pattern;
    BOOL ignore_case;
    BOOL invert;
    BOOL number;
    BOOL count;
    BOOL quiet;
} SE_GREP_OPTIONS;

/* TinyShell can delete the joined worker on Ctrl-C. Resources must
 * remain reachable from the cleanup handler after the command stack is gone. */
typedef struct {
    SE_GREP_OPTIONS options;
    SE_GREP_LINE line;
    FILE *owned_file;
    FILE *borrowed_stdin;
} SE_GREP_CONTEXT;

static int se_grep_close(SE_GREP_CONTEXT *ctx)
{
    int result, cause;

    if (!ctx->owned_file) {
        return 0;
    }
    API_ThreadSafe();
    result = fclose(ctx->owned_file);
    cause = errno;
    ctx->owned_file = NULL;
    API_ThreadUnsafe();
    errno = cause;
    return result;
}

static VOID se_grep_cleanup(PVOID arg)
{
    SE_GREP_CONTEXT *ctx = arg;
    size_t index;

    se_grep_close(ctx);
    if (ctx->borrowed_stdin) {
        clearerr(ctx->borrowed_stdin);
    }
    free(ctx->line.bytes);
    for (index = 0; index < ctx->options.pattern_count; index++) {
        free(ctx->options.patterns[index].prefix);
    }
    free(ctx->options.patterns);
    free(ctx);
}

static void se_grep_usage(FILE *output)
{
    fputs("Usage: grep [-Finvcq] [-e PATTERN ... | PATTERN] [FILE ...]\n"
          "  -F  match fixed strings (default)\n"
          "  -i  ignore case\n"
          "  -n  print line numbers\n"
          "  -v  select lines that do not match\n"
          "  -c  print the count of selected lines per input\n"
          "  -q  return as soon as a line is selected, without printing it\n"
          "  -e  specify a pattern, repeat to select lines matching any pattern\n"
          "  --  end option parsing\n"
          "  --help  show this help\n"
          "With no FILE, or when FILE is -, read standard input.\n"
          "Use standard input for FIFOs.\n", output);
}

static void se_grep_add_pattern(SE_GREP_OPTIONS *options, const char *text)
{
    SE_GREP_PATTERN *pattern = &options->patterns[options->pattern_count++];

    pattern->text = text;
    pattern->length = strlen(text);
    if (pattern->length == 0) {
        options->empty_pattern = LW_TRUE;
    }
}

/* Return the first file operand, or -1 after a usage error. */
static int se_grep_parse(int argc, char *argv[], SE_GREP_OPTIONS *options, FILE *error)
{
    int arg;

    for (arg = 1; arg < argc; arg++) {
        const char *option = argv[arg];

        if (option[0] != '-' || option[1] == '\0') {
            break;
        }
        if (strcmp(option, "--") == 0) {
            arg++;
            break;
        }

        while (*++option != '\0') {
            switch (*option) {
            case 'F':
                break;
            case 'i':
                options->ignore_case = LW_TRUE;
                break;
            case 'v':
                options->invert = LW_TRUE;
                break;
            case 'n':
                options->number = LW_TRUE;
                break;
            case 'c':
                options->count = LW_TRUE;
                break;
            case 'q':
                options->quiet = LW_TRUE;
                break;
            case 'e':
                if (option[1] != '\0') {
                    se_grep_add_pattern(options, option + 1);
                } else if (++arg < argc) {
                    se_grep_add_pattern(options, argv[arg]);
                } else {
                    fputs("grep: -e requires a pattern\n", error);
                    return -1;
                }
                option += strlen(option + 1);
                break;
            default:
                fprintf(error, "grep: unsupported option '%s'\n", argv[arg]);
                return -1;
            }
        }
    }

    if (options->pattern_count == 0) {
        if (arg == argc) {
            fputs("grep: a pattern is required\n", error);
            return -1;
        }
        se_grep_add_pattern(options, argv[arg++]);
    }
    return arg;
}

/* KMP keeps one prefix length per pattern while scanning the input once.
 * On a mismatch, reuse the longest suffix that is also a pattern prefix. */
static size_t se_grep_advance(const SE_GREP_PATTERN *pattern, size_t matched,
                              unsigned char byte, BOOL ignore_case)
{
    for (;;) {
        unsigned char expected = (unsigned char)pattern->text[matched];

        if (byte == (ignore_case ? tolower(expected) : expected)) {
            return matched + 1;
        }
        if (matched == 0) {
            return 0;
        }
        matched = pattern->prefix[matched - 1];
    }
}

static BOOL se_grep_prepare(const SE_GREP_OPTIONS *options)
{
    size_t index;

    if (options->empty_pattern) {
        return LW_TRUE;
    }
    for (index = 0; index < options->pattern_count; index++) {
        SE_GREP_PATTERN *pattern = &options->patterns[index];
        size_t i;

        API_ThreadSafe();
        pattern->prefix = calloc(pattern->length, sizeof(*pattern->prefix));
        API_ThreadUnsafe();
        if (pattern->prefix == NULL) {
            return LW_FALSE;
        }
        for (i = 1; i < pattern->length; i++) {
            unsigned char byte = (unsigned char)pattern->text[i];

            pattern->prefix[i] = se_grep_advance(pattern, pattern->prefix[i - 1],
                options->ignore_case ? tolower(byte) : byte, options->ignore_case);
        }
    }
    return LW_TRUE;
}

static BOOL se_grep_match_byte(const SE_GREP_OPTIONS *options, unsigned char byte)
{
    size_t i;

    if (options->ignore_case) {
        byte = tolower(byte);
    }
    for (i = 0; i < options->pattern_count; i++) {
        SE_GREP_PATTERN *pattern = &options->patterns[i];

        pattern->matched = se_grep_advance(pattern, pattern->matched, byte, options->ignore_case);
        if (pattern->matched == pattern->length) {
            return LW_TRUE;
        }
    }
    return LW_FALSE;
}

static BOOL se_grep_append(SE_GREP_LINE *line, unsigned char byte)
{
    if (line->length == line->capacity) {
        size_t capacity = line->capacity ? line->capacity * 2 : 256;
        unsigned char *bytes;

        /* An interrupt between realloc and assignment could otherwise free
         * the old buffer twice. Keep reads and writes interruptible. */
        API_ThreadSafe();
        bytes = capacity > line->capacity ? realloc(line->bytes, capacity) : NULL;
        if (bytes) {
            line->bytes = bytes;
            line->capacity = capacity;
        }
        API_ThreadUnsafe();
        if (!bytes) {
            errno = ENOMEM;
            return LW_FALSE;
        }
    }
    line->bytes[line->length++] = byte;
    return LW_TRUE;
}

/* Return 1 for a line (including an unterminated final line), 0 for EOF
 * and -1 for errors. Count and quiet modes never allocate a line buffer. */
static int se_grep_read_line(FILE *input, SE_GREP_LINE *line, const SE_GREP_OPTIONS *options)
{
    BOOL keep = !options->count && !options->quiet;
    size_t i;
    int byte;

    line->length = 0;
    line->matched = options->empty_pattern;
    for (i = 0; i < options->pattern_count; i++) {
        options->patterns[i].matched = 0;
    }

    errno = 0;
    byte = fgetc(input);
    if (byte == EOF) {
        return ferror(input) ? -1 : 0;
    }
    while (byte != '\n' && byte != EOF) {
        if (!line->matched) {
            line->matched = se_grep_match_byte(options, (unsigned char)byte);
        }
        /* A positive hit is final even if a pipe writer never finishes
         * this line. Inverted matches still need the whole line. */
        if (options->quiet && !options->invert && line->matched) {
            return 1;
        }
        if (keep && !(line->matched && options->invert) &&
            !se_grep_append(line, (unsigned char)byte)) {
            return -1;
        }
        byte = fgetc(input);
    }
    return ferror(input) ? -1 : 1;
}

static int se_grep_report_error(FILE *error, const char *name, int cause)
{
    fprintf(error, "grep: %s: %s\n", name, strerror(cause ? cause : EIO));
    return 2;
}

/* Defer deletion through both descriptor acquisition and FILE publication.
 * O_NONBLOCK bypasses SylixOS FIOPIPEBLOCK. A FIFO with no writer would
 * otherwise wait here, or report a misleading EOF on the first read. */
static int se_grep_open(SE_GREP_CONTEXT *ctx, const char *name, FILE *error)
{
    struct stat info;
    int fd = -1, cause;
    BOOL fifo = LW_FALSE;

    API_ThreadSafe();
    /* Query metadata before registering a FIFO reader. Keep the fstat
     * check below in case another task replaces the path after stat. */
    if (stat(name, &info) == 0) {
        fifo = S_ISFIFO(info.st_mode);
        if (!fifo) {
            fd = open(name, O_RDONLY | O_NONBLOCK);
        }
    }
    if (fd >= 0 && fstat(fd, &info) == 0) {
        if (S_ISFIFO(info.st_mode)) {
            fifo = LW_TRUE;
        } else if (S_ISDIR(info.st_mode)) {
            errno = EISDIR;
        } else if (S_ISREG(info.st_mode) || fcntl(fd, F_SETFL, O_RDONLY) >= 0 ||
                   S_ISCHR(info.st_mode)) {
            /* Try to restore blocking mode on devices. Some character
             * drivers (e.g. /dev/null) support reads but not F_SETFL. */
            errno = 0;
            ctx->owned_file = fdopen(fd, "r");
        }
    }
    cause = errno;
    if (fd >= 0 && !ctx->owned_file) {
        close(fd);
    }
    API_ThreadUnsafe();

    if (fifo) {
        fprintf(error, "grep: %s: use standard input for FIFOs\n", name);
        return 2;
    }
    return ctx->owned_file ? 0 : se_grep_report_error(error, name, cause);
}

static int se_grep_scan(FILE *input, FILE *output, FILE *error, const char *name,
                        BOOL show_name, SE_GREP_CONTEXT *ctx)
{
    SE_GREP_LINE *line = &ctx->line;
    const SE_GREP_OPTIONS *options = &ctx->options;
    unsigned long long number = 0;
    unsigned long long selected = 0;
    int result = 1;
    int read_result;

    while ((read_result = se_grep_read_line(input, line, options)) > 0) {
        number++;
        if (line->matched == options->invert) {
            continue;
        }

        selected++;
        result = 0;
        if (options->quiet) {
            break;
        }
        if (options->count) {
            continue;
        }

        errno = 0;
        if ((show_name && fprintf(output, "%s:", name) < 0) ||
            (options->number && fprintf(output, "%llu:", number) < 0) ||
            (line->length && fwrite(line->bytes, 1, line->length, output) != line->length) ||
            fputc('\n', output) == EOF) {
            result = se_grep_report_error(error, "output", errno);
            break;
        }
    }

    if (read_result < 0) {
        result = se_grep_report_error(error, name, errno);
    }
    if (result != 2 && options->count && !options->quiet) {
        errno = 0;
        if ((show_name && fprintf(output, "%s:", name) < 0) ||
            fprintf(output, "%llu\n", selected) < 0) {
            result = se_grep_report_error(error, "output", errno);
        }
    }

    if (result != 2 && !options->quiet && (selected || options->count) &&
        (fflush(output) == EOF || ferror(output))) {
        result = se_grep_report_error(error, "output", errno);
    }
    return result;
}

static int se_grep_run(SE_GREP_CONTEXT *ctx, int argc, char *argv[])
{
    FILE *output = stdout;
    FILE *error = stderr;
    SE_GREP_OPTIONS *options = &ctx->options;
    int arg;
    int status = 1;
    BOOL show_name;

    API_ThreadSafe();
    options->patterns = calloc((size_t)argc, sizeof(*options->patterns));
    API_ThreadUnsafe();
    if (options->patterns == NULL) {
        return se_grep_report_error(error, "patterns", ENOMEM);
    }
    arg = se_grep_parse(argc, argv, options, error);
    if (arg < 0) {
        return 2;
    }
    if (!se_grep_prepare(options)) {
        return se_grep_report_error(error, "patterns", ENOMEM);
    }

    show_name = argc - arg > 1;
    /* No operands and an explicit "-" have identical input semantics. */
    do {
        const char *name = arg < argc ? argv[arg] : "-";
        int result;

        if (strcmp(name, "-") == 0) {
            ctx->borrowed_stdin = stdin;
            result = se_grep_scan(ctx->borrowed_stdin, output, error,
                                  "(standard input)", show_name, ctx);
        } else if ((result = se_grep_open(ctx, name, error)) == 0) {
            result = se_grep_scan(ctx->owned_file, output, error, name, show_name, ctx);
            if (se_grep_close(ctx) == EOF && result != 2) {
                result = se_grep_report_error(error, name, errno);
            }
        }

        if (options->quiet && result == 0) {
            return 0;
        }
        if (result == 2 || status == 1) {
            status = result;
        }
        if (result == 2 && ferror(output)) {
            break;
        }
    } while (++arg < argc);
    return status;
}

INT se_grep(INT argc, PCHAR argv[])
{
    SE_GREP_CONTEXT *ctx;
    int status;

    if (argc == 2 && strcmp(argv[1], "--help") == 0) {
        se_grep_usage(stdout);
        return (fflush(stdout) == EOF || ferror(stdout)) ?
            se_grep_report_error(stderr, "output", errno) : 0;
    }
    if (argc < 2) {
        se_grep_usage(stderr);
        return 2;
    }

    API_ThreadSafe();
    ctx = calloc(1, sizeof(*ctx));
    if (ctx == NULL) {
        API_ThreadUnsafe();
        return se_grep_report_error(stderr, "context", ENOMEM);
    }
    if (API_ThreadCleanupPush(se_grep_cleanup, ctx) != ERROR_NONE) {
        free(ctx);
        API_ThreadUnsafe();
        fputs("grep: cannot register command cleanup\n", stderr);
        return 2;
    }
    API_ThreadUnsafe();
    status = se_grep_run(ctx, argc, argv);
    /* Every normal file scan closed its own input before returning. */
    API_ThreadSafe();
    API_ThreadCleanupPop(LW_TRUE);
    API_ThreadUnsafe();
    return status;
}

INT se_grep_shell(INT argc, PCHAR argv[])
{
    return se_run_command(se_grep, argc, argv, 2);
}
