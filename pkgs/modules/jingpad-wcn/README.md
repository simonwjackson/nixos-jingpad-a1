# jingpad_wcn

Wi-Fi and Bluetooth of the JingPad A1. The chip is a Unisoc SC2355 ("Marlin3") on PCIe.
Linux has no driver for it. This one is new code, written after the vendor's 4.14
drivers (`sprdwcn`, `sprdwl_ng` and the Bluetooth tty, all GPL-2.0, from UBports).

One module does both, because one DMA engine and one firmware serve both:

| File | What |
| --- | --- |
| `pci.c` | the PCI device, and the one start of the firmware after power-on |
| `transport.c`, `edma.c`, `addr-list.h` | the DMA engine, the shared memory, the rings |
| `shared.inc`, `owners.h` | the two clients, Wi-Fi and Bluetooth, and who may stop what |
| `commands.c` | the commands of the Wi-Fi firmware |
| `station.c`, `fullmac.c`, `fullmac-*.inc`, `station-rx.h` | the Wi-Fi station for cfg80211 |
| `datapath.c`, `tx-push.h`, `tx-ba.h` | the packets: rings, aggregation, reordering |
| `bt.c`, `device.c` | the Bluetooth adapter |

The comments speak of stages. They are the steps in which the driver came to life:
stage 5 is a Wi-Fi station for one connection, stage 7 is Bluetooth alone, and stage 8
is both. `stage=8 daily=1` is the normal driver, and `modules/wireless.nix` loads it
with that. The other stages are for tests.

It needs six files that are not here ([docs/firmware.md](../../../docs/firmware.md)).

Limits: channels 1 to 11 and the 5 GHz channels without radar detection, in the US
domain only. A firmware that crashed stays down until the next start of the tablet. The
Wi-Fi station can come back once per start.

The tests in `tests/` check the parts without hardware. They run in the flake check
`wcn-logic`.
