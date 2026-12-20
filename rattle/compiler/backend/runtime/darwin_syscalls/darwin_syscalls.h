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

/* --- Additional POSIX/BSD wrappers (direct symbol coverage) --- */
int64_t rattle_darwin_sys_open(const char *path, int32_t flags, uint32_t mode);
int64_t rattle_darwin_sys_stat(const char *path, void *statbuf);
int64_t rattle_darwin_sys_lstat(const char *path, void *statbuf);
int64_t rattle_darwin_sys_rename(const char *oldpath, const char *newpath);
int64_t rattle_darwin_sys_renameat(int32_t olddirfd, const char *oldpath, int32_t newdirfd,
                                   const char *newpath);
int64_t rattle_darwin_sys_unlink(const char *path);
int64_t rattle_darwin_sys_rmdir(const char *path);
int64_t rattle_darwin_sys_mkdir(const char *path, uint32_t mode);
int64_t rattle_darwin_sys_readlink(const char *path, char *buf, size_t bufsiz);
int64_t rattle_darwin_sys_getdents(int32_t fd, void *dirp, uint32_t count);
int64_t rattle_darwin_sys_pipe(int32_t pipefd[2]);
int64_t rattle_darwin_sys_accept(int32_t sockfd, void *addr, uint32_t *addrlen);
int64_t rattle_darwin_sys_accept4_no_address(int32_t sockfd, uint64_t addr, uint64_t addrlen,
                                             int32_t flags);

int64_t rattle_darwin_sys_fchdir(int32_t fd);
int64_t rattle_darwin_sys_truncate(const char *path, int64_t length);
int64_t rattle_darwin_sys_umask(uint32_t mask);
int64_t rattle_darwin_sys_chmod(const char *path, uint32_t mode);
int64_t rattle_darwin_sys_fchmod(int32_t fd, uint32_t mode);
int64_t rattle_darwin_sys_fchmodat(int32_t dirfd, const char *path, uint32_t mode);
int64_t rattle_darwin_sys_fchmodat2(int32_t dirfd, const char *path, uint32_t mode, int32_t flags);
int64_t rattle_darwin_sys_chown(const char *path, uint32_t owner, uint32_t group);
int64_t rattle_darwin_sys_lchown(const char *path, uint32_t owner, uint32_t group);
int64_t rattle_darwin_sys_fchown(int32_t fd, uint32_t owner, uint32_t group);
int64_t rattle_darwin_sys_fchownat(int32_t dirfd, const char *path, uint32_t owner, uint32_t group,
                                   int32_t flags);
int64_t rattle_darwin_sys_symlink(const char *target, const char *linkpath);
int64_t rattle_darwin_sys_symlinkat(const char *target, int32_t newdirfd, const char *linkpath);
int64_t rattle_darwin_sys_link(const char *oldpath, const char *newpath);
int64_t rattle_darwin_sys_linkat(int32_t olddirfd, const char *oldpath, int32_t newdirfd,
                                 const char *newpath, int32_t flags);
int64_t rattle_darwin_sys_access(const char *path, int32_t mode);
int64_t rattle_darwin_sys_faccessat(int32_t dirfd, const char *path, int32_t mode);
int64_t rattle_darwin_sys_faccessat2(int32_t dirfd, const char *path, int32_t mode, int32_t flags);
int64_t rattle_darwin_sys_utimensat(int32_t dirfd, const char *path, const void *times,
                                    int32_t flags);
int64_t rattle_darwin_sys_utimes(const char *path, const void *times);
int64_t rattle_darwin_sys_utime(const char *path, const void *times);
int64_t rattle_darwin_sys_futimesat(int32_t dirfd, const char *path, const void *times);
int64_t rattle_darwin_sys_flock(int32_t fd, int32_t operation);
int64_t rattle_darwin_sys_sync(void);
int64_t rattle_darwin_sys_chroot(const char *path);

int64_t rattle_darwin_sys_getuid(void);
int64_t rattle_darwin_sys_geteuid(void);
int64_t rattle_darwin_sys_getgid(void);
int64_t rattle_darwin_sys_getegid(void);
int64_t rattle_darwin_sys_getppid(void);
int64_t rattle_darwin_sys_getpgrp(void);
int64_t rattle_darwin_sys_getpgid(int32_t pid);
int64_t rattle_darwin_sys_getsid(int32_t pid);
int64_t rattle_darwin_sys_setsid(void);
int64_t rattle_darwin_sys_getgroups(int32_t size, uint32_t *list);
int64_t rattle_darwin_sys_getresuid(uint32_t *ruid, uint32_t *euid, uint32_t *suid);
int64_t rattle_darwin_sys_getresgid(uint32_t *rgid, uint32_t *egid, uint32_t *sgid);
int64_t rattle_darwin_sys_gettid(void);
int64_t rattle_darwin_sys_getrusage(int32_t who, void *usage);
int64_t rattle_darwin_sys_getpriority(int32_t which, uint32_t who);
int64_t rattle_darwin_sys_setpriority(int32_t which, uint32_t who, int32_t prio);
int64_t rattle_darwin_sys_prlimit64(int32_t pid, uint32_t resource, const void *new_limit,
                                    void *old_limit);
int64_t rattle_darwin_sys_uname(void *buf);
int64_t rattle_darwin_sys_sethostname(const char *name, size_t len);
int64_t rattle_darwin_sys_setdomainname(const char *name, size_t len);
int64_t rattle_darwin_sys_sched_get_priority_max(int32_t policy);
int64_t rattle_darwin_sys_sched_get_priority_min(int32_t policy);
int64_t rattle_darwin_sys_rt_sigprocmask_block(int32_t how, const void *set, void *oldset,
                                               size_t sigsetsize);

int64_t rattle_darwin_sys_time(int64_t *tloc);
int64_t rattle_darwin_sys_gettimeofday(void *tv, void *tz);
int64_t rattle_darwin_sys_settimeofday(const void *tv, const void *tz);
int64_t rattle_darwin_sys_clock_getres(uint32_t clk_id, void *res);
int64_t rattle_darwin_sys_clock_nanosleep(uint32_t clk_id, int32_t flags, const void *req,
                                          void *rem);
int64_t rattle_darwin_sys_times(void *buf);

int64_t rattle_darwin_sys_fcntl_dupfd(int32_t fd, int32_t cmd, uint64_t arg);
int64_t rattle_darwin_sys_fcntl_dupfd_cloexec(int32_t fd, int32_t cmd, uint64_t arg);
int64_t rattle_darwin_sys_fcntl_getfd(int32_t fd, int32_t cmd);
int64_t rattle_darwin_sys_fcntl_setfd(int32_t fd, int32_t cmd, uint64_t arg);
int64_t rattle_darwin_sys_fcntl_getfl(int32_t fd, int32_t cmd);
int64_t rattle_darwin_sys_ioctl_fionbio(int32_t fd, uint64_t request, uint64_t arg);
int64_t rattle_darwin_sys_ioctl_fionread(int32_t fd, uint64_t request, uint64_t arg);
int64_t rattle_darwin_sys_ioctl_tiocgwinsz(int32_t fd, uint64_t request, uint64_t arg);

int64_t rattle_darwin_sys_socketpair(int32_t domain, int32_t type, int32_t protocol, int32_t sv[2]);
int64_t rattle_darwin_sys_sendto(int32_t sockfd, const void *buf, size_t len, int32_t flags,
                                 const void *dest_addr, uint32_t addrlen);
int64_t rattle_darwin_sys_recvfrom(int32_t sockfd, void *buf, size_t len, int32_t flags,
                                   void *src_addr, uint32_t *addrlen);
int64_t rattle_darwin_sys_recvfrom_no_address(int32_t sockfd, void *buf, size_t len, int32_t flags,
                                              uint64_t ignored);
int64_t rattle_darwin_sys_ppoll(void *fds, uint64_t nfds, const void *tmo_p, const void *sigmask);
int64_t rattle_darwin_sys_select(int32_t nfds, void *readfds, void *writefds, void *exceptfds,
                                 void *timeout);
int64_t rattle_darwin_sys_pselect6(int32_t nfds, void *readfds, void *writefds, void *exceptfds,
                                   const void *timeout, const void *sigmask);
int64_t rattle_darwin_sys_kqueue(void);
int64_t rattle_darwin_sys_kevent(int32_t kq, const void *changelist, int32_t nchanges,
                                 void *eventlist, int32_t nevents, const void *timeout);

int64_t rattle_darwin_sys_getsockopt_broadcast(int32_t fd, int32_t level, int32_t opt, void *val,
                                               uint32_t *len);
int64_t rattle_darwin_sys_getsockopt_error(int32_t fd, int32_t level, int32_t opt, void *val,
                                           uint32_t *len);
int64_t rattle_darwin_sys_getsockopt_ip_multicast_loop(int32_t fd, int32_t level, int32_t opt,
                                                       void *val, uint32_t *len);
int64_t rattle_darwin_sys_getsockopt_ip_multicast_ttl(int32_t fd, int32_t level, int32_t opt,
                                                      void *val, uint32_t *len);
int64_t rattle_darwin_sys_getsockopt_ip_ttl(int32_t fd, int32_t level, int32_t opt, void *val,
                                            uint32_t *len);
int64_t rattle_darwin_sys_getsockopt_ipv6_multicast_hops(int32_t fd, int32_t level, int32_t opt,
                                                         void *val, uint32_t *len);
int64_t rattle_darwin_sys_getsockopt_ipv6_multicast_loop(int32_t fd, int32_t level, int32_t opt,
                                                         void *val, uint32_t *len);
int64_t rattle_darwin_sys_getsockopt_ipv6_unicast_hops(int32_t fd, int32_t level, int32_t opt,
                                                       void *val, uint32_t *len);
int64_t rattle_darwin_sys_getsockopt_ipv6_v6only(int32_t fd, int32_t level, int32_t opt, void *val,
                                                 uint32_t *len);
int64_t rattle_darwin_sys_getsockopt_keepalive(int32_t fd, int32_t level, int32_t opt, void *val,
                                               uint32_t *len);
int64_t rattle_darwin_sys_getsockopt_keepcnt(int32_t fd, int32_t level, int32_t opt, void *val,
                                             uint32_t *len);
int64_t rattle_darwin_sys_getsockopt_keepidle(int32_t fd, int32_t level, int32_t opt, void *val,
                                              uint32_t *len);
int64_t rattle_darwin_sys_getsockopt_keepintvl(int32_t fd, int32_t level, int32_t opt, void *val,
                                               uint32_t *len);
int64_t rattle_darwin_sys_getsockopt_linger(int32_t fd, int32_t level, int32_t opt, void *val,
                                            uint32_t *len);
int64_t rattle_darwin_sys_getsockopt_nodelay(int32_t fd, int32_t level, int32_t opt, void *val,
                                             uint32_t *len);
int64_t rattle_darwin_sys_getsockopt_rcvbuf(int32_t fd, int32_t level, int32_t opt, void *val,
                                            uint32_t *len);
int64_t rattle_darwin_sys_getsockopt_rcvtimeo(int32_t fd, int32_t level, int32_t opt, void *val,
                                              uint32_t *len);
int64_t rattle_darwin_sys_getsockopt_reuseaddr(int32_t fd, int32_t level, int32_t opt, void *val,
                                               uint32_t *len);
int64_t rattle_darwin_sys_getsockopt_reuseport(int32_t fd, int32_t level, int32_t opt, void *val,
                                               uint32_t *len);
int64_t rattle_darwin_sys_getsockopt_sndbuf(int32_t fd, int32_t level, int32_t opt, void *val,
                                            uint32_t *len);
int64_t rattle_darwin_sys_getsockopt_sndtimeo(int32_t fd, int32_t level, int32_t opt, void *val,
                                              uint32_t *len);
int64_t rattle_darwin_sys_getsockopt_type(int32_t fd, int32_t level, int32_t opt, void *val,
                                          uint32_t *len);

int64_t rattle_darwin_sys_setsockopt_broadcast(int32_t fd, int32_t level, int32_t opt,
                                               const void *val, uint32_t len);
int64_t rattle_darwin_sys_setsockopt_ip_multicast_loop(int32_t fd, int32_t level, int32_t opt,
                                                       const void *val, uint32_t len);
int64_t rattle_darwin_sys_setsockopt_ip_multicast_ttl(int32_t fd, int32_t level, int32_t opt,
                                                      const void *val, uint32_t len);
int64_t rattle_darwin_sys_setsockopt_ip_ttl(int32_t fd, int32_t level, int32_t opt, const void *val,
                                            uint32_t len);
int64_t rattle_darwin_sys_setsockopt_ipv6_multicast_hops(int32_t fd, int32_t level, int32_t opt,
                                                         const void *val, uint32_t len);
int64_t rattle_darwin_sys_setsockopt_ipv6_multicast_loop(int32_t fd, int32_t level, int32_t opt,
                                                         const void *val, uint32_t len);
int64_t rattle_darwin_sys_setsockopt_ipv6_unicast_hops(int32_t fd, int32_t level, int32_t opt,
                                                       const void *val, uint32_t len);
int64_t rattle_darwin_sys_setsockopt_ipv6_v6only(int32_t fd, int32_t level, int32_t opt,
                                                 const void *val, uint32_t len);
int64_t rattle_darwin_sys_setsockopt_keepalive(int32_t fd, int32_t level, int32_t opt,
                                               const void *val, uint32_t len);
int64_t rattle_darwin_sys_setsockopt_keepcnt(int32_t fd, int32_t level, int32_t opt,
                                             const void *val, uint32_t len);
int64_t rattle_darwin_sys_setsockopt_keepidle(int32_t fd, int32_t level, int32_t opt,
                                              const void *val, uint32_t len);
int64_t rattle_darwin_sys_setsockopt_keepintvl(int32_t fd, int32_t level, int32_t opt,
                                               const void *val, uint32_t len);
int64_t rattle_darwin_sys_setsockopt_linger(int32_t fd, int32_t level, int32_t opt, const void *val,
                                            uint32_t len);
int64_t rattle_darwin_sys_setsockopt_nodelay(int32_t fd, int32_t level, int32_t opt,
                                             const void *val, uint32_t len);
int64_t rattle_darwin_sys_setsockopt_rcvbuf(int32_t fd, int32_t level, int32_t opt, const void *val,
                                            uint32_t len);
int64_t rattle_darwin_sys_setsockopt_rcvtimeo(int32_t fd, int32_t level, int32_t opt,
                                              const void *val, uint32_t len);
int64_t rattle_darwin_sys_setsockopt_reuseaddr(int32_t fd, int32_t level, int32_t opt,
                                               const void *val, uint32_t len);
int64_t rattle_darwin_sys_setsockopt_reuseport(int32_t fd, int32_t level, int32_t opt,
                                               const void *val, uint32_t len);
int64_t rattle_darwin_sys_setsockopt_sndbuf(int32_t fd, int32_t level, int32_t opt, const void *val,
                                            uint32_t len);
int64_t rattle_darwin_sys_setsockopt_sndtimeo(int32_t fd, int32_t level, int32_t opt,
                                              const void *val, uint32_t len);

#ifdef __cplusplus
}
#endif

#endif /* RATTLE_DARWIN_SYSCALLS_H */
