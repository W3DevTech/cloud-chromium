#!/usr/bin/env bash
# Record the X display to RUN_DIR/session.mp4 with ffmpeg x11grab.
#
#   bash record.sh start RUN_DIR      # needs DISPLAY
#   bash record.sh stop  RUN_DIR      # finalizes the file and writes video.json
#
# start writes RUN_DIR/video-start.json (UTC time taken immediately before
# ffmpeg is launched) so events.jsonl times can be lined up with video time.
# The offset is accurate to about a second: ffmpeg needs a moment to open the
# display, and the first frame is not timestamped by ffmpeg itself.
# stop sends SIGINT so ffmpeg writes the container trailer; it escalates only
# if ffmpeg does not exit in time, and always reports what ffprobe finds.
set -euo pipefail

action="${1:?usage: record.sh start|stop RUN_DIR}"
run_dir="${2:?usage: record.sh start|stop RUN_DIR}"
pid_file="$run_dir/ffmpeg.pid"
video="$run_dir/session.mp4"

case "$action" in
  start)
    : "${DISPLAY:?DISPLAY must be set}"
    size="$(DISPLAY="$DISPLAY" xdpyinfo | awk '/dimensions:/ && !seen { print $2; seen = 1 }')"
    [[ "$size" =~ ^[0-9]+x[0-9]+$ ]]
    mkdir -p "$run_dir"
    start_epoch_ms="$(date +%s%3N)"
    start_iso="$(date -u +%Y-%m-%dT%H:%M:%S.%3NZ)"
    # Fragmented MP4 keeps the file playable even if ffmpeg is killed; the
    # clean stop below still produces a normal trailer-complete file.
    # Even dimensions are required by yuv420p; the geometry is already even.
    ffmpeg -nostdin -hide_banner -loglevel warning -y \
      -f x11grab -framerate "${VNC_FPS:-15}" -video_size "$size" -i "$DISPLAY" \
      -c:v libx264 -preset ultrafast -crf 28 -pix_fmt yuv420p \
      -movflags +frag_keyframe+empty_moov+default_base_moof \
      "$video" >"$run_dir/ffmpeg.log" 2>&1 &
    echo "$!" >"$pid_file"
    printf '{"epochMs":%s,"iso":"%s","display":"%s","size":"%s","fps":%s}\n' \
      "$start_epoch_ms" "$start_iso" "$DISPLAY" "$size" "${VNC_FPS:-15}" >"$run_dir/video-start.json"
    for _ in $(seq 1 100); do
      if [[ -s "$video" ]]; then break; fi
      if ! kill -0 "$(cat "$pid_file")" 2>/dev/null; then
        echo "ffmpeg exited during startup; see ffmpeg.log in the run directory" >&2
        exit 1
      fi
      sleep 0.1
    done
    echo "Recording started at $start_iso"
    ;;
  stop)
    if [[ -f "$pid_file" ]]; then
      pid="$(cat "$pid_file")"
      if [[ "$pid" =~ ^[1-9][0-9]*$ ]] && kill -0 "$pid" 2>/dev/null; then
        kill -INT "$pid" 2>/dev/null || true
        for _ in $(seq 1 150); do
          kill -0 "$pid" 2>/dev/null || break
          sleep 0.2
        done
        if kill -0 "$pid" 2>/dev/null; then
          echo "ffmpeg ignored SIGINT for 30 s; sending SIGTERM" >&2
          kill -TERM "$pid" 2>/dev/null || true
          sleep 3
          kill -KILL "$pid" 2>/dev/null || true
        fi
      fi
      rm -f "$pid_file"
    fi
    present=false
    duration=null
    size_bytes=0
    if [[ -s "$video" ]]; then
      size_bytes="$(stat -c %s "$video")"
      probe="$(ffprobe -v error -show_entries format=duration -of default=nw=1:nk=1 "$video" 2>/dev/null || true)"
      if [[ "$probe" =~ ^[0-9]+(\.[0-9]+)?$ ]]; then
        duration="$probe"
        present=true
      fi
    fi
    started=null
    if [[ -f "$run_dir/video-start.json" ]]; then
      started="\"$(sed -n 's/.*"iso":"\([^"]*\)".*/\1/p' "$run_dir/video-start.json")\""
    fi
    printf '{"present":%s,"durationSec":%s,"sizeBytes":%s,"startedAt":%s}\n' \
      "$present" "$duration" "$size_bytes" "$started" >"$run_dir/video.json"
    cat "$run_dir/video.json"
    ;;
  *)
    echo "usage: record.sh start|stop RUN_DIR" >&2
    exit 2
    ;;
esac
