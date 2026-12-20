#!/usr/bin/env bash
# Copyright 2026 Anthropic PBC
# SPDX-License-Identifier: Apache-2.0
#
# arm64-selfhost-smoke.sh — Fast local smoke suite for native `rattle-darwin`.
#
# Verifies:
#   1. Valid ad-hoc/Apple code signature (`codesign -v`).
#   2. Zero Apple-reserved `x18`/`w18` register references in disassembly (`objdump -d`).
#   3. The 35-case self-hosted `rattle-darwin check` probe matrix (positive & negative cases),
#      plus an optional `darwin_kv` stdlib check when `rattle/build/darwin-lib/std.rti` exists.
#
# Environment variables (no hostnames or machine paths are hardcoded):
#   RATTLE_DARWIN_BIN   Path to `rattle-darwin` executable
#                       (default: <repo>/rattle/build/rattle-darwin)
#   DARWIN_LIB_DIR      Path to prebuilt `darwin-lib/` interfaces (`*.rti`/`*.rtc`)
#                       (default: <repo>/rattle/build/darwin-lib)
#   SMOKE_WORKDIR       Optional scratch directory (defaults to a fresh mktemp dir,
#                       cleaned up on exit unless KEEP_SMOKE_WORKDIR=1)
#   KEEP_SMOKE_WORKDIR  Set to 1 to retain generated `.rt` probes and logs
#   SMOKE_TIMEOUT_SECS  Per-probe timeout in seconds (default: 5)

set -euo pipefail

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo_rattle_dir="$(cd "${script_dir}/.." && pwd)"
RATTLE_DARWIN_BIN="${RATTLE_DARWIN_BIN:-${repo_rattle_dir}/build/rattle-darwin}"
DARWIN_LIB_DIR="${DARWIN_LIB_DIR:-${repo_rattle_dir}/build/darwin-lib}"
SMOKE_TIMEOUT_SECS="${SMOKE_TIMEOUT_SECS:-5}"

if [[ ! -x "${RATTLE_DARWIN_BIN}" ]]; then
  echo "error: rattle-darwin binary not found or not executable: ${RATTLE_DARWIN_BIN}" >&2
  echo "hint: set RATTLE_DARWIN_BIN=/path/to/rattle-darwin" >&2
  exit 1
fi

cleanup_workdir=0
if [[ -z "${SMOKE_WORKDIR:-}" ]]; then
  SMOKE_WORKDIR="$(mktemp -d "${TMPDIR:-/tmp}/rattle-selfhost-smoke.XXXXXX")"
  cleanup_workdir=1
else
  mkdir -p "${SMOKE_WORKDIR}"
fi

cleanup() {
  if [[ "${cleanup_workdir}" -eq 1 && "${KEEP_SMOKE_WORKDIR:-0}" != "1" ]]; then
    rm -rf "${SMOKE_WORKDIR}"
  fi
}
trap cleanup EXIT

run_with_timeout() {
  local secs="$1"
  shift
  if command -v timeout >/dev/null 2>&1; then
    timeout "${secs}" "$@"
  elif command -v gtimeout >/dev/null 2>&1; then
    gtimeout "${secs}" "$@"
  else
    python3 -c '
import subprocess, sys
t = int(sys.argv[1])
cmd = sys.argv[2:]
try:
    sys.exit(subprocess.call(cmd, timeout=t))
except subprocess.TimeoutExpired:
    sys.exit(124)
' "${secs}" "$@"
  fi
}

t_start="$(date +%s)"
failures=0
passed=0

echo "==> Checking binary: ${RATTLE_DARWIN_BIN}"

# 1. Code signature check
if codesign -v --strict "${RATTLE_DARWIN_BIN}" >/dev/null 2>&1; then
  echo "  [PASS] codesign -v --strict"
  passed=$((passed + 1))
else
  echo "  [FAIL] codesign -v --strict"
  codesign -v --strict --verbose=2 "${RATTLE_DARWIN_BIN}" || true
  failures=$((failures + 1))
fi

# 2. Zero Apple-reserved x18/w18 register check
if command -v objdump >/dev/null 2>&1; then
  x18_hits="$(objdump -d "${RATTLE_DARWIN_BIN}" 2>/dev/null \
    | grep -E '[xw]18' \
    | awk '
      /^[[:space:]]*[0-9a-f]+:/ {
        line = $0
        sub(/#.*/, "", line)
        sub(/\/\/.*/, "", line)
        sub(/;.*/, "", line)
        sub(/<[^>]*>/, "", line)
        if (line ~ /(^|[^[:alnum:]_])[xw]18([^[:alnum:]_]|$)/) {
          print
          c++
          if (c >= 10) exit
        }
      }
    ' || true)"
  if [[ -z "${x18_hits}" ]]; then
    echo "  [PASS] objdump -d (x18/w18 == 0)"
    passed=$((passed + 1))
  else
    echo "  [FAIL] objdump -d found Apple-reserved x18/w18 references:"
    echo "${x18_hits}"
    failures=$((failures + 1))
  fi
else
  echo "  [FAIL] objdump not found on PATH"
  failures=$((failures + 1))
fi

# 3. Generate the 35-case self-hosted probe matrix
run_probe() {
  local name="$1"
  local expect_rc="$2"
  local expect_substr="$3"
  local src="$4"

  local rt_file="${SMOKE_WORKDIR}/${name}.rt"
  local log_file="${SMOKE_WORKDIR}/${name}.log"
  printf '%s\n' "${src}" > "${rt_file}"

  local rc=0
  run_with_timeout "${SMOKE_TIMEOUT_SECS}" \
    "${RATTLE_DARWIN_BIN}" check "${rt_file}" >"${log_file}" 2>&1 || rc=$?

  if [[ "${rc}" -ne "${expect_rc}" ]]; then
    echo "  [FAIL] ${name} (expected rc=${expect_rc}, got rc=${rc})"
    sed 's/^/         /' "${log_file}" | head -n 5
    failures=$((failures + 1))
    return
  fi

  if [[ -n "${expect_substr}" ]] && ! grep -qF "${expect_substr}" "${log_file}"; then
    echo "  [FAIL] ${name} (rc=${rc}, missing expected output: ${expect_substr})"
    sed 's/^/         /' "${log_file}" | head -n 5
    failures=$((failures + 1))
    return
  fi

  echo "  [PASS] ${name} (rc=${rc})"
  passed=$((passed + 1))
}

echo "==> Running 35-case self-hosted probe matrix"

run_probe "one" 0 "" \
'fn main() {}'

run_probe "const_u8" 0 "" \
'const X: u8 = 1 + 2;'

run_probe "const_chain_u8" 0 "" \
'const X: u8 = 1; const Z: u8 = X; fn f() -> u8 { Z }'

run_probe "const_chain_bool" 0 "" \
'const X: bool = true; const Z: bool = X; fn f() -> bool { Z }'

run_probe "const_add_u8" 0 "" \
'const X: u8 = 1; const Y: u8 = 2; const Z: u8 = X + Y; fn f() -> u8 { Z }'

run_probe "const_sub_u8" 0 "" \
'const X: u8 = 3; const Y: u8 = 1; const Z: u8 = X - Y; fn f() -> u8 { Z }'

run_probe "const_add_u32" 0 "" \
'const X: u32 = 10; const Y: u32 = 20; const Z: u32 = X + Y; fn f() -> u32 { Z }'

run_probe "const_fn_lit" 0 "" \
'const fn g() -> u8 { 1 } const Z: u8 = g(); fn f() -> u8 { Z }'

run_probe "const_fn_cap" 0 "" \
'const X: u8 = 1; const fn g() -> u8 { X } const Z: u8 = g(); fn f() -> u8 { Z }'

run_probe "const_array_idx" 0 "" \
'const X: [u8; 2] = [1, 2]; const Z: u8 = X[0]; fn f() -> u8 { Z }'

run_probe "v1" 0 "" \
'fn f(x: i32) -> i32 { x + 1 }'

run_probe "sg" 0 "" \
'struct S<T> { x: T }'

run_probe "two_empty" 0 "" \
'fn a() {}
fn b() {}'

run_probe "valid_rt" 0 "" \
'fn f(x: i32) -> i32 { x + 1 }
fn main() { let _ = f(1); }'

run_probe "len_60" 0 "" \
'fn f(x: i32) -> i32 { x + 1 }
fn main() { let _y = f(1); }  '

run_probe "fs_destr" 0 "" \
'struct S { x: u32 }
fn f(s: S) -> u32 { let S { x } = s; x }'

run_probe "fs_ref" 0 "" \
'struct S { x: u32 }
fn f(s: &S) -> u32 { s.x }'

run_probe "fs_bool" 0 "" \
'struct S { x: bool }
fn f(s: S) -> bool { let S { x } = s; x }'

run_probe "fab_i32" 0 "" \
'fn f(a: i32, b: i32) -> i32 { b }'

run_probe "fab_bool" 0 "" \
'fn f(a: bool, b: i32) -> i32 { b }'

run_probe "fab_ret_a" 0 "" \
'fn f(a: bool, b: i32) -> bool { a }'

run_probe "p3_c_u8" 0 "" \
'fn f(a: bool, b: i32, c: u8) -> u8 { c }'

run_probe "p3_c_bool" 0 "" \
'fn f(a: bool, b: i32, c: bool) -> bool { c }'

run_probe "call_1_u32" 0 "" \
'fn g(x: u32) -> u32 { x }
fn f() -> u32 { g(1) }'

run_probe "call_2_ok" 0 "" \
'fn g(a: bool, b: i32) -> i32 { b }
fn f() -> i32 { g(true, 1) }'

run_probe "call_2_bad" 1 "Types(" \
'fn g(a: bool, b: i32) -> i32 { b }
fn f() -> i32 { g(1, true) }'

run_probe "tyerr" 1 "Types(" \
'fn foo() -> i32 { true }'

run_probe "three_fns" 0 "" \
'fn a() -> i32 { 1 }
fn b(x: i32) -> i32 { a() + x }
fn main() { let _ = b(2); }'

run_probe "app_rt" 0 "" \
'struct Pair { left: u32, right: u32 }
enum Flag { On, Off }
const BASE: u32 = 10;
fn sum_pair(p: Pair) -> u32 {
    let Pair { left, right } = p;
    left + right
}
fn step(flag: Flag, x: u32) -> u32 {
    let y = match flag {
        Flag::On => x,
        Flag::Off => BASE,
    };
    let p = Pair { left: x, right: y };
    sum_pair(p)
}
fn main() {
    let _ = step(Flag::On, 5);
}'

run_probe "non_exhaustive_match" 1 "MissingVariants" \
'pub enum E { A, B, C } pub fn bad(e: E) -> u32 { match e { E::A => 1, E::B => 2 } }'

run_probe "mut_reborrow" 0 "" \
'pub fn bump(c: &mut u32) { *c = *c + 1; } pub fn run() -> u32 { let mut c: u32 = 0; let r = &mut c; bump(r); *r }'

run_probe "into_inner" 0 "" \
'pub struct Wrapper<T> { pub inner: T } impl<T> Wrapper<T> { pub fn into_inner(self) -> T { self.inner } } pub fn test_w() -> u32 { let w = Wrapper { inner: 42u32 }; w.into_inner() }'

run_probe "match_line" 1 "Borrows(NotConsumed" \
'pub struct Pt { pub x: u32, pub y: u32 } pub struct Line { pub a: Pt, pub b: Pt } pub fn match_line(l: Line) -> u32 { match l { Line { a: Pt { x: 0, y }, b: Pt { x: 0, y: y2 } } => y + y2, Line { a: Pt { x, y: _ }, b: _ } => x, } }'

run_probe "rec_const_fn" 0 "" \
'const fn fact(n: u64) -> u64 { if n <= 1 { 1 } else { n * fact(n - 1) } } const F5: u64 = fact(5);'

run_probe "double_ref_liveness" 0 "" \
'fn take_ref(x: &&i32) -> bool { true } fn main() { let v: i32 = 1; let a = &v; let b = take_ref(&(&v)); let _ = (a, b); }'

# 4. Optional `darwin_kv` stdlib check probe (runs only when darwin-lib/std.rti exists)
darwin_kv_src="${repo_rattle_dir}/examples/darwin_kv/src/main.rt"
if [[ -f "${DARWIN_LIB_DIR}/std.rti" && -f "${darwin_kv_src}" ]]; then
  echo "==> Running optional darwin_kv stdlib check probe"
  kv_args=()
  for p in "${DARWIN_LIB_DIR}"/*.rti; do
    [[ -f "${p}" ]] && kv_args+=(--interface "${p}")
  done
  for p in "${DARWIN_LIB_DIR}"/*.rtc; do
    [[ -f "${p}" ]] && kv_args+=(--codegen-interface "${p}")
  done
  kv_log="${SMOKE_WORKDIR}/darwin_kv_check.log"
  kv_rc=0
  run_with_timeout "$((SMOKE_TIMEOUT_SECS * 4))" \
    "${RATTLE_DARWIN_BIN}" check "${darwin_kv_src}" "${kv_args[@]}" >"${kv_log}" 2>&1 || kv_rc=$?
  if [[ "${kv_rc}" -eq 0 ]]; then
    echo "  [PASS] darwin_kv_check (rc=0)"
    passed=$((passed + 1))
  else
    echo "  [FAIL] darwin_kv_check (expected rc=0, got rc=${kv_rc})"
    sed 's/^/         /' "${kv_log}" | head -n 5
    failures=$((failures + 1))
  fi
else
  echo "==> Skipping optional darwin_kv check probe (${DARWIN_LIB_DIR}/std.rti not present)"
fi

t_end="$(date +%s)"
elapsed="$((t_end - t_start))"
total="$((passed + failures))"

echo "==> Summary: ${passed}/${total} passed, ${failures} failed (${elapsed}s)"
if [[ "${failures}" -ne 0 ]]; then
  exit 1
fi
