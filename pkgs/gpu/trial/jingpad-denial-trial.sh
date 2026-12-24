# shellcheck shell=bash
# jingpad-denial-trial: Denial in place of the session on tty1, for a while.
#
#   jingpad-denial-trial start [--for SECONDS] [--first-frame SECONDS] [--swipe] [--glass]
#   jingpad-denial-trial stop
#
# As root, for example over SSH. The present session on tty1 ends, and it
# comes back (getty@tty1) when Denial exits, shows no frame in time (60 s),
# does not answer for 40 s, or when the time is over (300 s). The trial is a
# systemd unit, so it does not need the connection that started it. Nothing
# changes the next start of the tablet: all of it is in /run.
#
# --swipe moves the shell with a finger that is not there, and the end of the trial says
# how many frames a second Denial showed. --glass leaves the shell's glass on, which costs
# this GPU two frames of three (docs/graphics.md, "Frame rate").
#
# Logs: /var/log/jingpad-denial-trial/DATE, the last one also as "last".
#
#   TRIAL_USER        who gets the session (default: the owner of tty1)
#   TRIAL_WRAPPER     the program that gives Denial its environment
#   TRIAL_RESET       a program with "bomb SECONDS normal" and "defuse": a
#                     timer that resets the tablet when even the kernel hangs
#
# default.nix puts store paths in place of the marks between two @.

denial=@denial@
wrapper=${TRIAL_WRAPPER:-@wrapper@}
unit=jingpad-denial
state=/run/jingpad-denial-trial

say() { echo "trial: $*"; }

# As the user, in the runtime directory of the session.
as_user() {
  setpriv --reuid="$user" --regid="$(id -g "$user")" --init-groups \
    env HOME="$home" XDG_RUNTIME_DIR="/run/user/$(id -u "$user")" "$@"
}

snapshot() { # NAME: what the kernel says about the display and the GPU
  local at
  for at in /sys/kernel/debug/dri/*/{state,framebuffer} /sys/kernel/debug/pvr/status \
    /sys/kernel/debug/ion/heaps/*fb* /sys/class/devfreq/*.gpu/{governor,trans_stat} \
    /sys/devices/system/cpu/cpufreq/policy*/{scaling_governor,stats/time_in_state}; do
    if [ -r "$at" ]; then
      echo "== $at"
      timeout 5 cat "$at" || true
    fi
  done > "$logs/$1.txt" 2>&1
}

end_tty1() { # the session there, whoever started it
  local session
  # Two calls. Since version 262 one call is one transaction: when one unit is not loaded,
  # it stops none of them. getty then starts the session again at once.
  systemctl stop getty@tty1.service
  if systemctl is-active --quiet "$unit"; then systemctl stop "$unit"; fi
  for session in $(loginctl list-sessions --no-legend | awk '{print $1}'); do
    if [ "$(loginctl show-session -p TTY --value "$session" 2> /dev/null)" = tty1 ]; then
      loginctl terminate-session "$session" || true
    fi
  done
  # The display's memory is free when its programs have ended.
  for _ in $(seq 50); do
    if ! pgrep -t tty1 > /dev/null && ! pgrep -x deniald > /dev/null; then return; fi
    sleep 0.2
  done
  # Also a program that is stopped or does not listen.
  pkill -KILL -t tty1 || true
  pkill -KILL -x deniald || true
  sleep 1
}

# Denial asks for PulseAudio, and WirePlumber then opens every sound device. On the vendor's
# kernel one of them (FE_DAI_ID_FM_CAPTURE_AP) ends in a panic.
hide_sound() {
  [ -d /dev/snd ] || return 0
  mountpoint -q /dev/snd || mount -t tmpfs -o mode=755 trial-no-sound /dev/snd
  say "sound devices hidden: $(find /dev/snd -mindepth 1 | wc -l) left"
}
show_sound() {
  if grep -q '^trial-no-sound /dev/snd ' /proc/mounts; then umount -l /dev/snd; fi
}

prepare() {
  hide_sound
  mkdir -p "$state/config/denial" /run/systemd/user
  install -m644 "$settings" "$state/config/denial/settings.json"
  touch "$state/config/denial/welcome"
  chown -R "$user:" "$state/config"
  # denial-session wants its own target in the user's systemd.
  for at in "$denial"/lib/systemd/user/*; do
    [ -e "/run/systemd/user/${at##*/}" ] || ln -s "$at" /run/systemd/user/
  done
  # Denial may ask for sleep. Nobody has tried that here, and it ends USB. (Not "systemctl
  # mask --runtime": on NixOS the units in /etc win.) The lock ends with this unit.
  systemd-inhibit --what=sleep:idle:handle-power-key:handle-suspend-key --mode=block \
    --who=jingpad-denial-trial --why="the trial needs the tablet awake" sleep infinity &
}

start_denial() {
  chvt 1
  systemd-run --unit="$unit" --collect --uid="$user" \
    -p PAMName=login -p TTYPath=/dev/tty1 -p StandardInput=tty-force \
    -p StandardOutput=journal -p StandardError=journal -p SyslogIdentifier="$unit" \
    -p UtmpIdentifier=tty1 -p UtmpMode=user -p TimeoutStopSec=15 \
    --setenv=PATH="@path@:$denial/bin:$PATH" \
    --setenv=XDG_CONFIG_HOME="$state/config" \
    --setenv=XDG_SESSION_TYPE=wayland --setenv=XDG_CURRENT_DESKTOP=Denial \
    --setenv=DENIAL_OUTPUT_CONFIG=@outputs@ \
    --setenv=DENIAL_SHELL_PROFILE=mobile --setenv=DENIAL_POLKIT_AGENT=0 \
    --setenv=DENIAL_RENDER_AUDIT=1 --setenv=GBM_DUMB_LOG=1 \
    ${DENIAL_RUST_LOG:+--setenv=DENIAL_RUST_LOG="$DENIAL_RUST_LOG"} \
    @session@ "$wrapper" "$denial/bin/denial-session" --no-xwayland
}

# By name: the login makes a session of its own, and Denial is in that and not in the unit.
journal() { journalctl --no-pager -o short-monotonic -t "$unit" --since "@$began"; }
# Reads all of it: with pipefail, "grep -q" would break the pipe and look like a miss.
in_journal() { journal | grep -E "$1" > /dev/null; }

# Seconds in which the shell moved, and the frames that the display showed in them.
speed() {
  journal | awk '
    /source="output_scheduler"/ {
      split("", value)
      for (i = 1; i <= NF; i++) { split($i, pair, "="); value[pair[1]] = pair[2] }
      if (value["interval_ms"] < 1200 && value["presentations"] >= 10)
        print value["presentations"] * 1000 / value["interval_ms"], value["completion_interval_p50_us"] / 1000, value["deadline_to_fence_p50_us"] / 1000, value["deadline_to_fence_p95_us"] / 1000, value["deadline_to_ready_p50_us"] / 1000, value["ready_to_fence_avg_us"] / 1000
    }' | sort -n | awk '
    { line[NR] = $0 }
    END {
      if (!NR) { print "the shell did not move"; exit }
      split(line[int((NR + 1) / 2)], middle, " ")
      printf "%.1f frames per second while the shell moved (median of %d s; %.1f ms from frame to frame, a frame takes %.1f ms, 1 in 20 more than %.1f; processor %.1f, then GPU %.1f)\n", middle[1], NR, middle[2], middle[3], middle[4], middle[5], middle[6]
    }'
}

# How long the GPU ran at each clock between two snapshots. Idle time counts for the
# clock that was set.
gpu_clock() { # FROM TO
  awk '
    /^== / { gpu = /trans_stat/; next }
    gpu && /^[* ]*[0-9]+:/ {
      gsub(/[*:]/, " ")
      if (NR == FNR) from[$1] = $NF; else { spent[$1] = $NF - from[$1]; all += spent[$1] }
    }
    END {
      if (all <= 0) exit
      printf "GPU clock:"
      for (hz = 0; hz <= 1000000000; hz += 100000) if (spent[hz] > 0) printf " %d MHz %d %%", hz / 1000000, spent[hz] * 100 / all
      print ""
    }' "$logs/$1.txt" "$logs/$2.txt"
}

picture() { # NAME: from Denial itself, so it also shows that Denial answers
  local display file
  display=$(journal | sed -n 's/.*wayland_display="\([^"]*\)".*/\1/p' | tail -1)
  file=/run/user/$(id -u "$user")/trial.png
  as_user WAYLAND_DISPLAY="$display" timeout 20 grim "$file" &&
    mv "$file" "$logs/$1.png" && say "picture: $logs/$1.png"
}

watch() { # ends with the reason in $result
  local frames='' silent=0 now started end=''
  started=$(date +%s)
  while :; do
    sleep 2
    now=$(($(date +%s) - started))
    if ! systemctl is-active --quiet "$unit"; then
      result="FAIL Denial ended after $now s"
      return
    fi
    if [ -z "$frames" ]; then
      # A flip that the kernel finished. Not the counts of "output_scheduler": Denial writes
      # those with a later frame, and a still screen has none until its clock moves.
      if in_journal 'source="drm_feedback"'; then
        frames=1
        end=$((now + for_seconds))
        say "first frame on the display within $now s"
        sleep 5
        snapshot first
        picture first || say "no picture"
        # A panic takes everything that is not on the disk.
        journal > "$logs/denial-first.log"
        sync
        say "the logs until here are on the disk"
        if [ -n "$swipe" ]; then jingpad-swipe $((for_seconds > 20 ? for_seconds - 15 : 5)) & fi
      elif [ "$now" -ge "$first_frame" ]; then
        result="FAIL no frame in $now s"
        return
      fi
    elif as_user timeout 5 "$denial/bin/denialctl" --json status > "$logs/status.json" 2>&1; then
      silent=0
    else
      silent=$((silent + 1))
      say "no answer from Denial ($silent)"
      if [ "$silent" -ge 4 ]; then
        result="FAIL Denial hangs after $now s"
        return
      fi
    fi
    if [ -n "$end" ] && [ "$now" -ge "$end" ]; then
      snapshot end
      picture end || say "no picture"
      result="PASS Denial ran for $now s"
      return
    fi
    [ -z "$frames" ] || sleep 3
  done
}

# In the unit jingpad-denial-trial.
run() {
  began=$(date +%s)
  exec > >(tee -a "$logs/trial.log") 2>&1
  result="FAIL the trial did not get to Denial"
  trap 'echo "$result" > "$logs/result"' EXIT
  trap 'exit 1' TERM
  say "$(uname -r), $denial, user $user, logs $logs"
  if [ -n "${TRIAL_RESET:-}" ]; then
    "$TRIAL_RESET" bomb $((for_seconds + first_frame + 180)) normal
  fi
  snapshot before
  prepare
  end_tty1
  snapshot free
  say "each step of the graphics path, without a compositor"
  # As root: Linux 4.14 lets only an authenticated client export a buffer. A compositor is
  # that as the display's master, through logind. Without it only root is.
  # shellcheck disable=SC2016
  if ! GBM_DUMB_LOG=1 timeout 60 "$wrapper" sh -c \
    'exec gpu-path-check "$DENIAL_DRM_DEVICE" "$DENIAL_RENDER_DEVICE"' 2>&1 | tee "$logs/path-check.log"; then
    result="FAIL gpu-path-check: $(grep -m1 FAIL "$logs/path-check.log" ||
      echo "a crash, or no end in 60 s, after: $(grep ^ok "$logs/path-check.log" | tail -1)")"
    say "$result"
    return 1
  fi
  result="FAIL the trial was stopped"
  start_denial
  watch
  say "$result"
  say "$(speed)"
  if grep -qs trans_stat "$logs/end.txt"; then say "$(gpu_clock first end)"; fi
}

# ExecStopPost of that unit: after any end of it.
back() {
  began=$(cat "$state/began")
  exec >> "$logs/trial.log" 2>&1
  end_tty1
  journal > "$logs/denial.log" || true
  journalctl --no-pager -k -o short-monotonic --since "@$began" > "$logs/kernel.log" || true
  find /run/systemd/user -maxdepth 1 -lname "$denial/*" -delete
  show_sound
  sync
  systemctl start getty@tty1.service
  for _ in $(seq 20); do
    if pgrep -t tty1 -u "$user" > /dev/null; then break; fi
    sleep 1
  done
  say "on tty1 again: $(pgrep -a -t tty1 -u "$user" | cut -c1-80 | tr '\n' ';')"
  snapshot after
  if [ -n "${TRIAL_RESET:-}" ]; then
    if pgrep -t tty1 -u "$user" > /dev/null && ! pgrep -x deniald > /dev/null; then
      "$TRIAL_RESET" defuse
    else
      say "the session is not back: the reset timer goes on. Stop it with: $TRIAL_RESET defuse"
    fi
  fi
  [ -s "$logs/result" ] || echo "FAIL the trial was stopped" > "$logs/result"
  sync
  touch "$logs/done"
}

start() {
  first_frame=60 for_seconds=300 swipe='' settings=@settings@
  while [ $# -gt 0 ]; do
    case $1 in
      --swipe) swipe=1; shift; continue ;;
      --glass) settings=@settingsGlass@; shift; continue ;;
      --for) for_seconds=$2 ;;
      --first-frame) first_frame=$2 ;;
      *) echo "jingpad-denial-trial: unknown option $1" >&2; exit 2 ;;
    esac
    shift 2
  done
  if systemctl is-active --quiet jingpad-denial-trial; then
    echo "a trial runs already" >&2
    exit 1
  fi
  user=${TRIAL_USER:-$(stat -c %U /dev/tty1)}
  if [ "$user" = root ] || ! id "$user" > /dev/null; then
    echo "nobody is logged in on tty1: set TRIAL_USER" >&2
    exit 1
  fi
  # Before anything ends: are the devices there? The first open of the GPU starts its
  # firmware, and on the vendor's kernel nobody may read the GPU's status before that.
  # shellcheck disable=SC2016
  "$wrapper" sh -c ': < "$DENIAL_DRM_DEVICE" && : <> "$DENIAL_RENDER_DEVICE"'
  logs=/var/log/jingpad-denial-trial/$(date +%Y%m%d-%H%M%S)
  mkdir -p "$logs" "$state"
  ln -sfnT "$logs" /var/log/jingpad-denial-trial/last
  date +%s > "$state/began"
  systemctl reset-failed jingpad-denial-trial "$unit" 2> /dev/null || true
  systemd-run --unit=jingpad-denial-trial --collect --quiet \
    -p ExecStopPost="$self back" -p TimeoutStopSec=90 \
    -p RuntimeMaxSec=$((for_seconds + first_frame + 120)) \
    --setenv=PATH="$PATH" --setenv=user="$user" --setenv=logs="$logs" \
    --setenv=for_seconds="$for_seconds" --setenv=first_frame="$first_frame" \
    --setenv=swipe="$swipe" --setenv=settings="$settings" \
    --setenv=TRIAL_WRAPPER="$wrapper" --setenv=TRIAL_RESET="${TRIAL_RESET:-}" \
    --setenv=DENIAL_RUST_LOG="${DENIAL_RUST_LOG:-}" \
    "$self" run
  touch "$logs/trial.log"
  tail -n +1 -f "$logs/trial.log" &
  tail=$!
  until [ -e "$logs/done" ]; do sleep 1; done
  sleep 1
  kill "$tail"
  cat "$logs/result"
  grep -q ^PASS "$logs/result"
}

self=$(readlink -f "$0")
if [ -n "${user:-}" ]; then home=$(getent passwd "$user" | cut -d: -f6); fi
case ${1:-} in
  start) shift; start "$@" ;;
  stop) systemctl stop jingpad-denial-trial ;;
  run | back) "$1" ;;
  *) sed -n '2,/^$/s/^# \{0,1\}//p' "$self" | sed '/^default.nix/,$d'; exit 2 ;;
esac
