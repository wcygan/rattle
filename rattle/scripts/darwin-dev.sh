#!/usr/bin/env bash
# Copyright 2026 Anthropic PBC
# SPDX-License-Identifier: Apache-2.0
#
# darwin-dev.sh — One-command check / prove / build / run loop for Rattle on Apple Silicon.
#
# Mode selection:
#   1. If a local native `rattle-darwin` binary is available (via RATTLE_DARWIN_BIN,
#      `rattle/build/rattle-darwin` relative to this script, or PATH), it is invoked directly.
#   2. Otherwise, falls back to remote `rattle bodies` + `arm64_compile` over SSH
#      (configured via RATTLE_REMOTE_HOST) + local `antt` + local `/usr/bin/ld`.
#
# Environment variables (no hostnames or machine paths are hardcoded):
#   RATTLE_DARWIN_BIN           Path to local native `rattle-darwin` binary
#   RATTLE_REMOTE_HOST          SSH host for remote fallback compilation
#   RATTLE_REMOTE_BIN           Remote `rattle` executable (default: rattle)
#   RATTLE_REMOTE_ARM64_COMPILE Remote `arm64_compile` executable (default: arm64_compile)
#   RATTLE_REMOTE_WORKDIR       Remote scratch dir (default: /tmp/rattle-darwin-dev)
#   RATTLE_REMOTE_IFACES        Space-separated remote `.rti` interface paths (optional)
#   RATTLE_REMOTE_CG_IFACES     Space-separated remote `.rtc` codegen interface paths (optional)
#   RATTLE_DARWIN_IFACES        Space-separated local `.rti` interface paths (overrides darwin-lib/)
#   RATTLE_DARWIN_CG_IFACES     Space-separated local `.rtc` codegen interface paths (overrides darwin-lib/)
#   RATTLE_DARWIN_ABI_BODIES    Space-separated local `.rtg` exported body paths for ABI seeding (overrides darwin-lib/)
#   DARWIN_SYSCALLS_O           Optional local `darwin_syscalls_all.o` to link (overrides darwin-lib/)
#   (Auto-discovery: if `rattle/build/darwin-lib/` exists relative to this script,
#    `*.rti`, `*.rtc`, extra `*.o` (excluding `darwin_syscalls_all.o` and
#    `runtime_darwin.o`, which are linked via `--syscalls`/emitted runtime), and
#    `darwin_syscalls_all.o` are picked up automatically.)
#   ANTT_BIN                    Local `antt` executable for `prove` (default: antt)
#   SDKROOT                     macOS SDK path (default: $(xcrun --show-sdk-path))
#   RATTLE_DARWIN_CACHE         Local cache dir (default: ${TMPDIR:-/tmp}/rattle-darwin-cache)
#   RATTLE_DARWIN_TIMING        If set to 1, prints elapsed milliseconds to stderr

set -euo pipefail

usage() {
  cat >&2 <<'EOF'
usage:
  darwin-dev.sh check <file.rt>
  darwin-dev.sh prove <file.rt> [antt-args...]
  darwin-dev.sh build <file.rt> [-o <out>]
  darwin-dev.sh run   <file.rt> [-- program-args...]
EOF
  exit 2
}

now_ms() {
  if command -v python3 >/dev/null 2>&1; then
    python3 -c 'import time; print(int(time.time() * 1000))'
  else
    echo $(( $(date +%s) * 1000 ))
  fi
}

file_hash() {
  if command -v shasum >/dev/null 2>&1; then
    shasum -a 256 "$1" | awk '{print substr($1,1,16)}'
  elif command -v sha256sum >/dev/null 2>&1; then
    sha256sum "$1" | awk '{print substr($1,1,16)}'
  else
    cksum "$1" | awk '{print $1 "-" $2}'
  fi
}

crate_name_of() {
  local base
  base="$(basename "$1")"
  base="${base%.rt}"
  base="${base%.rs}"
  printf '%s' "${base:-main}"
}

find_native_cli() {
  if [[ -n "${RATTLE_DARWIN_BIN:-}" && -x "${RATTLE_DARWIN_BIN}" ]]; then
    printf '%s' "${RATTLE_DARWIN_BIN}"
    return 0
  fi
  local script_dir repo_bin
  script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
  repo_bin="${script_dir}/../build/rattle-darwin"
  if [[ -x "${repo_bin}" ]]; then
    printf '%s' "${repo_bin}"
    return 0
  fi
  if command -v rattle-darwin >/dev/null 2>&1; then
    command -v rattle-darwin
    return 0
  fi
  return 1
}

require_remote_host() {
  if [[ -z "${RATTLE_REMOTE_HOST:-}" ]]; then
    echo "error: no local 'rattle-darwin' found and RATTLE_REMOTE_HOST is not set." >&2
    echo "hint: set RATTLE_DARWIN_BIN=/path/to/rattle-darwin or RATTLE_REMOTE_HOST=<ssh-host>" >&2
    exit 1
  fi
}

resolve_sdk() {
  if [[ -n "${SDKROOT:-}" ]]; then
    printf '%s' "$SDKROOT"
  elif command -v xcrun >/dev/null 2>&1; then
    xcrun --show-sdk-path
  else
    echo "error: SDKROOT is not set and xcrun is unavailable" >&2
    exit 1
  fi
}

remote_emit_objects() {
  local src="$1"
  local obj_out="$2"
  local rt_out="$3"
  local crate
  crate="$(crate_name_of "$src")"
  local key
  key="$(file_hash "$src")"

  local cache_dir="${RATTLE_DARWIN_CACHE:-${TMPDIR:-/tmp}/rattle-darwin-cache}"
  mkdir -p "$cache_dir"
  local cached_obj="${cache_dir}/${crate}-${key}.o"
  local cached_rt="${cache_dir}/${crate}-${key}.runtime.o"

  if [[ -f "$cached_obj" && -f "$cached_rt" ]]; then
    cp -f "$cached_obj" "$obj_out"
    cp -f "$cached_rt" "$rt_out"
    return 0
  fi

  require_remote_host
  local rbin="${RATTLE_REMOTE_BIN:-rattle}"
  local rarm64="${RATTLE_REMOTE_ARM64_COMPILE:-arm64_compile}"
  local rdir="${RATTLE_REMOTE_WORKDIR:-/tmp/rattle-darwin-dev}/${crate}-${key}"
  local base
  base="$(basename "$src")"

  local iface_flags=""
  for p in ${RATTLE_REMOTE_IFACES:-}; do
    iface_flags+=" --interface $(printf '%q' "$p")"
  done
  for p in ${RATTLE_REMOTE_CG_IFACES:-}; do
    iface_flags+=" --codegen-interface $(printf '%q' "$p")"
  done

  ssh -o BatchMode=yes "$RATTLE_REMOTE_HOST" "mkdir -p $(printf '%q' "$rdir")"
  scp -q "$src" "${RATTLE_REMOTE_HOST}:${rdir}/${base}"

  ssh -o BatchMode=yes "$RATTLE_REMOTE_HOST" \
    "set -euo pipefail; \
     $(printf '%q' "$rbin") bodies --crate-name $(printf '%q' "$crate") --output $(printf '%q' "${rdir}/${crate}.rtb")${iface_flags} $(printf '%q' "${rdir}/${base}"); \
     $(printf '%q' "$rarm64") --with-runtime $(printf '%q' "${rdir}/runtime.o") $(printf '%q' "${rdir}/${crate}.rtb") --output $(printf '%q' "${rdir}/${crate}.o")"

  scp -q "${RATTLE_REMOTE_HOST}:${rdir}/${crate}.o" "$cached_obj"
  scp -q "${RATTLE_REMOTE_HOST}:${rdir}/runtime.o" "$cached_rt"
  cp -f "$cached_obj" "$obj_out"
  cp -f "$cached_rt" "$rt_out"
}

darwin_lib_dir() {
  local script_dir
  script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
  printf '%s' "${script_dir}/../build/darwin-lib"
}

resolve_syscalls_obj() {
  if [[ -n "${DARWIN_SYSCALLS_O:-}" && -f "${DARWIN_SYSCALLS_O}" ]]; then
    printf '%s' "${DARWIN_SYSCALLS_O}"
    return 0
  fi
  local script_dir lib_dir candidate
  script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
  lib_dir="$(darwin_lib_dir)"
  for candidate in \
    "${lib_dir}/darwin_syscalls_all.o" \
    "${script_dir}/../build/darwin_syscalls_all.o" \
    "${script_dir}/../compiler/backend/runtime/darwin_syscalls/darwin_syscalls_all.o" \
    "/tmp/darwin_syscalls_all.o"; do
    if [[ -f "$candidate" ]]; then
      printf '%s' "$candidate"
      return 0
    fi
  done
  return 1
}

resolve_native_iface_args() {
  local -a args=()
  local p lib_dir
  lib_dir="$(darwin_lib_dir)"

  if [[ -n "${RATTLE_DARWIN_IFACES:-}" ]]; then
    for p in ${RATTLE_DARWIN_IFACES}; do
      [[ -f "$p" ]] && args+=(--interface "$p")
    done
  elif [[ -d "$lib_dir" ]]; then
    for p in "$lib_dir"/*.rti; do
      [[ -f "$p" ]] && args+=(--interface "$p")
    done
  fi

  if [[ -n "${RATTLE_DARWIN_CG_IFACES:-}" ]]; then
    for p in ${RATTLE_DARWIN_CG_IFACES}; do
      [[ -f "$p" ]] && args+=(--codegen-interface "$p")
    done
  elif [[ -d "$lib_dir" ]]; then
    for p in "$lib_dir"/*.rtc; do
      [[ -f "$p" ]] && args+=(--codegen-interface "$p")
    done
  fi

  if [[ ${#args[@]} -gt 0 ]]; then
    printf '%s\n' "${args[@]}"
  fi
}

resolve_native_abi_args() {
  local -a args=()
  local p lib_dir
  lib_dir="$(darwin_lib_dir)"

  if [[ -n "${RATTLE_DARWIN_ABI_BODIES:-}" ]]; then
    for p in ${RATTLE_DARWIN_ABI_BODIES}; do
      [[ -f "$p" ]] && args+=(--abi-bodies "$p")
    done
  elif [[ -d "$lib_dir" ]]; then
    for p in "$lib_dir"/*.rtg; do
      [[ -f "$p" ]] && args+=(--abi-bodies "$p")
    done
  fi

  if [[ ${#args[@]} -gt 0 ]]; then
    printf '%s\n' "${args[@]}"
  fi
}

resolve_darwin_lib_objects() {
  local lib_dir p base
  lib_dir="$(darwin_lib_dir)"
  [[ -d "$lib_dir" ]] || return 0
  for p in "$lib_dir"/*.o; do
    [[ -f "$p" ]] || continue
    base="$(basename "$p")"
    # `rattle-darwin build` PLAN_LD (and link_local_darwin) already link the
    # emitted runtime object and `--syscalls` object.
    [[ "$base" == "darwin_syscalls_all.o" || "$base" == "runtime_darwin.o" ]] && continue
    printf '%s\n' "$p"
  done
}

link_local_darwin() {
  local obj="$1"
  local rt_obj="$2"
  local out="$3"
  local sdk
  sdk="$(resolve_sdk)"

  local ld_args=(
    -arch arm64
    -lSystem
    -syslibroot "$sdk"
    -platform_version macos 14.0 14.0
    -o "$out"
    "$obj"
    "$rt_obj"
  )
  local sysobj=""
  if sysobj="$(resolve_syscalls_obj)"; then
    ld_args+=("$sysobj")
  fi
  local lib_obj=""
  while IFS= read -r lib_obj; do
    [[ -n "$lib_obj" ]] && ld_args+=("$lib_obj")
  done < <(resolve_darwin_lib_objects)
  /usr/bin/ld "${ld_args[@]}"
}

main() {
  [[ $# -ge 2 ]] || usage
  local cmd="$1"
  local src="$2"
  shift 2

  [[ -f "$src" ]] || { echo "error: source file not found: $src" >&2; exit 1; }

  local start_ms=0
  if [[ "${RATTLE_DARWIN_TIMING:-0}" == "1" ]]; then
    start_ms="$(now_ms)"
  fi

  local rc=0
  if native_cli="$(find_native_cli)"; then
    case "$cmd" in
      check)
        local extra_check_args=()
        local iface_arg=""
        while IFS= read -r iface_arg; do
          [[ -n "$iface_arg" ]] && extra_check_args+=("$iface_arg")
        done < <(resolve_native_iface_args)
        "$native_cli" check "$src" ${extra_check_args[@]+"${extra_check_args[@]}"} "$@" || rc=$?
        ;;
      prove)
        local antt_extra=("$@")
        local extra_prove_args=()
        local iface_arg=""
        while IFS= read -r iface_arg; do
          [[ -n "$iface_arg" ]] && extra_prove_args+=("$iface_arg")
        done < <(resolve_native_iface_args)
        local plan
        if plan="$("$native_cli" prove "$src" --emit-plan ${extra_prove_args[@]+"${extra_prove_args[@]}"})"; then
          local line tag tool
          while IFS= read -r line; do
            if [[ "$line" == PLAN_ANTT$'\t'* ]]; then
              IFS=$'\t' read -r -a parts <<< "$line"
              tool="${ANTT_BIN:-${parts[1]}}"
              if command -v "$tool" >/dev/null 2>&1 || [[ -x "$tool" ]]; then
                "$tool" "${parts[@]:2}" ${antt_extra[@]+"${antt_extra[@]}"} || rc=$?
              else
                echo "note: antt not found (set ANTT_BIN=/path/to/antt); skipping proof check" >&2
              fi
            else
              printf '%s\n' "$line"
            fi
          done <<< "$plan"
        else
          rc=$?
        fi
        ;;
      build)
        local extra_build_args=()
        if command -v xcrun >/dev/null 2>&1 || [[ -n "${SDKROOT:-}" ]]; then
          extra_build_args+=(--sdk "$(resolve_sdk)")
        fi
        local sysobj=""
        if sysobj="$(resolve_syscalls_obj)"; then
          extra_build_args+=(--syscalls "$sysobj")
        fi
        local iface_arg=""
        while IFS= read -r iface_arg; do
          [[ -n "$iface_arg" ]] && extra_build_args+=("$iface_arg")
        done < <(resolve_native_iface_args)
        local abi_arg=""
        while IFS= read -r abi_arg; do
          [[ -n "$abi_arg" ]] && extra_build_args+=("$abi_arg")
        done < <(resolve_native_abi_args)
        local lib_objs=()
        local lib_obj=""
        while IFS= read -r lib_obj; do
          [[ -n "$lib_obj" ]] && lib_objs+=("$lib_obj")
        done < <(resolve_darwin_lib_objects)
        local plan
        if plan="$("$native_cli" build "$src" --emit-plan ${extra_build_args[@]+"${extra_build_args[@]}"} "$@")"; then
          local line
          while IFS= read -r line; do
            if [[ "$line" == PLAN_LD$'\t'* ]]; then
              IFS=$'\t' read -r -a parts <<< "$line"
              "${parts[1]}" "${parts[@]:2}" ${lib_objs[@]+"${lib_objs[@]}"} || rc=$?
            else
              printf '%s\n' "$line"
            fi
          done <<< "$plan"
        else
          rc=$?
        fi
        ;;
      run)
        local prog_args=() cli_args=()
        while [[ $# -gt 0 ]]; do
          if [[ "$1" == "--" ]]; then
            shift
            prog_args=("$@")
            break
          fi
          cli_args+=("$1")
          shift
        done
        if command -v xcrun >/dev/null 2>&1 || [[ -n "${SDKROOT:-}" ]]; then
          cli_args+=(--sdk "$(resolve_sdk)")
        fi
        local sysobj=""
        if sysobj="$(resolve_syscalls_obj)"; then
          cli_args+=(--syscalls "$sysobj")
        fi
        local iface_arg=""
        while IFS= read -r iface_arg; do
          [[ -n "$iface_arg" ]] && cli_args+=("$iface_arg")
        done < <(resolve_native_iface_args)
        local abi_arg=""
        while IFS= read -r abi_arg; do
          [[ -n "$abi_arg" ]] && cli_args+=("$abi_arg")
        done < <(resolve_native_abi_args)
        local lib_objs=()
        local lib_obj=""
        while IFS= read -r lib_obj; do
          [[ -n "$lib_obj" ]] && lib_objs+=("$lib_obj")
        done < <(resolve_darwin_lib_objects)
        local plan
        if plan="$("$native_cli" run "$src" --emit-plan ${cli_args[@]+"${cli_args[@]}"})"; then
          local line
          while IFS= read -r line; do
            if [[ "$line" == PLAN_LD$'\t'* ]]; then
              IFS=$'\t' read -r -a parts <<< "$line"
              "${parts[1]}" "${parts[@]:2}" ${lib_objs[@]+"${lib_objs[@]}"} || { rc=$?; break; }
            elif [[ "$line" == PLAN_EXEC$'\t'* ]]; then
              IFS=$'\t' read -r -a parts <<< "$line"
              if [[ ${#prog_args[@]} -gt 0 ]]; then
                "${parts[1]}" "${prog_args[@]}" || rc=$?
              else
                "${parts[1]}" || rc=$?
              fi
            else
              printf '%s\n' "$line"
            fi
          done <<< "$plan"
        else
          rc=$?
        fi
        ;;
      *)
        usage
        ;;
    esac
  else
    local crate
    crate="$(crate_name_of "$src")"
    local cache_dir="${RATTLE_DARWIN_CACHE:-${TMPDIR:-/tmp}/rattle-darwin-cache}"
    mkdir -p "$cache_dir"

    case "$cmd" in
      check)
        local key
        key="$(file_hash "$src")"
        local stamp="${cache_dir}/${crate}-${key}.checked"
        if [[ -f "$stamp" ]]; then
          echo "ok: checked \`$src\` (cached)"
        else
          require_remote_host
          local rbin="${RATTLE_REMOTE_BIN:-rattle}"
          local rdir="${RATTLE_REMOTE_WORKDIR:-/tmp/rattle-darwin-dev}/${crate}-${key}"
          local base
          base="$(basename "$src")"
          local iface_flags=""
          for p in ${RATTLE_REMOTE_IFACES:-}; do
            iface_flags+=" --interface $(printf '%q' "$p")"
          done
          for p in ${RATTLE_REMOTE_CG_IFACES:-}; do
            iface_flags+=" --codegen-interface $(printf '%q' "$p")"
          done
          ssh -o BatchMode=yes "$RATTLE_REMOTE_HOST" "mkdir -p $(printf '%q' "$rdir")"
          scp -q "$src" "${RATTLE_REMOTE_HOST}:${rdir}/${base}"
          ssh -o BatchMode=yes "$RATTLE_REMOTE_HOST" \
            "$(printf '%q' "$rbin") bodies --crate-name $(printf '%q' "$crate") --output $(printf '%q' "${rdir}/${crate}.rtb")${iface_flags} $(printf '%q' "${rdir}/${base}")"
          touch "$stamp"
          echo "ok: checked \`$src\`"
        fi
        ;;
      prove)
        local antt="${ANTT_BIN:-antt}"
        if command -v "$antt" >/dev/null 2>&1 || [[ -x "$antt" ]]; then
          "$antt" check "$@" "$src" || rc=$?
        else
          echo "error: '$antt' not found in PATH (set ANTT_BIN to check .antt proofs locally)" >&2
          rc=1
        fi
        ;;
      build)
        local out="${crate}"
        while [[ $# -gt 0 ]]; do
          case "$1" in
            -o|--output)
              [[ $# -ge 2 ]] || usage
              out="$2"
              shift 2
              ;;
            --output=*)
              out="${1#--output=}"
              shift
              ;;
            *)
              echo "error: unexpected option '$1'" >&2
              usage
              ;;
          esac
        done
        local work="${cache_dir}/build-${crate}"
        mkdir -p "$work"
        remote_emit_objects "$src" "${work}/${crate}.o" "${work}/${crate}.runtime.o"
        link_local_darwin "${work}/${crate}.o" "${work}/${crate}.runtime.o" "$out"
        echo "ok: built \`$out\`"
        ;;
      run)
        local prog_args=()
        if [[ $# -gt 0 ]]; then
          if [[ "$1" == "--" ]]; then
            shift
          fi
          prog_args=("$@")
        fi
        local work="${cache_dir}/run-${crate}"
        mkdir -p "$work"
        local bin="${work}/${crate}"
        remote_emit_objects "$src" "${work}/${crate}.o" "${work}/${crate}.runtime.o"
        link_local_darwin "${work}/${crate}.o" "${work}/${crate}.runtime.o" "$bin"
        if [[ ${#prog_args[@]} -gt 0 ]]; then
          "$bin" "${prog_args[@]}" || rc=$?
        else
          "$bin" || rc=$?
        fi
        ;;
      *)
        usage
        ;;
    esac
  fi

  if [[ "${RATTLE_DARWIN_TIMING:-0}" == "1" ]]; then
    local end_ms
    end_ms="$(now_ms)"
    echo "timing: ${cmd} completed in $((end_ms - start_ms)) ms" >&2
  fi
  exit "$rc"
}

main "$@"
