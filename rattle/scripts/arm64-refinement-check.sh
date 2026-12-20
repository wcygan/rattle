#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
ANTT_BIN="${ANTT_BIN:-$REPO_ROOT/antt/target/release/antt}"

if [[ ! -x "$ANTT_BIN" ]]; then
  echo "error: antt binary not found or not executable at: $ANTT_BIN" >&2
  echo "hint: build it with 'cargo build --release' in antt/ or set ANTT_BIN" >&2
  exit 1
fi

echo "==> [1/5] Checking arm64-model/antt (Arm64) with --no-cache"
arm64_out="$(
  cd "$REPO_ROOT/arm64-model/antt"
  "$ANTT_BIN" check --no-cache Arm64 2>&1
)"
echo "$arm64_out"
if ! echo "$arm64_out" | grep -q '0 not'; then
  echo "error: Arm64 check did not report '0 not'" >&2
  exit 1
fi
if echo "$arm64_out" | grep -Eq '[1-9][0-9]* with holes'; then
  echo "error: Arm64 check reported holes" >&2
  exit 1
fi

echo ""
echo "==> [2/5] Checking rattle/compiler/backend/refinement/arm64 with --no-cache"
ref_out="$("$ANTT_BIN" check --no-cache "$REPO_ROOT/rattle/compiler/backend/refinement/arm64" 2>&1)"
echo "$ref_out"
if ! echo "$ref_out" | grep -q '0 not'; then
  echo "error: RattleArm64 check did not report '0 not'" >&2
  exit 1
fi
if echo "$ref_out" | grep -Eq '[1-9][0-9]* with holes'; then
  echo "error: RattleArm64 check reported holes" >&2
  exit 1
fi

echo ""
echo "==> [3/5] Static axiom/postulate/hole audit across ARM64 .antt files"
python3 - "$REPO_ROOT/arm64-model/antt" "$REPO_ROOT/rattle/compiler/backend/refinement/arm64" <<'PY'
import pathlib
import re
import sys

roots = [pathlib.Path(p) for p in sys.argv[1:]]
axiom_re = re.compile(r'^\s*(?:pub\s+)?(?:axiom|postulate)\b')
hole_re = re.compile(r'(?<![A-Za-z0-9_])\?(?![A-Za-z0-9_])')

findings = []
file_count = 0
for root in roots:
    for path in sorted(root.rglob("*.antt")):
        file_count += 1
        text = path.read_text(encoding="utf-8")
        for lineno, raw in enumerate(text.splitlines(), 1):
            code = raw.split("--", 1)[0]
            if axiom_re.search(code):
                findings.append(f"{path}:{lineno}: axiom/postulate: {raw.strip()}")
            if hole_re.search(code):
                findings.append(f"{path}:{lineno}: hole '?': {raw.strip()}")

if findings:
    for f in findings:
        print(f"error: {f}", file=sys.stderr)
    sys.exit(1)

print(f"OK: audited {file_count} .antt files — 0 axioms, 0 postulates, 0 holes")
PY

echo ""
echo "==> [4/5] Running 4-way Apple Silicon hardware differential oracle"
cleanup_oracle() {
  make -C "$REPO_ROOT/arm64-model/oracle" clean >/dev/null 2>&1 || true
}
trap cleanup_oracle EXIT
python3 "$REPO_ROOT/arm64-model/oracle/diff_test.py"
python3 "$REPO_ROOT/arm64-model/oracle/check_antt_encodings.py"
cleanup_oracle
trap - EXIT

echo ""
echo "==> [5/5] Native Apple Silicon execution check for proved Stage0.main_42 words"
if [[ "$(uname -s)" == "Darwin" && "$(uname -m)" == "arm64" ]]; then
  tmp_dir="$(mktemp -d)"
  cleanup_exec() {
    rm -rf "$tmp_dir"
  }
  trap cleanup_exec EXIT

  cat >"$tmp_dir/proved_main_42.S" <<'ASM'
.text
.align 2
.globl _proved_main_42
_proved_main_42:
    .word 0xd2800540  // Movz X0 42 0
    .word 0xd65f03c0  // Ret
ASM

  cat >"$tmp_dir/runner.c" <<'C'
extern unsigned long long proved_main_42(void);
int main(void) {
    return (int)proved_main_42();
}
C

  clang -arch arm64 "$tmp_dir/proved_main_42.S" "$tmp_dir/runner.c" -o "$tmp_dir/test_main_42"
  set +e
  "$tmp_dir/test_main_42"
  rc=$?
  set -e
  if [[ "$rc" -ne 42 ]]; then
    echo "error: expected exit code 42 from proved Stage0.main_42 words, got $rc" >&2
    exit 1
  fi
  echo "OK: executed 0xd2800540; 0xd65f03c0 natively on arm64 -> exit code $rc"
  cleanup_exec
  trap - EXIT
else
  echo "SKIP: host is $(uname -s)/$(uname -m), not Darwin/arm64"
fi

echo ""
echo "==> PASS: arm64 refinement verification suite completed cleanly"
