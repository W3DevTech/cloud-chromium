# Sourced. Whether releases carry `cloudchromium`, the program of paired computers.
# infra/machine/release-switch.txt says `off` until the security review (V) of
# .agents/tasks/2026-12-25/02-own-machines/DESIGN.md has passed; turning it `on`
# is a commit of its own. A missing file is `off`; any other word stops the release.
# Env: CLOUDCHROMIUM_MACHINE_SWITCH  another switch file (tests only)
machine_program_switch() { # <infra/ci folder>
  local file="${CLOUDCHROMIUM_MACHINE_SWITCH:-$1/../machine/release-switch.txt}" word=off
  if [[ -e "$file" ]]; then word="$(tr -d '[:space:]' < "$file")"; fi
  case "$word" in
    on | off) echo "$word" ;;
    *) echo "FAIL: $file must say on or off, not \"$word\"" >&2; return 1 ;;
  esac
}
