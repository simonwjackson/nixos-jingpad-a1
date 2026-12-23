# Close both parts and take the driver out, so that the chip does not write into memory
# while the tablet restarts.
[ ! -e /sys/module/jingpad_wcn ] || rmmod jingpad_wcn || echo "<4>the driver stays: it is not sure that the chip is quiet" >&2
