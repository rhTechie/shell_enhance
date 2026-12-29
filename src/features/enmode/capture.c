#include "enmode.h"

/* Native commands may ignore writes to fd 1, and TinyShell clears
 * ferror(stdout) before returning. Route both fd and stdio through a blocking
 * pipe so the only writer to the temporary file can check every byte. */
static int se_copy_all(int fd, const char *buf, size_t len)
{
    while (len) {
        ssize_t n = write(fd, buf, len);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            return n < 0 && errno ? errno : EIO;
        }
        buf += n;
        len -= (size_t)n;
    }
    return 0;
}

static void *se_capture_worker(void *arg)
{
    SE_CAPTURE *capture = arg;
    char buf[2048];
    int error = 0;

    for (;;) {
        ssize_t n = read(capture->reader, buf, sizeof(buf));
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0) {
            if (!error) {
                error = errno ? errno : EIO;
            }
            /* An unreadable pipe must wake a blocked producer. */
            API_ThreadSafe();
            close(capture->reader);
            capture->reader = -1;
            API_ThreadUnsafe();
            break;
        }
        if (!n) {
            break;
        }
        /* Drain the pipe even after a storage error. Otherwise the
         * foreground producer could block forever on a full pipe. */
        if (!error) {
            error = se_copy_all(capture->destination, buf, (size_t)n);
        }
    }
    capture->error = error;
    return capture; /* Only a normal return supplies this completion token. */
}

/* The shell owns the pipe and temporary file until join. No worker-owned
 * allocation or duplicated fd is lost if Ctrl-C kills the joined thread. */
BOOL se_capture_start(SE_CAPTURE *capture, FILE *destination)
{
    int ends[2];
    int error;

    if (pipe(ends) != 0) {
        return LW_FALSE;
    }
#ifdef FIOPIPENOSIG
    ioctl(ends[1], FIOPIPENOSIG, 1);
#endif
    capture->reader = ends[0];
    capture->destination = fileno(destination);
    capture->writer = fdopen(ends[1], "w");
    if (!capture->writer) {
        error = errno ? errno : EIO;
        close(ends[1]);
    } else {
        error = setvbuf(capture->writer, NULL, _IONBF, 0) == 0
              ? pthread_create(&capture->worker, NULL, se_capture_worker, capture) : EIO;
        if (!error) {
            return LW_TRUE;
        }
        fclose(capture->writer);
        capture->writer = NULL;
    }
    close(ends[0]);
    errno = error;
    return LW_FALSE;
}

/* Called with restarts deferred on the parent. TinyShell can still send
 * SIGKILL to the join target. A killed thread may have a NULL exit value. */
int se_capture_finish(SE_CAPTURE *capture)
{
    void *result = NULL;
    int error, joined;

    if (!capture->writer) {
        return 0;
    }
    error = fclose(capture->writer) == 0 ? 0 : EIO;
    capture->writer = NULL;
    do {
        joined = pthread_join(capture->worker, &result);
    } while (joined == EINTR);
    if (capture->reader >= 0) {
        close(capture->reader);
    }
    if (joined || result != capture) {
        return EINTR;
    }
    return capture->error ? capture->error : error;
}
