#!/usr/bin/env bash
# Print the fingerprint of the chromium/ source folder as committed at a ref, read through
# the GitHub contents API (no checkout, one request): the recorded chromium/FINGERPRINT.
#
#   read-source-fingerprint.sh <owner/repo> <ref>
#
# A commit from before the folder existed (the single-patch scheme) has no such file; that
# prints the word no-source-layout, which never equals a fingerprint, so a package or a
# checkpoint made at such a commit can never match a newer one. Any other failure (network,
# rate limit, a malformed answer) exits non-zero after bounded retries: a failed lookup must
# never read as a match. Env: GH_TOKEN (for gh); READ_FINGERPRINT_SLEEP (seconds, default 5).
set -euo pipefail
repo="${1:?usage: read-source-fingerprint.sh <owner/repo> <ref>}"
ref="${2:?usage: read-source-fingerprint.sh <owner/repo> <ref>}"
err="$(mktemp)"
trap 'rm -f "$err"' EXIT
for attempt in 1 2 3; do
  if content="$(gh api "repos/$repo/contents/chromium/FINGERPRINT?ref=$ref" --jq .content 2>"$err")"; then
    value="$(printf '%s' "$content" | base64 -d 2>/dev/null | tr -d '[:space:]')" || value=""
    if [[ "$value" =~ ^[0-9a-f]{64}$ ]]; then
      printf '%s\n' "$value"
      exit 0
    fi
    echo "chromium/FINGERPRINT at $ref is not a fingerprint" >&2
  elif grep -q 'HTTP 404' "$err"; then
    echo no-source-layout
    exit 0
  else
    echo "could not read chromium/FINGERPRINT at $ref: $(head -c 200 "$err")" >&2
  fi
  sleep $((attempt * ${READ_FINGERPRINT_SLEEP:-5}))
done
exit 1
