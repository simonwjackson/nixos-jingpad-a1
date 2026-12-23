#!/usr/bin/env python3
"""Test of jingpad-rotate.py, without the tablet.

1. The orientation code against the vectors of iio-sensor-proxy 3.9
   src/test-orientation.c.
2. Hub samples (Android frame) through the daily DT mount matrix.
3. The calibration matrices against an independent model of the glass.
4. The daemon against a fake sway IPC server and a fake IIO device:
   turns, touch mapping, no turn at rest, buffer off with the panel off,
   SIGUSR1 state, SIGTERM.
"""
import importlib.util
import json
import math
import os
import random
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location('jingpad_rotate', HERE / 'jingpad-rotate.py')
jr = importlib.util.module_from_spec(spec)
spec.loader.exec_module(jr)

G = 9.81
ONEG = 256
DT_MATRIX = '-1, 0, 0; 0, -1, 0; 0, 0, 1'  # pkgs/kernel/dts/ud710-jingpad-a1.dts
failures = []


def check(cond, what):
    print(('ok   ' if cond else 'FAIL ') + what)
    if not cond:
        failures.append(what)


def proxy_vectors():
    # src/test-orientation.c, units of 256 per g, scale = 9.81/256.
    for (x, y, z), want in [((0, -ONEG, 0), 'normal'), ((-ONEG, 0, 0), 'right-up'),
                            ((ONEG, 0, 0), 'left-up'), ((0, ONEG, 0), 'bottom-up')]:
        got = jr.orientation('undefined', x * G / ONEG, y * G / ONEG, z * G / ONEG)
        check(got == want, f'iio-sensor-proxy vector {(x, y, z)} -> {want} (got {got})')
    prev = 'undefined'
    for x in (0, 183, 176, 183):
        prev = jr.orientation(prev, x * G / ONEG, -G, 0)
        check(prev == 'normal', f'iio-sensor-proxy threshold vector ({x}, -ONEG, 0) stays normal')


def hub_frame():
    m = jr.parse_matrix(DT_MATRIX)
    # Android frame: the axis that points up reads +g.
    cases = [((0, G, 0), 'normal', 'normal'),        # upright, native portrait
             ((G, 0, 0), 'right-up', '90'),          # native right edge up: the landscape default
             ((0, -G, 0), 'bottom-up', '180'),
             ((-G, 0, 0), 'left-up', '270')]
    for v, want, transform in cases:
        got = jr.orientation('undefined', *jr.apply_matrix(m, v))
        check(got == want and jr.TRANSFORM[got] == transform,
              f'hub {v} -> {want} -> transform {transform} (got {got})')
    # Samples of the tablet at rest (milli-m/s^2): flat, face up, no turn.
    for raw in [(228, -319, 9864), (221, -310, 9833), (231, -314, 9809), (233, -319, 9849)]:
        v = jr.apply_matrix(m, [c / 1000 for c in raw])
        check(jr.orientation('undefined', *v) == 'undefined' and jr.tilt(*v) == 'face-up',
              f'rest sample {raw}: undefined, face-up')
    check(jr.tilt(*jr.apply_matrix(m, (0, 0, -G))) == 'face-down', 'face down')


def rotate_cw(p):
    """A glass point (x right, y down, 0..1) in the coordinates of a picture
    that the compositor turned 90 degrees clockwise: the picture's top-left
    corner is at the glass top-right."""
    x, y = p
    return (y, 1 - x)


def picture(p, transform):
    for _ in range(jr.DEGREES[transform] // 90):
        p = rotate_cw(p)
    return p


def calibration_geometry():
    rnd = random.Random(7)
    for touch_frame in jr.DEGREES:
        for transform in jr.DEGREES:
            a, b, c, d, e, f = jr.calibration(transform, touch_frame)
            ok = True
            for _ in range(50):
                p = (rnd.random(), rnd.random())
                u, v = picture(p, touch_frame)  # what the touch controller reports
                want = picture(p, transform)    # where the picture has that point
                got = (a * u + b * v + c, d * u + e * v + f)
                ok &= math.isclose(got[0], want[0], abs_tol=1e-9) and math.isclose(got[1], want[1], abs_tol=1e-9)
            check(ok, f'calibration for transform {transform}, touch frame {touch_frame}')
    check(jr.calibration('90', '90') == (1, 0, 0, 0, 1, 0), 'identity at the landscape default')


class FakeSway(threading.Thread):
    def __init__(self, path):
        super().__init__(daemon=True)
        self.path = path
        self.power = True
        self.transform = '90'
        self.commands = []
        self.subscribers = []
        self.lock = threading.Lock()
        self.srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.srv.bind(path)
        self.srv.listen(4)

    def run(self):
        while True:
            try:
                c, _ = self.srv.accept()
            except OSError:
                return
            threading.Thread(target=self.client, args=(c,), daemon=True).start()

    @staticmethod
    def send(c, typ, obj):
        data = json.dumps(obj).encode()
        c.sendall(b'i3-ipc' + struct.pack('<II', len(data), typ) + data)

    def event(self):
        with self.lock:
            for c in self.subscribers:
                try:
                    self.send(c, 0x80000001, {'change': 'unspecified'})
                except OSError:
                    pass

    def client(self, c):
        while True:
            try:
                head = c.recv(14, socket.MSG_WAITALL)
                if len(head) < 14:
                    return
                n, typ = struct.unpack('<II', head[6:])
                payload = c.recv(n, socket.MSG_WAITALL).decode() if n else ''
            except OSError:
                return
            if typ == 2:
                with self.lock:
                    self.subscribers.append(c)
                self.send(c, typ, {'success': True})
            elif typ == 3:
                self.send(c, typ, [{'name': 'DSI-1', 'power': self.power, 'transform': self.transform}])
            elif typ == 0:
                cmds = [x.strip() for x in payload.split(';')]
                changed = False
                with self.lock:
                    self.commands += cmds
                for cmd in cmds:
                    if cmd.startswith('output DSI-1 transform '):
                        self.transform = cmd.split()[-1]
                        changed = True
                self.send(c, typ, [{'success': True} for _ in cmds])
                if changed:
                    self.event()


def wait_for(pred, what, secs=5):
    end = time.time() + secs
    while time.time() < end:
        if pred():
            return True
        time.sleep(0.05)
    check(False, f'timeout: {what}')
    return False


def daemon():
    tmp = Path(tempfile.mkdtemp())
    sysdir = tmp / 'iio:device0'
    for d in ('buffer', 'scan_elements'):
        (sysdir / d).mkdir(parents=True)
    (sysdir / 'name').write_text('roc1-shub-accel\n')
    (sysdir / 'in_accel_scale').write_text('0.001000\n')
    (sysdir / 'in_accel_mount_matrix').write_text(DT_MATRIX + '\n')
    for f in ('sampling_frequency', 'buffer/enable', 'buffer/length'):
        (sysdir / f).write_text('0\n')
    dev = tmp / 'dev'
    os.mkfifo(dev)
    wfd = os.open(dev, os.O_RDWR)  # the writer end stays open: no EOF
    sway = FakeSway(str(tmp / 'sway.sock'))
    sway.start()
    state = tmp / 'rotate.state'
    p = subprocess.Popen([sys.executable, str(HERE / 'jingpad-rotate.py'), '--user', 'nobody', '--iio', str(sysdir), '--dev', str(dev),
                          '--sway', sway.path, '--state', str(state)])
    enable = sysdir / 'buffer/enable'

    def st():
        try:
            return dict(line.split('=', 1) for line in state.read_text().splitlines())
        except (OSError, ValueError):
            return {}

    def scan(x, y, z):
        os.write(wfd, struct.pack('<iii4xq', x, y, z, time.monotonic_ns()))

    try:
        wait_for(lambda: enable.read_text().strip() == '1' and st().get('streaming') == '1', 'streaming with the panel on')
        check((sysdir / 'sampling_frequency').read_text().strip() == '5', 'sampling_frequency 5')
        check(all((sysdir / 'scan_elements' / e).read_text().strip() == '1'
                  for e in ('in_accel_x_en', 'in_accel_y_en', 'in_accel_z_en', 'in_timestamp_en')), 'scan elements on')
        check('input type:touch calibration_matrix 1 0 0 0 1 0' in sway.commands and
              'input type:touch map_to_output DSI-1' in sway.commands and
              'input type:tablet_tool calibration_matrix 1 0 0 0 1 0' in sway.commands,
              'touch and pen mapped with the identity at transform 90')
        check(not any(c.startswith('output') for c in sway.commands), 'no transform command at start')
        for _ in range(4):
            scan(228, -319, 9864)  # the tablet at rest
        time.sleep(0.5)
        check(sway.transform == '90' and not any(c.startswith('output') for c in sway.commands), 'no turn at rest')
        p.send_signal(signal.SIGUSR1)  # the state is written on a change or on SIGUSR1
        wait_for(lambda: st().get('tilt') == 'face-up' and st().get('orientation') == 'undefined' and
                 st().get('scans') == '4', 'state at rest after SIGUSR1')
        scan(0, 9810, 0)  # one scan is not enough
        time.sleep(0.3)
        check(sway.transform == '90', 'one scan does not turn')
        for raw, transform, cal in [((0, 9810, 0), 'normal', '0 -1 1 1 0 0'),
                                    ((0, -9810, 0), '180', '0 1 0 -1 0 1'),
                                    ((-9810, 0, 0), '270', '-1 0 1 0 -1 1'),
                                    ((9810, 0, 0), '90', '1 0 0 0 1 0')]:
            sway.commands.clear()
            scan(*raw)
            scan(*raw)
            wait_for(lambda: sway.transform == transform, f'turn to {transform}')
            check(f'input type:touch calibration_matrix {cal}' in sway.commands and
                  f'input type:tablet_tool calibration_matrix {cal}' in sway.commands, f'calibration {cal} at {transform}')
            wait_for(lambda: st().get('transform') == transform, f'state transform {transform}')
        scans = int(st().get('scans', 0))
        check(scans == 4 + 1 + 8, f'{scans} scans counted, want 13')
        sway.power = False
        sway.event()
        wait_for(lambda: enable.read_text().strip() == '0' and st().get('streaming') == '0', 'buffer off with the panel off')
        sway.power = True
        sway.event()
        wait_for(lambda: enable.read_text().strip() == '1', 'buffer on with the panel on')
        mono = st().get('mono')
        time.sleep(0.05)
        p.send_signal(signal.SIGUSR1)
        wait_for(lambda: st().get('mono') != mono, 'SIGUSR1 writes the state')
        check(p.poll() is None, 'still running after SIGUSR1')
        p.send_signal(signal.SIGTERM)
        check(p.wait(5) == 0, 'SIGTERM: exit 0')
        check(enable.read_text().strip() == '0', 'SIGTERM: buffer off')
    finally:
        if p.poll() is None:
            p.kill()
        sway.srv.close()


if __name__ == '__main__':
    proxy_vectors()
    hub_frame()
    calibration_geometry()
    daemon()
    print(f'test_jingpad_rotate: {"PASS" if not failures else f"{len(failures)} failures"}')
    sys.exit(1 if failures else 0)
