#!/usr/bin/env bash
# Private control for one fixture-only /commands/next delivery barrier.
set -euo pipefail
umask 077

state="$HOME/ci-fixture/native-login/command-gate"
action="${1:-}"
request_id="${2:-}"
case "$action" in
  arm|wait|release) [[ "$request_id" =~ ^[a-zA-Z0-9._-]{1,128}$ ]] || exit 2 ;;
  session-get) [[ "$request_id" =~ ^(0|[1-9][0-9]*)$ ]] || exit 2 ;;
  clear|scrub|session-count|auth-observations|viewer-observations) ;;
  *) exit 2 ;;
esac
[[ -d "$state" && ! -L "$state" ]] || exit 2
mode="$(stat -c '%a' "$state")"
[[ "$mode" == 700 ]] || exit 2
armed="$state/armed"
delivered="$state/delivered"
released="$state/released"

write_marker() {
  local path="$1" value="$2" temporary
  temporary="$(mktemp "$state/.marker.XXXXXX")"
  chmod 600 "$temporary"
  printf '%s\n' "$value" > "$temporary"
  mv -f "$temporary" "$path"
}

case "$action" in
  arm)
    if [[ -f "$armed" && "$(cat "$armed")" != "$request_id" ]]; then exit 3; fi
    rm -f "$delivered" "$released"
    write_marker "$armed" "$request_id"
    ;;
  wait)
    for _ in $(seq 1 1200); do
      [[ -f "$armed" && "$(cat "$armed")" == "$request_id" ]] || exit 4
      if [[ -f "$delivered" && "$(cat "$delivered")" == "$request_id" ]]; then exit 0; fi
      sleep 0.05
    done
    exit 5
    ;;
  release)
    [[ -f "$delivered" && "$(cat "$delivered")" == "$request_id" ]] || exit 6
    write_marker "$released" "$request_id"
    ;;
  clear)
    if [[ -f "$delivered" && -f "$armed" && "$(cat "$delivered")" == "$(cat "$armed")" ]]; then
      write_marker "$released" "$(cat "$armed")"
    fi
    rm -f "$armed" "$delivered" "$released"
    ;;
  scrub)
    if [[ -f "$delivered" && -f "$armed" && "$(cat "$delivered")" == "$(cat "$armed")" ]]; then
      write_marker "$released" "$(cat "$armed")"
    fi
    rm -f "$armed" "$delivered" "$released" "$state/sessions.json" \
      "$state/authorization-observations.json" "$state/viewer-session-observations.json"
    ;;
  session-count)
    if [[ -f "$state/sessions.json" ]]; then
      [[ "$(stat -c '%a' "$state/sessions.json")" == 600 ]] || exit 7
      bun -e 'const values = JSON.parse(await Bun.file(process.argv[1]).text()); console.log(values.length)' \
        "$state/sessions.json"
    else
      printf '0\n'
    fi
    ;;
  session-get)
    [[ "$request_id" =~ ^(0|[1-9][0-9]*)$ ]] || exit 2
    [[ -f "$state/sessions.json" && "$(stat -c '%a' "$state/sessions.json")" == 600 ]] || exit 7
    bun -e 'const values = JSON.parse(await Bun.file(process.argv[1]).text()); const value = values[Number(process.argv[2])]; if (typeof value === "string") console.log(value)' \
      "$state/sessions.json" "$request_id"
    ;;
  auth-observations)
    if [[ -f "$state/authorization-observations.json" ]]; then
      [[ "$(stat -c '%a' "$state/authorization-observations.json")" == 600 ]] || exit 7
      cat "$state/authorization-observations.json"
    else
      printf '[]\n'
    fi
    ;;
  viewer-observations)
    if [[ -f "$state/viewer-session-observations.json" ]]; then
      [[ "$(stat -c '%a' "$state/viewer-session-observations.json")" == 600 ]] || exit 7
      cat "$state/viewer-session-observations.json"
    else
      printf '[]\n'
    fi
    ;;
  *) exit 2 ;;
esac
