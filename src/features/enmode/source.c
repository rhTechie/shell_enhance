#include "enmode.h"

#include <fcntl.h>

static int se_source_cat(int fd)
{
    char buf[2048];
    BOOL newline = LW_TRUE;

    for (;;) {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0) {
            return -1;
        }
        if (!n) {
            /* Base cat appends a missing final newline. */
            return newline || fputc('\n', stdout) != EOF ? 0 : -1;
        }
        if (fwrite(buf, 1, (size_t)n, stdout) != (size_t)n) {
            return -1;
        }
        newline = buf[n - 1] == '\n';
    }
}

static int se_source_ls(DIR *dir)
{
    for (;;) {
        /* Do not leave the directory semaphore locked for the parent. */
        API_ThreadSafe();
        errno = 0;
        struct dirent *entry = readdir(dir);
        int error = errno;
        API_ThreadUnsafe();
        if (!entry) {
            if (!error || error == ENOENT) { /* SylixOS rootfs EOF */
                return 0;
            }
            errno = error;
            return -1;
        }
        if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, "..") &&
            fprintf(stdout, "%s\n", entry->d_name) < 0) {
            return -1;
        }
    }
}

/* Never rely on a kernel worker's automatic resource accounting or a
 * cleanup push after open. Publish ownership before enabling deletion.
 * A nonblocking open also avoids the FIFO wait for a missing writer. */
INT se_source_run(SE_SOURCE *source, SE_COMMAND_KIND kind, const char *command)
{
    char path[SE_PATH_MAX];
    struct stat info;
    int result;

    if (!se_source_path(command, path)) {
        fprintf(stderr, "enmode: invalid path or variable in %s\n", command);
        return -1;
    }
    if (kind == SE_LS && !strcmp(path, "-l")) {
        return puts("you can use 'll' command.") < 0 ? -1 : 0;
    }

    /* SylixOS stat uses O_PEEKONLY. Merely listing a device must never
     * activate it. O_DIRECTORY also protects against a changed path. */
    API_ThreadSafe();
    result = stat(path, &info);
    if (!result && kind == SE_LS && S_ISDIR(info.st_mode)) {
        source->fd = open(path, O_RDONLY | O_DIRECTORY | O_NONBLOCK);
        if (source->fd >= 0) {
            source->dir = fdopendir(source->fd);
        }
        if (source->dir) {
            source->fd = -1; /* closedir now owns the fd */
        } else {
            result = -1;
        }
    } else if (!result && kind == SE_CAT && !S_ISFIFO(info.st_mode)) {
        if (!S_ISDIR(info.st_mode)) {
            /* Recheck the opened object in case the path was replaced. */
            source->fd = open(path, O_RDONLY | O_NONBLOCK);
            result = source->fd < 0 ? -1 : fstat(source->fd, &info);
        }
        if (!result && S_ISDIR(info.st_mode)) {
            errno = EISDIR;
            result = -1;
        }
    }
    int error = errno;
    API_ThreadUnsafe();

    errno = error;
    if (!result) {
        if (source->dir) {
            result = se_source_ls(source->dir);
        } else if (kind == SE_LS) {
            const char *slash = strrchr(path, '/');
            result = fprintf(stdout, "%s\n", slash ? slash + 1 : path) < 0 ? -1 : 0;
        } else if (S_ISFIFO(info.st_mode)) {
            fprintf(stderr, "enmode: cat: %s: FIFO input is not supported\n", path);
            return -1;
        } else {
            result = se_source_cat(source->fd);
        }
    }
    if (result || fflush(stdout) == EOF || ferror(stdout)) {
        fprintf(stderr, "enmode: %s: %s\n", command, strerror(errno ? errno : EIO));
        return -1;
    }
    return 0;
}

int se_source_close(SE_SOURCE *source)
{
    int result = 0;

    if (source->dir) {
        result = closedir(source->dir);
    } else if (source->fd >= 0) {
        result = close(source->fd);
    }
    return result == 0 ? 0 : (errno ? errno : EIO);
}
