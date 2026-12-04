#!/usr/bin/env bash
# Read placement from the Mac job that hosted the guest, after its logs are available.
set -euo pipefail

run_id=${1:?run ID required}
attempt=${2:?run attempt required}
job_name=${3:-acceptance}
[[ "$run_id" =~ ^[0-9]+$ && "$attempt" =~ ^[0-9]+$ ]]
api="repos/${GITHUB_REPOSITORY:?}/actions"
job=$(gh api "$api/runs/$run_id/attempts/$attempt/jobs?per_page=100" |
  jq -er --arg name "$job_name" '[.jobs[] | select(.name == $name and .status == "completed")] | select(length == 1) | .[0]')
job_id=$(jq -er .id <<<"$job")
# Recent gh versions reject ANSI in Actions logs, even in a pipe. Only the
# validated placement fields from the runner setup section reach stdout.
log_flags=()
if gh api --allow-escape-sequences --help >/dev/null 2>&1; then
  log_flags+=(--allow-escape-sequences)
fi
for delay in 0 2 4 8 16; do
  sleep "$delay"
  if placement=$(gh api "${log_flags[@]}" "$api/jobs/$job_id/logs" | awk '
    / ##\[group\]Runner Image Provisioner\r?$/ { header=1; next }
    / ##\[endgroup\]/ { header=0 }
    header && $2 == "Region:" { sub(/\r$/, "", $3); region=$3 }
    header && $2 == "Azure" && $3 == "Region:" { sub(/\r$/, "", $4); region=$4; cloud="Azure" }
    header && $2 == "Cloud:" { sub(/\r$/, "", $3); cloud=$3 }
    END {
      if (region !~ /^[A-Za-z0-9_.-]+$/ || cloud !~ /^[A-Za-z0-9_.-]+$/) exit 1
      print region, cloud
    }'); then
    read -r region cloud <<<"$placement"
    jq --arg region "$region" --arg cloud "$cloud" \
      '{provider:"GitHub Actions",region:$region,cloud:$cloud,job:.name,job_id:.id,run_id,head_sha,conclusion,labels,html_url}' <<<"$job"
    exit 0
  fi
done
echo "Hosted runner placement was unavailable in the completed job setup log" >&2
exit 1
