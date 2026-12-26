#!/bin/sh
# Installs CloudChromium on a Linux computer without a screen, as your own user,
# and sets it up for your paired browsers:
#
#   curl -fsSL https://cloudchromium.w3dev.app/install.sh | sh
#
# A certain release instead of the newest one:
#
#   curl -fsSL https://cloudchromium.w3dev.app/install.sh | sh -s -- --tag v2027-01-31
#
# A package is accepted only when the release's update manifest carries a valid
# signature of the CloudChromium release key and the package matches it. What
# this cannot check is this script itself: it is as trustworthy as the place it
# was read from.
#
# Everything is inside one pair of braces, which the last line closes: a script
# that arrived only in part is a syntax error and runs nothing.
{
set -eu

releases='https://github.com/W3DevTech/cloud-chromium/releases'
protocols='=https'
system_directory='/opt/cloudchromium'
# The same key as infra/ci/update-signing-public.pem, the browser's updater and `cloudchromium update`.
public_key='-----BEGIN PUBLIC KEY-----
MCowBQYDK2VwAyEAmU5Ej8ZUkWhXt++jSz8Ds+l/4TKe7G8nAFxcfjy6SAo=
-----END PUBLIC KEY-----'

say() { printf '%s\n' "$*"; }
fail() { printf '%s\n' "$*" >&2; exit 1; }

is_tag() {
  printf '%s\n' "$1" | grep -Eq '^v[0-9]{4}-(0[1-9]|1[0-2])-(0[1-9]|[12][0-9]|3[01])(\.[1-9][0-9]{0,2})?$'
}

check_computer() {
  [ "$(id -u)" != 0 ] || fail "Do not run this as root or with sudo. Run it as the user whose computer this is."
  if [ "$(uname -s)" != Linux ] || [ "$(uname -m)" != x86_64 ]; then
    fail "CloudChromium can be paired on Linux x64 computers only."
  fi
  case "${HOME:-}" in /*) ;; *) fail "HOME is not set." ;; esac
}

check_tools() {
  missing=
  for tool in curl tar gzip openssl sha256sum base64 getconf df; do
    command -v "$tool" >/dev/null 2>&1 || missing="$missing $tool"
  done
  [ -z "$missing" ] || fail "These programs are needed and missing:$missing. Install them with your package manager."
  # The C library of the browser and of its helper.
  library="$(getconf GNU_LIBC_VERSION 2>/dev/null || true)"
  case "$library" in
    "glibc "*) ;;
    *) fail "CloudChromium needs a Linux with glibc; this system has another C library." ;;
  esac
  version=${library#glibc }
  [ "$(printf '2.25\n%s\n' "$version" | sort -V | head -n 1)" = 2.25 ] ||
    fail "CloudChromium needs glibc 2.25 or newer; this system has $version."
  case "$(openssl version)" in
    "OpenSSL "[3-9].* | "OpenSSL "[1-9][0-9].*) ;;
    *) fail "Checking the release's signature needs OpenSSL 3 or newer; this system has: $(openssl version)." ;;
  esac
}

# $1 address, $2 file, $3 largest size in bytes
fetch() {
  status="$(curl -sSL --proto "$protocols" --proto-redir "$protocols" --connect-timeout 30 --max-time 120 \
    --max-filesize "$3" -w '%{http_code}' -o "$2" "$1")" || fail "Could not download $1"
  if [ "$status" = 404 ]; then
    [ -z "$tag" ] || fail "There is no Linux release $tag with a signed manifest. Nothing was installed."
    fail "The latest release has no signed Linux manifest, so it cannot be used here.
Releases made after the program for paired computers was added have one. Nothing was installed."
  fi
  [ "$status" = 200 ] || fail "Could not download $1 (status $status)."
  [ "$(wc -c <"$2")" -le "$3" ] || fail "The release's manifest is too large. Nothing was installed."
}

# The one value of a key in the manifest, which is one line of JSON without nesting.
# $1 key, $2 pattern of the value
field() {
  found="$(grep -o "\"$1\":$2" "$work/manifest")" || return 1
  [ "$(printf '%s\n' "$found" | wc -l)" -eq 1 ] || return 1
  printf '%s\n' "${found#\"$1\":}"
}

text_field() {
  value="$(field "$1" '"[^"\\]*"')" || return 1
  value=${value#\"}
  printf '%s\n' "${value%\"}"
}

# Sets release, size and sum from a manifest that is signed, made for this kind of computer and complete.
read_manifest() {
  unreadable="The release's manifest cannot be read. Nothing was installed."
  if [ -n "$tag" ]; then from="$releases/download/$tag"; else from="$releases/latest/download"; fi
  fetch "$from/update-linux-x86_64.json" "$work/manifest" 16384
  fetch "$from/update-linux-x86_64.json.sig" "$work/signature" 1024

  unsigned="The release's manifest is not signed by CloudChromium's release key. Nothing was installed."
  signature="$(tr -d ' \t\r\n' <"$work/signature")"
  printf '%s\n' "$signature" | grep -Eq '^[A-Za-z0-9+/]{86}==$' || fail "$unsigned"
  printf '%s' "$signature" | base64 -d >"$work/signature.raw" || fail "$unsigned"
  printf '%s\n' "$public_key" >"$work/key.pem"
  openssl pkeyutl -verify -rawin -pubin -inkey "$work/key.pem" -in "$work/manifest" \
    -sigfile "$work/signature.raw" >/dev/null 2>&1 || fail "$unsigned"

  schema="$(field schema '[0-9][0-9]*')" || fail "$unreadable"
  release="$(text_field tag)" || fail "$unreadable"
  platform="$(text_field platform)" || fail "$unreadable"
  url="$(text_field url)" || fail "$unreadable"
  size="$(field size '[0-9][0-9]*')" || fail "$unreadable"
  sum="$(text_field sha256)" || fail "$unreadable"
  [ "$schema" = 1 ] || fail "$unreadable"
  is_tag "$release" || fail "$unreadable"
  printf '%s\n' "$size" | grep -Eq '^[1-9][0-9]{0,9}$' || fail "$unreadable"
  [ "$size" -le 4294967296 ] || fail "$unreadable"
  printf '%s\n' "$sum" | grep -Eq '^[0-9a-f]{64}$' || fail "$unreadable"
  [ "$platform" = linux-x86_64 ] || fail "The release's manifest is for another platform. Nothing was installed."
  [ "$url" = "$releases/download/$release/cloud-chromium-$release-linux-x86_64.tar.gz" ] ||
    fail "The release's manifest points outside CloudChromium's releases. Nothing was installed."
  [ -z "$tag" ] || [ "$release" = "$tag" ] ||
    fail "The manifest of $tag names another release, $release. Nothing was installed."
  grep -q '"machineProgram":true' "$work/manifest" ||
    fail "Release $release does not include the program for paired computers, so it cannot be used here.
Releases made after the program was added include it. Nothing was installed."
  [ -n "$tag" ] || warn_if_old "$release"
}

# A manifest is signed with its release's date and no expiry: an old one that is
# offered as the newest shows only by its age.
warn_if_old() {
  day=${1#v}
  released="$(date -u -d "${day%%.*}" +%s 2>/dev/null)" || return 0
  age=$((($(date -u +%s) - released) / 86400))
  [ "$age" -le 90 ] ||
    say "Note: the newest release offered, $1, is $age days old. Check $releases for a newer one."
}

install_release() {
  mkdir -p "$root/releases"
  # What a killed install or a power cut left behind; one that still runs keeps its folder.
  for old in "$root"/.install.*; do
    [ -d "$old" ] || continue
    owner=${old##*/.install.}
    owner=${owner%%.*}
    case "$owner" in
      '' | *[!0-9]*) ;;
      *) [ ! -d "/proc/$owner" ] || continue ;;
    esac
    rm -rf "$old"
  done
  work="$(mktemp -d "$root/.install.$$.XXXXXX")"
  trap 'rm -rf "$work"' EXIT
  # dash runs the EXIT trap only when a signal is turned into an exit, a dropped SSH session included.
  trap 'exit 129' HUP
  trap 'exit 130' INT
  trap 'exit 143' TERM
  read_manifest

  free="$(df -Pk "$root" | awk 'NR == 2 { print $4 }')"
  needed=$((size / 1024 * 4))
  [ "$free" -ge "$needed" ] ||
    fail "Not enough free disk space in $root: about $((needed / 1024)) MB are needed. Nothing was installed."

  say "Downloading CloudChromium $release ($((size / 1048576)) MB)..."
  curl -fL --progress-bar --proto "$protocols" --proto-redir "$protocols" --connect-timeout 30 \
    --speed-limit 1024 --speed-time 60 --max-filesize "$size" -o "$work/package.tar.gz" "$url" ||
    fail "The download failed. Nothing was installed. Try again."
  damaged="The download does not match the release's manifest. Nothing was installed. Try again."
  [ "$(wc -c <"$work/package.tar.gz")" -eq "$size" ] || fail "$damaged"
  printf '%s  %s\n' "$sum" "$work/package.tar.gz" | sha256sum -c - >/dev/null 2>&1 || fail "$damaged"

  mkdir "$work/package"
  tar -xzf "$work/package.tar.gz" -C "$work/package" --no-same-owner ||
    fail "The package could not be unpacked. Nothing was installed."
  (cd "$work/package" && sha256sum --strict --quiet -c SHA256SUMS >/dev/null 2>&1) ||
    fail "The unpacked files do not match the package's list. Nothing was installed."
  grep -q "\"tag\":\"$release\"" "$work/package/cloudchromium-release.json" 2>/dev/null ||
    fail "The package is not the release the manifest names. Nothing was installed."
  if [ ! -x "$work/package/cloudchromium" ] || [ ! -x "$work/package/CloudChromium" ]; then
    fail "The package of $release has no cloudchromium program. Nothing was installed."
  fi

  rm -rf "$root/releases/$release"
  mv "$work/package" "$root/releases/$release"
  ln -sfn "releases/$release" "$root/current.new"
  mv -Tf "$root/current.new" "$root/current"
  rm -rf "$work"
  trap - EXIT HUP INT TERM
}

# Makes `cloudchromium` a command, unless a file or a link of the person's own is there.
link_command() {
  command_path="$HOME/.local/bin/cloudchromium"
  mkdir -p "$HOME/.local/bin"
  if [ -e "$command_path" ] || [ -L "$command_path" ]; then
    target=
    [ ! -L "$command_path" ] || target="$(readlink "$command_path")"
    case "$target" in
      "$root"/* | "$system_directory"/*) ;;
      *)
        say "Not making the command $command_path: a file or link of yours is there."
        return
        ;;
    esac
  fi
  ln -sfn "$1" "$command_path"
}

main() {
  tag=
  while [ $# -gt 0 ]; do
    case "$1" in
      --tag)
        [ $# -ge 2 ] || fail "--tag needs a release, such as --tag v2027-01-31."
        tag=$2
        shift 2
        is_tag "$tag" || fail "Not a release tag: $tag. A tag looks like v2027-01-31."
        ;;
      *) fail "Unknown argument: $1. The only one is --tag <release>." ;;
    esac
  done
  check_computer
  # Everything this makes is for this user only.
  umask 077
  data=${XDG_DATA_HOME:-}
  case "$data" in /*) ;; *) data="$HOME/.local/share" ;; esac
  root="$data/cloudchromium"

  # An installed copy is kept: running this again only sets it up again.
  program=
  for folder in "$system_directory/current" "$root/current"; do
    if [ -x "$folder/cloudchromium" ]; then
      program="$folder/cloudchromium"
      break
    fi
  done
  if [ -n "$program" ]; then
    installed="$("$program" version)" || fail "The installed program does not run: $program"
    say "CloudChromium $installed is already installed."
    if [ -n "$tag" ] && [ "$tag" != "$installed" ]; then
      say "This script does not replace it. To change to $tag, run: cloudchromium update --tag $tag"
    else
      say "Newer releases: cloudchromium update"
    fi
  else
    check_tools
    install_release
    program="$root/current/cloudchromium"
    say "Installed CloudChromium $release in $root."
  fi
  link_command "$program"
  say ""
  exec "$program" setup
}

main "$@"
}
