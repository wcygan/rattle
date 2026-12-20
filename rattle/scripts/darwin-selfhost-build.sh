#!/usr/bin/env bash
# Copyright 2026 Anthropic PBC
# SPDX-License-Identifier: Apache-2.0
#
# darwin-selfhost-build.sh — Zero-SSH Apple Silicon self-host probe & build script.
#
# Probes compiling representative Rattle compiler crates natively on Apple Silicon
# using `rattle/build/rattle-darwin`, timing each stage and reporting which crates
# check / emit Mach-O objects natively vs remaining blockers to Stage 2 == Stage 3
# full self-hosting.
#
# Environment variables (no hostnames or machine paths are hardcoded):
#   RATTLE_DARWIN_BIN      Path to `rattle-darwin` executable
#                          (default: <repo>/rattle/build/rattle-darwin)
#   DARWIN_LIB_DIR         Path to prebuilt `darwin-lib/` directory
#                          (default: <repo>/rattle/build/darwin-lib)
#   SELFHOST_WORKDIR       Optional scratch dir (defaults to mktemp dir)
#   KEEP_SELFHOST_WORKDIR  Set to 1 to retain generated objects and logs
#   SELFHOST_TIMEOUT_SECS  Per-crate timeout in seconds (default: 30)

set -euo pipefail

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo_rattle_dir="$(cd "${script_dir}/.." && pwd)"
RATTLE_DARWIN_BIN="${RATTLE_DARWIN_BIN:-${repo_rattle_dir}/build/rattle-darwin}"
DARWIN_LIB_DIR="${DARWIN_LIB_DIR:-${repo_rattle_dir}/build/darwin-lib}"
SELFHOST_TIMEOUT_SECS="${SELFHOST_TIMEOUT_SECS:-30}"

if [[ ! -x "${RATTLE_DARWIN_BIN}" ]]; then
  echo "error: rattle-darwin binary not found or not executable: ${RATTLE_DARWIN_BIN}" >&2
  echo "hint: set RATTLE_DARWIN_BIN=/path/to/rattle-darwin" >&2
  exit 1
fi

cleanup_workdir=0
if [[ -z "${SELFHOST_WORKDIR:-}" ]]; then
  SELFHOST_WORKDIR="$(mktemp -d "${TMPDIR:-/tmp}/rattle-darwin-selfhost.XXXXXX")"
  cleanup_workdir=1
else
  mkdir -p "${SELFHOST_WORKDIR}"
fi

cleanup() {
  if [[ "${cleanup_workdir}" -eq 1 && "${KEEP_SELFHOST_WORKDIR:-0}" != "1" ]]; then
    rm -rf "${SELFHOST_WORKDIR}"
  fi
}
trap cleanup EXIT

now_ms() {
  if command -v python3 >/dev/null 2>&1; then
    python3 -c 'import time; print(int(time.time() * 1000))'
  else
    echo $(( $(date +%s) * 1000 ))
  fi
}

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

first_blocker() {
  local log_file="$1"
  local line=""
  line="$(grep -m1 -E '^error:|can'\''t |panic|Segmentation|Abort' "${log_file}" || true)"
  if [[ -z "${line}" ]]; then
    line="$(head -n 1 "${log_file}" || true)"
  fi
  printf '%s' "${line}"
}

overall_start="$(now_ms)"

echo "==> Stage 0: Host & Toolchain Check"
echo "    binary:     ${RATTLE_DARWIN_BIN}"
echo "    darwin-lib: ${DARWIN_LIB_DIR}"
echo "    workdir:    ${SELFHOST_WORKDIR}"

if codesign -v --strict "${RATTLE_DARWIN_BIN}" >/dev/null 2>&1; then
  echo "    [OK]   codesign -v --strict"
else
  echo "    [WARN] codesign verification failed"
fi

if [[ -f "${DARWIN_LIB_DIR}/std.rti" ]]; then
  echo "    [OK]   darwin-lib/std.rti present"
else
  echo "    [WARN] darwin-lib/std.rti missing (std-dependent crates will fail to resolve)"
fi

if [[ -f "${DARWIN_LIB_DIR}/darwin_stdlib.o" ]]; then
  echo "    [OK]   darwin-lib/darwin_stdlib.o present"
else
  echo "    [WARN] darwin-lib/darwin_stdlib.o missing"
fi

if [[ -f "${DARWIN_LIB_DIR}/darwin_syscalls_all.o" ]]; then
  echo "    [OK]   darwin-lib/darwin_syscalls_all.o present"
else
  echo "    [WARN] darwin-lib/darwin_syscalls_all.o missing"
fi

# Detect whether the binary supports auto-discovery / --no-std
supports_no_std=0
if "${RATTLE_DARWIN_BIN}" --help 2>&1 | grep -q -- '--no-std'; then
  supports_no_std=1
  echo "    [OK]   native darwin-lib/ auto-discovery CLI detected"
else
  echo "    [INFO] legacy CLI (no --no-std flag); passing explicit --interface flags"
fi

iface_args=()
if [[ "${supports_no_std}" -eq 0 && -d "${DARWIN_LIB_DIR}" ]]; then
  for name in core global heap access alloc os std; do
    [[ -f "${DARWIN_LIB_DIR}/${name}.rti" ]] && iface_args+=(--interface "${DARWIN_LIB_DIR}/${name}.rti")
    [[ -f "${DARWIN_LIB_DIR}/${name}.rtc" ]] && iface_args+=(--codegen-interface "${DARWIN_LIB_DIR}/${name}.rtc")
  done
fi

echo ""
echo "==> Stage 1: Native Compiler Crate Check & Object-Emit Probes"

# Format: "<crate_name>:<relative_root_file>"
crates=(
  "limits:compiler/limits/src/lib.rt"
  "pool:compiler/pool/src/lib.rt"
  "base:compiler/base/src/lib.rt"
  "encoding:compiler/encoding/src/lib.rt"
  "file_header:compiler/cli/header/src/lib.rt"
  "link_versions:compiler/backend/link/versions/src/lib.rt"
  "arm64:compiler/backend/arm64/src/lib.rt"
  "object:compiler/backend/object/src/lib.rt"
  "runtime_darwin:compiler/backend/runtime/darwin/src/lib.rt"
  "arm64_baseline:compiler/backend/codegen/arm64_baseline/src/lib.rt"
  "driver:compiler/driver/src/lib.rt"
  "rattle_darwin:compiler/cli/darwin/src/main.rt"
)

check_pass=0
check_fail=0
build_pass=0
build_fail=0
blockers=()

for entry in "${crates[@]}"; do
  name="${entry%%:*}"
  rel="${entry#*:}"
  src="${repo_rattle_dir}/${rel}"
  check_log="${SELFHOST_WORKDIR}/${name}.check.log"
  build_log="${SELFHOST_WORKDIR}/${name}.build.log"
  obj_out="${SELFHOST_WORKDIR}/${name}.o"

  if [[ ! -f "${src}" ]]; then
    printf "  [SKIP] %-16s (missing %s)\n" "${name}" "${rel}"
    continue
  fi

  extra=()
  if [[ "${supports_no_std}" -eq 1 && -d "${DARWIN_LIB_DIR}" ]]; then
    extra+=(--darwin-lib "${DARWIN_LIB_DIR}")
  elif [[ ${#iface_args[@]} -gt 0 ]]; then
    extra+=("${iface_args[@]}")
  fi

  t0="$(now_ms)"
  rc=0
  run_with_timeout "${SELFHOST_TIMEOUT_SECS}" \
    "${RATTLE_DARWIN_BIN}" check --crate-name "${name}" ${extra[@]+"${extra[@]}"} "${src}" \
    >"${check_log}" 2>&1 || rc=$?
  t1="$(now_ms)"
  dt_check="$((t1 - t0))"

  if [[ "${rc}" -eq 0 ]]; then
    check_pass=$((check_pass + 1))
    b0="$(now_ms)"
    brc=0
    run_with_timeout "${SELFHOST_TIMEOUT_SECS}" \
      "${RATTLE_DARWIN_BIN}" build --crate-name "${name}" --emit-object-only -o "${obj_out}" ${extra[@]+"${extra[@]}"} "${src}" \
      >"${build_log}" 2>&1 || brc=$?
    b1="$(now_ms)"
    dt_build="$((b1 - b0))"
    if [[ "${brc}" -eq 0 && -f "${obj_out}" ]]; then
      build_pass=$((build_pass + 1))
      obj_size="$(wc -c < "${obj_out}" | tr -d ' ')"
      printf "  [PASS] %-16s check=%5dms  obj=%5dms (%s B)\n" "${name}" "${dt_check}" "${dt_build}" "${obj_size}"
    else
      build_fail=$((build_fail + 1))
      reason="$(first_blocker "${build_log}")"
      printf "  [PART] %-16s check=%5dms  obj=FAIL(rc=%d, %dms): %s\n" "${name}" "${dt_check}" "${brc}" "${dt_build}" "${reason}"
      blockers+=("${name} (build rc=${brc}): ${reason}")
    fi
  else
    check_fail=$((check_fail + 1))
    reason="$(first_blocker "${check_log}")"
    printf "  [FAIL] %-16s check=FAIL(rc=%d, %dms): %s\n" "${name}" "${rc}" "${dt_check}" "${reason}"
    blockers+=("${name} (check rc=${rc}): ${reason}")
  fi
done

echo ""
echo "==> Stage 2: Native Interface Emission Readiness"
echo "    Current status: rattle-darwin does not yet expose --interface-output / --export-output"
echo "    (.rti/.rtc/.rtg emission) needed to build multi-crate dependency DAGs natively without"
echo "    pre-populated darwin-lib/ or cross-host .rti/.rtc/.rtg artifacts."
echo "    That is the primary architectural gap remaining before Stage 2 == Stage 3 self-hosting."

overall_end="$(now_ms)"
total_ms="$((overall_end - overall_start))"

echo ""
echo "==> Summary (${total_ms} ms total)"
echo "    check: ${check_pass} passed, ${check_fail} failed"
echo "    obj:   ${build_pass} passed, ${build_fail} failed"
if [[ ${#blockers[@]} -gt 0 ]]; then
  echo "    remaining blockers:"
  for b in "${blockers[@]}"; do
    echo "      - ${b}"
  done
fi
