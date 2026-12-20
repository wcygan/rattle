#!/usr/bin/env bash
# Copyright 2026 Anthropic PBC
# SPDX-License-Identifier: Apache-2.0
#
# arm64-diff-test.sh — Differential micro-test runner for arm64_baseline (Apple Silicon vs x86-64).
#
# Compiles and executes tiny self-contained `.rt` micro-tests both:
#   - as x86-64 Linux ELF binaries on RATTLE_REMOTE_HOST (ground truth)
#   - as AArch64 Darwin Mach-O binaries linked and executed natively on Apple Silicon
# and reports every mismatch or crash with its exit/signal and lldb top frame.
#
# Environment variables (no hostnames or machine paths are hardcoded):
#   RATTLE_REMOTE_HOST          SSH host for x86-64 reference + arm64_compile (required)
#   RATTLE_REMOTE_BIN           Remote x86-64 `rattle` executable (default: rattle)
#   RATTLE_REMOTE_ARM64_COMPILE Remote `arm64_compile` executable (required)
#   RATTLE_REMOTE_BB            Remote bazel-bin path containing library .rti/.rtb (required)
#   RATTLE_REMOTE_WORKDIR       Remote isolated scratch dir (default: /tmp/arm64-diff-build)
#   ARM64_LIB_OBJS              Local dir with prebuilt core..std + runtime_darwin .o files
#   DARWIN_SYSCALLS_O           Local path to darwin_syscalls_all.o
#   SDKROOT                     macOS SDK path (default: $(xcrun --show-sdk-path))
#   DIFF_WORKDIR                Local scratch dir (default: /tmp/arm64-diff-tests)
#   DIFF_TIMEOUT_SECS           Per-test runtime timeout in seconds (default: 5)
#   DIFF_SKIP_X86               Set to 1 to skip x86-64 reference runs

set -euo pipefail

DIFF_WORKDIR="${DIFF_WORKDIR:-/tmp/arm64-diff-tests}"
DIFF_TIMEOUT_SECS="${DIFF_TIMEOUT_SECS:-5}"
RATTLE_REMOTE_WORKDIR="${RATTLE_REMOTE_WORKDIR:-/tmp/arm64-diff-build}"
RATTLE_REMOTE_BIN="${RATTLE_REMOTE_BIN:-rattle}"
ARM64_LIB_OBJS="${ARM64_LIB_OBJS:-${DIFF_WORKDIR}/lib_objs}"

usage() {
  cat >&2 <<'EOF'
usage:
  arm64-diff-test.sh [--generate-only] [test.rt ...]
EOF
  exit 2
}

generate_suite() {
  local dir="$1"
  mkdir -p "$dir"

  cat > "$dir/01_empty_main.rt" <<'EOF'
fn main() {}
EOF

  cat > "$dir/02_const_expr_u8.rt" <<'EOF'
const X: u8 = 1 + 2;
const Y: u8 = X * 4 + 5;

#[unconfined]
fn main() {
    if X != 3 { std::process::exit(11); }
    if Y != 17 { std::process::exit(12); }
}
EOF

  cat > "$dir/03_const_expr_multi.rt" <<'EOF'
const A: u8 = 200 + 50;
const B: u32 = 1000 * 30 + 7;
const C: i64 = -42 + 100;
const D: usize = 4 * 8;

#[unconfined]
fn main() {
    let arr: [u8; 4] = [A, 1, 2, 3];
    if arr[0] != 250 { std::process::exit(11); }
    if B != 30007 { std::process::exit(12); }
    if C != 58 { std::process::exit(13); }
    if D != 32 { std::process::exit(14); }
}
EOF

  cat > "$dir/04_narrow_u8_ops.rt" <<'EOF'
#[unconfined]
fn main() {
    let a: u8 = 250;
    let b: u8 = 10;
    if a.saturating_add(b) != 255 { std::process::exit(11); }
    if b.saturating_sub(a) != 0 { std::process::exit(12); }
    if a.wrapping_add(b) != 4 { std::process::exit(13); }
    if b.wrapping_sub(a) != 16 { std::process::exit(14); }
    if ((1u8 << 7) >> 3) != 16 { std::process::exit(15); }
    if (!0u8) != 255 { std::process::exit(16); }
}
EOF

  cat > "$dir/05_narrow_i8_i16_ops.rt" <<'EOF'
#[unconfined]
fn main() {
    let a: i8 = -100;
    let b: i8 = 50;
    let c: i8 = -50;
    if a.saturating_add(c) != -128 { std::process::exit(11); }
    if b.saturating_sub(a) != 127 { std::process::exit(12); }
    if a.wrapping_add(c) != 106 { std::process::exit(13); }
    let x: i16 = -30000;
    let y: i16 = -10000;
    if x.saturating_add(y) != -32768 { std::process::exit(14); }
    if x.wrapping_add(y) != 25536 { std::process::exit(15); }
    if ((-7i16) / 2) != -3 { std::process::exit(16); }
    if ((-7i16) % 2) != -1 { std::process::exit(17); }
    if ((a as i64) + (x as i64)) != -30100 { std::process::exit(18); }
}
EOF

  cat > "$dir/06_u128_wide_ops.rt" <<'EOF'
#[unconfined]
fn main() {
    let a: u128 = (1u128 << 64) + 5;
    let b: u128 = (2u128 << 64) + 7;
    let sum = a + b;
    let diff = b - a;
    if ((sum >> 64) as u64) != 3 { std::process::exit(11); }
    if (sum as u64) != 12 { std::process::exit(12); }
    if ((diff >> 64) as u64) != 1 { std::process::exit(13); }
    if (diff as u64) != 2 { std::process::exit(14); }
    let shl = 0x1234_5678u128 << 60;
    let shr = shl >> 60;
    if !(a < b && b > a && a != b && shr == 0x1234_5678u128) {
        std::process::exit(15);
    }
}
EOF

  cat > "$dir/07_overlapping_copy.rt" <<'EOF'
#[unconfined]
fn main() {
    let mut v: Vec<u8> = Vec::new();
    let mut i: u8 = 0;
    while i < 16 {
        v.push(i);
        i += 1;
    }
    // Forward overlap
    v.copy_within(2..10, 5);
    // Backward overlap
    v.copy_within(6..14, 1);
    let mut s = String::new();
    for x in &v {
        s.push_str(&format!("{},", *x));
    }
    println!("{s}");
}
EOF

  cat > "$dir/08_sret_large_struct.rt" <<'EOF'
#[derive(Clone, Copy)]
struct Big {
    a: u64,
    b: u64,
    c: u64,
    d: u64,
}

fn make_big(x: u64) -> Big {
    Big { a: x, b: x + 1, c: x + 2, d: x + 3 }
}

fn sum_big(v: Big) -> u64 {
    v.a + v.b + v.c + v.d
}

fn bump_big(mut v: Big, k: u64) -> Big {
    v.a += k;
    v.b += k * 2;
    v.c += k * 3;
    v.d += k * 4;
    v
}

#[unconfined]
fn main() {
    let b = bump_big(make_big(10), 5);
    if b.a != 15 { std::process::exit(11); }
    if b.b != 21 { std::process::exit(12); }
    if b.c != 27 { std::process::exit(13); }
    if b.d != 33 { std::process::exit(14); }
    if sum_big(b) != 96 { std::process::exit(15); }
}
EOF

  cat > "$dir/09_sret_generic_pair.rt" <<'EOF'
#[derive(Clone, Copy)]
struct Pair<A, B> {
    first: A,
    second: B,
}

fn swap_pair<A: Copy, B: Copy>(p: Pair<A, B>) -> Pair<B, A> {
    Pair { first: p.second, second: p.first }
}

#[unconfined]
fn main() {
    let p: Pair<(u64, u64), (u64, u8)> = Pair { first: (11, 22), second: (33, 4) };
    let q = swap_pair(p);
    if q.first.0 != 33 { std::process::exit(11); }
    if q.first.1 != 4 { std::process::exit(12); }
    if q.second.0 != 11 { std::process::exit(13); }
    if q.second.1 != 22 { std::process::exit(14); }
}
EOF

  cat > "$dir/10_option_take.rt" <<'EOF'
#[unconfined]
fn main() {
    let mut a: Option<u8> = Some(42);
    let ta = a.take();
    let mut b: Option<(u64, u64, u64)> = Some((1, 2, 3));
    let tb = b.take();
    let mut c: Option<String> = Some(String::from("hello"));
    let tc = c.take();
    let mut d: Option<Vec<u64>> = Some(vec![7, 8, 9]);
    let td = d.take();
    println!(
        "{:?} {:?} {:?} {:?} {:?} {:?} {} {}",
        a.is_none(),
        ta.unwrap_or(0),
        b.is_none(),
        tb.map(|t| t.0 + t.1 + t.2).unwrap_or(0),
        c.is_none(),
        tc.unwrap_or_default(),
        d.is_none(),
        td.map(|v| v.len()).unwrap_or(0),
    );
}
EOF

  cat > "$dir/11_multi_variant_enum.rt" <<'EOF'
#[derive(Drop)]
enum Msg<A, B> {
    Empty,
    Small(u8),
    First(A),
    Both(A, B),
}

fn tag_of<A, B>(m: &Msg<A, B>) -> u64 {
    match m {
        Msg::Empty => 0,
        Msg::Small(x) => 100 + (*x as u64),
        Msg::First(_) => 200,
        Msg::Both(_, _) => 300,
    }
}

#[unconfined]
fn main() {
    let m0: Msg<(u64, u64, u64), u64> = Msg::Empty;
    let m1: Msg<(u64, u64, u64), u64> = Msg::Small(7);
    let m2: Msg<(u64, u64, u64), u64> = Msg::First((1, 2, 3));
    let m3: Msg<(u64, u64, u64), u64> = Msg::Both((10, 20, 30), 40);
    if tag_of(&m0) != 0 { std::process::exit(11); }
    if tag_of(&m1) != 107 { std::process::exit(12); }
    if tag_of(&m2) != 200 { std::process::exit(13); }
    if tag_of(&m3) != 300 { std::process::exit(14); }
    let v3 = match m3 {
        Msg::Both((a, b, c), d) => a + b + c + d,
        _ => 0,
    };
    if v3 != 100 { std::process::exit(15); }
}
EOF

  cat > "$dir/12_enum_nested_option.rt" <<'EOF'
#[unconfined]
fn main() {
    let a: Option<Option<u8>> = Some(Some(9));
    let b: Option<Option<u8>> = Some(None);
    let c: Option<Option<u8>> = None;
    let r: Result<(usize, String), (u64, u64, u64)> = Ok((3, String::from("abc")));
    let e: Result<(usize, String), (u64, u64, u64)> = Err((10, 20, 30));
    let ok_s = match r {
        Ok((n, s)) => format!("{n}:{s}"),
        Err(_) => String::from("err"),
    };
    let er_s = match e {
        Ok(_) => 0,
        Err((x, y, z)) => x + y + z,
    };
    println!("{:?} {:?} {:?} {} {}", a, b, c, ok_s, er_s);
}
EOF

  cat > "$dir/13_zst_global_struct.rt" <<'EOF'
#[derive(Drop)]
struct Z;

#[derive(Drop)]
struct WithZst<T: Drop> {
    z1: Z,
    tag: u8,
    val: T,
    z2: (),
    tail: usize,
}

#[unconfined]
fn main() {
    let s = WithZst { z1: Z, tag: 5, val: 99u64, z2: (), tail: 1234 };
    let t = WithZst { z1: Z, tag: 6, val: (1u64, 2u64, 3u64), z2: (), tail: 5678 };
    if s.tag != 5 || s.val != 99 || s.tail != 1234 { std::process::exit(11); }
    if t.tag != 6 || (t.val.0 + t.val.1 + t.val.2) != 6 || t.tail != 5678 { std::process::exit(12); }
}
EOF

  cat > "$dir/14_generic_counts_vs_slots.rt" <<'EOF'
#[derive(Drop)]
struct MyCounts {
    len: usize,
    cap: usize,
    mark: u8,
}

#[derive(Drop)]
struct MyTable<T> {
    memory: *mut T,
    mask: usize,
}

#[derive(Drop)]
struct MySlots<T> {
    start: *mut T,
    cap: usize,
}

#[derive(Drop)]
struct MyRawMap<K, V> {
    table: MyTable<MyCounts>,
    slots: MySlots<(K, V)>,
}

#[unconfined]
fn main() {
    let mut counts = MyCounts { len: 0, cap: 4, mark: 0xdc };
    let mut kv: (u64, u64) = (0, 0);
    let map: MyRawMap<u64, u64> = MyRawMap {
        table: MyTable { memory: &mut counts as *mut MyCounts, mask: 3 },
        slots: MySlots { start: &mut kv as *mut (u64, u64), cap: 1 },
    };
    unsafe {
        (*map.table.memory).len = 1;
        *map.slots.start = (42, 99);
        if (*map.table.memory).len != 1 { std::process::exit(11); }
        if (*map.table.memory).cap != 4 { std::process::exit(12); }
        if (*map.table.memory).mark != 0xdc { std::process::exit(13); }
        if map.table.mask != 3 { std::process::exit(14); }
        if (*map.slots.start).0 != 42 { std::process::exit(15); }
        if (*map.slots.start).1 != 99 { std::process::exit(16); }
    }
}
EOF

  cat > "$dir/15_generic_nested_named.rt" <<'EOF'
#[derive(Drop)]
struct Mid<X: Drop, Y: Drop> {
    x: X,
    y: Y,
}

#[derive(Drop)]
struct Outer<A: Drop, B: Drop> {
    a: Mid<A, (B, u8)>,
    b: Mid<u64, B>,
    tail: u64,
}

fn read_tail<A: Drop, B: Drop>(o: &Outer<A, B>) -> u64 {
    o.tail
}

#[unconfined]
fn main() {
    let o = Outer {
        a: Mid { x: 10u8, y: (20u64, 3u8) },
        b: Mid { x: 30u64, y: 40u64 },
        tail: 777,
    };
    if o.a.x != 10 { std::process::exit(11); }
    if o.a.y.0 != 20 || o.a.y.1 != 3 { std::process::exit(12); }
    if o.b.x != 30 || o.b.y != 40 { std::process::exit(13); }
    if read_tail(&o) != 777 { std::process::exit(14); }
}
EOF

  cat > "$dir/16_vec_push_pop_grow.rt" <<'EOF'
#[unconfined]
fn main() {
    let mut v: Vec<i64> = Vec::new();
    let mut i: i64 = 0;
    while i < 64 {
        v.push(i * 3 - 10);
        i += 1;
    }
    let popped = v.pop().unwrap_or(-1);
    let mut sum: i64 = 0;
    for x in &v {
        sum += *x;
    }
    let mut b: Vec<u8> = Vec::new();
    let mut j: u8 = 0;
    while j < 40 {
        b.push(j);
        j += 1;
    }
    println!("{} {} {} {} {}", v.len(), popped, sum, b.len(), b[39]);
}
EOF

  cat > "$dir/17_vec_large_elem.rt" <<'EOF'
#[unconfined]
fn main() {
    let mut v: Vec<(u64, u64, u64)> = Vec::new();
    let mut i: u64 = 0;
    while i < 16 {
        v.push((i, i * 10, i * 100));
        i += 1;
    }
    let rem = v.swap_remove(3);
    v.reverse();
    let mut s: u64 = 0;
    for e in v {
        s += e.0 + e.1 + e.2;
    }
    println!("{} {} {} {}", rem.0, rem.1, rem.2, s);
}
EOF

  cat > "$dir/18_vec_into_iter.rt" <<'EOF'
#[unconfined]
fn main() {
    let mut v: Vec<(usize, String)> = Vec::new();
    v.push((1, String::from("alpha")));
    v.push((2, String::from("beta")));
    v.push((3, String::from("gamma")));
    let mut acc = String::new();
    let mut total: usize = 0;
    for (idx, s) in v.into_iter() {
        total += idx;
        acc.push_str(&s);
        acc.push(',');
    }
    println!("{total} {acc}");
}
EOF

  cat > "$dir/19_vec_zst.rt" <<'EOF'
#[unconfined]
fn main() {
    let mut v: Vec<()> = Vec::new();
    v.push(());
    v.push(());
    v.push(());
    let l1 = v.len();
    let p = v.pop().is_some();
    let mut n: usize = 0;
    for () in v.into_iter() {
        n += 1;
    }
    println!("{} {} {}", l1, p as u8, n);
}
EOF

  cat > "$dir/20_hashmap_u64.rt" <<'EOF'
use std::collections::HashMap;

#[unconfined]
fn main() {
    let mut m: HashMap<u64, u64> = HashMap::new();
    m.insert(1, 10);
    m.insert(2, 20);
    m.insert(3, 30);
    m.insert(2, 200);
    let r = m.remove(&1).unwrap_or(0);
    println!("{} {} {} {} {}", m.len(), r, m.get(&1).is_none() as u8, *m.get(&2).unwrap_or(&0), *m.get(&3).unwrap_or(&0));
}
EOF

  cat > "$dir/21_hashmap_string_resize.rt" <<'EOF'
use std::collections::HashMap;

#[unconfined]
fn main() {
    let mut m: HashMap<String, i64> = HashMap::new();
    let mut i: i64 = 0;
    while i < 40 {
        m.insert(format!("key_{i}"), i * 7);
        i += 1;
    }
    let mut ok: i64 = 0;
    i = 0;
    while i < 40 {
        if let Some(v) = m.get(&format!("key_{i}")) {
            if *v == i * 7 {
                ok += 1;
            }
        }
        i += 1;
    }
    println!("{} {}", m.len(), ok);
}
EOF

  cat > "$dir/22_hashmap_large_value.rt" <<'EOF'
use std::collections::HashMap;

#[unconfined]
fn main() {
    let mut m: HashMap<String, (u64, u64, u64)> = HashMap::new();
    let mut i: u64 = 0;
    while i < 12 {
        m.insert(format!("k{i}"), (i, i + 1, i + 2));
        i += 1;
    }
    let mut sum: u64 = 0;
    i = 0;
    while i < 12 {
        if let Some(t) = m.get(&format!("k{i}")) {
            sum += t.0 + t.1 + t.2;
        }
        i += 1;
    }
    println!("{} {}", m.len(), sum);
}
EOF

  cat > "$dir/23_box_large_and_drop.rt" <<'EOF'
#[derive(Drop)]
struct Quad {
    a: u64,
    b: u64,
    c: u64,
    d: u64,
}

fn boxed_quad(x: u64) -> Box<Quad> {
    Box::new(Quad { a: x, b: x + 10, c: x + 20, d: x + 30 })
}

#[unconfined]
fn main() {
    let b = boxed_quad(5);
    if b.a != 5 || b.b != 15 || b.c != 25 || b.d != 35 {
        std::process::exit(11);
    }
}
EOF

  cat > "$dir/24_arc_clone_drop.rt" <<'EOF'
use std::sync::Arc;

#[unconfined]
fn main() {
    let a = Arc::new((10u64, 20u64, 30u64));
    let b = Arc::clone(&a);
    let c = Arc::clone(&b);
    println!("{} {} {} {}", a.0, b.1, c.2, Arc::strong_count(&a));
}
EOF

  cat > "$dir/25_mutex_lock_update.rt" <<'EOF'
use std::sync::{Arc, Mutex};

#[unconfined]
fn main() {
    let m = Arc::new(Mutex::new(Vec::<u64>::new()));
    {
        let mut g = m.lock();
        g.push(11);
        g.push(22);
        g.push(33);
    }
    let g = m.lock();
    println!("{} {} {}", g.len(), g[0], g[2]);
}
EOF

  cat > "$dir/26_unsafe_cell.rt" <<'EOF'
use core::cell::UnsafeCell;

#[unconfined]
fn main() {
    let cu: UnsafeCell<u8> = UnsafeCell::new(7);
    let cb: UnsafeCell<(u64, u64, u64)> = UnsafeCell::new((1, 2, 3));
    unsafe {
        *cu.get() = 42;
        *cb.get() = (10, 20, 30);
        let t = *cb.get();
        println!("{} {} {} {}", *cu.get(), t.0, t.1, t.2);
    }
}
EOF

  cat > "$dir/27_closures_indirect.rt" <<'EOF'
fn apply<F: Fn(i64) -> i64 + Drop>(f: F, x: i64) -> i64 {
    f(x)
}

fn add_five(x: i64) -> i64 {
    x + 5
}

#[unconfined]
fn main() {
    let k: i64 = 10;
    let b: i64 = 3;
    if apply(|x| x * 2, 7) != 14 { std::process::exit(11); }
    if apply(|x| x + k, 7) != 17 { std::process::exit(12); }
    if apply(|x| x * b + k, 7) != 31 { std::process::exit(13); }
    let fp: fn(i64) -> i64 = add_five;
    if fp(7) != 12 { std::process::exit(14); }
}
EOF

  cat > "$dir/29_println_smoke.rt" <<'EOF'
#[unconfined]
fn main() {
    println!("hi");
}
EOF

  cat > "$dir/28_string_format_extract.rt" <<'EOF'
#[unconfined]
fn main() {
    let mut s = String::from("one::");
    s.push_str("main");
    let item: Option<(usize, String)> = Some((4, s));
    let out = match item {
        Some((idx, name)) => format!("{idx}:{name}"),
        None => String::from("none"),
    };
    println!("{out}");
}
EOF
}

resolve_sdk() {
  if [[ -n "${SDKROOT:-}" ]]; then
    printf '%s' "$SDKROOT"
  else
    xcrun --show-sdk-path
  fi
}

run_with_timeout() {
  local secs="$1"
  shift
  if command -v perl >/dev/null 2>&1; then
    perl -e 'alarm shift; exec @ARGV' "$secs" "$@"
  else
    "$@"
  fi
}

lldb_crash_frame() {
  local bin="$1"
  if ! command -v lldb >/dev/null 2>&1; then
    echo "no-lldb"
    return 0
  fi
  local out
  out="$(run_with_timeout 15 lldb -b -o "run" -o "bt 8" -o "quit" -- "$bin" 2>&1 || true)"
  local summary
  summary="$(printf '%s\n' "$out" | grep -E 'stop reason|frame #[0-3]' | head -n 5 | tr '\n' ' ' | sed 's/  */ /g')"
  if [[ -z "$summary" ]]; then
    summary="no-frame"
  fi
  printf '%s' "$summary"
}

run_one_test() {
  local src="$1"
  local name
  name="$(basename "$src" .rt)"
  local crate="t_${name//[^A-Za-z0-9_]/_}"
  local outdir="${DIFF_WORKDIR}/out/${name}"
  mkdir -p "$outdir"

  local sdk
  sdk="$(resolve_sdk)"

  local x86_rc="SKIP" x86_out="" x86_err=""
  if [[ "${DIFF_SKIP_X86:-0}" != "1" ]]; then
    local x86_build_out="${outdir}/x86_build.log"
    if ssh -o BatchMode=yes -o ConnectTimeout=5 "$RATTLE_REMOTE_HOST" \
      "bash -eo pipefail -c '
        mkdir -p \"$RATTLE_REMOTE_WORKDIR/tests\"
        cat > \"$RATTLE_REMOTE_WORKDIR/tests/${name}.rt\"
        ARGS=()
        for p in \$(find -L \"$RATTLE_REMOTE_BB/library\" -name \"*.rti\" ! -name \"*.tests.rti\" | sort); do
          n=\$(basename \"\$p\" .rti)
          ARGS+=(\"\${n}=\${p}\")
        done
        \"$RATTLE_REMOTE_BIN\" build --unproved --crate-name \"$crate\" --output \"$RATTLE_REMOTE_WORKDIR/tests/${name}.x86\" \"\${ARGS[@]}\" \"$crate=$RATTLE_REMOTE_WORKDIR/tests/${name}.rt,core,std\"
      '" < "$src" > "$x86_build_out" 2>&1; then
      set +e
      ssh -o BatchMode=yes -o ConnectTimeout=5 "$RATTLE_REMOTE_HOST" \
        "timeout ${DIFF_TIMEOUT_SECS} \"$RATTLE_REMOTE_WORKDIR/tests/${name}.x86\" > \"$RATTLE_REMOTE_WORKDIR/tests/${name}.out\" 2> \"$RATTLE_REMOTE_WORKDIR/tests/${name}.err\"; rc=\$?; cat \"$RATTLE_REMOTE_WORKDIR/tests/${name}.out\"; echo '---ERR---'; cat \"$RATTLE_REMOTE_WORKDIR/tests/${name}.err\"; rm -f \"$RATTLE_REMOTE_WORKDIR/tests/${name}.x86\" \"$RATTLE_REMOTE_WORKDIR/tests/${name}.out\" \"$RATTLE_REMOTE_WORKDIR/tests/${name}.err\"; exit \$rc" \
        > "${outdir}/x86_combined.txt" 2>&1
      x86_rc=$?
      set -e
      x86_out="$(awk '/^---ERR---$/{exit} {print}' "${outdir}/x86_combined.txt")"
      x86_err="$(awk 'p{print} /^---ERR---$/{p=1}' "${outdir}/x86_combined.txt")"
    else
      x86_rc="BUILD_FAIL"
      x86_err="$(head -n 3 "$x86_build_out" | tr '\n' ' ')"
      ssh -o BatchMode=yes -o ConnectTimeout=5 "$RATTLE_REMOTE_HOST" "rm -f \"$RATTLE_REMOTE_WORKDIR/tests/${name}.x86\"" >/dev/null 2>&1 || true
    fi
  fi

  # Emit .rtb and combined (core..std + test) arm64 .o remotely, stream back, remove remote temp immediately.
  local arm64_obj="${outdir}/${name}.o"
  local arm64_build_log="${outdir}/arm64_build.log"
  local arm64_rc="" arm64_out="" arm64_err="" crash=""

  if ! ssh -o BatchMode=yes -o ConnectTimeout=5 "$RATTLE_REMOTE_HOST" \
    "bash -eo pipefail -c '
      mkdir -p \"$RATTLE_REMOTE_WORKDIR/tests\"
      cat > \"$RATTLE_REMOTE_WORKDIR/tests/${name}.rt\"
      ARGS=()
      for p in \$(find -L \"$RATTLE_REMOTE_BB/library\" -name \"*.rti\" ! -name \"*.tests.rti\" | sort); do
        ARGS+=(\"--interface\" \"\$p\" \"--codegen-interface\" \"\${p%.rti}.rtc\")
      done
      \"$RATTLE_REMOTE_BIN\" bodies --crate-name \"$crate\" --output \"$RATTLE_REMOTE_WORKDIR/tests/${name}.rtb\" \"\${ARGS[@]}\" \"$RATTLE_REMOTE_WORKDIR/tests/${name}.rt\" >&2
      LIB_RTBS=()
      for f in core alloc os heap global access std; do
        rtb=\"$RATTLE_REMOTE_BB/library/\${f}/\${f}.rtb\"
        if [[ -f \"\$rtb\" ]]; then LIB_RTBS+=(\"\$rtb\"); fi
      done
      \"$RATTLE_REMOTE_ARM64_COMPILE\" --with-runtime /dev/null \"\${LIB_RTBS[@]}\" \"$RATTLE_REMOTE_WORKDIR/tests/${name}.rtb\" --output \"$RATTLE_REMOTE_WORKDIR/tests/${name}.o\" >&2
      cat \"$RATTLE_REMOTE_WORKDIR/tests/${name}.o\"
      rm -f \"$RATTLE_REMOTE_WORKDIR/tests/${name}.rt\" \"$RATTLE_REMOTE_WORKDIR/tests/${name}.rtb\" \"$RATTLE_REMOTE_WORKDIR/tests/${name}.o\"
    '" < "$src" > "$arm64_obj" 2> "$arm64_build_log"; then
    ssh -o BatchMode=yes -o ConnectTimeout=5 "$RATTLE_REMOTE_HOST" "rm -f \"$RATTLE_REMOTE_WORKDIR/tests/${name}.rt\" \"$RATTLE_REMOTE_WORKDIR/tests/${name}.rtb\" \"$RATTLE_REMOTE_WORKDIR/tests/${name}.o\"" >/dev/null 2>&1 || true
    arm64_rc="EMIT_FAIL"
    arm64_err="$(tail -n 3 "$arm64_build_log" | tr '\n' ' ')"
  else
    local arm64_bin="${outdir}/${name}"
    local ld_args=(
      -arch arm64
      -lSystem
      -syslibroot "$sdk"
      -platform_version macos 14.0 14.0
      -dead_strip
      -o "$arm64_bin"
      "$arm64_obj"
    )
    if [[ -f "${ARM64_LIB_OBJS}/runtime_darwin.o" ]]; then
      ld_args+=("${ARM64_LIB_OBJS}/runtime_darwin.o")
    fi
    if [[ -n "${DARWIN_SYSCALLS_O:-}" && -f "${DARWIN_SYSCALLS_O}" ]]; then
      ld_args+=("${DARWIN_SYSCALLS_O}")
    fi
    if ! /usr/bin/ld "${ld_args[@]}" > "${outdir}/ld.log" 2>&1; then
      arm64_rc="LINK_FAIL"
      arm64_err="$(head -n 5 "${outdir}/ld.log" | tr '\n' ' ')"
    else
      codesign -s - -f "$arm64_bin" >/dev/null 2>&1 || true
      set +e
      run_with_timeout "$DIFF_TIMEOUT_SECS" "$arm64_bin" > "${outdir}/arm64.out" 2> "${outdir}/arm64.err"
      arm64_rc=$?
      set -e
      arm64_out="$(cat "${outdir}/arm64.out")"
      arm64_err="$(cat "${outdir}/arm64.err")"
      if [[ "$arm64_rc" -ge 128 ]]; then
        crash="$(lldb_crash_frame "$arm64_bin")"
      fi
    fi
  fi

  local status="PASS"
  if [[ "$arm64_rc" == "EMIT_FAIL" || "$arm64_rc" == "LINK_FAIL" ]]; then
    status="$arm64_rc"
  elif [[ "${DIFF_SKIP_X86:-0}" == "1" || "$x86_rc" == "BUILD_FAIL" ]]; then
    if [[ "$arm64_rc" != "0" ]]; then
      status="ARM64_FAIL"
    elif [[ "$x86_rc" == "BUILD_FAIL" ]]; then
      status="ARM64_OK_X86_N/A"
    fi
  else
    if [[ "$arm64_rc" != "$x86_rc" || "$arm64_out" != "$x86_out" ]]; then
      status="MISMATCH"
    fi
  fi

  printf "%-30s %-16s x86=%-10s arm64=%-10s\n" "$name" "$status" "$x86_rc" "$arm64_rc"
  if [[ "$status" != "PASS" && "$status" != "ARM64_OK_X86_N/A" ]]; then
    {
      echo "=== $name [$status] ==="
      echo "src: $src"
      echo "x86: rc=$x86_rc out=$(printf '%q' "$x86_out") err=$(printf '%q' "$x86_err")"
      echo "arm64: rc=$arm64_rc out=$(printf '%q' "$arm64_out") err=$(printf '%q' "$arm64_err")"
      if [[ -n "$crash" ]]; then
        echo "lldb: $crash"
      fi
      echo
    } >> "${DIFF_WORKDIR}/failures.txt"
  fi
}

main() {
  local gen_only=0
  if [[ $# -gt 0 && "$1" == "--generate-only" ]]; then
    gen_only=1
    shift
  fi

  local tests=()
  if [[ $# -eq 0 ]]; then
    generate_suite "${DIFF_WORKDIR}/tests"
    for f in "${DIFF_WORKDIR}/tests/"*.rt; do
      tests+=("$f")
    done
  else
    for f in "$@"; do
      tests+=("$f")
    done
  fi

  if [[ "$gen_only" -eq 1 ]]; then
    echo "ok: generated ${#tests[@]} tests in ${DIFF_WORKDIR}/tests"
    exit 0
  fi

  : "${RATTLE_REMOTE_HOST:?set RATTLE_REMOTE_HOST}"
  : "${RATTLE_REMOTE_ARM64_COMPILE:?set RATTLE_REMOTE_ARM64_COMPILE}"
  : "${RATTLE_REMOTE_BB:?set RATTLE_REMOTE_BB}"

  rm -f "${DIFF_WORKDIR}/failures.txt"
  touch "${DIFF_WORKDIR}/failures.txt"

  for t in "${tests[@]}"; do
    run_one_test "$t"
  done

  echo "---"
  if [[ -s "${DIFF_WORKDIR}/failures.txt" ]]; then
    echo "FAILURES written to ${DIFF_WORKDIR}/failures.txt"
    exit 1
  else
    echo "ALL PASSED"
  fi
}

main "$@"
