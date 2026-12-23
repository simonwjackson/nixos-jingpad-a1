# The tests of the Wi-Fi driver that need no hardware. $1 = a copy of its directory
set -euo pipefail
cd "$1"
for test in tests/*.c; do
  cc -Wall -Wextra -Werror -O2 "$test" -o program
  timeout 60 ./program
  echo "ok   $test"
done

# No work of this driver on a queue of the system. Another driver waited for such a queue
# when it was removed, and hung for ever. The one exception is the short poll of the
# station, which the driver itself cancels.
files=(src/*.c src/*.h src/*.inc)
if grep -nE '\bschedule_work(_on)?\(|\bqueue_work(_on)?\(\s*system_|flush_scheduled_work\(\)\s*;|flush_workqueue\(\s*system_' "${files[@]}"; then
  exit 1
fi
if grep -nE '\bschedule_delayed_work(_on)?\(|\b(queue|mod)_delayed_work(_on)?\(\s*system_' "${files[@]}" |
  grep -vE '&s->poll\b'; then
  exit 1
fi
[ "$(cat "${files[@]}" | grep -cE '\b(devm_)?alloc_(ordered_)?workqueue\(')" = 3 ]
grep -q 'cancel_delayed_work_sync(&s->poll)' src/fullmac-stop.inc
grep -q 'destroy_workqueue(a.wq)' src/device.c
echo "ok   work queues"
