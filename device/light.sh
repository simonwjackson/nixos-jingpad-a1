# jingpad-light: let the panel shine for a while (../modules/panel.nix, docs/recovery.md).
#
#   jingpad-light LEVEL [MINUTES]   1 to 40, for 10 minutes. Again: from now on
#   jingpad-light off               at once
#
# The panel is an OLED that keeps a still picture, so the light always has an end: a
# service holds it, and whatever ends that service puts the limit back that the system has
# (hardware.jingpad-a1.panel.maxLevel).
limit=/sys/module/panel_jingpad_lattice/parameters/max_level
level=/sys/class/backlight/jingpad-oled/brightness

shine() { # LEVEL
  echo 0 > "$level"
  echo "$1" > "$limit"
  echo "$1" > "$level"
  echo "limit $(cat "$limit"), brightness $(cat "$level")"
}

case "${1:-}" in
  # The two that the service calls.
  hold) shine "$2"; exec sleep "$(($3 * 60))" ;;
  rest) shine "$REST"; exit ;;
esac
if [ "$(id -u)" != 0 ]; then echo "only root can do this" >&2; exit 1; fi
if [ ! -w "$limit" ] || [ ! -w "$level" ]; then echo "this kernel has no panel of a JingPad" >&2; exit 1; fi
if [ "${1:-}" = off ]; then
  systemctl stop jingpad-light.service 2> /dev/null || true
  shine "$REST"
  exit
fi
minutes=${2:-10}
if [[ ! ${1:-} =~ ^[0-9]+$ || ! $minutes =~ ^[0-9]+$ ]] || (($1 < 1 || $1 > 40 || minutes < 1 || minutes > 1440)); then
  echo "use: jingpad-light LEVEL [MINUTES], with a level from 1 to 40, or: jingpad-light off" >&2
  exit 2
fi
self=$(readlink -f "$0")
systemctl stop jingpad-light.service 2> /dev/null || true
systemd-run --quiet --collect --unit=jingpad-light --description="The panel shines" \
  -p ExecStopPost="$self rest" "$self" hold "$1" "$minutes"
sleep 1
echo "limit $(cat "$limit"), brightness $(cat "$level"), for $minutes minutes. Before that: jingpad-light off"
