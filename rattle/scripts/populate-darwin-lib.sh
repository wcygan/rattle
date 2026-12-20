#!/usr/bin/env bash
# Copyright 2026 Anthropic PBC
# SPDX-License-Identifier: Apache-2.0
#
# populate-darwin-lib.sh — Populate `rattle/build/darwin-lib/` for `darwin-dev.sh`.
#
# Installs:
#   1. `darwin_syscalls_all.o` (copied from DARWIN_SYSCALLS_O if set, otherwise
#      built fresh via `make CC=clang all` in compiler/backend/runtime/darwin_syscalls/).
#   2. Optional prebuilt `*.rti`, `*.rtc`, `*.rtg`, and `*.o` files copied from a
#      user-supplied directory (`--from <dir>` or RATTLE_DARWIN_SRC_DIR).
#
# Environment variables (no hostnames, IPs, credentials, or machine paths are hardcoded):
#   RATTLE_DARWIN_LIB_DIR  Destination directory (default: rattle/build/darwin-lib)
#   RATTLE_DARWIN_SRC_DIR  Optional source dir for prebuilt .rti/.rtc/.rtg/.o files
#   DARWIN_SYSCALLS_O      Optional prebuilt `darwin_syscalls_all.o` to copy instead of building

set -euo pipefail

usage() {
  cat <<'EOF'
usage:
  populate-darwin-lib.sh [options] [dest-dir]

options:
  --from <dir>    Copy prebuilt *.rti, *.rtc, *.rtg, and *.o from <dir>
                  (overrides RATTLE_DARWIN_SRC_DIR)
  -n, --dry-run   Print actions without modifying the filesystem or building
  -h, --help      Show this help message and exit

environment:
  RATTLE_DARWIN_LIB_DIR  Destination directory (default: <repo>/rattle/build/darwin-lib)
  RATTLE_DARWIN_SRC_DIR  Optional source dir for prebuilt artifacts
  DARWIN_SYSCALLS_O      Optional prebuilt darwin_syscalls_all.o to copy instead of building
EOF
}

die() {
  echo "error: $*" >&2
  exit 1
}

main() {
  local dry_run=0
  local opt_src=""
  local pos_dest=""

  while [[ $# -gt 0 ]]; do
    case "$1" in
      -h|--help)
        usage
        exit 0
        ;;
      -n|--dry-run)
        dry_run=1
        shift
        ;;
      --from)
        [[ $# -ge 2 ]] || { echo "error: --from requires a directory argument" >&2; usage >&2; exit 2; }
        opt_src="$2"
        shift 2
        ;;
      --from=*)
        opt_src="${1#--from=}"
        shift
        ;;
      -*)
        echo "error: unknown option '$1'" >&2
        usage >&2
        exit 2
        ;;
      *)
        if [[ -n "$pos_dest" ]]; then
          echo "error: unexpected extra argument '$1'" >&2
          usage >&2
          exit 2
        fi
        pos_dest="$1"
        shift
        ;;
    esac
  done

  local script_dir repo_rattle_dir syscalls_dir default_dest dest_dir src_dir
  script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
  repo_rattle_dir="$(cd "${script_dir}/.." && pwd)"
  syscalls_dir="${repo_rattle_dir}/compiler/backend/runtime/darwin_syscalls"
  default_dest="${repo_rattle_dir}/build/darwin-lib"
  dest_dir="${pos_dest:-${RATTLE_DARWIN_LIB_DIR:-$default_dest}}"
  src_dir="${opt_src:-${RATTLE_DARWIN_SRC_DIR:-}}"

  if [[ -n "$src_dir" && ! -d "$src_dir" ]]; then
    die "source directory not found: $src_dir"
  fi

  local installed_syscalls=""
  local -a installed_rti=()
  local -a installed_rtg=()
  local -a installed_rtc=()
  local -a installed_obj=()

  if [[ "$dry_run" -eq 1 ]]; then
    echo "[dry-run] mkdir -p \"$dest_dir\""
  else
    mkdir -p "$dest_dir"
  fi

  # 1. Install darwin_syscalls_all.o
  if [[ -n "${DARWIN_SYSCALLS_O:-}" ]]; then
    [[ -f "${DARWIN_SYSCALLS_O}" ]] || die "DARWIN_SYSCALLS_O not found: ${DARWIN_SYSCALLS_O}"
    if [[ "$dry_run" -eq 1 ]]; then
      echo "[dry-run] cp \"${DARWIN_SYSCALLS_O}\" \"${dest_dir}/darwin_syscalls_all.o\""
    else
      cp -f "${DARWIN_SYSCALLS_O}" "${dest_dir}/darwin_syscalls_all.o"
      echo "installed: ${dest_dir}/darwin_syscalls_all.o (from DARWIN_SYSCALLS_O)"
    fi
    installed_syscalls="darwin_syscalls_all.o"
  else
    [[ -d "$syscalls_dir" ]] || die "darwin_syscalls directory not found: $syscalls_dir"
    if [[ "$dry_run" -eq 1 ]]; then
      echo "[dry-run] make -C \"$syscalls_dir\" CC=clang all"
      echo "[dry-run] cp \"${syscalls_dir}/darwin_syscalls_all.o\" \"${dest_dir}/darwin_syscalls_all.o\""
    else
      make -C "$syscalls_dir" CC=clang all
      cp -f "${syscalls_dir}/darwin_syscalls_all.o" "${dest_dir}/darwin_syscalls_all.o"
      echo "installed: ${dest_dir}/darwin_syscalls_all.o (built via make CC=clang all)"
    fi
    installed_syscalls="darwin_syscalls_all.o"
  fi

  # 2. Optionally copy prebuilt .rti/.rtc/.rtg/.o from src_dir
  if [[ -n "$src_dir" ]]; then
    local f base
    shopt -s nullglob
    for f in "$src_dir"/*.rti "$src_dir"/*.rtc "$src_dir"/*.rtg "$src_dir"/*.o; do
      [[ -f "$f" ]] || continue
      base="$(basename "$f")"
      if [[ "$base" == "darwin_syscalls_all.o" ]]; then
        continue
      fi
      if [[ "$dry_run" -eq 1 ]]; then
        echo "[dry-run] cp \"$f\" \"${dest_dir}/${base}\""
      else
        cp -f "$f" "${dest_dir}/${base}"
        echo "installed: ${dest_dir}/${base}"
      fi
      case "$base" in
        *.rti) installed_rti+=("$base") ;;
        *.rtg) installed_rtg+=("$base") ;;
        *.rtc) installed_rtc+=("$base") ;;
        *.o) installed_obj+=("$base") ;;
      esac
    done
    shopt -u nullglob
  fi

  # 3. Print summary of what darwin-dev.sh will auto-discover
  echo ""
  if [[ "$dry_run" -eq 1 ]]; then
    echo "darwin-dev.sh auto-discovery summary (dry-run, destination: $dest_dir):"
  else
    echo "darwin-dev.sh auto-discovery summary (destination: $dest_dir):"
  fi
  echo "  syscalls (--syscalls / link): ${installed_syscalls:-<none>}"
  if [[ ${#installed_rti[@]} -gt 0 ]]; then
    echo "  interfaces (--interface):     ${installed_rti[*]}"
  else
    echo "  interfaces (--interface):     <none>"
  fi
  if [[ ${#installed_rtc[@]} -gt 0 ]]; then
    echo "  codegen (--codegen-interface): ${installed_rtc[*]}"
  else
    echo "  codegen (--codegen-interface): <none>"
  fi
  if [[ ${#installed_rtg[@]} -gt 0 ]]; then
    echo "  copied only (bodies, not auto-passed): ${installed_rtg[*]}"
  fi
  if [[ ${#installed_obj[@]} -gt 0 ]]; then
    echo "  extra objects (link):         ${installed_obj[*]}"
  else
    echo "  extra objects (link):         <none>"
  fi

  if [[ "$dest_dir" != "$default_dest" ]]; then
    echo ""
    echo "note: darwin-dev.sh auto-discovers ${default_dest} by default."
  fi
}

main "$@"
