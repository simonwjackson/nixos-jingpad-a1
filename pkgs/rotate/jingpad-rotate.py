"""jingpad-rotate: turn the picture of sway with the tablet.

Reads the PM_SYS hub accelerometer (IIO roc1-shub-accel) while the panel
is on, computes the orientation as iio-sensor-proxy does, and sets the sway
output transform and the touch and pen mapping (map_to_output and the
libinput calibration matrix). With the panel off, or without sway, the
IIO buffer is off, so the kernel sends DISABLE and the hub stops the
sensor.

    jingpad-rotate --user NAME [--rate 5] [--state /run/jingpad/rotate.state]

SIGUSR1 writes the state file (also written on each change). SIGTERM turns
the buffer off and exits.
"""
import argparse
import glob
import json
import math
import os
import pwd
import select
import signal
import socket
import struct
import sys
import time

IIO = '/sys/bus/iio/devices'
NAME = 'roc1-shub-accel'
OUTPUT = 'DSI-1'
SCAN = struct.Struct('<iii4xq')  # x, y, z (s32), timestamp (s64)

# iio-sensor-proxy 3.9, src/orientation.c.
THRESHOLD_LANDSCAPE = 35
THRESHOLD_PORTRAIT = 35
THRESHOLD_FACE_DOWN = 70
THRESHOLD_TILT = 20
SAME_AXIS_LIMIT = 5

# Panel "normal" is sway "normal". sway transforms are clockwise
# (sway/ipc-json.c): "90" turns the picture so that its top is at the
# panel's native right edge, the edge that is up in "right-up".
TRANSFORM = {'normal': 'normal', 'right-up': '90', 'bottom-up': '180', 'left-up': '270'}
DEGREES = {'normal': 0, '90': 90, '180': 180, '270': 270}
# libinput calibration matrices that turn the picture's touch frame by k x 90
# degrees clockwise: (u, v) -> (v, 1 - u) for one step.
CALIBRATION = [
    (1, 0, 0, 0, 1, 0),
    (0, 1, 0, -1, 0, 1),
    (-1, 0, 1, 0, -1, 1),
    (0, -1, 1, 1, 0, 0),
]


def c_round(v):
    """C round(): halves away from zero."""
    return int(math.floor(abs(v) + 0.5)) * (1 if v >= 0 else -1)


def proxy_units(v):
    """SCALE() of orientation.c: m/s^2 to 256 per g, truncated."""
    return int(v * 256.0 / 9.81)


def orientation(prev, x, y, z):
    """orientation_calc of iio-sensor-proxy, x, y, z in m/s^2."""
    x, y, z = proxy_units(x), proxy_units(y), proxy_units(z)
    portrait = c_round(math.degrees(math.atan2(x, math.sqrt(y * y + z * z))))
    landscape = c_round(math.degrees(math.atan2(y, math.sqrt(x * x + z * z))))
    if abs(portrait) > THRESHOLD_PORTRAIT and abs(landscape) > THRESHOLD_LANDSCAPE:
        return prev
    ret = prev
    if abs(portrait) > THRESHOLD_PORTRAIT:
        ret = 'left-up' if portrait > 0 else 'right-up'
        if prev in ('left-up', 'right-up') and abs(portrait) < SAME_AXIS_LIMIT:
            ret = prev
    elif abs(landscape) > THRESHOLD_LANDSCAPE:
        ret = 'bottom-up' if landscape > 0 else 'normal'
        if prev in ('bottom-up', 'normal') and abs(landscape) < SAME_AXIS_LIMIT:
            ret = prev
    return ret


def tilt(x, y, z):
    """tilt_calc of iio-sensor-proxy (no previous state)."""
    x, y, z = proxy_units(x), proxy_units(y), proxy_units(z)
    t = c_round(math.degrees(math.atan2(z, math.sqrt(x * x + y * y))))
    if abs(t) <= THRESHOLD_TILT:
        return 'vertical'
    if abs(t) < THRESHOLD_FACE_DOWN:
        return 'tilted-up' if t > 0 else 'tilted-down'
    return 'face-up' if t > 0 else 'face-down'


def parse_matrix(text):
    """IIO mount matrix "a, b, c; d, e, f; g, h, i" to three rows."""
    rows = [[float(v) for v in row.split(',')] for row in text.strip().split(';')]
    if len(rows) != 3 or any(len(r) != 3 for r in rows):
        raise ValueError(f'bad mount matrix {text!r}')
    return rows


def apply_matrix(m, v):
    """apply_mount_matrix of iio-sensor-proxy: row i of M times the reading."""
    return tuple(sum(m[i][j] * v[j] for j in range(3)) for i in range(3))


def calibration(transform, touch_frame):
    k = (DEGREES[transform] - DEGREES[touch_frame]) // 90 % 4
    return CALIBRATION[k]


def input_commands(transform, touch_frame):
    m = ' '.join(str(v) for v in calibration(transform, touch_frame))
    cmds = []
    for kind in ('touch', 'tablet_tool'):
        cmds.append(f'input type:{kind} map_to_output {OUTPUT}')
        cmds.append(f'input type:{kind} calibration_matrix {m}')
    return cmds


class Sway:
    """The i3/sway IPC: magic, LE32 length, LE32 type, JSON payload."""
    RUN_COMMAND, SUBSCRIBE, GET_OUTPUTS = 0, 2, 3
    EVENT = 0x80000000

    def __init__(self, path):
        self.path = path
        self.cmd = self._connect()
        self.ev = self._connect()
        self._send(self.ev, self.SUBSCRIBE, json.dumps(['output', 'shutdown']))
        typ, reply = self._recv(self.ev)
        if not json.loads(reply).get('success'):
            raise OSError('sway refused the subscription')

    def _connect(self):
        s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        s.settimeout(5)
        s.connect(self.path)
        return s

    @staticmethod
    def _send(s, typ, payload):
        data = payload.encode()
        s.sendall(b'i3-ipc' + struct.pack('<II', len(data), typ) + data)

    @staticmethod
    def _read(s, n):
        buf = b''
        while len(buf) < n:
            chunk = s.recv(n - len(buf))
            if not chunk:
                raise OSError('sway closed the IPC socket')
            buf += chunk
        return buf

    def _recv(self, s):
        head = self._read(s, 14)
        if head[:6] != b'i3-ipc':
            raise OSError('not an i3-ipc reply')
        n, typ = struct.unpack('<II', head[6:])
        return typ, self._read(s, n).decode()

    def request(self, typ, payload=''):
        self._send(self.cmd, typ, payload)
        while True:
            t, reply = self._recv(self.cmd)
            if not t & self.EVENT:
                return json.loads(reply)

    def run(self, commands):
        replies = self.request(self.RUN_COMMAND, '; '.join(commands))
        return [r.get('error', '') for r in replies if not r.get('success')]

    def output(self):
        for o in self.request(self.GET_OUTPUTS):
            if o.get('name') == OUTPUT:
                return o
        return None

    def event(self):
        """One event; True if sway is going away."""
        typ, _ = self._recv(self.ev)
        return typ == self.EVENT | 6

    def close(self):
        for s in (self.cmd, self.ev):
            s.close()


def find_sway(user):
    uid = pwd.getpwnam(user).pw_uid
    socks = sorted(glob.glob(f'/run/user/{uid}/sway-ipc.{uid}.*.sock'),
                   key=lambda p: os.stat(p).st_mtime, reverse=True)
    return socks[0] if socks else None


def find_iio():
    for d in sorted(glob.glob(f'{IIO}/iio:device*')):
        try:
            with open(f'{d}/name') as f:
                if f.read().strip() == NAME:
                    return d
        except OSError:
            pass
    return None


class Accel:
    def __init__(self, sysdir, dev, rate):
        self.sysdir, self.dev, self.rate = sysdir, dev, rate
        self.fd = None
        self.buf = b''
        with open(f'{sysdir}/in_accel_scale') as f:
            self.scale = float(f.read())
        try:
            with open(f'{sysdir}/in_accel_mount_matrix') as f:
                self.matrix = parse_matrix(f.read())
        except FileNotFoundError:
            self.matrix = [[1, 0, 0], [0, 1, 0], [0, 0, 1]]

    def _write(self, name, value):
        with open(f'{self.sysdir}/{name}', 'w') as f:
            f.write(f'{value}\n')

    def start(self):
        # A buffer left on (a crash) keeps its scan elements locked.
        self._write('buffer/enable', 0)
        self._write('sampling_frequency', self.rate)
        for e in ('in_accel_x_en', 'in_accel_y_en', 'in_accel_z_en', 'in_timestamp_en'):
            self._write(f'scan_elements/{e}', 1)
        self._write('buffer/length', 32)
        self.fd = os.open(self.dev, os.O_RDONLY | os.O_NONBLOCK)
        try:
            self._write('buffer/enable', 1)
        except OSError:
            os.close(self.fd)
            self.fd = None
            raise
        self.buf = b''

    def stop(self):
        if self.fd is None:
            return
        try:
            self._write('buffer/enable', 0)
        finally:
            os.close(self.fd)
            self.fd = None

    def read(self):
        """Every whole scan now in the buffer, in m/s^2 after the matrix."""
        try:
            self.buf += os.read(self.fd, SCAN.size * 64)
        except BlockingIOError:
            return []
        n = len(self.buf) // SCAN.size * SCAN.size
        scans, self.buf = self.buf[:n], self.buf[n:]
        return [apply_matrix(self.matrix, (x * self.scale, y * self.scale, z * self.scale))
                for x, y, z, _ in SCAN.iter_unpack(scans)]


class Rotate:
    def __init__(self, args):
        self.args = args
        self.orientation = 'undefined'
        self.candidate = None
        self.tilt = 'undefined'
        self.transform = None
        self.power = None
        self.scans = 0
        self.changes = 0
        self.last = None
        self.error = ''
        self.accel = None

    def log(self, msg):
        print(f'jingpad-rotate: {msg}', flush=True)

    def state(self):
        last = self.last or (0.0, 0.0, 0.0)
        lines = {
            'pid': os.getpid(),
            'streaming': int(bool(self.accel and self.accel.fd is not None)),
            'power': {True: 'on', False: 'off', None: 'unknown'}[self.power],
            'orientation': self.orientation,
            'tilt': self.tilt,
            'transform': self.transform or 'unknown',
            'calibration': ' '.join(str(v) for v in calibration(self.transform, self.args.touch_frame))
            if self.transform in DEGREES else 'unknown',
            'scans': self.scans,
            'mono': f'{time.monotonic():.3f}',
            'last': ' '.join(f'{v:.3f}' for v in last),
            'g': f'{math.sqrt(sum(v * v for v in last)):.3f}',
            'changes': self.changes,
            'rate': self.args.rate,
            'error': self.error or 'none',
        }
        tmp = f'{self.args.state}.tmp'
        with open(tmp, 'w') as f:
            f.write(''.join(f'{k}={v}\n' for k, v in lines.items()))
        os.replace(tmp, self.args.state)

    def stream(self, on):
        if on and self.accel and self.accel.fd is None:
            try:
                self.accel.start()
                self.error = ''
                self.log(f'streaming at {self.args.rate} Hz')
            except OSError as e:
                self.error = f'buffer on: {e}'
                self.log(self.error)
        elif not on and self.accel and self.accel.fd is not None:
            try:
                self.accel.stop()
            except OSError as e:
                self.error = f'buffer off: {e}'
                self.log(self.error)
            self.log('stopped')
        self.state()

    def apply(self, sway, transform):
        cmds = [f'output {OUTPUT} transform {transform}'] if transform != self.transform else []
        errors = sway.run(cmds + input_commands(transform, self.args.touch_frame))
        if errors:
            self.error = 'sway: ' + '; '.join(errors)
            self.log(self.error)
        if cmds:
            self.changes += 1
            self.log(f'{self.orientation}: transform {transform}')
        self.transform = transform

    def sync(self, sway):
        """Read the output state; stream only while it is on."""
        out = sway.output()
        self.power = bool(out and out.get('power', out.get('dpms')))
        if out and out.get('transform') in DEGREES:
            self.transform = out['transform']
        self.stream(self.power)

    def samples(self, sway, vecs):
        for v in vecs:
            self.scans += 1
            self.last = v
            new = orientation(self.orientation, *v)
            self.tilt = tilt(*v)
            if new == self.orientation:
                self.candidate = None
                continue
            # Two scans in a row (0.4 s at 5 Hz) before the picture turns.
            if self.candidate != new:
                self.candidate = new
                continue
            self.candidate = None
            self.orientation = new
            self.apply(sway, TRANSFORM[new])
            self.state()

    def session(self, sway, wake, stop):
        if self.transform is None:
            out = sway.output()
            if out and out.get('transform') in DEGREES:
                self.transform = out['transform']
        if self.transform in DEGREES:
            self.apply(sway, self.transform)
        self.sync(sway)
        while not stop:
            fds = [sway.ev, wake]
            if self.accel and self.accel.fd is not None:
                fds.append(self.accel.fd)
            ready, _, _ = select.select(fds, [], [], 30)
            if wake in ready:
                drain(wake)  # a signal: SIGUSR1 writes the state, SIGTERM stops
                self.state()
            if sway.ev in ready:
                if sway.event():
                    raise OSError('sway shutdown')
                self.sync(sway)
            if self.accel and self.accel.fd is not None and self.accel.fd in ready:
                self.samples(sway, self.accel.read())
            if not ready:
                self.sync(sway)  # in case an output event was missed


def drain(fd):
    while True:
        try:
            if not os.read(fd, 64):
                return
        except BlockingIOError:
            return


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--user', required=True, help='the user whose sway turns')
    ap.add_argument('--rate', type=int, default=5, help='samples per second (1..25)')
    ap.add_argument('--state', default='/run/jingpad/rotate.state')
    # The touch and pen report in the frame of the landscape picture
    # (transform 90), as seen under the vendor's kernel. wlroots maps touch to
    # the output box without its transform.
    ap.add_argument('--touch-frame', default='90', choices=sorted(DEGREES))
    ap.add_argument('--iio', help='IIO sysfs directory (tests)')
    ap.add_argument('--dev', help='IIO character device (tests)')
    ap.add_argument('--sway', help='sway IPC socket (tests)')
    args = ap.parse_args()
    if not 1 <= args.rate <= 25:
        ap.error('--rate must be 1..25')

    r, w = os.pipe()
    os.set_blocking(r, False)
    os.set_blocking(w, False)
    signal.set_wakeup_fd(w)
    stop = []
    signal.signal(signal.SIGTERM, lambda *_: stop.append(1))
    signal.signal(signal.SIGINT, lambda *_: stop.append(1))
    signal.signal(signal.SIGUSR1, lambda *_: None)

    rot = Rotate(args)
    sysdir = args.iio or find_iio()
    if not sysdir:
        rot.log(f'no IIO device {NAME}')
        return 1
    dev = args.dev or f'/dev/{os.path.basename(sysdir)}'
    rot.accel = Accel(sysdir, dev, args.rate)
    rot.log(f'{sysdir}: scale {rot.accel.scale}, mount matrix {rot.accel.matrix}, touch frame {args.touch_frame}')
    rot.state()
    while not stop:
        sway = path = None
        try:
            path = args.sway or find_sway(args.user)
            if path:
                sway = Sway(path)
                rot.log(f'sway {path}')
                rot.session(sway, r, stop)
        except OSError as e:
            rot.error = f'sway: {e}'
            rot.log(rot.error)
        if sway:
            sway.close()
        rot.stream(False)
        # No sway (yet, or any more): look again in 5 s.
        while not stop and select.select([r], [], [], 5)[0]:
            drain(r)
            rot.state()
            if not args.sway and find_sway(args.user) != path:
                break
    rot.stream(False)
    return 0


if __name__ == '__main__':
    sys.exit(main())
