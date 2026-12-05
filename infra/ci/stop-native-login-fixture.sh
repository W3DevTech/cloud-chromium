#!/usr/bin/env bash
# Stop and remove the private per-run fixture, including Dex's named volume.
set -euo pipefail

if [[ $# -gt 1 || ( $# == 1 && "$1" != --remove-state ) ]]; then
  echo "Usage: $0 [--remove-state]" >&2
  exit 2
fi
root="$HOME/ci-fixture"
state="$root/native-login"
if [[ "$root" != "$HOME/ci-fixture" || "$state" != "$HOME/ci-fixture/native-login" || -L "$root" || -L "$state" ]]; then
  echo "Refusing to clean an unexpected fixture path" >&2
  exit 2
fi
if [[ ! -d "$state" ]]; then
  exit 0
fi
if [[ ! -f "$state/.fixture-owner" ]] || \
  [[ "$(cat "$state/.fixture-owner")" != cloud-chromium-native-login-fixture-v1 ]]; then
  echo "Refusing to remove a state directory without this fixture's ownership marker" >&2
  exit 2
fi

stop_owned_process() {
  local file=$1 expected=$2 pid command_line process_state
  [[ -f "$file" ]] || return 0
  pid="$(cat "$file")"
  if [[ ! "$pid" =~ ^[1-9][0-9]*$ ]]; then
    echo "Refusing to clean up an invalid private fixture PID" >&2
    return 1
  fi
  command_line="$(ps -p "$pid" -o args= 2>/dev/null || true)"
  [[ -n "$command_line" ]] || return 0
  if [[ "$command_line" != *"$expected"* ]]; then
    echo "Refusing to stop a process that does not match the recorded fixture service" >&2
    return 1
  fi
  kill "$pid" 2>/dev/null || true
  for _ in $(seq 1 30); do
    process_state="$(ps -p "$pid" -o stat= 2>/dev/null || true)"
    [[ -z "$process_state" || "$process_state" == Z* ]] && return 0
    sleep 0.1
  done
  kill -9 "$pid" 2>/dev/null || true
  for _ in $(seq 1 30); do
    process_state="$(ps -p "$pid" -o stat= 2>/dev/null || true)"
    [[ -z "$process_state" || "$process_state" == Z* ]] && return 0
    sleep 0.1
  done
  echo "Failed to stop a private fixture process" >&2
  return 1
}

stop_owned_process "$state/control-plane.pid" "services/control-plane/src/serve-entry.ts"
stop_owned_process "$state/native-command-gate.pid" "infra/ci/native-command-gate-entry.ts"
stop_owned_process "$state/fixture.pid" "$state/fixture.ts"

profile_browser_pids() {
  local cmdfile pid args
  for cmdfile in /proc/[0-9]*/cmdline; do
    [[ -r "$cmdfile" ]] || continue
    pid="${cmdfile#/proc/}"
    pid="${pid%/cmdline}"
    args="$(tr '\0' ' ' < "$cmdfile" 2>/dev/null || true)"
    if [[ "$args" == *"--user-data-dir=$state/profiles/"* ]]; then
      printf '%s\n' "$pid"
    fi
  done
}
mapfile -t browser_pids < <(profile_browser_pids)
if (( ${#browser_pids[@]} > 0 )); then
  kill "${browser_pids[@]}" 2>/dev/null || true
  for _ in $(seq 1 30); do
    mapfile -t browser_pids < <(profile_browser_pids)
    (( ${#browser_pids[@]} == 0 )) && break
    sleep 0.1
  done
  if (( ${#browser_pids[@]} > 0 )); then
    kill -9 "${browser_pids[@]}" 2>/dev/null || true
    sleep 0.2
    mapfile -t browser_pids < <(profile_browser_pids)
    if (( ${#browser_pids[@]} > 0 )); then
      echo "Failed to stop browsers using the private fixture profiles" >&2
      exit 1
    fi
  fi
fi

if [[ -f "$state/gateway-container-name" ]]; then
  gateway="$(cat "$state/gateway-container-name")"
  if [[ ! "$gateway" =~ ^cloud-chromium-native-login-[a-f0-9]{16}$ ]]; then
    echo "Refusing to remove an unexpected gateway container name" >&2
    exit 2
  fi
  docker rm -f "$gateway" >/dev/null 2>&1 || true
  if docker inspect "$gateway" >/dev/null 2>&1; then
    echo "Failed to remove the private fixture gateway container" >&2
    exit 1
  fi
fi
if [[ -f "$state/dex/container-id" ]]; then
  container="$(cat "$state/dex/container-id")"
  if [[ ! "$container" =~ ^[a-f0-9]{64}$ ]]; then
    echo "Refusing to remove an unexpected Dex container ID" >&2
    exit 2
  fi
  docker rm -f "$container" >/dev/null 2>&1 || true
  if docker inspect "$container" >/dev/null 2>&1; then
    echo "Failed to remove the private Dex container" >&2
    exit 1
  fi
fi
if [[ -f "$state/dex/volume-name" ]]; then
  volume="$(cat "$state/dex/volume-name")"
  if [[ ! "$volume" =~ ^cloud-chromium-dex-data-[a-f0-9]{12}$ ]]; then
    echo "Refusing to remove an unexpected Dex volume name" >&2
    exit 2
  fi
  docker volume rm "$volume" >/dev/null 2>&1 || true
  if docker volume inspect "$volume" >/dev/null 2>&1; then
    echo "Failed to remove the private Dex data volume" >&2
    exit 1
  fi
fi
rm -rf -- "$state"
