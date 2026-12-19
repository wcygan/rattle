# Darwin Syscall Compatibility Shim (`darwin_syscalls`)

C shim compiled for `aarch64-apple-darwin` that backs Rattle's `#[system_call = "<name>"]`
entries over stable `libSystem.B.dylib` APIs (zero raw `svc #0x80` instructions and zero
references to the Darwin-reserved `x18`/`w18` register).

## Exported Symbols (58)

- **File / FS I/O (26):** `rattle_darwin_sys_{read,write,readv,writev,pread64,pwrite64,preadv,pwritev,preadv2,pwritev2,openat,close,fstat,newfstatat,fsync,fdatasync,ftruncate,lseek,renameat2,unlinkat,mkdirat,getdents64,getcwd,chdir,readlinkat,statx}`
- **Process / Pipes / Env (13):** `rattle_darwin_sys_{pipe2,dup,dup2,dup3,fcntl,ioctl,fork,execve,wait4,kill,getpid,exit_group,sched_getaffinity}`
- **Clocks / Random / Signals / Net (19):** `rattle_darwin_sys_{clock_gettime,nanosleep,getrandom,rt_sigaction,rt_sigprocmask,socket,bind,listen,accept4,connect,setsockopt,getsockopt,getsockname,getpeername,shutdown,recvmsg,sendmsg,poll,report}`
- **Helper:** `rattle_darwin_errno_to_linux`

## ABI Translations

- Linux `O_*` flags (`O_CREAT=0x40`, `O_EXCL=0x80`, `O_TRUNC=0x200`, `O_APPEND=0x400`,
  `O_NONBLOCK=0x800`, `O_DIRECTORY=0x10000`, `O_NOFOLLOW=0x20000`, `O_CLOEXEC=0x80000`) and
  `AT_FDCWD=-100` map to Darwin `O_*` and `AT_FDCWD=-2`.
- Darwin `struct stat` (144 B) converts to x86-64 Linux `struct stat` (144 B) with exact
  offsets checked at compile time via `_Static_assert`.
- Darwin `errno` via `__error()` maps to negative Linux `errno`.
- `getdents64` converts `fdopendir(dup(fd))` + `readdir()` into packed 8-byte-aligned
  Linux `struct linux_dirent64` records.
- `getrandom` delegates to `arc4random_buf`; `clock_gettime` maps Linux
  `CLOCK_REALTIME=0` / `CLOCK_MONOTONIC=1` to Darwin `CLOCK_REALTIME=0` / `CLOCK_MONOTONIC=6`.
- Variadic `openat`, `fcntl`, and `ioctl` are invoked through C declarations so Clang
  handles Apple AAPCS64 stack-passed variadic arguments automatically.
- Linux `sockaddr` (`u16 sa_family`) translates to/from Darwin `sockaddr` (`u8 sa_len`,
  `u8 sa_family`), and Linux `SOL_SOCKET=1` / socket options map to Darwin equivalents.

## Build & Verify

```sh
make -C rattle/compiler/backend/runtime/darwin_syscalls test
```

Verify zero `x18`/`w18` references:

```sh
otool -tv rattle/compiler/backend/runtime/darwin_syscalls/darwin_syscalls.o | grep -E '\b[xw]18\b'
```
