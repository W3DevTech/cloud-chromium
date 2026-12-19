#!/usr/bin/env bash
# Verify and install a previously built Linux fork package for the tour.
#
#   GH_TOKEN=... bash install-fork.sh ARTIFACT_DIR LINUX_BUILD_RUN_ID
#
# ARTIFACT_DIR holds the downloaded `linux-fork-worker` artifact
# (linux-worker.tar.gz and linux-worker-source.fingerprint). Run it after
# infra/ci/verify-build-inputs.sh, which fetches the producing commit this
# script compares against. The package is installed at /opt/cloud-chromium so
# the existing hosted-worker AppArmor profile (path-bound) applies to it, the
# same way mac-linux-acceptance.yml installs it.
#
# Exports for later steps (through GITHUB_ENV when set):
#   CLOUD_CHROME_TEST_CHROME_BINARY, VNC_FORK_SHA, VNC_SOURCE_FINGERPRINT
set -euo pipefail

artifact="${1:?usage: install-fork.sh ARTIFACT_DIR LINUX_BUILD_RUN_ID}"
run_id="${2:?usage: install-fork.sh ARTIFACT_DIR LINUX_BUILD_RUN_ID}"
[[ "$run_id" =~ ^[0-9]+$ ]]
repo_root="$(git rev-parse --show-toplevel)"

tarball="$artifact/linux-worker.tar.gz"
fingerprint_file="$artifact/linux-worker-source.fingerprint"
test -s "$tarball"
test -s "$fingerprint_file"

prior_sha="$(gh api "repos/$GITHUB_REPOSITORY/actions/runs/$run_id" --jq .head_sha)"
# Fails for a producer commit from before the chromium/ folder (the single-patch scheme).
expected_fingerprint="$(bash "$repo_root/scripts/chromium/source-fingerprint.sh" --rev "$prior_sha")"
expected_gitlink="$(git -C "$repo_root" rev-parse "$prior_sha:deps/chromium")"
[[ "$expected_fingerprint" =~ ^[0-9a-f]{64}$ ]]
test "$(cat "$fingerprint_file")" = "$expected_fingerprint"
provenance="$(tar -xOf "$tarball" ./build-provenance.json)"
jq -e --arg outer "$prior_sha" --arg fork "$expected_gitlink" \
  '.outer.head == $outer and .fork.head == $fork' <<<"$provenance" >/dev/null

sudo install -d /opt/cloud-chromium
sudo tar -xzf "$tarball" -C /opt/cloud-chromium
(cd /opt/cloud-chromium && sha256sum --quiet -c SHA256SUMS && ./chrome --version)
if command -v apparmor_parser >/dev/null && [[ -e /sys/module/apparmor ]]; then
  sudo apparmor_parser -r "$repo_root/infra/ci/hosted-worker.apparmor"
fi

fork_sha="$expected_gitlink"
source_fingerprint="$(cat "$fingerprint_file")"
echo "Installed Linux fork package from run $run_id (producer commit $prior_sha, fork $fork_sha)"
if [[ -n "${GITHUB_ENV:-}" ]]; then
  {
    echo "CLOUD_CHROME_TEST_CHROME_BINARY=/opt/cloud-chromium/chrome"
    echo "VNC_FORK_SHA=$fork_sha"
    echo "VNC_SOURCE_FINGERPRINT=$source_fingerprint"
  } >>"$GITHUB_ENV"
fi
