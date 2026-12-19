/*
 * Copyright 2026 Anthropic PBC
 * SPDX-License-Identifier: Apache-2.0
 *
 * Darwin/arm64 syscall compatibility shim backing Rattle's `#[system_call]`
 * ABI over stable libSystem.B.dylib APIs (zero raw `svc #0x80`).
 */

#ifndef RATTLE_DARWIN_SYSCALLS_H
#define RATTLE_DARWIN_SYSCALLS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* --- x86-64 Linux ABI constants used across the shim boundary --- */

#define RATTLE_LINUX_AT_FDCWD (-100)
#define RATTLE_LINUX_AT_SYMLINK_NOFOLLOW 0x100
#define RATTLE_LINUX_AT_REMOVEDIR 0x200
#define RATTLE_LINUX_AT_SYMLINK_FOLLOW 0x400
#define RATTLE_LINUX_AT_EMPTY_PATH 0x1000

#define RATTLE_LINUX_O_ACCMODE 0x3
#define RATTLE_LINUX_O_RDONLY 0x0
#define RATTLE_LINUX_O_WRONLY 0x1
#define RATTLE_LINUX_O_RDWR 0x2
#define RATTLE_LINUX_O_CREAT 0x40
#define RATTLE_LINUX_O_EXCL 0x80
#define RATTLE_LINUX_O_NOCTTY 0x100
#define RATTLE_LINUX_O_TRUNC 0x200
#define RATTLE_LINUX_O_APPEND 0x400
#define RATTLE_LINUX_O_NONBLOCK 0x800
#define RATTLE_LINUX_O_DSYNC 0x1000
#define RATTLE_LINUX_O_DIRECTORY 0x10000
#define RATTLE_LINUX_O_NOFOLLOW 0x20000
#define RATTLE_LINUX_O_CLOEXEC 0x80000

#define RATTLE_LINUX_RENAME_NOREPLACE 1u
#define RATTLE_LINUX_RENAME_EXCHANGE 2u

#define RATTLE_LINUX_CLOCK_REALTIME 0u
#define RATTLE_LINUX_CLOCK_MONOTONIC 1u
#define RATTLE_LINUX_CLOCK_PROCESS_CPUTIME_ID 2u
#define RATTLE_LINUX_CLOCK_THREAD_CPUTIME_ID 3u
#define RATTLE_LINUX_CLOCK_MONOTONIC_RAW 4u

/* Linux x86-64 `struct stat` (144 bytes). */
struct rattle_linux_stat {
    uint64_t st_dev;
    uint64_t st_ino;
    uint64_t st_nlink;
    uint32_t st_mode;
    uint32_t st_uid;
    uint32_t st_gid;
    uint32_t __pad0;
    uint64_t st_rdev;
    int64_t st_size;
    int64_t st_blksize;
    int64_t st_blocks;
    int64_t st_atime_sec;
    int64_t st_atime_nsec;
    int64_t st_mtime_sec;
    int64_t st_mtime_nsec;
    int64_t st_ctime_sec;
    int64_t st_ctime_nsec;
    int64_t pad_unused[3];
};

/* Packed Linux `struct linux_dirent64` header (followed by NUL-terminated d_name). */
struct rattle_linux_dirent64 {
    uint64_t d_ino;
    int64_t d_off;
    uint16_t d_reclen;
    uint8_t d_type;
    char d_name[];
};

/* Helper: translate positive Darwin errno to negative Linux errno. */
int64_t rattle_darwin_errno_to_linux(int darwin_err);

/* --- File / FS I/O --- */
int64_t rattle_darwin_sys_read(int32_t fd, void *buf, size_t count);
int64_t rattle_darwin_sys_write(int32_t fd, const void *buf, size_t count);
int64_t rattle_darwin_sys_readv(int32_t fd, const void *iov, int32_t iovcnt);
int64_t rattle_darwin_sys_writev(int32_t fd, const void *iov, int32_t iovcnt);
int64_t rattle_darwin_sys_pread64(int32_t fd, void *buf, size_t count, int64_t offset);
int64_t rattle_darwin_sys_pwrite64(int32_t fd, const void *buf, size_t count, int64_t offset);
int64_t rattle_darwin_sys_preadv(int32_t fd, const void *iov, int32_t iovcnt, int64_t offset);
int64_t rattle_darwin_sys_pwritev(int32_t fd, const void *iov, int32_t iovcnt, int64_t offset);
int64_t rattle_darwin_sys_preadv2(int32_t fd, const void *iov, int32_t iovcnt, int64_t offset,
                                  int32_t flags);
int64_t rattle_darwin_sys_pwritev2(int32_t fd, const void *iov, int32_t iovcnt, int64_t offset,
                                   int32_t flags);
int64_t rattle_darwin_sys_openat(int32_t dirfd, const char *path, int32_t flags, uint32_t mode);
int64_t rattle_darwin_sys_close(int32_t fd);
int64_t rattle_darwin_sys_fstat(int32_t fd, void *statbuf);
int64_t rattle_darwin_sys_newfstatat(int32_t dirfd, const char *path, void *statbuf, int32_t flags);
int64_t rattle_darwin_sys_fsync(int32_t fd);
int64_t rattle_darwin_sys_fdatasync(int32_t fd);
int64_t rattle_darwin_sys_ftruncate(int32_t fd, int64_t length);
int64_t rattle_darwin_sys_lseek(int32_t fd, int64_t offset, int32_t whence);
int64_t rattle_darwin_sys_renameat2(int32_t olddirfd, const char *oldpath, int32_t newdirfd,
                                    const char *newpath, uint32_t flags);
int64_t rattle_darwin_sys_unlinkat(int32_t dirfd, const char *path, int32_t flags);
int64_t rattle_darwin_sys_mkdirat(int32_t dirfd, const char *path, uint32_t mode);
int64_t rattle_darwin_sys_getdents64(int32_t fd, void *dirp, uint32_t count);
int64_t rattle_darwin_sys_getcwd(char *buf, size_t size);
int64_t rattle_darwin_sys_chdir(const char *path);
int64_t rattle_darwin_sys_readlinkat(int32_t dirfd, const char *path, char *buf, size_t bufsiz);
int64_t rattle_darwin_sys_statx(int32_t dirfd, const char *path, int32_t flags, uint32_t mask,
                                void *statxbuf);

/* --- Process / Pipes / Env --- */
int64_t rattle_darwin_sys_pipe2(int32_t pipefd[2], int32_t flags);
int64_t rattle_darwin_sys_dup(int32_t oldfd);
int64_t rattle_darwin_sys_dup2(int32_t oldfd, int32_t newfd);
int64_t rattle_darwin_sys_dup3(int32_t oldfd, int32_t newfd, int32_t flags);
int64_t rattle_darwin_sys_fcntl(int32_t fd, int32_t cmd, uint64_t arg);
int64_t rattle_darwin_sys_ioctl(int32_t fd, uint64_t request, uint64_t arg);
int64_t rattle_darwin_sys_fork(void);
int64_t rattle_darwin_sys_execve(const char *path, char *const argv[], char *const envp[]);
int64_t rattle_darwin_sys_wait4(int32_t pid, int32_t *wstatus, int32_t options, void *rusage);
int64_t rattle_darwin_sys_kill(int32_t pid, int32_t sig);
int64_t rattle_darwin_sys_getpid(void);
void rattle_darwin_sys_exit_group(int32_t status);
int64_t rattle_darwin_sys_sched_getaffinity(int32_t pid, size_t cpusetsize, void *mask);

/* --- Clocks / Random / Signals / Net --- */
int64_t rattle_darwin_sys_clock_gettime(uint32_t clk_id, void *tp);
int64_t rattle_darwin_sys_nanosleep(const void *req, void *rem);
int64_t rattle_darwin_sys_getrandom(void *buf, size_t buflen, uint32_t flags);
int64_t rattle_darwin_sys_rt_sigaction(int32_t signum, const void *act, void *oldact,
                                       size_t sigsetsize);
int64_t rattle_darwin_sys_rt_sigprocmask(int32_t how, const void *set, void *oldset,
                                         size_t sigsetsize);
int64_t rattle_darwin_sys_socket(int32_t domain, int32_t type, int32_t protocol);
int64_t rattle_darwin_sys_bind(int32_t sockfd, const void *addr, uint32_t addrlen);
int64_t rattle_darwin_sys_listen(int32_t sockfd, int32_t backlog);
int64_t rattle_darwin_sys_accept4(int32_t sockfd, void *addr, uint32_t *addrlen, int32_t flags);
int64_t rattle_darwin_sys_connect(int32_t sockfd, const void *addr, uint32_t addrlen);
int64_t rattle_darwin_sys_setsockopt(int32_t sockfd, int32_t level, int32_t optname,
                                     const void *optval, uint32_t optlen);
int64_t rattle_darwin_sys_getsockopt(int32_t sockfd, int32_t level, int32_t optname,
                                     void *optval, uint32_t *optlen);
int64_t rattle_darwin_sys_getsockname(int32_t sockfd, void *addr, uint32_t *addrlen);
int64_t rattle_darwin_sys_getpeername(int32_t sockfd, void *addr, uint32_t *addrlen);
int64_t rattle_darwin_sys_shutdown(int32_t sockfd, int32_t how);
int64_t rattle_darwin_sys_recvmsg(int32_t sockfd, void *msg, int32_t flags);
int64_t rattle_darwin_sys_sendmsg(int32_t sockfd, const void *msg, int32_t flags);
int64_t rattle_darwin_sys_poll(void *fds, uint64_t nfds, int32_t timeout);
int64_t rattle_darwin_sys_report(const void *buf, size_t count);

#ifdef __cplusplus
}
#endif

#endif /* RATTLE_DARWIN_SYSCALLS_H */
