#!/usr/bin/env bash
set -euo pipefail

BUN_VERSION="1.4.2"
BUN_INSTALL="${BUN_INSTALL:-$HOME/.bun}"
export BUN_INSTALL
export PATH="$BUN_INSTALL/bin:$PATH"

install_bun() {
  local current_version=""

  if command -v bun >/dev/null 2>&1; then
    current_version="$(bun --version)"
  fi

  if [[ "$current_version" == "$BUN_VERSION" ]]; then
    echo "bun $BUN_VERSION already installed"
    return
  fi

  echo "Installing bun $BUN_VERSION"
  curl -fsSL https://bun.sh/install | bash -s -- "bun-v${BUN_VERSION}"
}

install_workspace_dependencies() {
  local install_stamp_dir=".devcontainer/.cache"
  local install_stamp_file="$install_stamp_dir/bun-install.stamp"
  local hash_inputs=()
  local install_hash=""

  mkdir -p "$install_stamp_dir"

  hash_inputs+=("package.json")
  while IFS= read -r workspace_package; do
    hash_inputs+=("$workspace_package")
  done < <(find packages services -mindepth 2 -maxdepth 2 -name package.json -type f | sort)

  if [[ -f bun.lock ]]; then
    hash_inputs+=("bun.lock")
  fi

  if [[ -f bun.lockb ]]; then
    hash_inputs+=("bun.lockb")
  fi

  install_hash="$(sha256sum "${hash_inputs[@]}" | sha256sum | awk '{print $1}')"

  if [[ -d node_modules && -f "$install_stamp_file" ]] && [[ "$(cat "$install_stamp_file")" == "$install_hash" ]]; then
    echo "Skipping bun install (workspace dependency hash unchanged)"
    return
  fi

  if [[ -f bun.lock || -f bun.lockb ]]; then
    bun install --frozen-lockfile
  else
    bun install
  fi

  echo "$install_hash" > "$install_stamp_file"
}

install_chromium_dependencies() {
  local chromium_deps_script="deps/chromium/build/install-build-deps.sh"

  if "$chromium_deps_script" --quick-check --unsupported; then
    echo "Chromium build dependencies already installed"
    return
  fi

  "$chromium_deps_script" --no-prompt --unsupported
}

# Keep submodule metadata aligned with .gitmodules before initializing.
git submodule sync -- deps/chromium

# Initialize and update only the Chromium submodule (including nested submodules).
git submodule update --init --recursive deps/chromium

install_bun
install_workspace_dependencies
install_chromium_dependencies
