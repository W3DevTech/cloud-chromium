#!/usr/bin/env bash
# Expose the running desktop over VNC on the Tailscale interface ONLY.
#
#   bash live-vnc.sh RUN_DIR
#
# Preconditions: Tailscale is up on this runner, DISPLAY is the recorded
# desktop, SESSION_MINUTES is set (clamped to 1..120). Behaviour:
#   * x11vnc listens on the tailnet IPv4 address only (never 0.0.0.0 or ::);
#     the listening socket is checked and the script aborts if it is wider.
#   * A random 8-character password is read by x11vnc from a 0600 file
#     (-passwdfile), masked in the log with ::add-mask::, and written to the
#     job summary. It is never placed on a command line.
#   * A firewall rule drops port 5900 on every interface except tailscale0.
#   * A hard deadline ends the session; cleanup removes the rule and secrets.
set -euo pipefail

run_dir="${1:?usage: live-vnc.sh RUN_DIR}"
: "${DISPLAY:?DISPLAY must be set}"
minutes="${SESSION_MINUTES:-30}"
if ! [[ "$minutes" =~ ^[0-9]+$ ]]; then minutes=30; fi
if (( minutes < 1 )); then minutes=1; fi
if (( minutes > 120 )); then minutes=120; fi
port=5900

ts_ips="$(tailscale ip -4)"
ts_ip="${ts_ips%%$'\n'*}"
if ! [[ "$ts_ip" =~ ^100\.([0-9]{1,3})\.([0-9]{1,3})\.([0-9]{1,3})$ ]]; then
  echo "Tailscale has no 100.x IPv4 address on this runner; refusing to start VNC" >&2
  exit 1
fi
dns_name="$(tailscale status --json 2>/dev/null | jq -r '.Self.DNSName // empty' | sed 's/\.$//')"

raw_password="$(openssl rand -base64 24 | tr -dc 'A-Za-z0-9')"
password="${raw_password:0:8}"
[[ ${#password} -eq 8 ]]
echo "::add-mask::$password"
pass_file="$run_dir/vnc.pass"
(umask 077; printf '%s\n' "$password" >"$pass_file")

rule_added=false
vnc_pid=""
cleanup() {
  if [[ -n "$vnc_pid" ]]; then kill "$vnc_pid" 2>/dev/null || true; fi
  if [[ "$rule_added" == true ]]; then
    sudo iptables -D INPUT -p tcp --dport "$port" ! -i tailscale0 -j DROP 2>/dev/null || true
  fi
  shred -u "$pass_file" 2>/dev/null || rm -f "$pass_file"
}
trap cleanup EXIT

if sudo -n iptables -I INPUT -p tcp --dport "$port" ! -i tailscale0 -j DROP 2>/dev/null; then
  rule_added=true
else
  echo "::warning::could not install the defence-in-depth firewall rule; relying on the tailnet-only bind"
fi

x11vnc -display "$DISPLAY" -rfbport "$port" -listen "$ts_ip" -no6 \
  -passwdfile "$pass_file" -forever -shared -noxdamage -nowf \
  -o "$run_dir/x11vnc.log" -bg -quiet >/dev/null
vnc_pid="$(pgrep -n -x x11vnc || true)"
[[ -n "$vnc_pid" ]]

bound=""
for _ in $(seq 1 50); do
  bound="$(ss -H -ltn "sport = :$port" | awk '{print $4}' | sort -u | tr '\n' ' ')"
  [[ -n "$bound" ]] && break
  sleep 0.2
done
if [[ "$bound" != "$ts_ip:$port " ]]; then
  echo "VNC is bound to '$bound' instead of $ts_ip:$port only; shutting it down" >&2
  exit 1
fi

deadline="$(date -u -d "+$minutes minutes" +%H:%M:%S)"
{
  echo "## Live VNC session"
  echo
  echo "Connect from a device on your tailnet within **$minutes minutes** (ends about $deadline UTC)."
  echo
  echo "- Address: \`$ts_ip:$port\`${dns_name:+ (or \`$dns_name:$port\`)}"
  echo "- Password: \`$password\`"
  echo
  echo "The listener is bound to the Tailscale address only. Treat this password as a second factor behind your tailnet ACL: this job summary is visible to anyone who can read the repository's Actions runs."
} >>"${GITHUB_STEP_SUMMARY:-/dev/null}"
echo "VNC listening on $ts_ip:$port until $deadline UTC (password is in the job summary)"

end=$(( $(date +%s) + minutes * 60 ))
while (( $(date +%s) < end )); do
  if ! kill -0 "$vnc_pid" 2>/dev/null; then
    echo "x11vnc stopped before the deadline" >&2
    exit 1
  fi
  sleep 5
done
echo "Session time limit of $minutes minutes reached"
