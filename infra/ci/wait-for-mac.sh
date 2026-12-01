#!/usr/bin/env bash
# Hold the native worker until the Mac signals completion or its job ends.
set -euo pipefail
job=${1:?Mac job name required}
marker=${2:?completion marker required}
timeout=${3:?deadline in seconds required}
deadline=$((SECONDS + timeout))
next_poll=0
while ((SECONDS < deadline)); do
  [[ ! -f "$marker" ]] || exit 0
  if ((SECONDS >= next_poll)); then
    next_poll=$((SECONDS + 45))
    # A temporary API outage does not end a live acceptance test.
    if rows=$(gh api "repos/$GITHUB_REPOSITORY/actions/runs/$GITHUB_RUN_ID/attempts/$GITHUB_RUN_ATTEMPT/jobs?per_page=100"); then
      if jq -e --arg job "$job" 'any(.jobs[]; .name == $job and .status == "completed")' <<<"$rows" >/dev/null; then
        [[ ! -f "$marker" ]] || exit 0
        echo "The Mac job ended without sending its worker completion marker" >&2
        exit 1
      fi
    fi
  fi
  sleep 5
done
echo "Timed out waiting for the Mac job to finish with this worker" >&2
exit 1
