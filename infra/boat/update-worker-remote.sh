#!/usr/bin/env bash
# The part of update-worker.ts that runs inside the sandbox. It arrives on
# stdin: bash -s -- <mode> <args>. Modes:
#   inspect                          read only
#   prepare <stamp> <seconds>        install and try the staged release
#   swap <stamp> <seconds> <id>      replace the worker, check it, roll back;
#                                    runs detached and reports to a log file
#   result <stamp>                   read what swap reported so far
# It never writes under $STATE/profiles. Results are "cc:name=value" lines.

# Everything is inside main so that no child can read the rest of the script.
main() {
  umask 077
  STATE="${CLOUD_CHROME_STATE_DIR:-$HOME/state}"
  CURRENT="$HOME/cc"
  MODE="$1"
  say() { printf 'cc:%s=%s\n' "$1" "$2"; }
  die() { say error "$1"; exit 1; }

  # Only workers that use this state directory, never any other process.
  worker_pids() {
    local p
    for p in $(pgrep -f 'infra/boat/worker-entry[.]ts'); do
      if tr '\0' '\n' 2>/dev/null < "/proc/$p/environ" | grep -qxF "CLOUD_CHROME_STATE_PATH=$STATE/state.json"; then
        echo "$p"
      fi
    done
  }
  # The environment the running worker was started with. It holds no secrets:
  # start-worker.sh passes those as files.
  WORKER_ENV=()
  read_worker_env() {
    local p kv
    p="$(worker_pids | head -n 1)"
    [ -n "$p" ] || return 1
    while IFS= read -r -d '' kv; do
      case "$kv" in
        CLOUD_CHROME_AUTH_TOKEN*=*|CLOUD_CHROME_SANDBOX_SECRET*=*) ;;
        CLOUD_CHROME_*=*) WORKER_ENV+=("$kv") ;;
      esac
    done < "/proc/$p/environ"
  }
  worker_value() {
    local kv
    for kv in "${WORKER_ENV[@]}"; do
      if [ "${kv%%=*}" = "$1" ]; then printf '%s' "${kv#*=}"; return; fi
    done
  }
  answers() { curl -fsS -m 2 -o /dev/null "http://127.0.0.1:$1/healthz" 2>/dev/null; }
  # What a backup of the state leaves out: Chromium rebuilds these.
  CACHES=(--exclude=Cache --exclude="Code Cache" --exclude=GPUCache --exclude=DawnCache --exclude=DawnGraphiteCache
    --exclude=DawnWebGPUCache --exclude=GrShaderCache --exclude=ShaderCache --exclude=GraphiteDawnCache)
  free_kb() { df -Pk "$HOME" | awk 'NR==2 {print $4}'; }
  owner_proof() {
    curl -fsS -m 2 -D - -o /dev/null "http://127.0.0.1:$1/healthz" 2>/dev/null |
      tr -d '\r' | sed -n 's/^x-cloud-chrome-principal: *//Ip'
  }

  case "$MODE" in
    inspect)
      read_worker_env
      PORT="$(worker_value CLOUD_CHROME_CONTROL_PORT)"; PORT="${PORT:-8787}"
      if [ -d "$CURRENT" ]; then say installed yes; else say installed no; fi
      say revision "$(cat "$CURRENT/REVISION" 2>/dev/null || cat "$CURRENT/.git/HEAD" 2>/dev/null || echo unknown)"
      if [ -f "$CURRENT/services/control-plane/src/viewer-state.ts" ]; then say viewer_commands yes; else say viewer_commands no; fi
      if [ -n "$(worker_pids)" ]; then say running yes; else say running no; fi
      if answers "$PORT"; then say healthy yes; else say healthy no; fi
      if [ -d "$STATE/profiles" ]; then say profiles present; else say profiles absent; fi
      say free_kb "$(free_kb)"
      ;;

    prepare)
      local new="$HOME/cc-new-$2" seconds="$3" tmp chrome port owner=""
      give_up() { cd "$HOME"; rm -rf "$new" ${tmp:+"$tmp"}; die "$1"; }
      cd "$new" || die "staged release is missing"
      [ -f infra/boat/start-worker.sh ] && [ -f infra/boat/worker-entry.ts ] || give_up "the release has no worker"
      bun install --production --filter @cloud-chrome/control-plane >"$new/.install.log" 2>&1 ||
        { tail -n 20 "$new/.install.log" >&2; give_up "bun install failed"; }

      # Try the new worker beside the old one, with its own port and temporary
      # state, so the real profile is never opened by untried code.
      read_worker_env
      chrome="$(worker_value CLOUD_CHROME_CHROME_BINARY)"
      chrome="${chrome:-${CLOUD_CHROME_CHROME_BINARY:-$(command -v google-chrome || command -v chromium)}}"
      port="${CLOUD_CHROME_PROBE_PORT:-8799}"
      answers "$port" && give_up "the probe port $port is in use"
      tmp="$(mktemp -d)" || give_up "no temporary directory"
      trial() { # trial <state dir> [owner]
        local dir="$1" probe ok=no i
        head -c 32 /dev/urandom | od -An -tx1 | tr -d ' \n' > "$dir/token"
        (
          for i in $(compgen -e | grep '^CLOUD_CHROME_'); do unset "$i"; done
          export CLOUD_CHROME_AUTH_TOKEN_FILE="$dir/token" CLOUD_CHROME_CONTROL_PORT="$port"
          export CLOUD_CHROME_CHROME_BINARY="$chrome" CLOUD_CHROME_STATE_PATH="$dir/state.json"
          export CLOUD_CHROME_USER_DATA_ROOT="$dir/profiles"
          if [ -n "${2:-}" ]; then export CLOUD_CHROME_PRINCIPAL_ID="$2"; fi
          exec bun infra/boat/worker-entry.ts >"$dir/worker.log" 2>&1 </dev/null
        ) &
        probe=$!
        for ((i = 0; i < seconds; i++)); do
          kill -0 "$probe" 2>/dev/null || break
          if answers "$port"; then ok=yes; break; fi
          sleep 1
        done
        kill -TERM "$probe" 2>/dev/null
        for ((i = 0; i < 30; i++)); do kill -0 "$probe" 2>/dev/null || break; sleep 1; done
        kill -KILL "$probe" 2>/dev/null
        wait "$probe" 2>/dev/null
        pkill -KILL -f -- "--user-data-dir=$dir/profiles" 2>/dev/null
        [ "$ok" = yes ] || { tail -n 20 "$dir/worker.log" >&2; return 1; }
      }
      # First with nothing saved: this also starts Chromium.
      mkdir "$tmp/empty" "$tmp/saved"
      trial "$tmp/empty" || give_up "the new worker did not start in a trial run"
      # Then with a copy of the real Space records (no profiles), which the new
      # worker must be able to read.
      if [ -s "$STATE/state.json" ]; then
        cp "$STATE/state.json" "$tmp/saved/state.json" || give_up "could not copy the saved state"
        [ ! -f "$STATE/state.json.tabs.json" ] || cp "$STATE/state.json.tabs.json" "$tmp/saved/" ||
          give_up "could not copy the saved state"
        owner="$(bun -e 'const s = (await Bun.file(process.argv[1]).json()).spaces ?? [];
          console.log((s.find((x) => x.id === "manual-space") ?? s[0])?.ownerId ?? "")' "$tmp/saved/state.json" 2>/dev/null)"
        trial "$tmp/saved" "$owner" || give_up "the new worker could not read a copy of the saved state"
      fi
      cd "$HOME"
      rm -rf "$tmp"
      say prepared yes
      ;;

    result)
      local log="$HOME/cc-update-$2.log" pid
      if [ ! -f "$log" ]; then say started no; return 0; fi
      say started yes
      # Read whether it still runs before its output, so its last lines are not missed.
      pid="$(sed -n 's/^cc:pid=//p' "$log" | head -n 1)"
      if [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null; then say finished no; else say finished yes; fi
      grep '^cc:' "$log"
      grep -v '^cc:' "$log" | tail -n 20 >&2
      return 0
      ;;

    swap)
      local new="$HOME/cc-new-$2" seconds="$3" sandbox="$4" saved="$HOME/state-backup-$2"
      local previous="$HOME/cc-previous-$2" failed="$HOME/cc-failed-$2" running=no proof="" port name need
      trap '' HUP INT TERM PIPE # finish (or roll back) even if the caller goes away
      set -C # never run the same swap twice
      exec >"$HOME/cc-update-$2.log" || exit 1
      set +C
      exec 2>&1 </dev/null
      say pid "$$"
      rm -f -- "$HOME/cc-update-$2.sh"
      # Nothing has changed yet: drop the staged release and report why.
      refuse() { rm -rf "$new"; die "$1"; }
      [ -d "$new" ] && [ -d "$CURRENT" ] || refuse "staged or current worker is missing"
      case "$(cd "$STATE" 2>/dev/null && pwd -P)/" in
        "$(cd "$CURRENT" && pwd -P)"/*) refuse "the state directory is inside the worker folder" ;;
      esac
      if read_worker_env; then
        running=yes
        # Check everything a restart needs before changing anything.
        for name in CLOUD_CHROME_LAUNCHER_ORIGIN CLOUD_CHROME_SANDBOX_ID CLOUD_CHROME_PRINCIPAL_ID; do
          [ -n "$(worker_value $name)" ] || refuse "the running worker has no $name"
        done
        [ "$(worker_value CLOUD_CHROME_SANDBOX_ID)" = "$sandbox" ] || refuse "the running worker belongs to another sandbox id"
        [ -s "$STATE/sandbox-secret" ] || refuse "the sandbox secret file is missing"
        name="$(worker_value CLOUD_CHROME_NATIVE_BRIDGE_TOKEN_FILE)"
        [ -z "$name" ] || [ -s "$name" ] || refuse "the native bridge token file is missing"
      fi
      port="$(worker_value CLOUD_CHROME_CONTROL_PORT)"; port="${port:-8787}"
      if [ "$running" = yes ]; then
        proof="$(owner_proof "$port")"
      elif answers "$port"; then
        refuse "something this script does not recognise answers on port $port"
      fi
      if [ -d "$STATE" ]; then
        need="$(du -sk "${CACHES[@]}" "$STATE" | cut -f1)"
        [ "$(free_kb)" -gt "$((need + 512000))" ] || refuse "not enough free disk to back up the browser state"
      fi

      stop_worker() {
        # Only the workers there are now: the launcher may start the
        # replacement itself while the old one is closing.
        local pids p i left
        pids="$(worker_pids)"
        [ -n "$pids" ] && kill -TERM $pids 2>/dev/null # a clean stop saves cookies and tabs
        for ((i = 0; i < 60; i++)); do
          left=""
          for p in $pids; do worker_pids | grep -qx "$p" && left="$left $p"; done
          [ -n "$left" ] || break
          sleep 1
        done
        [ -n "$left" ] && kill -KILL $left 2>/dev/null
        [ -z "$(worker_pids)" ] || return 0
        # Chromium children of the old worker would still hold the profile locks.
        pkill -TERM -f -- "--user-data-dir=$STATE/profiles"
        for ((i = 0; i < 10; i++)); do pgrep -f -- "--user-data-dir=$STATE/profiles" >/dev/null || return 0; sleep 1; done
        pkill -KILL -f -- "--user-data-dir=$STATE/profiles"
        return 0
      }
      back_up_state() {
        [ -d "$STATE" ] || return 0
        mkdir "$saved" || return 1
        # The launcher rewrites the secrets at each start, so they are not copied.
        tar -C "$STATE" "${CACHES[@]}" --exclude=./sandbox-secret --exclude=./operator-token --exclude=./bridge \
          --exclude=./worker.log -cf - . | tar -C "$saved" -xpf -
        local codes=("${PIPESTATUS[@]}") # 1 from the first tar: a file changed while it was read
        [ "${codes[0]}" -le 1 ] && [ "${codes[1]}" -eq 0 ]
      }
      start_worker() {
        (
          local kv
          for kv in "${WORKER_ENV[@]}"; do export "$kv"; done
          CLOUD_CHROME_SANDBOX_SECRET="$(cat "$STATE/sandbox-secret")"
          export CLOUD_CHROME_SANDBOX_SECRET
          exec bash "$CURRENT/infra/boat/start-worker.sh" >>"$STATE/worker.log" 2>&1 </dev/null
        ) &
      }
      # A worker runs from ~/cc itself, not from a folder that was moved away.
      runs_current() {
        local p here
        here="$(cd "$CURRENT" && pwd -P)"
        for p in $(worker_pids); do [ "$(readlink "/proc/$p/cwd")" = "$here" ] && return 0; done
        return 1
      }
      healthy() {
        local good=0 end=$((SECONDS + seconds))
        while [ "$SECONDS" -lt "$end" ]; do
          if runs_current && answers "$port" && { [ -z "$proof" ] || [ "$(owner_proof "$port")" = "$proof" ]; }; then
            good=$((good + 1))
            [ "$good" -ge 5 ] && return 0 # stays up, not only comes up
          else
            good=0
          fi
          sleep 1
        done
        return 1
      }

      # ~/cc is missing only between these two renames.
      mv -T "$CURRENT" "$previous" || refuse "could not back up the current worker"
      mv -T "$new" "$CURRENT" || { mv -T "$previous" "$CURRENT"; refuse "could not install the new worker"; }
      say backup "$previous"
      [ "$running" = no ] || stop_worker
      if back_up_state; then
        say state_backup "$saved"
        if [ "$running" = no ]; then
          say result swapped
          return 0
        fi
        start_worker
        if healthy; then
          say result updated
          return 0
        fi
        stop_worker
        # The old worker may not read records the new one rewrote. The profiles
        # stay as they are: the browser did not change.
        for name in state.json state.json.tabs.json; do
          if [ -f "$saved/$name" ]; then
            cp -p "$saved/$name" "$STATE/$name.restore" && mv -f "$STATE/$name.restore" "$STATE/$name"
          fi
        done
      else
        rm -rf "$saved"
        say reason "the browser state could not be backed up"
        [ "$running" = no ] || stop_worker
      fi
      mv -T "$CURRENT" "$failed" && mv -T "$previous" "$CURRENT" || die "rollback could not restore $previous"
      say failed "$failed"
      if [ "$running" = no ]; then say result rolled_back_files; return 1; fi
      start_worker
      if healthy; then say result rolled_back; else say result rollback_unhealthy; fi
      return 1
      ;;

    *) die "unknown mode" ;;
  esac
}
main "$@"
exit
