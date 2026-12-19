/*
 * Copyright 2026 Anthropic PBC
 * SPDX-License-Identifier: Apache-2.0
 *
 * Native Apple Silicon test suite for `darwin_syscalls`.
 */

#include "darwin_syscalls.h"

#include <arpa/inet.h>
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

static void test_errno_mapping(void) {
    assert(rattle_darwin_errno_to_linux(0) == 0);
    assert(rattle_darwin_errno_to_linux(ENOENT) == -2);
    assert(rattle_darwin_errno_to_linux(EAGAIN) == -11);
    assert(rattle_darwin_errno_to_linux(EEXIST) == -17);
    assert(rattle_darwin_errno_to_linux(EINVAL) == -22);
    assert(rattle_darwin_errno_to_linux(EPIPE) == -32);
    assert(rattle_darwin_errno_to_linux(ENOSYS) == -38);
    assert(rattle_darwin_errno_to_linux(EOVERFLOW) == -75);
    assert(rattle_darwin_errno_to_linux(EADDRINUSE) == -98);
    assert(rattle_darwin_errno_to_linux(ECONNRESET) == -104);
    assert(rattle_darwin_errno_to_linux(ETIMEDOUT) == -110);
    assert(rattle_darwin_errno_to_linux(ECONNREFUSED) == -111);
    assert(rattle_darwin_errno_to_linux(EINPROGRESS) == -115);

    int64_t fd = rattle_darwin_sys_openat(RATTLE_LINUX_AT_FDCWD,
                                          "/nonexistent/rattle_darwin_syscalls_probe",
                                          RATTLE_LINUX_O_RDONLY, 0);
    assert(fd == -2); /* -ENOENT */
    assert(rattle_darwin_sys_close(9999) == -9); /* -EBADF */
    printf("PASS: errno_mapping\n");
}

static void test_file_and_stat(const char *tmpdir) {
    char path[512];
    snprintf(path, sizeof(path), "%s/hello.txt", tmpdir);

    int64_t fd = rattle_darwin_sys_openat(
        RATTLE_LINUX_AT_FDCWD, path,
        RATTLE_LINUX_O_RDWR | RATTLE_LINUX_O_CREAT | RATTLE_LINUX_O_TRUNC | RATTLE_LINUX_O_CLOEXEC,
        0644);
    assert(fd >= 0);

    /* EEXIST check with Linux O_CREAT | O_EXCL */
    int64_t dup_create = rattle_darwin_sys_openat(
        RATTLE_LINUX_AT_FDCWD, path,
        RATTLE_LINUX_O_RDWR | RATTLE_LINUX_O_CREAT | RATTLE_LINUX_O_EXCL, 0644);
    assert(dup_create == -17); /* -EEXIST */

    /* Write + lseek + read */
    const char *msg = "hello darwin syscalls!";
    size_t msglen = strlen(msg);
    assert(rattle_darwin_sys_write((int32_t)fd, msg, msglen) == (int64_t)msglen);
    assert(rattle_darwin_sys_lseek((int32_t)fd, 0, SEEK_SET) == 0);
    char buf[64];
    memset(buf, 0, sizeof(buf));
    assert(rattle_darwin_sys_read((int32_t)fd, buf, sizeof(buf)) == (int64_t)msglen);
    assert(memcmp(buf, msg, msglen) == 0);

    /* pwrite64 / pread64 */
    assert(rattle_darwin_sys_pwrite64((int32_t)fd, "WORLD", 5, 6) == 5);
    char pbuf[6] = {0};
    assert(rattle_darwin_sys_pread64((int32_t)fd, pbuf, 5, 6) == 5);
    assert(strcmp(pbuf, "WORLD") == 0);

    /* writev / readv / pwritev / preadv / pwritev2 / preadv2 */
    const char *p1 = "AB";
    const char *p2 = "CDE";
    struct iovec wiov[2] = {
        {.iov_base = (void *)p1, .iov_len = 2},
        {.iov_base = (void *)p2, .iov_len = 3},
    };
    assert(rattle_darwin_sys_pwritev((int32_t)fd, wiov, 2, 32) == 5);
    char r1[2] = {0}, r2[3] = {0};
    struct iovec riov[2] = {
        {.iov_base = r1, .iov_len = 2},
        {.iov_base = r2, .iov_len = 3},
    };
    assert(rattle_darwin_sys_preadv2((int32_t)fd, riov, 2, 32, 0) == 5);
    assert(memcmp(r1, "AB", 2) == 0 && memcmp(r2, "CDE", 3) == 0);

    assert(rattle_darwin_sys_lseek((int32_t)fd, 40, SEEK_SET) == 40);
    assert(rattle_darwin_sys_writev((int32_t)fd, wiov, 2) == 5);
    assert(rattle_darwin_sys_lseek((int32_t)fd, 40, SEEK_SET) == 40);
    memset(r1, 0, sizeof(r1));
    memset(r2, 0, sizeof(r2));
    assert(rattle_darwin_sys_readv((int32_t)fd, riov, 2) == 5);
    assert(memcmp(r1, "AB", 2) == 0 && memcmp(r2, "CDE", 3) == 0);

    assert(rattle_darwin_sys_pwritev2((int32_t)fd, wiov, 2, 48, 0) == 5);
    memset(r1, 0, sizeof(r1));
    memset(r2, 0, sizeof(r2));
    assert(rattle_darwin_sys_preadv((int32_t)fd, riov, 2, 48) == 5);
    assert(memcmp(r1, "AB", 2) == 0 && memcmp(r2, "CDE", 3) == 0);

    assert(rattle_darwin_sys_fsync((int32_t)fd) == 0);
    assert(rattle_darwin_sys_fdatasync((int32_t)fd) == 0);
    assert(rattle_darwin_sys_ftruncate((int32_t)fd, 42) == 0);

    /* fstat + newfstatat Linux 144-byte layout check */
    uint8_t st_raw[144];
    uint8_t st_at_raw[144];
    assert(rattle_darwin_sys_fstat((int32_t)fd, st_raw) == 0);
    assert(rattle_darwin_sys_newfstatat(RATTLE_LINUX_AT_FDCWD, path, st_at_raw, 0) == 0);

    struct rattle_linux_stat lst;
    struct rattle_linux_stat lst_at;
    memcpy(&lst, st_raw, sizeof(lst));
    memcpy(&lst_at, st_at_raw, sizeof(lst_at));
    struct stat native;
    assert(fstat((int)fd, &native) == 0);

    assert(lst.st_size == 42);
    assert(lst_at.st_size == 42);
    assert(lst.st_ino == (uint64_t)native.st_ino);
    assert(lst.st_dev == (uint64_t)native.st_dev);
    assert(lst.st_mode == (uint32_t)native.st_mode);
    assert(lst.st_uid == (uint32_t)native.st_uid);
    assert(lst.st_gid == (uint32_t)native.st_gid);
    assert(lst.st_mtime_sec == (int64_t)native.st_mtimespec.tv_sec);
    assert(S_ISREG(lst.st_mode));

    /* statx check */
    uint8_t stx[256];
    assert(rattle_darwin_sys_statx(RATTLE_LINUX_AT_FDCWD, path, 0, 0x07ffu, stx) == 0);
    uint64_t stx_size = 0;
    uint64_t stx_ino = 0;
    memcpy(&stx_size, stx + 40, 8);
    memcpy(&stx_ino, stx + 32, 8);
    assert(stx_size == 42);
    assert(stx_ino == (uint64_t)native.st_ino);

    assert(rattle_darwin_sys_close((int32_t)fd) == 0);

    /* mkdirat, renameat2, readlinkat, unlinkat, getcwd, chdir */
    char sub[512], renamed[512], linkpath[512], linkbuf[512];
    snprintf(sub, sizeof(sub), "%s/subdir", tmpdir);
    snprintf(renamed, sizeof(renamed), "%s/renamed.txt", tmpdir);
    snprintf(linkpath, sizeof(linkpath), "%s/link.txt", tmpdir);

    assert(rattle_darwin_sys_mkdirat(RATTLE_LINUX_AT_FDCWD, sub, 0755) == 0);
    assert(rattle_darwin_sys_renameat2(RATTLE_LINUX_AT_FDCWD, path, RATTLE_LINUX_AT_FDCWD, renamed,
                                       RATTLE_LINUX_RENAME_NOREPLACE) == 0);
    assert(symlink("renamed.txt", linkpath) == 0);
    int64_t rl = rattle_darwin_sys_readlinkat(RATTLE_LINUX_AT_FDCWD, linkpath, linkbuf,
                                              sizeof(linkbuf) - 1);
    assert(rl == (int64_t)strlen("renamed.txt"));
    linkbuf[rl] = '\0';
    assert(strcmp(linkbuf, "renamed.txt") == 0);

    /* getdents64 check */
    int64_t dfd = rattle_darwin_sys_openat(RATTLE_LINUX_AT_FDCWD, tmpdir,
                                           RATTLE_LINUX_O_RDONLY | RATTLE_LINUX_O_DIRECTORY, 0);
    assert(dfd >= 0);
    uint8_t dbuf[4096];
    int found_renamed = 0;
    int found_subdir = 0;
    for (;;) {
        int64_t n = rattle_darwin_sys_getdents64((int32_t)dfd, dbuf, sizeof(dbuf));
        assert(n >= 0);
        if (n == 0) {
            break;
        }
        int64_t off = 0;
        while (off < n) {
            const struct rattle_linux_dirent64 *ent =
                (const struct rattle_linux_dirent64 *)(dbuf + off);
            assert(ent->d_reclen >= 24 && (ent->d_reclen % 8) == 0);
            if (strcmp(ent->d_name, "renamed.txt") == 0) {
                found_renamed = 1;
                assert(ent->d_type == DT_REG);
            }
            if (strcmp(ent->d_name, "subdir") == 0) {
                found_subdir = 1;
                assert(ent->d_type == DT_DIR);
            }
            off += ent->d_reclen;
        }
    }
    assert(found_renamed && found_subdir);
    assert(rattle_darwin_sys_close((int32_t)dfd) == 0);

    char orig_cwd[1024], new_cwd[1024];
    assert(rattle_darwin_sys_getcwd(orig_cwd, sizeof(orig_cwd)) > 0);
    assert(rattle_darwin_sys_chdir(sub) == 0);
    assert(rattle_darwin_sys_getcwd(new_cwd, sizeof(new_cwd)) > 0);
    assert(strstr(new_cwd, "subdir") != NULL);
    assert(rattle_darwin_sys_chdir(orig_cwd) == 0);

    assert(rattle_darwin_sys_unlinkat(RATTLE_LINUX_AT_FDCWD, linkpath, 0) == 0);
    assert(rattle_darwin_sys_unlinkat(RATTLE_LINUX_AT_FDCWD, renamed, 0) == 0);
    assert(rattle_darwin_sys_unlinkat(RATTLE_LINUX_AT_FDCWD, sub, RATTLE_LINUX_AT_REMOVEDIR) == 0);
    printf("PASS: file_and_stat\n");
}

static void test_process_and_pipes(void) {
    assert(rattle_darwin_sys_getpid() == (int64_t)getpid());

    /* sched_getaffinity */
    uint8_t mask[16] = {0};
    assert(rattle_darwin_sys_sched_getaffinity(0, sizeof(mask), mask) == (int64_t)sizeof(mask));
    assert((mask[0] & 1u) != 0);

    /* pipe2 + fcntl + ioctl(FIONREAD) + dup/dup2/dup3 */
    int32_t fds[2] = {-1, -1};
    assert(rattle_darwin_sys_pipe2(fds, RATTLE_LINUX_O_CLOEXEC | RATTLE_LINUX_O_NONBLOCK) == 0);
    assert((rattle_darwin_sys_fcntl(fds[0], 1 /* F_GETFD */, 0) & FD_CLOEXEC) != 0);
    assert((rattle_darwin_sys_fcntl(fds[0], 3 /* F_GETFL */, 0) & RATTLE_LINUX_O_NONBLOCK) != 0);

    /* Non-blocking empty read -> -EAGAIN (-11) */
    char tmp[8];
    assert(rattle_darwin_sys_read(fds[0], tmp, sizeof(tmp)) == -11);

    assert(rattle_darwin_sys_write(fds[1], "xyz", 3) == 3);
    int avail = 0;
    assert(rattle_darwin_sys_ioctl(fds[0], 0x541Bu /* FIONREAD */, (uint64_t)(uintptr_t)&avail) ==
           0);
    assert(avail == 3);

    int64_t d1 = rattle_darwin_sys_dup(fds[0]);
    assert(d1 >= 0);
    int64_t d2 = rattle_darwin_sys_dup2((int32_t)d1, (int32_t)d1 + 5);
    assert(d2 == d1 + 5);
    assert(rattle_darwin_sys_dup3((int32_t)d1, (int32_t)d1, 0) == -22); /* -EINVAL */
    int64_t d3 = rattle_darwin_sys_dup3((int32_t)d1, (int32_t)d1 + 6, RATTLE_LINUX_O_CLOEXEC);
    assert(d3 == d1 + 6);
    assert((rattle_darwin_sys_fcntl((int32_t)d3, 1 /* F_GETFD */, 0) & FD_CLOEXEC) != 0);
    assert(rattle_darwin_sys_close((int32_t)d1) == 0);
    assert(rattle_darwin_sys_close((int32_t)d2) == 0);
    assert(rattle_darwin_sys_close((int32_t)d3) == 0);
    assert(rattle_darwin_sys_close(fds[0]) == 0);
    assert(rattle_darwin_sys_close(fds[1]) == 0);

    /* fork + execve + wait4 running /usr/bin/true */
    int64_t pid = rattle_darwin_sys_fork();
    assert(pid >= 0);
    if (pid == 0) {
        char *argv[] = {"/usr/bin/true", NULL};
        rattle_darwin_sys_execve("/usr/bin/true", argv, environ);
        rattle_darwin_sys_exit_group(127);
    }
    int32_t status = -1;
    assert(rattle_darwin_sys_wait4((int32_t)pid, &status, 0, NULL) == pid);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);

    /* pipe2 + fork + execve + wait4 capturing stdout from /bin/echo */
    int32_t ep[2] = {-1, -1};
    assert(rattle_darwin_sys_pipe2(ep, RATTLE_LINUX_O_CLOEXEC) == 0);
    pid = rattle_darwin_sys_fork();
    assert(pid >= 0);
    if (pid == 0) {
        rattle_darwin_sys_close(ep[0]);
        rattle_darwin_sys_dup2(ep[1], STDOUT_FILENO);
        rattle_darwin_sys_close(ep[1]);
        char *argv[] = {"/bin/echo", "rattle-darwin-ok", NULL};
        rattle_darwin_sys_execve("/bin/echo", argv, environ);
        rattle_darwin_sys_exit_group(127);
    }
    rattle_darwin_sys_close(ep[1]);
    char out[128] = {0};
    int64_t n = rattle_darwin_sys_read(ep[0], out, sizeof(out) - 1);
    assert(n > 0);
    rattle_darwin_sys_close(ep[0]);
    assert(rattle_darwin_sys_wait4((int32_t)pid, &status, 0, NULL) == pid);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    assert(strcmp(out, "rattle-darwin-ok\n") == 0);

    /* fork + exit_group */
    pid = rattle_darwin_sys_fork();
    assert(pid >= 0);
    if (pid == 0) {
        rattle_darwin_sys_exit_group(42);
    }
    assert(rattle_darwin_sys_wait4((int32_t)pid, &status, 0, NULL) == pid);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 42);

    /* kill(self, 0) */
    assert(rattle_darwin_sys_kill((int32_t)getpid(), 0) == 0);
    printf("PASS: process_and_pipes\n");
}

static void test_clocks_random_signals(void) {
    int64_t ts_real[2] = {0, 0};
    int64_t ts_mono1[2] = {0, 0};
    int64_t ts_mono2[2] = {0, 0};
    assert(rattle_darwin_sys_clock_gettime(RATTLE_LINUX_CLOCK_REALTIME, ts_real) == 0);
    assert(ts_real[0] > 1700000000LL);
    assert(rattle_darwin_sys_clock_gettime(RATTLE_LINUX_CLOCK_MONOTONIC, ts_mono1) == 0);
    int64_t req[2] = {0, 10000000LL}; /* 10 ms */
    assert(rattle_darwin_sys_nanosleep(req, NULL) == 0);
    assert(rattle_darwin_sys_clock_gettime(RATTLE_LINUX_CLOCK_MONOTONIC, ts_mono2) == 0);
    int64_t dt_ns = (ts_mono2[0] - ts_mono1[0]) * 1000000000LL + (ts_mono2[1] - ts_mono1[1]);
    assert(dt_ns >= 5000000LL);

    uint8_t r1[32] = {0};
    uint8_t r2[32] = {0};
    assert(rattle_darwin_sys_getrandom(r1, sizeof(r1), 0) == 32);
    assert(rattle_darwin_sys_getrandom(r2, sizeof(r2), 0) == 32);
    assert(memcmp(r1, r2, sizeof(r1)) != 0);

    /* rt_sigaction + rt_sigprocmask */
    uint8_t act[32] = {0};
    uint8_t oldact[32] = {0};
    void (*ign)(int) = SIG_IGN;
    memcpy(act, &ign, sizeof(ign));
    assert(rattle_darwin_sys_rt_sigaction(10 /* Linux SIGUSR1 */, act, oldact, 8) == 0);

    uint64_t set = 1ull << (10 - 1);
    uint64_t oldset = 0;
    assert(rattle_darwin_sys_rt_sigprocmask(0 /* SIG_BLOCK */, &set, &oldset, 8) == 0);
    uint64_t curset = 0;
    assert(rattle_darwin_sys_rt_sigprocmask(2 /* SIG_SETMASK */, &oldset, &curset, 8) == 0);
    assert((curset & set) != 0);
    printf("PASS: clocks_random_signals\n");
}

static void test_networking(void) {
    /* Linux sockaddr_in: uint16_t sin_family (2), uint16_t port, uint32_t addr, zero[8] */
    struct {
        uint16_t sin_family;
        uint16_t sin_port;
        uint32_t sin_addr;
        uint8_t sin_zero[8];
    } addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = 2; /* AF_INET */
    addr.sin_port = 0;
    addr.sin_addr = htonl(INADDR_LOOPBACK);

    int64_t srv = rattle_darwin_sys_socket(2 /* AF_INET */, 1 /* SOCK_STREAM */ | RATTLE_LINUX_O_CLOEXEC, 0);
    assert(srv >= 0);

    int32_t one = 1;
    assert(rattle_darwin_sys_setsockopt((int32_t)srv, 1 /* Linux SOL_SOCKET */,
                                        2 /* Linux SO_REUSEADDR */, &one, sizeof(one)) == 0);
    assert(rattle_darwin_sys_bind((int32_t)srv, &addr, sizeof(addr)) == 0);
    assert(rattle_darwin_sys_listen((int32_t)srv, 4) == 0);

    uint32_t bound_len = sizeof(addr);
    assert(rattle_darwin_sys_getsockname((int32_t)srv, &addr, &bound_len) == 0);
    assert(addr.sin_family == 2 && addr.sin_port != 0);

    int64_t cli = rattle_darwin_sys_socket(2 /* AF_INET */, 1 /* SOCK_STREAM */ | RATTLE_LINUX_O_CLOEXEC, 0);
    assert(cli >= 0);
    assert(rattle_darwin_sys_setsockopt((int32_t)cli, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one)) ==
           0);
    assert(rattle_darwin_sys_connect((int32_t)cli, &addr, sizeof(addr)) == 0);

    struct pollfd pfd = {.fd = (int)srv, .events = POLLIN, .revents = 0};
    assert(rattle_darwin_sys_poll(&pfd, 1, 1000) == 1);
    assert((pfd.revents & POLLIN) != 0);

    uint8_t peer_raw[16] = {0};
    uint32_t peer_len = sizeof(peer_raw);
    int64_t acc = rattle_darwin_sys_accept4((int32_t)srv, peer_raw, &peer_len,
                                            RATTLE_LINUX_O_CLOEXEC);
    assert(acc >= 0);
    uint16_t peer_family = 0;
    memcpy(&peer_family, peer_raw, 2);
    assert(peer_family == 2);

    uint8_t gpeer[16] = {0};
    uint32_t gpeer_len = sizeof(gpeer);
    assert(rattle_darwin_sys_getpeername((int32_t)acc, gpeer, &gpeer_len) == 0);

    int32_t so_err = -1;
    uint32_t so_len = sizeof(so_err);
    assert(rattle_darwin_sys_getsockopt((int32_t)cli, 1 /* SOL_SOCKET */, 4 /* SO_ERROR */,
                                        &so_err, &so_len) == 0);
    assert(so_err == 0);

    /* sendmsg / recvmsg */
    char sdata[] = "ping";
    struct iovec siov = {.iov_base = sdata, .iov_len = 4};
    struct msghdr smsg;
    memset(&smsg, 0, sizeof(smsg));
    smsg.msg_iov = &siov;
    smsg.msg_iovlen = 1;
    assert(rattle_darwin_sys_sendmsg((int32_t)cli, &smsg, 0) == 4);

    char rdata[8] = {0};
    struct iovec riov = {.iov_base = rdata, .iov_len = sizeof(rdata)};
    struct msghdr rmsg;
    memset(&rmsg, 0, sizeof(rmsg));
    rmsg.msg_iov = &riov;
    rmsg.msg_iovlen = 1;
    assert(rattle_darwin_sys_recvmsg((int32_t)acc, &rmsg, 0) == 4);
    assert(strcmp(rdata, "ping") == 0);

    assert(rattle_darwin_sys_shutdown((int32_t)cli, SHUT_RDWR) == 0);
    assert(rattle_darwin_sys_close((int32_t)acc) == 0);
    assert(rattle_darwin_sys_close((int32_t)cli) == 0);
    assert(rattle_darwin_sys_close((int32_t)srv) == 0);

    /* report (stderr write) */
    const char *rep = "";
    assert(rattle_darwin_sys_report(rep, 0) == 0);
    printf("PASS: networking\n");
}

/* External stub declarations to verify -ENOSYS (-38) linking and return value. */
extern int64_t rattle_darwin_sys_epoll_create1(void);
extern int64_t rattle_darwin_sys_inotify_init1(void);
extern int64_t rattle_darwin_sys_eventfd2(void);
extern int64_t rattle_darwin_sys_timerfd_create(void);
extern int64_t rattle_darwin_sys_memfd_create(void);
extern int64_t rattle_darwin_sys_signalfd4(void);

static void test_posix_extras_and_stubs(const char *tmpdir) {
    /* IDs / system info / time */
    assert(rattle_darwin_sys_getuid() >= 0);
    assert(rattle_darwin_sys_geteuid() >= 0);
    assert(rattle_darwin_sys_getgid() >= 0);
    assert(rattle_darwin_sys_getegid() >= 0);
    assert(rattle_darwin_sys_getppid() > 0);
    assert(rattle_darwin_sys_getpgrp() > 0);
    assert(rattle_darwin_sys_gettid() == rattle_darwin_sys_getpid());

    uint32_t ruid = 0, euid = 0, suid = 0;
    assert(rattle_darwin_sys_getresuid(&ruid, &euid, &suid) == 0);
    assert(ruid == (uint32_t)rattle_darwin_sys_getuid());
    assert(euid == (uint32_t)rattle_darwin_sys_geteuid());

    char uts[390];
    assert(rattle_darwin_sys_uname(uts) == 0);
    assert(strcmp(uts, "Darwin") == 0);

    int64_t now = 0;
    assert(rattle_darwin_sys_time(&now) > 0);
    assert(now > 0);

    uint8_t tv[16] = {0};
    assert(rattle_darwin_sys_gettimeofday(tv, NULL) == 0);
    int64_t sec = 0;
    memcpy(&sec, tv, 8);
    assert(sec > 0);

    uint8_t rlim[16] = {0};
    assert(rattle_darwin_sys_prlimit64(0, 7 /* RLIMIT_NOFILE */, NULL, rlim) == 0);
    uint64_t cur_nofile = 0;
    memcpy(&cur_nofile, rlim, 8);
    assert(cur_nofile > 0);

    /* Non-*at file wrappers, chmod, access, symlink, truncate, stat/lstat */
    char p1[256], p2[256], plink[256], d1[256];
    snprintf(p1, sizeof(p1), "%s/posix_a.txt", tmpdir);
    snprintf(p2, sizeof(p2), "%s/posix_b.txt", tmpdir);
    snprintf(plink, sizeof(plink), "%s/posix_link", tmpdir);
    snprintf(d1, sizeof(d1), "%s/posix_dir", tmpdir);

    int64_t fd = rattle_darwin_sys_open(
        p1, RATTLE_LINUX_O_CREAT | RATTLE_LINUX_O_RDWR | RATTLE_LINUX_O_TRUNC, 0600);
    assert(fd >= 0);
    assert(rattle_darwin_sys_write((int32_t)fd, "abcdef", 6) == 6);
    assert(rattle_darwin_sys_fchmod((int32_t)fd, 0640) == 0);
    assert(rattle_darwin_sys_close((int32_t)fd) == 0);

    assert(rattle_darwin_sys_access(p1, R_OK | W_OK) == 0);
    assert(rattle_darwin_sys_truncate(p1, 3) == 0);

    struct rattle_linux_stat st;
    assert(rattle_darwin_sys_stat(p1, &st) == 0);
    assert(st.st_size == 3);

    assert(rattle_darwin_sys_symlink(p1, plink) == 0);
    assert(rattle_darwin_sys_lstat(plink, &st) == 0);
    assert((st.st_mode & S_IFMT) == S_IFLNK);

    char linkbuf[256] = {0};
    int64_t nlink = rattle_darwin_sys_readlink(plink, linkbuf, sizeof(linkbuf) - 1);
    assert(nlink > 0 && strcmp(linkbuf, p1) == 0);

    assert(rattle_darwin_sys_rename(p1, p2) == 0);
    assert(rattle_darwin_sys_unlink(plink) == 0);
    assert(rattle_darwin_sys_unlink(p2) == 0);

    assert(rattle_darwin_sys_mkdir(d1, 0700) == 0);
    assert(rattle_darwin_sys_rmdir(d1) == 0);

    /* socketpair + sendto/recvfrom + pipe + umask */
    int32_t sv[2] = {-1, -1};
    assert(rattle_darwin_sys_socketpair(1 /* AF_UNIX */, SOCK_STREAM, 0, sv) == 0);
    assert(rattle_darwin_sys_sendto(sv[0], "hi", 2, 0, NULL, 0) == 2);
    char rbuf[8] = {0};
    assert(rattle_darwin_sys_recvfrom_no_address(sv[1], rbuf, sizeof(rbuf), 0, 0) == 2);
    assert(strcmp(rbuf, "hi") == 0);
    assert(rattle_darwin_sys_close(sv[0]) == 0);
    assert(rattle_darwin_sys_close(sv[1]) == 0);

    int32_t pfd[2] = {-1, -1};
    assert(rattle_darwin_sys_pipe(pfd) == 0);
    assert(rattle_darwin_sys_close(pfd[0]) == 0);
    assert(rattle_darwin_sys_close(pfd[1]) == 0);

    int64_t old_mask = rattle_darwin_sys_umask(0022);
    assert(old_mask >= 0);
    assert(rattle_darwin_sys_umask((uint32_t)old_mask) == 0022);

    /* Stubs return Linux -ENOSYS (-38) */
    assert(rattle_darwin_sys_epoll_create1() == -38);
    assert(rattle_darwin_sys_inotify_init1() == -38);
    assert(rattle_darwin_sys_eventfd2() == -38);
    assert(rattle_darwin_sys_timerfd_create() == -38);
    assert(rattle_darwin_sys_memfd_create() == -38);
    assert(rattle_darwin_sys_signalfd4() == -38);

    printf("PASS: posix_extras_and_stubs\n");
}

int main(void) {
    char tmpdir[] = "/tmp/rattle-darwin-syscalls-XXXXXX";
    assert(mkdtemp(tmpdir) != NULL);

    test_errno_mapping();
    test_file_and_stat(tmpdir);
    test_process_and_pipes();
    test_clocks_random_signals();
    test_networking();
    test_posix_extras_and_stubs(tmpdir);

    assert(rmdir(tmpdir) == 0);
    printf("ALL DARWIN SYSCALL TESTS PASSED\n");
    return 0;
}
