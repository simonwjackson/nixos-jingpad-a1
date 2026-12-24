#!/bin/busybox sh
# jingpad-trial.service (../modules/watchdog.nix): restart the tablet MINUTES after its
# start. First through systemd. When that does not end in 90 seconds, through the kernel,
# which needs neither systemd nor the disk.
#
#   trial.sh MINUTES BUSYBOX SYSTEMCTL
#
# The shell reads a file as it goes. The braces make it read all of this before it begins,
# and the programs come from memory: the root can be gone by then.
{
  set -u
  minutes=$1 busybox=$2 systemctl=$3
  say() { echo "<4>jingpad-trial: $*" > /dev/kmsg; }
  copy=/run/jingpad-trial
  if "$busybox" mkdir -p $copy && "$busybox" cp "$busybox" $copy/busybox && cd $copy; then
    busybox=./busybox
  fi
  exec 3> /proc/sysrq-trigger
  read -r up _ < /proc/uptime
  up=${up%%.*} left=$((minutes * 60))
  # Counted from the start of the tablet, except when somebody starts this again later.
  if [ "$up" -lt 300 ] && [ "$left" -gt "$up" ]; then left=$((left - up)); fi
  say "restart in $left seconds. To stay: systemctl stop jingpad-trial"
  "$busybox" sleep "$left"
  say "the trial is over: restart"
  "$busybox" timeout 60 "$systemctl" reboot &
  "$busybox" sleep 90
  say "systemd did not restart the tablet: the kernel does it"
  # Write out what there is, make every filesystem read-only, restart.
  for key in s u b; do
    echo $key >&3
    "$busybox" sleep 3
  done
  exit
}
