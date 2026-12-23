"""Fastboot for the U-Boot of this tablet. The normal fastboot program asks it questions
that it does not answer, and then hangs. After that the tablet needs a long press on
Power. So this sends the bare commands (docs/boot-chain.md)."""

import sys

from . import Stop

# Fastboot's USB class.
INTERFACE = (0xFF, 0x42, 0x03)
PIECE = 1 << 20


class Fastboot:
    def __init__(self, device, interface, out, back):
        self.device, self.interface, self.out, self.back = device, interface, out, back

    @classmethod
    def find(cls):
        import usb.core
        import usb.util

        found = []
        for device in usb.core.find(find_all=True):
            for configuration in device:
                for interface in configuration:
                    kind = (interface.bInterfaceClass, interface.bInterfaceSubClass, interface.bInterfaceProtocol)
                    if kind == INTERFACE:
                        found.append((device, interface))
        if len(found) != 1:
            raise Stop(f"{len(found)} devices in fastboot are connected, and not exactly one")
        device, interface = found[0]
        try:
            if device.is_kernel_driver_active(interface.bInterfaceNumber):
                device.detach_kernel_driver(interface.bInterfaceNumber)
            usb.util.claim_interface(device, interface.bInterfaceNumber)
        except usb.core.USBError as problem:
            raise Stop(f"cannot open the USB device: {problem}. Try it as root") from problem

        def endpoint(direction):
            return usb.util.find_descriptor(
                interface, custom_match=lambda e: usb.util.endpoint_direction(e.bEndpointAddress) == direction
            )

        return cls(device, interface, endpoint(usb.util.ENDPOINT_OUT), endpoint(usb.util.ENDPOINT_IN))

    def answer(self, limit):
        while True:
            reply = bytes(self.back.read(512, timeout=int(limit * 1000))).decode(errors="replace")
            print(f"  tablet: {reply}", file=sys.stderr)
            if reply[:4] != "INFO":
                return reply

    def command(self, text, limit=60, want="OKAY"):
        print(f"  send: {text}", file=sys.stderr)
        self.out.write(text.encode(), timeout=5000)
        reply = self.answer(limit)
        if not reply.startswith(want):
            raise Stop(f"the bootloader answered {reply!r} to {text!r}")
        return reply

    def send(self, data):
        """Put data into the bootloader's memory. One big transfer fails."""
        self.command(f"download:{len(data):08x}", want="DATA")
        for at in range(0, len(data), PIECE):
            self.out.write(data[at : at + PIECE], timeout=20000)
        if not self.answer(60).startswith("OKAY"):
            raise Stop("the bootloader did not take the image")
