#!/usr/bin/env bash
# Test bounded() from test-macos-package.sh: the real function text, extracted.
#
#   bash infra/ci/test-bounded.sh [quick-runs]     (default 300)
#
# Proves: a finished command is never reported as timed out (many quick runs),
# its status passes through, a real timeout returns 124 and kills the whole
# process group (children too), a TERM-ignoring command is killed, and no
# stray sleep or watcher is left behind. Uses nothing newer than bash 3.2.
set -u
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
runs="${1:-300}"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
sed -n '/^bounded() {/,/^}/p' "$here/test-macos-package.sh" > "$work/bounded.sh"
grep -q '^}' "$work/bounded.sh" || { echo "FAIL: bounded() not found" >&2; exit 1; }
# shellcheck disable=SC1090
. "$work/bounded.sh"
# bounded() reads variables the packaging script defines at top level, which this
# test does not load. Under `set -u` an unset one silently stops the watcher
# (case 4 then never gets its KILL and hangs), so define each one here, and fail
# loudly if bounded() ever starts using one this test does not know about.
GRACE=3 active_group="" active_watcher=""
used="$(grep -o '\$[A-Za-z_][A-Za-z_0-9]*\|\${[A-Za-z_][A-Za-z_0-9]*' "$work/bounded.sh" | tr -d '${' | sort -u)"
for v in $used; do
  case "$v" in
    secs|pid|watcher|status|claim|work|GRACE|active_group|active_watcher|RANDOM) ;;
    [0-9@*?#]*) ;;
    *) echo "FAIL: bounded() uses \$$v, which this test does not define" >&2; exit 1 ;;
  esac
done
fails=0
check() { # <name> <ok 0|1> [detail]
  if [[ "$2" == 0 ]]; then echo "ok   $1"; else echo "FAIL $1 ${3:-}"; fails=$((fails + 1)); fi
}

# 1. Many quick runs: never a false timeout, the status always passes through.
false_timeouts=0 wrong=0
i=0
while [[ $i -lt $runs ]]; do
  bounded 60 true 2>/dev/null; rc=$?
  [[ $rc == 124 ]] && false_timeouts=$((false_timeouts + 1))
  [[ $rc != 0 ]] && wrong=$((wrong + 1))
  bounded 60 sh -c 'exit 7' 2>/dev/null; rc=$?
  [[ $rc == 124 ]] && false_timeouts=$((false_timeouts + 1))
  [[ $rc != 7 ]] && wrong=$((wrong + 1))
  i=$((i + 1))
done
check "$runs x2 quick runs: 0 false timeouts" "$false_timeouts" "($false_timeouts false timeouts)"
check "$runs x2 quick runs: statuses pass through" "$wrong" "($wrong wrong)"

# 2. A command finishing right at the deadline (1 s) is never left running.
bounded 1 sleep 0.2; rc=$?
check "command finishing before a 1 s deadline returns 0" "$([[ $rc == 0 ]] && echo 0 || echo 1)" "(rc $rc)"

# 3. Real timeout: 124, and the whole group (a child) is gone.
start=$SECONDS
bounded 1 sh -c 'sleep 300 & echo $! > "$0"; wait' "$work/child.pid" 2>/dev/null; rc=$?
took=$((SECONDS - start))
check "real timeout returns 124" "$([[ $rc == 124 ]] && echo 0 || echo 1)" "(rc $rc)"
check "real timeout is prompt (<= 6 s)" "$([[ $took -le 6 ]] && echo 0 || echo 1)" "(took ${took}s)"
sleep 0.3
if kill -0 "$(cat "$work/child.pid")" 2>/dev/null; then check "child process killed with the group" 1; else check "child process killed with the group" 0; fi

# 4. A command that ignores TERM is killed after the grace period.
start=$SECONDS
bounded 1 sh -c 'trap "" TERM; while :; do sleep 1; done' 2>/dev/null; rc=$?
took=$((SECONDS - start))
check "TERM-ignoring command: 124" "$([[ $rc == 124 ]] && echo 0 || echo 1)" "(rc $rc)"
check "TERM-ignoring command killed by KILL (GRACE $GRACE s, <= 8 s)" "$([[ $took -ge $GRACE && $took -le 8 ]] && echo 0 || echo 1)" "(took ${took}s)"

# 5. A shell function, and a command with a child that outlives nothing.
fn() { sleep 300 & echo $! >> "$work/fn.pids"; wait; }
bounded 1 fn 2>/dev/null; rc=$?
check "shell function timeout: 124" "$([[ $rc == 124 ]] && echo 0 || echo 1)" "(rc $rc)"
fn2() { sh -c 'exit 3'; }
bounded 5 fn2; rc=$?
check "shell function status passes through" "$([[ $rc == 3 ]] && echo 0 || echo 1)" "(rc $rc)"

# 6. Nothing left behind: no marker directories, no stray sleep of ours.
left="$(ls "$work" | grep -c '^claim' || true)"
check "no claim directories left" "$([[ $left == 0 ]] && echo 0 || echo 1)" "($left)"
sleep 0.5
stray=0
for p in $(cat "$work/child.pid" "$work/fn.pids" 2>/dev/null); do kill -0 "$p" 2>/dev/null && stray=$((stray + 1)); done
check "no stray sleep started by this test is left" "$([[ $stray == 0 ]] && echo 0 || echo 1)" "($stray)"

[[ $fails == 0 ]] && echo "all bounded() checks passed" || { echo "$fails bounded() check(s) failed"; exit 1; }
