"""A finger on a touch screen that never stops: swipe.py SECONDS

It pulls the panel at the top of Denial's mobile shell down and up again, with a sample
every 10 ms like the JingPad's touch screen, so every frame has something new to draw.
"""

import math
import sys
import time

from evdev import AbsInfo, UInput
from evdev import ecodes as e

WIDTH, HEIGHT = 1512, 2072


def axis(maximum):
    return AbsInfo(value=0, min=0, max=maximum, fuzz=0, flat=0, resolution=8)


screen = UInput(
    {
        e.EV_KEY: [e.BTN_TOUCH],
        e.EV_ABS: [
            (e.ABS_X, axis(WIDTH - 1)),
            (e.ABS_Y, axis(HEIGHT - 1)),
            (e.ABS_MT_SLOT, axis(9)),
            (e.ABS_MT_TRACKING_ID, axis(65535)),
            (e.ABS_MT_POSITION_X, axis(WIDTH - 1)),
            (e.ABS_MT_POSITION_Y, axis(HEIGHT - 1)),
        ],
    },
    name="test touch screen",
    input_props=[e.INPUT_PROP_DIRECT],
)
time.sleep(3)  # until the compositor has it


def move(x, y):
    for code, value in ((e.ABS_MT_POSITION_X, x), (e.ABS_MT_POSITION_Y, y), (e.ABS_X, x), (e.ABS_Y, y)):
        screen.write(e.EV_ABS, code, int(value))


start = time.monotonic()
screen.write(e.EV_ABS, e.ABS_MT_SLOT, 0)
screen.write(e.EV_ABS, e.ABS_MT_TRACKING_ID, 1)
screen.write(e.EV_KEY, e.BTN_TOUCH, 1)
move(400, 4)
screen.syn()
while (now := time.monotonic() - start) < float(sys.argv[1]):
    time.sleep(0.01)
    move(400 + 40 * math.sin(now * 5), 10 + 700 * (1 - math.cos(now * 2)))
    screen.syn()
screen.write(e.EV_ABS, e.ABS_MT_TRACKING_ID, -1)
screen.write(e.EV_KEY, e.BTN_TOUCH, 0)
screen.syn()
time.sleep(1)
