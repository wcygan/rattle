// Copyright 2026 Anthropic PBC
// SPDX-License-Identifier: Apache-2.0

//! The process-level system calls that std does not offer safely: an exit status in place of an abort where memory runs out
//! ([`exit_where_memory_ran_out`]), no huge pages ([`no_huge_pages`]), an exit that runs nothing more ([`exit_now`]), and two
//! questions about processes. Each unsafe block carries its safety argument; nothing here touches antt's own data.
#![allow(unsafe_code)]
#![deny(unsafe_op_in_unsafe_fn, clippy::undocumented_unsafe_blocks)]

/// End this process NOW with `code`: no destructors, no atexit handlers, no flushing beyond what
/// the caller did. For a thread that must end the whole process (the watcher of what the process holds).
pub fn exit_now(code: u8) -> ! {
    // SAFETY: _exit never returns and touches no Rust state.
    unsafe { libc::_exit(i32::from(code)) }
}

/// Install `handler` for `sig` (SIG_IGN, SIG_DFL or a function), asserting in debug builds that the
/// kernel accepted it.
fn set_signal(sig: libc::c_int, handler: libc::sighandler_t) {
    // SAFETY: signal(2) with a valid disposition; installing one has no memory preconditions
    // (what a HANDLER may do is argued where the handler is defined).
    let previous = unsafe { libc::signal(sig, handler) };
    debug_assert_ne!(previous, libc::SIG_ERR, "signal({sig}) refused");
}

/// From now on, a thread that aborts the process while its `errno` says "out of memory" writes `says` to standard error
/// and ends the process with status `code`, where the process would die of SIGABRT (a shell shows that as 134).
///
/// Where code that cannot go on without memory is refused it (a `Vec` that grows, a `Box`, a `String`), Rust prints
/// "memory allocation of N bytes failed" and aborts. Stable Rust offers no hook there, so the abort's signal is caught.
/// `abort(3)` raises it on the thread that calls it. What tells this abort from another is that thread's `errno`: the
/// system call that refused the allocator memory left ENOMEM there, and between the refusal and the abort Rust as a
/// rule only writes its line. To look at each allocation's result instead can be made exact, and was measured: about one
/// instruction in a hundred more, in every run.
///
/// Any other abort kills the process by the signal, as before: a bug in the program, a SIGABRT sent from outside.
///
/// The test is not exact, either way. It can miss: if Rust's line cannot be written (standard error is closed, or its
/// reader has gone), or Rust prints a backtrace after it (RUST_BACKTRACE is set), or the allocator refuses a size without asking the system, `errno` says something else, and the
/// process dies of the signal as before. And it can take too much: `errno` keeps its value until something else on the
/// thread sets it, so an abort after a refusal that the thread recovered from (a `try_reserve` that failed) is taken
/// for want of memory if nothing has set it in between. Rust's own line above `says`, or its absence, still tells the
/// two apart.
///
/// Forked children inherit the handler, and the forking thread's `errno`. Call it once; a second call changes nothing.
pub fn exit_where_memory_ran_out(code: u8, says: &'static str) {
    static ENDS: std::sync::OnceLock<(u8, &'static str)> = std::sync::OnceLock::new();
    if ENDS.set((code, says)).is_err() {
        return;
    }
    extern "C" fn on_abort(_: libc::c_int) {
        // (it reads the calling thread's errno and allocates nothing)
        let refused = std::io::Error::last_os_error().raw_os_error() == Some(libc::ENOMEM);
        if refused && let Some((code, says)) = ENDS.get() {
            // SAFETY: write and _exit are async-signal-safe (OnceLock::get is an acquire load of an initialized
            // cell); `says` is a static string, read for its own length; _exit never returns.
            unsafe {
                libc::write(2, says.as_ptr().cast(), says.len());
                libc::_exit(i32::from(*code));
            }
        }
        // SAFETY: signal and raise are async-signal-safe. The signal takes its default course.
        unsafe {
            libc::signal(libc::SIGABRT, libc::SIG_DFL);
            libc::raise(libc::SIGABRT);
        }
    }
    set_signal(
        libc::SIGABRT,
        on_abort as extern "C" fn(libc::c_int) as libc::sighandler_t,
    );
}

/// From now on the system gives this process no transparent huge pages, even where its allocator asks for them.
/// Children inherit this. Where the system refuses the call, or is not Linux, nothing changes.
pub fn no_huge_pages() {
    #[cfg(target_os = "linux")]
    {
        let (on, unused): (libc::c_ulong, libc::c_ulong) = (1, 0);
        // SAFETY: the call takes and returns plain numbers and touches no memory of ours.
        unsafe { libc::prctl(libc::PR_SET_THP_DISABLE, on, unused, unused, unused) };
    }
}

/// Whether another process group is in the foreground of standard error's terminal.
pub fn is_a_background_job() -> bool {
    // SAFETY: both calls take and return plain numbers and touch no memory of ours.
    let (in_front, own) = unsafe { (libc::tcgetpgrp(libc::STDERR_FILENO), libc::getpgrp()) };
    in_front != -1 && in_front != own
}

/// Whether a process with this id exists right now (`kill(pid, 0)`: no signal is sent). A process
/// of another user's counts as existing (EPERM).
pub fn pid_alive(pid: u32) -> bool {
    let Ok(pid) = libc::pid_t::try_from(pid) else {
        return false;
    };
    if pid <= 0 {
        return false;
    }
    // SAFETY: kill with signal 0 performs only the existence and permission check.
    let r = unsafe { libc::kill(pid, 0) };
    r == 0 || std::io::Error::last_os_error().raw_os_error() == Some(libc::EPERM)
}

/// The main executable's in-memory `mach_header_64` and its load commands (`32 + sizeofcmds`
/// bytes), as mapped by `dyld` when the process started.
///
/// Reading from `dyld`'s loaded header instead of opening `std::env::current_exe()` on disk
/// eliminates the rebuild-while-running race where another file has been placed at the original
/// executable path. Returns `None` if `dyld` reports no image, if the header is not a 64-bit
/// little-endian Mach-O header (`MH_MAGIC_64`), or if `sizeofcmds` exceeds 1 MiB.
#[cfg(target_os = "macos")]
pub fn loaded_mach_header() -> Option<&'static [u8]> {
    const MH_MAGIC_64: u32 = 0xfeed_facf;
    const HEADER_BYTES: usize = 32;
    const MAX_CMDS_BYTES: u32 = 1 << 20;

    unsafe extern "C" {
        fn _dyld_get_image_header(image_index: u32) -> *const u8;
    }

    // SAFETY: `_dyld_get_image_header(0)` is a read-only libSystem/dyld query taking a plain
    // integer index. For index 0 it returns either null or a pointer to the main executable's
    // mapped `mach_header`, which remains mapped for the entire lifetime of the process.
    let header_ptr = unsafe { _dyld_get_image_header(0) };
    if header_ptr.is_null() {
        return None;
    }

    // SAFETY: On macOS, a non-null pointer from `_dyld_get_image_header(0)` points to a mapped
    // Mach-O header in memory (at least 32 bytes for `mach_header_64`; we read only bytes `0..24`
    // after verifying `MH_MAGIC_64`). `u8` has alignment 1, and image 0 is never unloaded, so the
    // slice is valid for `'static` and is never mutated.
    let header = unsafe { std::slice::from_raw_parts(header_ptr, HEADER_BYTES) };
    let magic = u32::from_le_bytes(header[0..4].try_into().ok()?);
    if magic != MH_MAGIC_64 {
        return None;
    }
    let sizeofcmds = u32::from_le_bytes(header[20..24].try_into().ok()?);
    if sizeofcmds > MAX_CMDS_BYTES {
        return None;
    }
    let total_len = HEADER_BYTES.checked_add(sizeofcmds as usize)?;

    // SAFETY: `magic == MH_MAGIC_64` confirms a 64-bit little-endian Mach-O header whose
    // `sizeofcmds` load-command bytes immediately follow the 32-byte header in the same read-only
    // `dyld` mapping. We bounded `sizeofcmds <= 1 << 20` and checked `total_len` for overflow.
    // Because image 0 stays mapped and immutable for the lifetime of the process and `u8` has
    // alignment 1, returning `&'static [u8]` is sound.
    Some(unsafe { std::slice::from_raw_parts(header_ptr, total_len) })
}
