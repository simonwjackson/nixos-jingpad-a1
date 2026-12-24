# The hardware, part by part

One tablet, with the ROM `1.0.0002.011`, gave all of these results, in November 2026.
"Passed" means that a program measured it. When a person used a part, it says so.

**How the runs went.** The vendor's 4.14 kernel started first, set the hardware
up, and started Linux 7.3.6 with kexec. That system ran for 12 minutes, or for
up to 70 minutes, with checks, and then restarted. So this kernel mostly found hardware
that was already awake. A start by the bootloader leaves more to do. It happened once, in
a restart. **Nobody has started this kernel on a tablet that was off.**

## After a start by the bootloader (once)

| Part | Result |
| --- | --- |
| Bootloader to Linux | The vendor's system restarted the tablet into the partition `recovery`. The overlay went in, the time bomb was armed at the first moment |
| USB | The network card was on the computer after 20 seconds |
| NixOS, read-only from the root file, and SSH | after 29 seconds |
| Display | **Stopped.** The driver turned the picture of the bootloader off, and then the supply of the panel did not switch off. It gave up, as it should. The cause was found by reading: the bootloader leaves an I2C controller in another state. The repair is in this kernel and passed after a handover |
| Everything else | Not in that image |

## After a handover from the vendor's kernel

| Part | Result | Not known |
| --- | --- | --- |
| Internal storage (UFS) | Root for all runs. Writable root over several starts, with the f2fs around it unchanged | Speed at full load |
| Display (RM69380 OLED, 1512x2072) | 49.57 pictures per second, no lost picture in the checks. Off and on again works | **Nobody has looked at it.** The backlight was at 0 in every run |
| GPU (PowerVR GM9446) | OpenGL ES 3.2 and Vulkan through the vendor's libraries. sway has drawn with it on this tablet, at full rate. 384 MHz | Denial through this repository's packages. On the vendor's 4.14 kernel it shows 48.9 pictures per second without its glass effect, with the GPU at 384 MHz, and 16.6 with it. On this kernel, with the same clock, it has not been tried ([graphics](graphics.md#on-mainline)) |
| Wi-Fi (SC2355) | 591 Mbit/s down, 552 up at 5 GHz. One hour without a break | An access point that changes its keys. Roaming |
| Bluetooth | Scan and Wi-Fi at the same time | Headphones, keyboards |
| Touchscreen and pen (Elan) | Found, with all seven inputs in sway | **No finger has touched it with this kernel** |
| Buttons, cover and dock switches | Registered | A press |
| Vibration | Registered | Whether it is felt |
| Battery gauge | Plausible values for the voltage, the current and the level | **Its `temp` is not a temperature** ([charging](#charging)) |
| Charger | Read only: cable, state, limit | Who decides about the charging. A full charge with this kernel |
| PMIC watchdog | systemd fed it for 30 minutes. A stopped system was reset | |
| Restart | Many times | |
| Power off | **Not tried** | Whether the tablet stays off |
| USB network and serial port | In every run | |
| Motion, light, proximity | Values arrive, and the picture turns with the tablet | Only after a handover: the trusted OS starts the sensor processor when Android asks for it |

## In the test kernels

| Part | Result |
| --- | --- |
| Sound ([variant](kernel.md#the-three-variants) `audio`) | Silence was played and two microphones recorded, at the right rate. No sound was heard. The amplifiers stayed off |
| USB host mode, microSD (`ports`) | The port changed to host and back. A 64 GB card was found and 4 MiB were read. One run |
| Sleep (`sleep`) | The five test levels passed. Real sleep was never entered |

## Nothing yet

| Part | Why |
| --- | --- |
| Control of the charging | Two charger chips and the policy of the vendor's kernel ([charging](#charging)) |
| CPU frequency scaling | No driver for the controller that changes the CPU voltage |
| Cameras | No driver for the camera interface, and no driver for the rear sensor |
| 5G modem, phone, GPS | The modem has its own processors and firmware. Nobody has looked |
| Fingerprint reader | The trusted OS owns it |
| Picture over USB-C | No path in the hardware was found |
| 60 Hz | The panel runs at 49.57 Hz, as with Android. Faster timings did not reach the glass |

## Charging

Linux sets nothing in the charger (an SC2703). It keeps what somebody set before. These
facts come from the code of the vendor's kernel and of the bootloader, except where it says
"measured".

| Who | What it leaves in the charger |
| --- | --- |
| The vendor's kernel, at each restart, power off and kexec | The voltage that the battery is charged to: 3.8 V, the lowest there is. The rest stays |
| The bootloader, at **each** start with a cable, not only in its charging picture | Charging on. 1 A into the battery and at most 3 A from the cable at a charger that it knows, else 450 mA and 500 mA. The chip's own timer that would end the charging: off. **It never sets the voltage** |
| The chip | It ends the charging by itself when the voltage is there and the current is small, and after 10 hours. It has limits for too much voltage and for its own temperature |

So after a clean end of the vendor's kernel, **the battery does not charge above about 3.8 V,
some 35 to 40 %**, also with a cable. It goes down, about 8 % in an hour (measured after a
kexec: 630 mA out of the battery with the cable in). What comes then depends on the start:

| Start | Below about 3.8 V |
| --- | --- |
| By the bootloader | The charger should hold the battery there (inferred: the charger hangs on the battery, so a reset of the tablet does not reach the voltage in it) |
| By a handover | **Nothing holds it. The battery can go down to empty with the cable in** (inferred). The charger says `Charging` at first, and `Not charging` from about 45 seconds after the start on (measured). Very likely its own watchdog stops it: the vendor's kernel switches that on and feeds it, and this kernel does not. The bootloader switches it off |

After a start that followed a crash or a hard reset of the vendor's kernel, its last voltage is
still there (4.35 V in its table), and then the battery should charge to it. Nobody watches its
temperature then: the vendor's kernel did that, and this one cannot even read it (below).

Look for yourself, some minutes after the start:

```sh
grep . /sys/class/power_supply/{sc2703_charger/{online,status,input_current_limit},sc27xx-fgu/{status,voltage_now,current_now,temp}}
```

| Value | Means |
| --- | --- |
| `input_current_limit` 3000000 or 500000 | the bootloader has set the charger up in this start: a charger, or another port. Any other value is from before |
| `current_now` above 0 | the battery charges |
| `current_now` below 0, `online` 1, `voltage_now` above 3800000 | the first case above: the cable is in, and the battery still goes down |
| `status` | `Charging` only says that the chip is on. It says so also when no current goes into the battery. `Not charging` after a handover: the chip is off |
| `temp` | **not a temperature.** See below |

**The number in `temp` is the voltage of the sensor in millivolts, and it falls when the battery
gets warm.** The driver in Linux hands it on as if it were tenths of a degree. The vendor's
kernel converts it with a table of this board (`voltage-temp-table`), and our driver does not do
that yet. Two pairs from the tablet, with the vendor's kernel a minute later: 348 at 22.6 °C, and
336 at 23.5 °C.

| `temp` | Looks like | Is, with the vendor's table |
| --- | --- | --- |
| 348 | 34.8 °C | 21.9 °C |
| 310 | 31.0 °C | 25.6 °C |
| 169 | 16.9 °C | 45 °C. From here on the vendor's kernel charges less |
| 108 | 10.8 °C | 60 °C. From here on it does not charge |

So **nobody can use this number as a limit for the temperature** until the driver converts it: a
limit like "stop above 450" never stops anything. What reads it from the kernel is wrong too:
`upower`, `sensors`, and the battery's temperature in Denial.

## Tell us

A result from a second tablet is worth a lot, also a bad one. Say which image, which
step of [install](install.md), what you saw, and add `jingpad logs`. Look into the logs
first: they can have the serial number and the addresses of your tablet.
