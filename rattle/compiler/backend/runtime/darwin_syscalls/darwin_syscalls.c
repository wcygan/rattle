/*
 * Copyright 2026 Anthropic PBC
 * SPDX-License-Identifier: Apache-2.0
 *
 * Darwin/arm64 syscall compatibility shim backing Rattle's `#[system_call]`
 * ABI over stable libSystem.B.dylib APIs (zero raw `svc #0x80`).
 */

#define _DARWIN_C_SOURCE

#include "darwin_syscalls.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <sys/times.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>

/* Verify exact x86-64 Linux `struct stat` size and field offsets. */
_Static_assert(sizeof(struct rattle_linux_stat) == 144, "Linux stat must be 144 bytes");
_Static_assert(offsetof(struct rattle_linux_stat, st_dev) == 0, "st_dev offset");
_Static_assert(offsetof(struct rattle_linux_stat, st_ino) == 8, "st_ino offset");
_Static_assert(offsetof(struct rattle_linux_stat, st_nlink) == 16, "st_nlink offset");
_Static_assert(offsetof(struct rattle_linux_stat, st_mode) == 24, "st_mode offset");
_Static_assert(offsetof(struct rattle_linux_stat, st_uid) == 28, "st_uid offset");
_Static_assert(offsetof(struct rattle_linux_stat, st_gid) == 32, "st_gid offset");
_Static_assert(offsetof(struct rattle_linux_stat, st_rdev) == 40, "st_rdev offset");
_Static_assert(offsetof(struct rattle_linux_stat, st_size) == 48, "st_size offset");
_Static_assert(offsetof(struct rattle_linux_stat, st_blksize) == 56, "st_blksize offset");
_Static_assert(offsetof(struct rattle_linux_stat, st_blocks) == 64, "st_blocks offset");
_Static_assert(offsetof(struct rattle_linux_stat, st_atime_sec) == 72, "st_atime offset");
_Static_assert(offsetof(struct rattle_linux_stat, st_mtime_sec) == 88, "st_mtime offset");
_Static_assert(offsetof(struct rattle_linux_stat, st_ctime_sec) == 104, "st_ctime offset");
_Static_assert(sizeof(struct kevent) == 32, "Darwin struct kevent must be 32 bytes");

/* --- Internal helpers: errno, flags, dirfd, stat, sockaddr, signals --- */

static int darwin_to_linux_errno_pos(int err) {
    switch (err) {
    case 0:
        return 0;
    case EPERM:
        return 1;
    case ENOENT:
        return 2;
    case ESRCH:
        return 3;
    case EINTR:
        return 4;
    case EIO:
        return 5;
    case ENXIO:
        return 6;
    case E2BIG:
        return 7;
    case ENOEXEC:
        return 8;
    case EBADF:
        return 9;
    case ECHILD:
        return 10;
    case EAGAIN:
        return 11;
    case ENOMEM:
        return 12;
    case EACCES:
        return 13;
    case EFAULT:
        return 14;
    case EBUSY:
        return 16;
    case EEXIST:
        return 17;
    case EXDEV:
        return 18;
    case ENODEV:
        return 19;
    case ENOTDIR:
        return 20;
    case EISDIR:
        return 21;
    case EINVAL:
        return 22;
    case ENFILE:
        return 23;
    case EMFILE:
        return 24;
    case ENOTTY:
        return 25;
    case ETXTBSY:
        return 26;
    case EFBIG:
        return 27;
    case ENOSPC:
        return 28;
    case ESPIPE:
        return 29;
    case EROFS:
        return 30;
    case EMLINK:
        return 31;
    case EPIPE:
        return 32;
    case EDOM:
        return 33;
    case ERANGE:
        return 34;
    case EDEADLK:
        return 35;
    case ENAMETOOLONG:
        return 36;
    case ENOLCK:
        return 37;
    case ENOSYS:
        return 38;
    case ENOTEMPTY:
        return 39;
    case ELOOP:
        return 40;
    case EPROTO:
        return 71;
    case EOVERFLOW:
        return 75;
    case ENOTSOCK:
        return 88;
    case EDESTADDRREQ:
        return 89;
    case EMSGSIZE:
        return 90;
    case EPROTOTYPE:
        return 91;
    case ENOPROTOOPT:
        return 92;
    case EPROTONOSUPPORT:
        return 93;
    case EOPNOTSUPP:
        return 95;
    case EAFNOSUPPORT:
        return 97;
    case EADDRINUSE:
        return 98;
    case EADDRNOTAVAIL:
        return 99;
    case ENETDOWN:
        return 100;
    case ENETUNREACH:
        return 101;
    case ENETRESET:
        return 102;
    case ECONNABORTED:
        return 103;
    case ECONNRESET:
        return 104;
    case ENOBUFS:
        return 105;
    case EISCONN:
        return 106;
    case ENOTCONN:
        return 107;
    case ESHUTDOWN:
        return 108;
    case ETIMEDOUT:
        return 110;
    case ECONNREFUSED:
        return 111;
    case EHOSTDOWN:
        return 112;
    case EHOSTUNREACH:
        return 113;
    case EALREADY:
        return 114;
    case EINPROGRESS:
        return 115;
    case ESTALE:
        return 116;
    case ECANCELED:
        return 125;
    default:
        return err;
    }
}

int64_t rattle_darwin_errno_to_linux(int darwin_err) {
    return -(int64_t)darwin_to_linux_errno_pos(darwin_err);
}

static inline int64_t ret_errno(void) {
    return rattle_darwin_errno_to_linux(*__error());
}

static inline int translate_dirfd(int32_t dirfd) {
    return (dirfd == RATTLE_LINUX_AT_FDCWD) ? AT_FDCWD : (int)dirfd;
}

static int translate_open_flags_to_darwin(int32_t lflags) {
    int dflags = 0;
    switch (lflags & RATTLE_LINUX_O_ACCMODE) {
    case RATTLE_LINUX_O_RDONLY:
        dflags |= O_RDONLY;
        break;
    case RATTLE_LINUX_O_WRONLY:
        dflags |= O_WRONLY;
        break;
    case RATTLE_LINUX_O_RDWR:
        dflags |= O_RDWR;
        break;
    default:
        break;
    }
    if (lflags & RATTLE_LINUX_O_CREAT) {
        dflags |= O_CREAT;
    }
    if (lflags & RATTLE_LINUX_O_EXCL) {
        dflags |= O_EXCL;
    }
    if (lflags & RATTLE_LINUX_O_NOCTTY) {
        dflags |= O_NOCTTY;
    }
    if (lflags & RATTLE_LINUX_O_TRUNC) {
        dflags |= O_TRUNC;
    }
    if (lflags & RATTLE_LINUX_O_APPEND) {
        dflags |= O_APPEND;
    }
    if (lflags & RATTLE_LINUX_O_NONBLOCK) {
        dflags |= O_NONBLOCK;
    }
    if (lflags & RATTLE_LINUX_O_DSYNC) {
        dflags |= O_DSYNC;
    }
    if (lflags & RATTLE_LINUX_O_DIRECTORY) {
        dflags |= O_DIRECTORY;
    }
    if (lflags & RATTLE_LINUX_O_NOFOLLOW) {
        dflags |= O_NOFOLLOW;
    }
    if (lflags & RATTLE_LINUX_O_CLOEXEC) {
        dflags |= O_CLOEXEC;
    }
    return dflags;
}

static int32_t translate_open_flags_to_linux(int dflags) {
    int32_t lflags = 0;
    switch (dflags & O_ACCMODE) {
    case O_RDONLY:
        lflags |= RATTLE_LINUX_O_RDONLY;
        break;
    case O_WRONLY:
        lflags |= RATTLE_LINUX_O_WRONLY;
        break;
    case O_RDWR:
        lflags |= RATTLE_LINUX_O_RDWR;
        break;
    default:
        break;
    }
    if (dflags & O_CREAT) {
        lflags |= RATTLE_LINUX_O_CREAT;
    }
    if (dflags & O_EXCL) {
        lflags |= RATTLE_LINUX_O_EXCL;
    }
    if (dflags & O_NOCTTY) {
        lflags |= RATTLE_LINUX_O_NOCTTY;
    }
    if (dflags & O_TRUNC) {
        lflags |= RATTLE_LINUX_O_TRUNC;
    }
    if (dflags & O_APPEND) {
        lflags |= RATTLE_LINUX_O_APPEND;
    }
    if (dflags & O_NONBLOCK) {
        lflags |= RATTLE_LINUX_O_NONBLOCK;
    }
    if (dflags & O_DSYNC) {
        lflags |= RATTLE_LINUX_O_DSYNC;
    }
    if (dflags & O_DIRECTORY) {
        lflags |= RATTLE_LINUX_O_DIRECTORY;
    }
    if (dflags & O_NOFOLLOW) {
        lflags |= RATTLE_LINUX_O_NOFOLLOW;
    }
    if (dflags & O_CLOEXEC) {
        lflags |= RATTLE_LINUX_O_CLOEXEC;
    }
    return lflags;
}

static int translate_at_flags(int32_t lflags) {
    int dflags = 0;
    if (lflags & RATTLE_LINUX_AT_SYMLINK_NOFOLLOW) {
        dflags |= AT_SYMLINK_NOFOLLOW;
    }
    if (lflags & RATTLE_LINUX_AT_REMOVEDIR) {
        dflags |= AT_REMOVEDIR;
    }
    if (lflags & RATTLE_LINUX_AT_SYMLINK_FOLLOW) {
        dflags |= AT_SYMLINK_FOLLOW;
    }
    return dflags;
}

static int apply_fd_flags(int fd, int32_t lflags) {
    if (lflags & RATTLE_LINUX_O_NONBLOCK) {
        int cur = fcntl(fd, F_GETFL, 0);
        if (cur < 0) {
            return -1;
        }
        if (fcntl(fd, F_SETFL, cur | O_NONBLOCK) < 0) {
            return -1;
        }
    }
    if (lflags & RATTLE_LINUX_O_CLOEXEC) {
        int cur = fcntl(fd, F_GETFD, 0);
        if (cur < 0) {
            return -1;
        }
        if (fcntl(fd, F_SETFD, cur | FD_CLOEXEC) < 0) {
            return -1;
        }
    }
    return 0;
}

static void convert_stat_to_linux(const struct stat *src, void *dst_raw) {
    struct rattle_linux_stat *dst = (struct rattle_linux_stat *)dst_raw;
    memset(dst, 0, sizeof(*dst));
    dst->st_dev = (uint64_t)src->st_dev;
    dst->st_ino = (uint64_t)src->st_ino;
    dst->st_nlink = (uint64_t)src->st_nlink;
    dst->st_mode = (uint32_t)src->st_mode;
    dst->st_uid = (uint32_t)src->st_uid;
    dst->st_gid = (uint32_t)src->st_gid;
    dst->st_rdev = (uint64_t)src->st_rdev;
    dst->st_size = (int64_t)src->st_size;
    dst->st_blksize = (int64_t)src->st_blksize;
    dst->st_blocks = (int64_t)src->st_blocks;
    dst->st_atime_sec = (int64_t)src->st_atimespec.tv_sec;
    dst->st_atime_nsec = (int64_t)src->st_atimespec.tv_nsec;
    dst->st_mtime_sec = (int64_t)src->st_mtimespec.tv_sec;
    dst->st_mtime_nsec = (int64_t)src->st_mtimespec.tv_nsec;
    dst->st_ctime_sec = (int64_t)src->st_ctimespec.tv_sec;
    dst->st_ctime_nsec = (int64_t)src->st_ctimespec.tv_nsec;
}

static int translate_domain_to_darwin(int32_t domain) {
    switch (domain) {
    case 0:
        return AF_UNSPEC;
    case 1:
        return AF_UNIX;
    case 2:
        return AF_INET;
    case 10:
        return AF_INET6;
    default:
        return domain;
    }
}

static uint16_t translate_domain_to_linux(uint8_t domain) {
    switch (domain) {
    case AF_UNSPEC:
        return 0;
    case AF_UNIX:
        return 1;
    case AF_INET:
        return 2;
    case AF_INET6:
        return 10;
    default:
        return (uint16_t)domain;
    }
}

static int sockaddr_linux_to_darwin(const void *src, uint32_t srclen,
                                    struct sockaddr_storage *dst, socklen_t *dstlen) {
    if (src == NULL || srclen < 2 || srclen > sizeof(*dst)) {
        *__error() = EINVAL;
        return -1;
    }
    uint16_t lfamily = 0;
    memcpy(&lfamily, src, sizeof(lfamily));
    memset(dst, 0, sizeof(*dst));

    int dfamily = translate_domain_to_darwin((int32_t)lfamily);
    const uint8_t *src_bytes = (const uint8_t *)src;
    uint8_t *dst_bytes = (uint8_t *)dst;
    dst_bytes[0] = (uint8_t)srclen;
    dst_bytes[1] = (uint8_t)dfamily;
    memcpy(dst_bytes + 2, src_bytes + 2, srclen - 2);
    *dstlen = (socklen_t)srclen;
    return 0;
}

static void sockaddr_darwin_to_linux(const struct sockaddr_storage *src, socklen_t srclen,
                                     void *dst, uint32_t *dstlen) {
    if (dst == NULL || dstlen == NULL) {
        return;
    }
    uint32_t cap = *dstlen;
    uint32_t copy_len = (uint32_t)srclen;
    if (copy_len < 2) {
        *dstlen = 0;
        return;
    }
    const uint8_t *src_bytes = (const uint8_t *)src;
    uint8_t tmp[sizeof(struct sockaddr_storage)];
    memset(tmp, 0, copy_len);
    uint16_t lfamily = translate_domain_to_linux(src_bytes[1]);
    memcpy(tmp, &lfamily, sizeof(lfamily));
    memcpy(tmp + 2, src_bytes + 2, copy_len - 2);
    uint32_t n = copy_len < cap ? copy_len : cap;
    memcpy(dst, tmp, n);
    *dstlen = copy_len;
}

static int translate_signal_to_darwin(int32_t lsig) {
    switch (lsig) {
    case 10:
        return SIGUSR1; /* 30 */
    case 12:
        return SIGUSR2; /* 31 */
    case 17:
        return SIGCHLD; /* 20 */
    case 18:
        return SIGCONT; /* 19 */
    case 19:
        return SIGSTOP; /* 17 */
    case 20:
        return SIGTSTP; /* 18 */
    default:
        return (int)lsig;
    }
}

static int translate_sockopt_to_darwin(int32_t llevel, int32_t lopt, int *dlevel, int *dopt) {
    if (llevel == 1) { /* Linux SOL_SOCKET */
        *dlevel = SOL_SOCKET;
        switch (lopt) {
        case 2:
            *dopt = SO_REUSEADDR;
            return 0;
        case 3:
            *dopt = SO_TYPE;
            return 0;
        case 4:
            *dopt = SO_ERROR;
            return 0;
        case 6:
            *dopt = SO_BROADCAST;
            return 0;
        case 7:
            *dopt = SO_SNDBUF;
            return 0;
        case 8:
            *dopt = SO_RCVBUF;
            return 0;
        case 9:
            *dopt = SO_KEEPALIVE;
            return 0;
        case 13:
            *dopt = SO_LINGER;
            return 0;
        case 15:
            *dopt = SO_REUSEPORT;
            return 0;
        case 20:
            *dopt = SO_RCVTIMEO;
            return 0;
        case 21:
            *dopt = SO_SNDTIMEO;
            return 0;
        default:
            *dopt = lopt;
            return 0;
        }
    }
    if (llevel == 0) { /* IPPROTO_IP */
        *dlevel = IPPROTO_IP;
        switch (lopt) {
        case 2:
            *dopt = IP_TTL;
            return 0;
        case 33:
            *dopt = IP_MULTICAST_TTL;
            return 0;
        case 34:
            *dopt = IP_MULTICAST_LOOP;
            return 0;
        default:
            *dopt = lopt;
            return 0;
        }
    }
    if (llevel == 6) { /* IPPROTO_TCP */
        *dlevel = IPPROTO_TCP;
        switch (lopt) {
        case 1:
            *dopt = TCP_NODELAY;
            return 0;
        case 4:
            *dopt = TCP_KEEPALIVE;
            return 0;
        case 5:
            *dopt = TCP_KEEPINTVL;
            return 0;
        case 6:
            *dopt = TCP_KEEPCNT;
            return 0;
        default:
            *dopt = lopt;
            return 0;
        }
    }
    if (llevel == 41) { /* IPPROTO_IPV6 */
        *dlevel = IPPROTO_IPV6;
        switch (lopt) {
        case 16:
            *dopt = IPV6_UNICAST_HOPS;
            return 0;
        case 18:
            *dopt = IPV6_MULTICAST_HOPS;
            return 0;
        case 19:
            *dopt = IPV6_MULTICAST_LOOP;
            return 0;
        case 26:
            *dopt = IPV6_V6ONLY;
            return 0;
        default:
            *dopt = lopt;
            return 0;
        }
    }
    *dlevel = (int)llevel;
    *dopt = (int)lopt;
    return 0;
}

/* =========================================================================
 * File / FS I/O
 * ========================================================================= */

int64_t rattle_darwin_sys_read(int32_t fd, void *buf, size_t count) {
    ssize_t r = read((int)fd, buf, count);
    return (r < 0) ? ret_errno() : (int64_t)r;
}

int64_t rattle_darwin_sys_write(int32_t fd, const void *buf, size_t count) {
    ssize_t r = write((int)fd, buf, count);
    return (r < 0) ? ret_errno() : (int64_t)r;
}

int64_t rattle_darwin_sys_readv(int32_t fd, const void *iov, int32_t iovcnt) {
    ssize_t r = readv((int)fd, (const struct iovec *)iov, (int)iovcnt);
    return (r < 0) ? ret_errno() : (int64_t)r;
}

int64_t rattle_darwin_sys_writev(int32_t fd, const void *iov, int32_t iovcnt) {
    ssize_t r = writev((int)fd, (const struct iovec *)iov, (int)iovcnt);
    return (r < 0) ? ret_errno() : (int64_t)r;
}

int64_t rattle_darwin_sys_pread64(int32_t fd, void *buf, size_t count, int64_t offset) {
    ssize_t r = pread((int)fd, buf, count, (off_t)offset);
    return (r < 0) ? ret_errno() : (int64_t)r;
}

int64_t rattle_darwin_sys_pwrite64(int32_t fd, const void *buf, size_t count, int64_t offset) {
    ssize_t r = pwrite((int)fd, buf, count, (off_t)offset);
    return (r < 0) ? ret_errno() : (int64_t)r;
}

int64_t rattle_darwin_sys_preadv(int32_t fd, const void *iov, int32_t iovcnt, int64_t offset) {
    if (iovcnt < 0) {
        return rattle_darwin_errno_to_linux(EINVAL);
    }
    const struct iovec *vecs = (const struct iovec *)iov;
    int64_t total = 0;
    int64_t cur = offset;
    for (int32_t i = 0; i < iovcnt; i++) {
        ssize_t r = pread((int)fd, vecs[i].iov_base, vecs[i].iov_len, (off_t)cur);
        if (r < 0) {
            return (total > 0) ? total : ret_errno();
        }
        total += (int64_t)r;
        cur += (int64_t)r;
        if ((size_t)r < vecs[i].iov_len) {
            break;
        }
    }
    return total;
}

int64_t rattle_darwin_sys_pwritev(int32_t fd, const void *iov, int32_t iovcnt, int64_t offset) {
    if (iovcnt < 0) {
        return rattle_darwin_errno_to_linux(EINVAL);
    }
    const struct iovec *vecs = (const struct iovec *)iov;
    int64_t total = 0;
    int64_t cur = offset;
    for (int32_t i = 0; i < iovcnt; i++) {
        ssize_t r = pwrite((int)fd, vecs[i].iov_base, vecs[i].iov_len, (off_t)cur);
        if (r < 0) {
            return (total > 0) ? total : ret_errno();
        }
        total += (int64_t)r;
        cur += (int64_t)r;
        if ((size_t)r < vecs[i].iov_len) {
            break;
        }
    }
    return total;
}

int64_t rattle_darwin_sys_preadv2(int32_t fd, const void *iov, int32_t iovcnt, int64_t offset,
                                  int32_t flags) {
    (void)flags;
    if (offset == -1) {
        return rattle_darwin_sys_readv(fd, iov, iovcnt);
    }
    return rattle_darwin_sys_preadv(fd, iov, iovcnt, offset);
}

int64_t rattle_darwin_sys_pwritev2(int32_t fd, const void *iov, int32_t iovcnt, int64_t offset,
                                   int32_t flags) {
    (void)flags;
    if (offset == -1) {
        return rattle_darwin_sys_writev(fd, iov, iovcnt);
    }
    return rattle_darwin_sys_pwritev(fd, iov, iovcnt, offset);
}

int64_t rattle_darwin_sys_openat(int32_t dirfd, const char *path, int32_t flags, uint32_t mode) {
    int ddirfd = translate_dirfd(dirfd);
    int dflags = translate_open_flags_to_darwin(flags);
    int r;
    /* Call variadic openat() via C declaration so Clang places mode on stack per Apple AAPCS64. */
    if (dflags & O_CREAT) {
        r = openat(ddirfd, path, dflags, (mode_t)mode);
    } else {
        r = openat(ddirfd, path, dflags);
    }
    return (r < 0) ? ret_errno() : (int64_t)r;
}

int64_t rattle_darwin_sys_close(int32_t fd) {
    int r = close((int)fd);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_fstat(int32_t fd, void *statbuf) {
    if (statbuf == NULL) {
        return rattle_darwin_errno_to_linux(EFAULT);
    }
    struct stat st;
    if (fstat((int)fd, &st) < 0) {
        return ret_errno();
    }
    convert_stat_to_linux(&st, statbuf);
    return 0;
}

int64_t rattle_darwin_sys_newfstatat(int32_t dirfd, const char *path, void *statbuf,
                                     int32_t flags) {
    if (statbuf == NULL) {
        return rattle_darwin_errno_to_linux(EFAULT);
    }
    struct stat st;
    if ((flags & RATTLE_LINUX_AT_EMPTY_PATH) && (path == NULL || path[0] == '\0')) {
        if (fstat((int)dirfd, &st) < 0) {
            return ret_errno();
        }
    } else {
        int ddirfd = translate_dirfd(dirfd);
        int dflags = translate_at_flags(flags);
        if (fstatat(ddirfd, path, &st, dflags) < 0) {
            return ret_errno();
        }
    }
    convert_stat_to_linux(&st, statbuf);
    return 0;
}

int64_t rattle_darwin_sys_fsync(int32_t fd) {
    int r = fsync((int)fd);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_fdatasync(int32_t fd) {
    int r = fsync((int)fd);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_ftruncate(int32_t fd, int64_t length) {
    int r = ftruncate((int)fd, (off_t)length);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_lseek(int32_t fd, int64_t offset, int32_t whence) {
    off_t r = lseek((int)fd, (off_t)offset, (int)whence);
    return (r < 0) ? ret_errno() : (int64_t)r;
}

int64_t rattle_darwin_sys_renameat2(int32_t olddirfd, const char *oldpath, int32_t newdirfd,
                                    const char *newpath, uint32_t flags) {
    int od = translate_dirfd(olddirfd);
    int nd = translate_dirfd(newdirfd);
    int r;
    if (flags == 0) {
        r = renameat(od, oldpath, nd, newpath);
    } else if (flags == RATTLE_LINUX_RENAME_NOREPLACE) {
        r = renameatx_np(od, oldpath, nd, newpath, RENAME_EXCL);
    } else if (flags == RATTLE_LINUX_RENAME_EXCHANGE) {
        r = renameatx_np(od, oldpath, nd, newpath, RENAME_SWAP);
    } else {
        return rattle_darwin_errno_to_linux(EINVAL);
    }
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_unlinkat(int32_t dirfd, const char *path, int32_t flags) {
    int r = unlinkat(translate_dirfd(dirfd), path, translate_at_flags(flags));
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_mkdirat(int32_t dirfd, const char *path, uint32_t mode) {
    int r = mkdirat(translate_dirfd(dirfd), path, (mode_t)mode);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_getdents64(int32_t fd, void *dirp, uint32_t count) {
    if (dirp == NULL) {
        return rattle_darwin_errno_to_linux(EFAULT);
    }
    int dupfd = dup((int)fd);
    if (dupfd < 0) {
        return ret_errno();
    }
    DIR *dir = fdopendir(dupfd);
    if (dir == NULL) {
        int saved = *__error();
        close(dupfd);
        return rattle_darwin_errno_to_linux(saved);
    }

    off_t cur_pos = lseek((int)fd, 0, SEEK_CUR);
    if (cur_pos > 0) {
        seekdir(dir, (long)cur_pos);
    }

    uint8_t *out = (uint8_t *)dirp;
    uint32_t written = 0;
    long next_pos = (long)(cur_pos >= 0 ? cur_pos : 0);

    for (;;) {
        long before = telldir(dir);
        *__error() = 0;
        struct dirent *ent = readdir(dir);
        if (ent == NULL) {
            int err = *__error();
            if (err != 0 && written == 0) {
                closedir(dir);
                return rattle_darwin_errno_to_linux(err);
            }
            next_pos = telldir(dir);
            break;
        }
        size_t namelen = strlen(ent->d_name);
        size_t reclen = (offsetof(struct rattle_linux_dirent64, d_name) + namelen + 1 + 7) & ~7u;
        if (written + reclen > count) {
            if (written == 0) {
                closedir(dir);
                return rattle_darwin_errno_to_linux(EINVAL);
            }
            next_pos = before;
            break;
        }
        next_pos = telldir(dir);
        struct rattle_linux_dirent64 *rec = (struct rattle_linux_dirent64 *)(out + written);
        memset(rec, 0, reclen);
        rec->d_ino = (uint64_t)ent->d_ino;
        rec->d_off = (int64_t)next_pos;
        rec->d_reclen = (uint16_t)reclen;
        rec->d_type = (uint8_t)ent->d_type;
        memcpy(rec->d_name, ent->d_name, namelen + 1);
        written += (uint32_t)reclen;
    }

    (void)lseek((int)fd, (off_t)next_pos, SEEK_SET);
    closedir(dir);
    return (int64_t)written;
}

int64_t rattle_darwin_sys_getcwd(char *buf, size_t size) {
    if (buf == NULL || size == 0) {
        return rattle_darwin_errno_to_linux(EINVAL);
    }
    if (getcwd(buf, size) == NULL) {
        return ret_errno();
    }
    return (int64_t)(strlen(buf) + 1);
}

int64_t rattle_darwin_sys_chdir(const char *path) {
    int r = chdir(path);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_readlinkat(int32_t dirfd, const char *path, char *buf, size_t bufsiz) {
    ssize_t r = readlinkat(translate_dirfd(dirfd), path, buf, bufsiz);
    return (r < 0) ? ret_errno() : (int64_t)r;
}

int64_t rattle_darwin_sys_statx(int32_t dirfd, const char *path, int32_t flags, uint32_t mask,
                                void *statxbuf) {
    (void)mask;
    if (statxbuf == NULL) {
        return rattle_darwin_errno_to_linux(EFAULT);
    }
    struct stat st;
    if ((flags & RATTLE_LINUX_AT_EMPTY_PATH) && (path == NULL || path[0] == '\0')) {
        if (fstat((int)dirfd, &st) < 0) {
            return ret_errno();
        }
    } else if (fstatat(translate_dirfd(dirfd), path, &st, translate_at_flags(flags)) < 0) {
        return ret_errno();
    }
    /* Linux `struct statx` is 256 bytes; populate the standard fields. */
    uint8_t *out = (uint8_t *)statxbuf;
    memset(out, 0, 256);
    uint32_t stx_mask = 0x07ffu; /* STATX_BASIC_STATS */
    uint32_t blksize = (uint32_t)st.st_blksize;
    uint32_t nlink = (uint32_t)st.st_nlink;
    uint32_t uid = (uint32_t)st.st_uid;
    uint32_t gid = (uint32_t)st.st_gid;
    uint16_t mode = (uint16_t)st.st_mode;
    uint64_t ino = (uint64_t)st.st_ino;
    uint64_t size = (uint64_t)st.st_size;
    uint64_t blocks = (uint64_t)st.st_blocks;
    int64_t atime_sec = (int64_t)st.st_atimespec.tv_sec;
    uint32_t atime_nsec = (uint32_t)st.st_atimespec.tv_nsec;
    int64_t ctime_sec = (int64_t)st.st_ctimespec.tv_sec;
    uint32_t ctime_nsec = (uint32_t)st.st_ctimespec.tv_nsec;
    int64_t mtime_sec = (int64_t)st.st_mtimespec.tv_sec;
    uint32_t mtime_nsec = (uint32_t)st.st_mtimespec.tv_nsec;

    memcpy(out + 0, &stx_mask, 4);
    memcpy(out + 4, &blksize, 4);
    memcpy(out + 16, &nlink, 4);
    memcpy(out + 20, &uid, 4);
    memcpy(out + 24, &gid, 4);
    memcpy(out + 28, &mode, 2);
    memcpy(out + 32, &ino, 8);
    memcpy(out + 40, &size, 8);
    memcpy(out + 48, &blocks, 8);
    memcpy(out + 64, &atime_sec, 8);
    memcpy(out + 72, &atime_nsec, 4);
    memcpy(out + 96, &ctime_sec, 8);
    memcpy(out + 104, &ctime_nsec, 4);
    memcpy(out + 112, &mtime_sec, 8);
    memcpy(out + 120, &mtime_nsec, 4);
    return 0;
}

/* =========================================================================
 * Process / Pipes / Env
 * ========================================================================= */

int64_t rattle_darwin_sys_pipe2(int32_t pipefd[2], int32_t flags) {
    if (pipefd == NULL) {
        return rattle_darwin_errno_to_linux(EFAULT);
    }
    int fds[2];
    if (pipe(fds) < 0) {
        return ret_errno();
    }
    if (apply_fd_flags(fds[0], flags) < 0 || apply_fd_flags(fds[1], flags) < 0) {
        int saved = *__error();
        close(fds[0]);
        close(fds[1]);
        return rattle_darwin_errno_to_linux(saved);
    }
    pipefd[0] = (int32_t)fds[0];
    pipefd[1] = (int32_t)fds[1];
    return 0;
}

int64_t rattle_darwin_sys_dup(int32_t oldfd) {
    int r = dup((int)oldfd);
    return (r < 0) ? ret_errno() : (int64_t)r;
}

int64_t rattle_darwin_sys_dup2(int32_t oldfd, int32_t newfd) {
    int r = dup2((int)oldfd, (int)newfd);
    return (r < 0) ? ret_errno() : (int64_t)r;
}

int64_t rattle_darwin_sys_dup3(int32_t oldfd, int32_t newfd, int32_t flags) {
    if (oldfd == newfd) {
        return rattle_darwin_errno_to_linux(EINVAL);
    }
    if (flags & ~RATTLE_LINUX_O_CLOEXEC) {
        return rattle_darwin_errno_to_linux(EINVAL);
    }
    int r = dup2((int)oldfd, (int)newfd);
    if (r < 0) {
        return ret_errno();
    }
    if (flags & RATTLE_LINUX_O_CLOEXEC) {
        if (fcntl(r, F_SETFD, FD_CLOEXEC) < 0) {
            int saved = *__error();
            return rattle_darwin_errno_to_linux(saved);
        }
    }
    return (int64_t)r;
}

int64_t rattle_darwin_sys_fcntl(int32_t fd, int32_t cmd, uint64_t arg) {
    int r;
    switch (cmd) {
    case 0: /* F_DUPFD */
        r = fcntl((int)fd, F_DUPFD, (int)arg);
        break;
    case 1: /* F_GETFD */
        r = fcntl((int)fd, F_GETFD);
        break;
    case 2: /* F_SETFD */
        r = fcntl((int)fd, F_SETFD, (int)arg);
        break;
    case 3: /* F_GETFL */
        r = fcntl((int)fd, F_GETFL);
        if (r < 0) {
            return ret_errno();
        }
        return (int64_t)translate_open_flags_to_linux(r);
    case 4: /* F_SETFL */
        r = fcntl((int)fd, F_SETFL, translate_open_flags_to_darwin((int32_t)arg));
        break;
    case 1030: /* Linux F_DUPFD_CLOEXEC */
        r = fcntl((int)fd, F_DUPFD_CLOEXEC, (int)arg);
        break;
    default:
        return rattle_darwin_errno_to_linux(EINVAL);
    }
    return (r < 0) ? ret_errno() : (int64_t)r;
}

int64_t rattle_darwin_sys_ioctl(int32_t fd, uint64_t request, uint64_t arg) {
    unsigned long dreq;
    switch (request) {
    case 0x541Bu: /* Linux FIONREAD */
        dreq = FIONREAD;
        break;
    case 0x5421u: /* Linux FIONBIO */
        dreq = FIONBIO;
        break;
    case 0x5413u: /* Linux TIOCGWINSZ */
        dreq = TIOCGWINSZ;
        break;
    default:
        dreq = (unsigned long)request;
        break;
    }
    int r = ioctl((int)fd, dreq, (void *)arg);
    return (r < 0) ? ret_errno() : (int64_t)r;
}

int64_t rattle_darwin_sys_fork(void) {
    pid_t r = fork();
    return (r < 0) ? ret_errno() : (int64_t)r;
}

int64_t rattle_darwin_sys_execve(const char *path, char *const argv[], char *const envp[]) {
    int r = execve(path, argv, envp);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_wait4(int32_t pid, int32_t *wstatus, int32_t options, void *rusage) {
    int st = 0;
    pid_t r = wait4((pid_t)pid, wstatus ? &st : NULL, (int)options, (struct rusage *)rusage);
    if (r < 0) {
        return ret_errno();
    }
    if (wstatus != NULL) {
        *wstatus = (int32_t)st;
    }
    return (int64_t)r;
}

int64_t rattle_darwin_sys_kill(int32_t pid, int32_t sig) {
    int r = kill((pid_t)pid, translate_signal_to_darwin(sig));
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_getpid(void) {
    return (int64_t)getpid();
}

void rattle_darwin_sys_exit_group(int32_t status) {
    _exit((int)status);
}

int64_t rattle_darwin_sys_sched_getaffinity(int32_t pid, size_t cpusetsize, void *mask) {
    (void)pid;
    if (mask == NULL || cpusetsize == 0) {
        return rattle_darwin_errno_to_linux(EINVAL);
    }
    int ncpu = 1;
    size_t len = sizeof(ncpu);
    if (sysctlbyname("hw.logicalcpu", &ncpu, &len, NULL, 0) < 0 || ncpu < 1) {
        ncpu = 1;
    }
    memset(mask, 0, cpusetsize);
    uint8_t *bytes = (uint8_t *)mask;
    size_t max_bits = cpusetsize * 8;
    size_t limit = (size_t)ncpu < max_bits ? (size_t)ncpu : max_bits;
    for (size_t i = 0; i < limit; i++) {
        bytes[i / 8] |= (uint8_t)(1u << (i % 8));
    }
    return (int64_t)cpusetsize;
}

/* =========================================================================
 * Clocks / Random / Signals / Net
 * ========================================================================= */

int64_t rattle_darwin_sys_clock_gettime(uint32_t clk_id, void *tp) {
    if (tp == NULL) {
        return rattle_darwin_errno_to_linux(EFAULT);
    }
    clockid_t dclk;
    switch (clk_id) {
    case RATTLE_LINUX_CLOCK_REALTIME:
        dclk = CLOCK_REALTIME;
        break;
    case RATTLE_LINUX_CLOCK_MONOTONIC:
        dclk = CLOCK_MONOTONIC;
        break;
    case RATTLE_LINUX_CLOCK_PROCESS_CPUTIME_ID:
        dclk = CLOCK_PROCESS_CPUTIME_ID;
        break;
    case RATTLE_LINUX_CLOCK_THREAD_CPUTIME_ID:
        dclk = CLOCK_THREAD_CPUTIME_ID;
        break;
    case RATTLE_LINUX_CLOCK_MONOTONIC_RAW:
        dclk = CLOCK_MONOTONIC_RAW;
        break;
    default:
        return rattle_darwin_errno_to_linux(EINVAL);
    }
    struct timespec ts;
    if (clock_gettime(dclk, &ts) < 0) {
        return ret_errno();
    }
    int64_t sec = (int64_t)ts.tv_sec;
    int64_t nsec = (int64_t)ts.tv_nsec;
    memcpy((uint8_t *)tp + 0, &sec, 8);
    memcpy((uint8_t *)tp + 8, &nsec, 8);
    return 0;
}

int64_t rattle_darwin_sys_nanosleep(const void *req, void *rem) {
    if (req == NULL) {
        return rattle_darwin_errno_to_linux(EFAULT);
    }
    struct timespec dreq;
    struct timespec drem;
    int64_t sec = 0;
    int64_t nsec = 0;
    memcpy(&sec, (const uint8_t *)req + 0, 8);
    memcpy(&nsec, (const uint8_t *)req + 8, 8);
    dreq.tv_sec = (time_t)sec;
    dreq.tv_nsec = (long)nsec;
    int r = nanosleep(&dreq, rem ? &drem : NULL);
    if (r < 0) {
        int err = *__error();
        if (rem != NULL && err == EINTR) {
            int64_t rsec = (int64_t)drem.tv_sec;
            int64_t rnsec = (int64_t)drem.tv_nsec;
            memcpy((uint8_t *)rem + 0, &rsec, 8);
            memcpy((uint8_t *)rem + 8, &rnsec, 8);
        }
        return rattle_darwin_errno_to_linux(err);
    }
    return 0;
}

int64_t rattle_darwin_sys_getrandom(void *buf, size_t buflen, uint32_t flags) {
    (void)flags;
    if (buf == NULL && buflen > 0) {
        return rattle_darwin_errno_to_linux(EFAULT);
    }
    if (buflen > 0) {
        arc4random_buf(buf, buflen);
    }
    return (int64_t)buflen;
}

int64_t rattle_darwin_sys_rt_sigaction(int32_t signum, const void *act, void *oldact,
                                       size_t sigsetsize) {
    (void)sigsetsize;
    int dsig = translate_signal_to_darwin(signum);
    struct sigaction dact;
    struct sigaction dold;
    memset(&dact, 0, sizeof(dact));
    memset(&dold, 0, sizeof(dold));
    if (act != NULL) {
        /* First word of Linux `struct sigaction` is sa_handler / sa_sigaction. */
        void (*handler)(int) = NULL;
        memcpy(&handler, act, sizeof(handler));
        dact.sa_handler = handler;
        sigemptyset(&dact.sa_mask);
        dact.sa_flags = 0;
    }
    int r = sigaction(dsig, act ? &dact : NULL, oldact ? &dold : NULL);
    if (r < 0) {
        return ret_errno();
    }
    if (oldact != NULL) {
        memset(oldact, 0, 32);
        void (*oh)(int) = dold.sa_handler;
        memcpy(oldact, &oh, sizeof(oh));
    }
    return 0;
}

int64_t rattle_darwin_sys_rt_sigprocmask(int32_t how, const void *set, void *oldset,
                                         size_t sigsetsize) {
    (void)sigsetsize;
    int dhow;
    switch (how) {
    case 0:
        dhow = SIG_BLOCK;
        break;
    case 1:
        dhow = SIG_UNBLOCK;
        break;
    case 2:
        dhow = SIG_SETMASK;
        break;
    default:
        return rattle_darwin_errno_to_linux(EINVAL);
    }
    sigset_t dset;
    sigset_t dold;
    sigemptyset(&dset);
    sigemptyset(&dold);
    if (set != NULL) {
        uint64_t mask = 0;
        memcpy(&mask, set, sizeof(mask));
        for (int32_t sig = 1; sig <= 31; sig++) {
            if (mask & (1ull << (sig - 1))) {
                sigaddset(&dset, translate_signal_to_darwin(sig));
            }
        }
    }
    int r = sigprocmask(dhow, set ? &dset : NULL, oldset ? &dold : NULL);
    if (r < 0) {
        return ret_errno();
    }
    if (oldset != NULL) {
        uint64_t omask = 0;
        for (int32_t sig = 1; sig <= 31; sig++) {
            if (sigismember(&dold, translate_signal_to_darwin(sig)) == 1) {
                omask |= (1ull << (sig - 1));
            }
        }
        memcpy(oldset, &omask, sizeof(omask));
    }
    return 0;
}

int64_t rattle_darwin_sys_socket(int32_t domain, int32_t type, int32_t protocol) {
    int32_t extra = type & (RATTLE_LINUX_O_NONBLOCK | RATTLE_LINUX_O_CLOEXEC);
    int32_t base_type = type & ~(RATTLE_LINUX_O_NONBLOCK | RATTLE_LINUX_O_CLOEXEC);
    int fd = socket(translate_domain_to_darwin(domain), (int)base_type, (int)protocol);
    if (fd < 0) {
        return ret_errno();
    }
    if (apply_fd_flags(fd, extra) < 0) {
        int saved = *__error();
        close(fd);
        return rattle_darwin_errno_to_linux(saved);
    }
    return (int64_t)fd;
}

int64_t rattle_darwin_sys_bind(int32_t sockfd, const void *addr, uint32_t addrlen) {
    struct sockaddr_storage ss;
    socklen_t dlen = 0;
    if (sockaddr_linux_to_darwin(addr, addrlen, &ss, &dlen) < 0) {
        return ret_errno();
    }
    int r = bind((int)sockfd, (const struct sockaddr *)&ss, dlen);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_listen(int32_t sockfd, int32_t backlog) {
    int r = listen((int)sockfd, (int)backlog);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_accept4(int32_t sockfd, void *addr, uint32_t *addrlen, int32_t flags) {
    struct sockaddr_storage ss;
    socklen_t dlen = sizeof(ss);
    int fd = accept((int)sockfd, addr ? (struct sockaddr *)&ss : NULL, addr ? &dlen : NULL);
    if (fd < 0) {
        return ret_errno();
    }
    if (apply_fd_flags(fd, flags) < 0) {
        int saved = *__error();
        close(fd);
        return rattle_darwin_errno_to_linux(saved);
    }
    if (addr != NULL && addrlen != NULL) {
        sockaddr_darwin_to_linux(&ss, dlen, addr, addrlen);
    }
    return (int64_t)fd;
}

int64_t rattle_darwin_sys_connect(int32_t sockfd, const void *addr, uint32_t addrlen) {
    struct sockaddr_storage ss;
    socklen_t dlen = 0;
    if (sockaddr_linux_to_darwin(addr, addrlen, &ss, &dlen) < 0) {
        return ret_errno();
    }
    int r = connect((int)sockfd, (const struct sockaddr *)&ss, dlen);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_setsockopt(int32_t sockfd, int32_t level, int32_t optname,
                                     const void *optval, uint32_t optlen) {
    int dlevel = 0;
    int dopt = 0;
    translate_sockopt_to_darwin(level, optname, &dlevel, &dopt);
    int r = setsockopt((int)sockfd, dlevel, dopt, optval, (socklen_t)optlen);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_getsockopt(int32_t sockfd, int32_t level, int32_t optname,
                                     void *optval, uint32_t *optlen) {
    int dlevel = 0;
    int dopt = 0;
    translate_sockopt_to_darwin(level, optname, &dlevel, &dopt);
    socklen_t dlen = optlen ? (socklen_t)(*optlen) : 0;
    int r = getsockopt((int)sockfd, dlevel, dopt, optval, optlen ? &dlen : NULL);
    if (r < 0) {
        return ret_errno();
    }
    if (optlen != NULL) {
        *optlen = (uint32_t)dlen;
    }
    if (dlevel == SOL_SOCKET && dopt == SO_ERROR && optval != NULL && dlen >= 4) {
        int32_t err = 0;
        memcpy(&err, optval, 4);
        err = (int32_t)darwin_to_linux_errno_pos(err);
        memcpy(optval, &err, 4);
    }
    return 0;
}

int64_t rattle_darwin_sys_getsockname(int32_t sockfd, void *addr, uint32_t *addrlen) {
    struct sockaddr_storage ss;
    socklen_t dlen = sizeof(ss);
    if (getsockname((int)sockfd, (struct sockaddr *)&ss, &dlen) < 0) {
        return ret_errno();
    }
    sockaddr_darwin_to_linux(&ss, dlen, addr, addrlen);
    return 0;
}

int64_t rattle_darwin_sys_getpeername(int32_t sockfd, void *addr, uint32_t *addrlen) {
    struct sockaddr_storage ss;
    socklen_t dlen = sizeof(ss);
    if (getpeername((int)sockfd, (struct sockaddr *)&ss, &dlen) < 0) {
        return ret_errno();
    }
    sockaddr_darwin_to_linux(&ss, dlen, addr, addrlen);
    return 0;
}

int64_t rattle_darwin_sys_shutdown(int32_t sockfd, int32_t how) {
    int r = shutdown((int)sockfd, (int)how);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_recvmsg(int32_t sockfd, void *msg, int32_t flags) {
    if (msg == NULL) {
        return rattle_darwin_errno_to_linux(EFAULT);
    }
    struct msghdr *m = (struct msghdr *)msg;
    struct sockaddr_storage ss;
    void *orig_name = m->msg_name;
    socklen_t orig_namelen = m->msg_namelen;
    if (orig_name != NULL && orig_namelen > 0) {
        m->msg_name = &ss;
        m->msg_namelen = sizeof(ss);
    }
    ssize_t r = recvmsg((int)sockfd, m, (int)flags);
    if (orig_name != NULL && orig_namelen > 0) {
        if (r >= 0) {
            uint32_t out_len = (uint32_t)orig_namelen;
            sockaddr_darwin_to_linux(&ss, m->msg_namelen, orig_name, &out_len);
            m->msg_namelen = (socklen_t)out_len;
        } else {
            m->msg_namelen = orig_namelen;
        }
        m->msg_name = orig_name;
    }
    return (r < 0) ? ret_errno() : (int64_t)r;
}

int64_t rattle_darwin_sys_sendmsg(int32_t sockfd, const void *msg, int32_t flags) {
    if (msg == NULL) {
        return rattle_darwin_errno_to_linux(EFAULT);
    }
    struct msghdr local = *(const struct msghdr *)msg;
    struct sockaddr_storage ss;
    if (local.msg_name != NULL && local.msg_namelen > 0) {
        socklen_t dlen = 0;
        if (sockaddr_linux_to_darwin(local.msg_name, (uint32_t)local.msg_namelen, &ss, &dlen) < 0) {
            return ret_errno();
        }
        local.msg_name = &ss;
        local.msg_namelen = dlen;
    }
    ssize_t r = sendmsg((int)sockfd, &local, (int)flags);
    return (r < 0) ? ret_errno() : (int64_t)r;
}

int64_t rattle_darwin_sys_poll(void *fds, uint64_t nfds, int32_t timeout) {
    int r = poll((struct pollfd *)fds, (nfds_t)nfds, (int)timeout);
    return (r < 0) ? ret_errno() : (int64_t)r;
}

int64_t rattle_darwin_sys_report(const void *buf, size_t count) {
    ssize_t r = write(STDERR_FILENO, buf, count);
    return (r < 0) ? ret_errno() : (int64_t)r;
}

/* =========================================================================
 * Additional POSIX/BSD wrappers (direct symbol coverage)
 * ========================================================================= */

int64_t rattle_darwin_sys_open(const char *path, int32_t flags, uint32_t mode) {
    return rattle_darwin_sys_openat(RATTLE_LINUX_AT_FDCWD, path, flags, mode);
}

int64_t rattle_darwin_sys_stat(const char *path, void *statbuf) {
    return rattle_darwin_sys_newfstatat(RATTLE_LINUX_AT_FDCWD, path, statbuf, 0);
}

int64_t rattle_darwin_sys_lstat(const char *path, void *statbuf) {
    return rattle_darwin_sys_newfstatat(RATTLE_LINUX_AT_FDCWD, path, statbuf,
                                        RATTLE_LINUX_AT_SYMLINK_NOFOLLOW);
}

int64_t rattle_darwin_sys_rename(const char *oldpath, const char *newpath) {
    return rattle_darwin_sys_renameat2(RATTLE_LINUX_AT_FDCWD, oldpath, RATTLE_LINUX_AT_FDCWD,
                                       newpath, 0);
}

int64_t rattle_darwin_sys_renameat(int32_t olddirfd, const char *oldpath, int32_t newdirfd,
                                   const char *newpath) {
    return rattle_darwin_sys_renameat2(olddirfd, oldpath, newdirfd, newpath, 0);
}

int64_t rattle_darwin_sys_unlink(const char *path) {
    return rattle_darwin_sys_unlinkat(RATTLE_LINUX_AT_FDCWD, path, 0);
}

int64_t rattle_darwin_sys_rmdir(const char *path) {
    return rattle_darwin_sys_unlinkat(RATTLE_LINUX_AT_FDCWD, path, RATTLE_LINUX_AT_REMOVEDIR);
}

int64_t rattle_darwin_sys_mkdir(const char *path, uint32_t mode) {
    return rattle_darwin_sys_mkdirat(RATTLE_LINUX_AT_FDCWD, path, mode);
}

int64_t rattle_darwin_sys_readlink(const char *path, char *buf, size_t bufsiz) {
    return rattle_darwin_sys_readlinkat(RATTLE_LINUX_AT_FDCWD, path, buf, bufsiz);
}

int64_t rattle_darwin_sys_getdents(int32_t fd, void *dirp, uint32_t count) {
    return rattle_darwin_sys_getdents64(fd, dirp, count);
}

int64_t rattle_darwin_sys_pipe(int32_t pipefd[2]) {
    return rattle_darwin_sys_pipe2(pipefd, 0);
}

int64_t rattle_darwin_sys_accept(int32_t sockfd, void *addr, uint32_t *addrlen) {
    return rattle_darwin_sys_accept4(sockfd, addr, addrlen, 0);
}

int64_t rattle_darwin_sys_accept4_no_address(int32_t sockfd, uint64_t addr, uint64_t addrlen,
                                             int32_t flags) {
    (void)addr;
    (void)addrlen;
    return rattle_darwin_sys_accept4(sockfd, NULL, NULL, flags);
}

int64_t rattle_darwin_sys_fchdir(int32_t fd) {
    int r = fchdir((int)fd);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_truncate(const char *path, int64_t length) {
    int r = truncate(path, (off_t)length);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_umask(uint32_t mask) {
    return (int64_t)umask((mode_t)mask);
}

int64_t rattle_darwin_sys_chmod(const char *path, uint32_t mode) {
    int r = chmod(path, (mode_t)mode);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_fchmod(int32_t fd, uint32_t mode) {
    int r = fchmod((int)fd, (mode_t)mode);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_fchmodat(int32_t dirfd, const char *path, uint32_t mode) {
    int r = fchmodat(translate_dirfd(dirfd), path, (mode_t)mode, 0);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_fchmodat2(int32_t dirfd, const char *path, uint32_t mode, int32_t flags) {
    int r = fchmodat(translate_dirfd(dirfd), path, (mode_t)mode, translate_at_flags(flags));
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_chown(const char *path, uint32_t owner, uint32_t group) {
    int r = chown(path, (uid_t)owner, (gid_t)group);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_lchown(const char *path, uint32_t owner, uint32_t group) {
    int r = lchown(path, (uid_t)owner, (gid_t)group);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_fchown(int32_t fd, uint32_t owner, uint32_t group) {
    int r = fchown((int)fd, (uid_t)owner, (gid_t)group);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_fchownat(int32_t dirfd, const char *path, uint32_t owner, uint32_t group,
                                   int32_t flags) {
    int r = fchownat(translate_dirfd(dirfd), path, (uid_t)owner, (gid_t)group,
                     translate_at_flags(flags));
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_symlink(const char *target, const char *linkpath) {
    int r = symlink(target, linkpath);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_symlinkat(const char *target, int32_t newdirfd, const char *linkpath) {
    int r = symlinkat(target, translate_dirfd(newdirfd), linkpath);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_link(const char *oldpath, const char *newpath) {
    int r = link(oldpath, newpath);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_linkat(int32_t olddirfd, const char *oldpath, int32_t newdirfd,
                                 const char *newpath, int32_t flags) {
    int r = linkat(translate_dirfd(olddirfd), oldpath, translate_dirfd(newdirfd), newpath,
                   translate_at_flags(flags));
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_access(const char *path, int32_t mode) {
    int r = access(path, (int)mode);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_faccessat(int32_t dirfd, const char *path, int32_t mode) {
    int r = faccessat(translate_dirfd(dirfd), path, (int)mode, 0);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_faccessat2(int32_t dirfd, const char *path, int32_t mode, int32_t flags) {
    int r = faccessat(translate_dirfd(dirfd), path, (int)mode, translate_at_flags(flags));
    return (r < 0) ? ret_errno() : 0;
}

static long translate_utime_nsec(int64_t lnsec) {
    if (lnsec == 0x3fffffff) { /* Linux UTIME_NOW */
        return UTIME_NOW;
    }
    if (lnsec == 0x3ffffffe) { /* Linux UTIME_OMIT */
        return UTIME_OMIT;
    }
    return (long)lnsec;
}

int64_t rattle_darwin_sys_utimensat(int32_t dirfd, const char *path, const void *times,
                                    int32_t flags) {
    struct timespec dtimes[2];
    const struct timespec *ptr = NULL;
    if (times != NULL) {
        for (int i = 0; i < 2; i++) {
            int64_t sec = 0;
            int64_t nsec = 0;
            memcpy(&sec, (const uint8_t *)times + (size_t)i * 16, 8);
            memcpy(&nsec, (const uint8_t *)times + (size_t)i * 16 + 8, 8);
            dtimes[i].tv_sec = (time_t)sec;
            dtimes[i].tv_nsec = translate_utime_nsec(nsec);
        }
        ptr = dtimes;
    }
    int r;
    if (path == NULL) {
        r = futimens((int)dirfd, ptr);
    } else {
        r = utimensat(translate_dirfd(dirfd), path, ptr, translate_at_flags(flags));
    }
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_utimes(const char *path, const void *times) {
    struct timeval dtv[2];
    const struct timeval *ptr = NULL;
    if (times != NULL) {
        for (int i = 0; i < 2; i++) {
            int64_t sec = 0;
            int64_t usec = 0;
            memcpy(&sec, (const uint8_t *)times + (size_t)i * 16, 8);
            memcpy(&usec, (const uint8_t *)times + (size_t)i * 16 + 8, 8);
            dtv[i].tv_sec = (time_t)sec;
            dtv[i].tv_usec = (suseconds_t)usec;
        }
        ptr = dtv;
    }
    int r = utimes(path, ptr);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_utime(const char *path, const void *times) {
    struct utimbuf buf;
    const struct utimbuf *ptr = NULL;
    if (times != NULL) {
        int64_t actime = 0;
        int64_t modtime = 0;
        memcpy(&actime, (const uint8_t *)times, 8);
        memcpy(&modtime, (const uint8_t *)times + 8, 8);
        buf.actime = (time_t)actime;
        buf.modtime = (time_t)modtime;
        ptr = &buf;
    }
    int r = utime(path, ptr);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_futimesat(int32_t dirfd, const char *path, const void *times) {
    struct timespec dtimes[2];
    const struct timespec *ptr = NULL;
    if (times != NULL) {
        for (int i = 0; i < 2; i++) {
            int64_t sec = 0;
            int64_t usec = 0;
            memcpy(&sec, (const uint8_t *)times + (size_t)i * 16, 8);
            memcpy(&usec, (const uint8_t *)times + (size_t)i * 16 + 8, 8);
            dtimes[i].tv_sec = (time_t)sec;
            dtimes[i].tv_nsec = (long)(usec * 1000);
        }
        ptr = dtimes;
    }
    int r = (path == NULL) ? futimens((int)dirfd, ptr)
                           : utimensat(translate_dirfd(dirfd), path, ptr, 0);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_flock(int32_t fd, int32_t operation) {
    int r = flock((int)fd, (int)operation);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_sync(void) {
    sync();
    return 0;
}

int64_t rattle_darwin_sys_chroot(const char *path) {
    int r = chroot(path);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_getuid(void) {
    return (int64_t)getuid();
}

int64_t rattle_darwin_sys_geteuid(void) {
    return (int64_t)geteuid();
}

int64_t rattle_darwin_sys_getgid(void) {
    return (int64_t)getgid();
}

int64_t rattle_darwin_sys_getegid(void) {
    return (int64_t)getegid();
}

int64_t rattle_darwin_sys_getppid(void) {
    return (int64_t)getppid();
}

int64_t rattle_darwin_sys_getpgrp(void) {
    return (int64_t)getpgrp();
}

int64_t rattle_darwin_sys_getpgid(int32_t pid) {
    pid_t r = getpgid((pid_t)pid);
    return (r < 0) ? ret_errno() : (int64_t)r;
}

int64_t rattle_darwin_sys_getsid(int32_t pid) {
    pid_t r = getsid((pid_t)pid);
    return (r < 0) ? ret_errno() : (int64_t)r;
}

int64_t rattle_darwin_sys_setsid(void) {
    pid_t r = setsid();
    return (r < 0) ? ret_errno() : (int64_t)r;
}

int64_t rattle_darwin_sys_getgroups(int32_t size, uint32_t *list) {
    int r = getgroups((int)size, (gid_t *)list);
    return (r < 0) ? ret_errno() : (int64_t)r;
}

int64_t rattle_darwin_sys_getresuid(uint32_t *ruid, uint32_t *euid, uint32_t *suid) {
    uint32_t r = (uint32_t)getuid();
    uint32_t e = (uint32_t)geteuid();
    if (ruid != NULL) {
        *ruid = r;
    }
    if (euid != NULL) {
        *euid = e;
    }
    if (suid != NULL) {
        *suid = e;
    }
    return 0;
}

int64_t rattle_darwin_sys_getresgid(uint32_t *rgid, uint32_t *egid, uint32_t *sgid) {
    uint32_t r = (uint32_t)getgid();
    uint32_t e = (uint32_t)getegid();
    if (rgid != NULL) {
        *rgid = r;
    }
    if (egid != NULL) {
        *egid = e;
    }
    if (sgid != NULL) {
        *sgid = e;
    }
    return 0;
}

int64_t rattle_darwin_sys_gettid(void) {
    return (int64_t)getpid();
}

int64_t rattle_darwin_sys_getrusage(int32_t who, void *usage) {
    if (usage == NULL) {
        return rattle_darwin_errno_to_linux(EFAULT);
    }
    int r = getrusage((int)who, (struct rusage *)usage);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_getpriority(int32_t which, uint32_t who) {
    *__error() = 0;
    int r = getpriority((int)which, (id_t)who);
    if (r == -1 && *__error() != 0) {
        return ret_errno();
    }
    /* Linux getpriority syscall returns 20 - nice (range 1..40). */
    return (int64_t)(20 - r);
}

int64_t rattle_darwin_sys_setpriority(int32_t which, uint32_t who, int32_t prio) {
    int r = setpriority((int)which, (id_t)who, (int)prio);
    return (r < 0) ? ret_errno() : 0;
}

static int translate_rlimit_to_darwin(uint32_t lres) {
    switch (lres) {
    case 0:
        return RLIMIT_CPU;
    case 1:
        return RLIMIT_FSIZE;
    case 2:
        return RLIMIT_DATA;
    case 3:
        return RLIMIT_STACK;
    case 4:
        return RLIMIT_CORE;
    case 5:
        return RLIMIT_RSS;
    case 6:
        return RLIMIT_NPROC;
    case 7:
        return RLIMIT_NOFILE;
    case 8:
        return RLIMIT_MEMLOCK;
    case 9:
        return RLIMIT_AS;
    default:
        return -1;
    }
}

int64_t rattle_darwin_sys_prlimit64(int32_t pid, uint32_t resource, const void *new_limit,
                                    void *old_limit) {
    if (pid != 0 && pid != (int32_t)getpid()) {
        return rattle_darwin_errno_to_linux(EPERM);
    }
    int dres = translate_rlimit_to_darwin(resource);
    if (dres < 0) {
        return rattle_darwin_errno_to_linux(EINVAL);
    }
    if (old_limit != NULL) {
        struct rlimit ol;
        if (getrlimit(dres, &ol) < 0) {
            return ret_errno();
        }
        uint64_t cur = (uint64_t)ol.rlim_cur;
        uint64_t max = (uint64_t)ol.rlim_max;
        memcpy((uint8_t *)old_limit, &cur, 8);
        memcpy((uint8_t *)old_limit + 8, &max, 8);
    }
    if (new_limit != NULL) {
        struct rlimit nl;
        uint64_t cur = 0;
        uint64_t max = 0;
        memcpy(&cur, (const uint8_t *)new_limit, 8);
        memcpy(&max, (const uint8_t *)new_limit + 8, 8);
        nl.rlim_cur = (rlim_t)cur;
        nl.rlim_max = (rlim_t)max;
        if (setrlimit(dres, &nl) < 0) {
            return ret_errno();
        }
    }
    return 0;
}

int64_t rattle_darwin_sys_uname(void *buf) {
    if (buf == NULL) {
        return rattle_darwin_errno_to_linux(EFAULT);
    }
    struct utsname u;
    if (uname(&u) < 0) {
        return ret_errno();
    }
    /* Linux `struct new_utsname`: 6 fields of 65 bytes each = 390 bytes. */
    uint8_t *out = (uint8_t *)buf;
    memset(out, 0, 390);
    strncpy((char *)(out + 0), u.sysname, 64);
    strncpy((char *)(out + 65), u.nodename, 64);
    strncpy((char *)(out + 130), u.release, 64);
    strncpy((char *)(out + 195), u.version, 64);
    strncpy((char *)(out + 260), u.machine, 64);
    return 0;
}

int64_t rattle_darwin_sys_sethostname(const char *name, size_t len) {
    int r = sethostname(name, (int)len);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_setdomainname(const char *name, size_t len) {
    int r = setdomainname(name, (int)len);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_sched_get_priority_max(int32_t policy) {
    int r = sched_get_priority_max((int)policy);
    return (r < 0) ? ret_errno() : (int64_t)r;
}

int64_t rattle_darwin_sys_sched_get_priority_min(int32_t policy) {
    int r = sched_get_priority_min((int)policy);
    return (r < 0) ? ret_errno() : (int64_t)r;
}

int64_t rattle_darwin_sys_rt_sigprocmask_block(int32_t how, const void *set, void *oldset,
                                               size_t sigsetsize) {
    return rattle_darwin_sys_rt_sigprocmask(how, set, oldset, sigsetsize);
}

int64_t rattle_darwin_sys_time(int64_t *tloc) {
    time_t t = time(NULL);
    if (t == (time_t)-1) {
        return ret_errno();
    }
    if (tloc != NULL) {
        *tloc = (int64_t)t;
    }
    return (int64_t)t;
}

int64_t rattle_darwin_sys_gettimeofday(void *tv, void *tz) {
    struct timeval dtv;
    int r = gettimeofday(tv ? &dtv : NULL, tz);
    if (r < 0) {
        return ret_errno();
    }
    if (tv != NULL) {
        int64_t sec = (int64_t)dtv.tv_sec;
        int64_t usec = (int64_t)dtv.tv_usec;
        memcpy((uint8_t *)tv, &sec, 8);
        memcpy((uint8_t *)tv + 8, &usec, 8);
    }
    return 0;
}

int64_t rattle_darwin_sys_settimeofday(const void *tv, const void *tz) {
    struct timeval dtv;
    const struct timeval *ptr = NULL;
    if (tv != NULL) {
        int64_t sec = 0;
        int64_t usec = 0;
        memcpy(&sec, (const uint8_t *)tv, 8);
        memcpy(&usec, (const uint8_t *)tv + 8, 8);
        dtv.tv_sec = (time_t)sec;
        dtv.tv_usec = (suseconds_t)usec;
        ptr = &dtv;
    }
    int r = settimeofday(ptr, (const struct timezone *)tz);
    return (r < 0) ? ret_errno() : 0;
}

int64_t rattle_darwin_sys_clock_getres(uint32_t clk_id, void *res) {
    clockid_t dclk;
    switch (clk_id) {
    case RATTLE_LINUX_CLOCK_REALTIME:
        dclk = CLOCK_REALTIME;
        break;
    case RATTLE_LINUX_CLOCK_MONOTONIC:
        dclk = CLOCK_MONOTONIC;
        break;
    case RATTLE_LINUX_CLOCK_PROCESS_CPUTIME_ID:
        dclk = CLOCK_PROCESS_CPUTIME_ID;
        break;
    case RATTLE_LINUX_CLOCK_THREAD_CPUTIME_ID:
        dclk = CLOCK_THREAD_CPUTIME_ID;
        break;
    case RATTLE_LINUX_CLOCK_MONOTONIC_RAW:
        dclk = CLOCK_MONOTONIC_RAW;
        break;
    default:
        return rattle_darwin_errno_to_linux(EINVAL);
    }
    struct timespec ts;
    if (clock_getres(dclk, res ? &ts : NULL) < 0) {
        return ret_errno();
    }
    if (res != NULL) {
        int64_t sec = (int64_t)ts.tv_sec;
        int64_t nsec = (int64_t)ts.tv_nsec;
        memcpy((uint8_t *)res, &sec, 8);
        memcpy((uint8_t *)res + 8, &nsec, 8);
    }
    return 0;
}

int64_t rattle_darwin_sys_clock_nanosleep(uint32_t clk_id, int32_t flags, const void *req,
                                          void *rem) {
    (void)clk_id;
    if (flags != 0) {
        return rattle_darwin_errno_to_linux(ENOSYS);
    }
    return rattle_darwin_sys_nanosleep(req, rem);
}

int64_t rattle_darwin_sys_times(void *buf) {
    struct tms t;
    clock_t r = times(&t);
    if (r == (clock_t)-1) {
        return ret_errno();
    }
    if (buf != NULL) {
        int64_t utime = (int64_t)t.tms_utime;
        int64_t stime = (int64_t)t.tms_stime;
        int64_t cutime = (int64_t)t.tms_cutime;
        int64_t cstime = (int64_t)t.tms_cstime;
        memcpy((uint8_t *)buf + 0, &utime, 8);
        memcpy((uint8_t *)buf + 8, &stime, 8);
        memcpy((uint8_t *)buf + 16, &cutime, 8);
        memcpy((uint8_t *)buf + 24, &cstime, 8);
    }
    return (int64_t)r;
}

int64_t rattle_darwin_sys_fcntl_dupfd(int32_t fd, int32_t cmd, uint64_t arg) {
    return rattle_darwin_sys_fcntl(fd, cmd, arg);
}

int64_t rattle_darwin_sys_fcntl_dupfd_cloexec(int32_t fd, int32_t cmd, uint64_t arg) {
    return rattle_darwin_sys_fcntl(fd, cmd, arg);
}

int64_t rattle_darwin_sys_fcntl_getfd(int32_t fd, int32_t cmd) {
    return rattle_darwin_sys_fcntl(fd, cmd, 0);
}

int64_t rattle_darwin_sys_fcntl_setfd(int32_t fd, int32_t cmd, uint64_t arg) {
    return rattle_darwin_sys_fcntl(fd, cmd, arg);
}

int64_t rattle_darwin_sys_fcntl_getfl(int32_t fd, int32_t cmd) {
    return rattle_darwin_sys_fcntl(fd, cmd, 0);
}

int64_t rattle_darwin_sys_ioctl_fionbio(int32_t fd, uint64_t request, uint64_t arg) {
    return rattle_darwin_sys_ioctl(fd, request, arg);
}

int64_t rattle_darwin_sys_ioctl_fionread(int32_t fd, uint64_t request, uint64_t arg) {
    return rattle_darwin_sys_ioctl(fd, request, arg);
}

int64_t rattle_darwin_sys_ioctl_tiocgwinsz(int32_t fd, uint64_t request, uint64_t arg) {
    return rattle_darwin_sys_ioctl(fd, request, arg);
}

int64_t rattle_darwin_sys_socketpair(int32_t domain, int32_t type, int32_t protocol,
                                     int32_t sv[2]) {
    if (sv == NULL) {
        return rattle_darwin_errno_to_linux(EFAULT);
    }
    int32_t extra = type & (RATTLE_LINUX_O_NONBLOCK | RATTLE_LINUX_O_CLOEXEC);
    int32_t base_type = type & ~(RATTLE_LINUX_O_NONBLOCK | RATTLE_LINUX_O_CLOEXEC);
    int fds[2];
    if (socketpair(translate_domain_to_darwin(domain), (int)base_type, (int)protocol, fds) < 0) {
        return ret_errno();
    }
    if (apply_fd_flags(fds[0], extra) < 0 || apply_fd_flags(fds[1], extra) < 0) {
        int saved = *__error();
        close(fds[0]);
        close(fds[1]);
        return rattle_darwin_errno_to_linux(saved);
    }
    sv[0] = (int32_t)fds[0];
    sv[1] = (int32_t)fds[1];
    return 0;
}

int64_t rattle_darwin_sys_sendto(int32_t sockfd, const void *buf, size_t len, int32_t flags,
                                 const void *dest_addr, uint32_t addrlen) {
    struct sockaddr_storage ss;
    socklen_t dlen = 0;
    const struct sockaddr *dst = NULL;
    if (dest_addr != NULL && addrlen > 0) {
        if (sockaddr_linux_to_darwin(dest_addr, addrlen, &ss, &dlen) < 0) {
            return ret_errno();
        }
        dst = (const struct sockaddr *)&ss;
    }
    ssize_t r = sendto((int)sockfd, buf, len, (int)flags, dst, dlen);
    return (r < 0) ? ret_errno() : (int64_t)r;
}

int64_t rattle_darwin_sys_recvfrom(int32_t sockfd, void *buf, size_t len, int32_t flags,
                                   void *src_addr, uint32_t *addrlen) {
    struct sockaddr_storage ss;
    socklen_t dlen = sizeof(ss);
    ssize_t r = recvfrom((int)sockfd, buf, len, (int)flags,
                         src_addr ? (struct sockaddr *)&ss : NULL, src_addr ? &dlen : NULL);
    if (r < 0) {
        return ret_errno();
    }
    if (src_addr != NULL && addrlen != NULL) {
        sockaddr_darwin_to_linux(&ss, dlen, src_addr, addrlen);
    }
    return (int64_t)r;
}

int64_t rattle_darwin_sys_recvfrom_no_address(int32_t sockfd, void *buf, size_t len, int32_t flags,
                                              uint64_t ignored) {
    (void)ignored;
    return rattle_darwin_sys_recvfrom(sockfd, buf, len, flags, NULL, NULL);
}

int64_t rattle_darwin_sys_ppoll(void *fds, uint64_t nfds, const void *tmo_p, const void *sigmask) {
    (void)sigmask;
    int timeout_ms = -1;
    if (tmo_p != NULL) {
        int64_t sec = 0;
        int64_t nsec = 0;
        memcpy(&sec, (const uint8_t *)tmo_p, 8);
        memcpy(&nsec, (const uint8_t *)tmo_p + 8, 8);
        int64_t ms = sec * 1000 + (nsec + 999999) / 1000000;
        timeout_ms = (ms > 0x7fffffff) ? 0x7fffffff : (int)ms;
    }
    return rattle_darwin_sys_poll(fds, nfds, timeout_ms);
}

int64_t rattle_darwin_sys_select(int32_t nfds, void *readfds, void *writefds, void *exceptfds,
                                 void *timeout) {
    struct timeval tv;
    struct timeval *tvp = NULL;
    if (timeout != NULL) {
        int64_t sec = 0;
        int64_t usec = 0;
        memcpy(&sec, (const uint8_t *)timeout, 8);
        memcpy(&usec, (const uint8_t *)timeout + 8, 8);
        tv.tv_sec = (time_t)sec;
        tv.tv_usec = (suseconds_t)usec;
        tvp = &tv;
    }
    int r = select((int)nfds, (fd_set *)readfds, (fd_set *)writefds, (fd_set *)exceptfds, tvp);
    if (r < 0) {
        return ret_errno();
    }
    return (int64_t)r;
}

int64_t rattle_darwin_sys_pselect6(int32_t nfds, void *readfds, void *writefds, void *exceptfds,
                                   const void *timeout, const void *sigmask) {
    (void)sigmask;
    struct timespec ts;
    struct timespec *tsp = NULL;
    if (timeout != NULL) {
        int64_t sec = 0;
        int64_t nsec = 0;
        memcpy(&sec, (const uint8_t *)timeout, 8);
        memcpy(&nsec, (const uint8_t *)timeout + 8, 8);
        ts.tv_sec = (time_t)sec;
        ts.tv_nsec = (long)nsec;
        tsp = &ts;
    }
    int r =
        pselect((int)nfds, (fd_set *)readfds, (fd_set *)writefds, (fd_set *)exceptfds, tsp, NULL);
    return (r < 0) ? ret_errno() : (int64_t)r;
}

int64_t rattle_darwin_sys_kqueue(void) {
    int r = kqueue();
    return (r < 0) ? ret_errno() : (int64_t)r;
}

int64_t rattle_darwin_sys_kevent(int32_t kq, const void *changelist, int32_t nchanges,
                                 void *eventlist, int32_t nevents, const void *timeout) {
    struct timespec ts;
    const struct timespec *tsp = NULL;
    if (timeout != NULL) {
        int64_t sec = 0;
        int64_t nsec = 0;
        memcpy(&sec, (const uint8_t *)timeout, 8);
        memcpy(&nsec, (const uint8_t *)timeout + 8, 8);
        ts.tv_sec = (time_t)sec;
        ts.tv_nsec = (long)nsec;
        tsp = &ts;
    }
    int r = kevent((int)kq, (const struct kevent *)changelist, (int)nchanges,
                   (struct kevent *)eventlist, (int)nevents, tsp);
    return (r < 0) ? ret_errno() : (int64_t)r;
}

#define RATTLE_GETSOCKOPT_FWD(suffix)                                                              \
    int64_t rattle_darwin_sys_getsockopt_##suffix(int32_t fd, int32_t level, int32_t opt,          \
                                                  void *val, uint32_t *len) {                      \
        return rattle_darwin_sys_getsockopt(fd, level, opt, val, len);                             \
    }

#define RATTLE_SETSOCKOPT_FWD(suffix)                                                              \
    int64_t rattle_darwin_sys_setsockopt_##suffix(int32_t fd, int32_t level, int32_t opt,          \
                                                  const void *val, uint32_t len) {                 \
        return rattle_darwin_sys_setsockopt(fd, level, opt, val, len);                             \
    }

RATTLE_GETSOCKOPT_FWD(broadcast)
RATTLE_GETSOCKOPT_FWD(error)
RATTLE_GETSOCKOPT_FWD(ip_multicast_loop)
RATTLE_GETSOCKOPT_FWD(ip_multicast_ttl)
RATTLE_GETSOCKOPT_FWD(ip_ttl)
RATTLE_GETSOCKOPT_FWD(ipv6_multicast_hops)
RATTLE_GETSOCKOPT_FWD(ipv6_multicast_loop)
RATTLE_GETSOCKOPT_FWD(ipv6_unicast_hops)
RATTLE_GETSOCKOPT_FWD(ipv6_v6only)
RATTLE_GETSOCKOPT_FWD(keepalive)
RATTLE_GETSOCKOPT_FWD(keepcnt)
RATTLE_GETSOCKOPT_FWD(keepidle)
RATTLE_GETSOCKOPT_FWD(keepintvl)
RATTLE_GETSOCKOPT_FWD(linger)
RATTLE_GETSOCKOPT_FWD(nodelay)
RATTLE_GETSOCKOPT_FWD(rcvbuf)
RATTLE_GETSOCKOPT_FWD(rcvtimeo)
RATTLE_GETSOCKOPT_FWD(reuseaddr)
RATTLE_GETSOCKOPT_FWD(reuseport)
RATTLE_GETSOCKOPT_FWD(sndbuf)
RATTLE_GETSOCKOPT_FWD(sndtimeo)
RATTLE_GETSOCKOPT_FWD(type)

RATTLE_SETSOCKOPT_FWD(broadcast)
RATTLE_SETSOCKOPT_FWD(ip_multicast_loop)
RATTLE_SETSOCKOPT_FWD(ip_multicast_ttl)
RATTLE_SETSOCKOPT_FWD(ip_ttl)
RATTLE_SETSOCKOPT_FWD(ipv6_multicast_hops)
RATTLE_SETSOCKOPT_FWD(ipv6_multicast_loop)
RATTLE_SETSOCKOPT_FWD(ipv6_unicast_hops)
RATTLE_SETSOCKOPT_FWD(ipv6_v6only)
RATTLE_SETSOCKOPT_FWD(keepalive)
RATTLE_SETSOCKOPT_FWD(keepcnt)
RATTLE_SETSOCKOPT_FWD(keepidle)
RATTLE_SETSOCKOPT_FWD(keepintvl)
RATTLE_SETSOCKOPT_FWD(linger)
RATTLE_SETSOCKOPT_FWD(nodelay)
RATTLE_SETSOCKOPT_FWD(rcvbuf)
RATTLE_SETSOCKOPT_FWD(rcvtimeo)
RATTLE_SETSOCKOPT_FWD(reuseaddr)
RATTLE_SETSOCKOPT_FWD(reuseport)
RATTLE_SETSOCKOPT_FWD(sndbuf)
RATTLE_SETSOCKOPT_FWD(sndtimeo)
