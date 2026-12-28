#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>
#include <unistd.h>

extern int sceKernelFcntl(int fd, int cmd, intptr_t arg);

/* PS5-safe fcntl: ignore FD_CLOEXEC EINVAL on sockets and map O_NONBLOCK to SO_NBIO (0x1200) */
int fcntl(int fd, int cmd, ...)
{
    intptr_t arg = 0;
    va_list ap;
    va_start(ap, cmd);
    switch (cmd)
    {
    case F_DUPFD:
#ifdef F_DUPFD_CLOEXEC
    case F_DUPFD_CLOEXEC:
#endif
    case F_SETFD:
    case F_SETFL:
    case F_SETOWN:
        arg = (intptr_t)va_arg(ap, int);
        break;
    case F_GETLK:
    case F_SETLK:
    case F_SETLKW:
        arg = (intptr_t)va_arg(ap, void *);
        break;
    default:
        break;
    }
    va_end(ap);

    switch (cmd)
    {
    case F_SETFD:
        (void)sceKernelFcntl(fd, cmd, arg);
        return 0;
    case F_GETFD:
    {
        int rc = sceKernelFcntl(fd, cmd, 0);
        return rc < 0 ? 0 : rc;
    }
    case F_GETFL:
    {
        int nb = 0;
        socklen_t len = sizeof(nb);
        if (getsockopt(fd, SOL_SOCKET, 0x1200 /* SO_NBIO */, &nb, &len) == 0)
            return nb ? O_NONBLOCK : 0;
        int rc = sceKernelFcntl(fd, cmd, 0);
        return rc < 0 ? 0 : rc;
    }
    case F_SETFL:
    {
        int nb = (arg & O_NONBLOCK) ? 1 : 0;
        if (setsockopt(fd, SOL_SOCKET, 0x1200 /* SO_NBIO */, &nb, sizeof(nb)) == 0)
            return 0;
        int rc = sceKernelFcntl(fd, cmd, arg);
        if (rc < 0)
        {
            errno = EINVAL;
            return -1;
        }
        return rc;
    }
    default:
    {
        int rc = sceKernelFcntl(fd, cmd, arg);
        if (rc < 0)
        {
            errno = EINVAL;
            return -1;
        }
        return rc;
    }
    }
}

/* Override libc.a pipe2/pipe with socketpair(AF_UNIX, SOCK_STREAM) for PS5 sandbox (fixes libcurl CURLE_FAILED_INIT) */
int pipe2(int fds[2], int flags)
{
    if (!fds)
    {
        errno = EFAULT;
        return -1;
    }
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0)
    {
        return -1;
    }
    if (flags & O_CLOEXEC)
    {
        (void)fcntl(fds[0], F_SETFD, FD_CLOEXEC);
        (void)fcntl(fds[1], F_SETFD, FD_CLOEXEC);
    }
    if (flags & O_NONBLOCK)
    {
        (void)fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL, 0) | O_NONBLOCK);
        (void)fcntl(fds[1], F_SETFL, fcntl(fds[1], F_GETFL, 0) | O_NONBLOCK);
    }
    return 0;
}

int pipe(int fds[2])
{
    return pipe2(fds, 0);
}

/* Weak tracing hooks referenced by static libzstd.a */
void *ZSTD_trace_decompress_begin(const void *dctx)
{
    (void)dctx;
    return NULL;
}

void ZSTD_trace_decompress_end(void *ctx, const void *trace)
{
    (void)ctx;
    (void)trace;
}

/* Stubs for optional payload-loader dynamic linking symbols referenced by static libc.a / OpenSSL */
void *__dlopen(const char *path, int mode)
{
    (void)path;
    (void)mode;
    return NULL;
}

void *__dlsym(void *handle, const char *symbol)
{
    (void)handle;
    (void)symbol;
    return NULL;
}

int __dlclose(void *handle)
{
    (void)handle;
    return 0;
}

int __dladdr(const void *addr, void *info)
{
    (void)addr;
    (void)info;
    return 0;
}

const char *__dlerror(void)
{
    return "dynamic loading not supported";
}

int kernel_mprotect(void *addr, size_t len, int prot)
{
    (void)addr;
    (void)len;
    (void)prot;
    return -1;
}
