# The files of the stock system

Some parts of the tablet need a file that belongs to its makers. Those files are not in
this repository, not in a build and not in an image that you build. The tablet takes
them out of **its own partitions** at the first start of NixOS.

| File in `/lib/firmware` | For | From | SHA-256 |
| --- | --- | --- | --- |
| `jingpad/crosslink-nx.bit` | the bridge chip between display controller and panel. Without it the screen stays dark | the stock kernel in `boot` | `7fdd24726436c441dd32e1493b37deaca180220bf1df1cb71eecc67fdff084bd` |
| `rgx.fw.24.50.208.504` | the GPU | `/vendor/firmware/rgx.fw.signed.24.50.208.504` in `super` | `5012a5e01bdd381f021e6c799a7c834f7326a1485855ba678317f08382b0b363` |
| `jingpad/sc2355/wcnmodem.bin` | the Wi-Fi and Bluetooth chip | the partition `wcnmodem` | `e6dfafa72f8b0147b4b3fb3e7e4a270c6068f8a0b0268ded4396347166fa189d` |
| `jingpad/sc2355/ini-1.bin` | Wi-Fi: board data, part 1 | `/vendor/etc/wifi_board_config.ini` in `super` | `0a19f11630d221d45fb184f7e13f4f1489b184a1b016cd8f243f29ec13a4b5e8` |
| `jingpad/sc2355/ini-2.bin` | part 2 | the same | `1ed26854393f9657dd3ebbb670bf64e3c7eba0fd6f625dea7f67738a0abd9e7f` |
| `jingpad/sc2355/ini-3.bin` | part 3 | the same | `fc05d9af2f27a7d7a3655dc70d1641472ba17b786ff4f95f3529063de98d8063` |
| `jingpad/sc2355/ini-4.bin` | part 4 | the same | `b61431a412157aba322384873b75f18d76096860eaaa24c8496a3c0e39cdb0ec` |
| `jingpad/pskey.bin` | Bluetooth: settings of the chip | `/vendor/etc` in `super` | `088951d5ccfc408d25acf66ce594238f198230430d014f1868fb2a7af4da277e` |
| `jingpad/rf.bin` | Bluetooth: radio settings | `/vendor/etc` in `super` | `c3329cc1b36dfa11ee865e7b4cffc115c987307482b90a19d1c88fffff9e528e` |
| `roc1-agdsp.bin` | the audio DSP, only for `kernel.variant = "audio"` | the partition `l_agdsp` | `03e6ae981a9e849d14a95c32139b4b9b72ffc3c0bd0fc5b61217083b9b9b6b7e` |

A file with another hash is not used. So another ROM version gives a message and not a
surprise in the hardware. The drivers check the file for the bridge chip once more.

The libraries of the PowerVR GPU for programs come from the same partition `super`. They
are part of the graphics path ([graphics](graphics.md)).

## How it goes

`jingpad-firmware.service` runs `jingpad-firmware` at each start:

- The files go to `/var/lib/jingpad/firmware` on the root. When all are there with the
  right hash, it does nothing.
- `/lib/firmware` points to `/run/jingpad/firmware`, a directory in memory with links to
  them. The kernel looks there after the firmware of NixOS itself.
- It reads the addresses of Wi-Fi and Bluetooth from the partition `prodnv`. They exist
  only in memory while NixOS runs. It mounts `prodnv` only when the ramdisk has made it
  read-only.

**When `boot` no longer has Android**, the file for the bridge chip cannot come from
there. It is on the root since the first start. For a new root take it from your backup:

```sh
nix run github:simonwjackson/nixos-jingpad-a1#jingpad -- firmware backup-jingpad files
scp files/jingpad/crosslink-nx.bit root@172.16.42.1:/var/lib/jingpad/firmware/jingpad/
```

A backup has `super` only when you made it with `--all`. The other files come from the
tablet's own `super`, which nothing here changes.

## Look at the files without a tablet

```sh
nix run github:simonwjackson/nixos-jingpad-a1#jingpad -- firmware ROM.pac files
```

This reads the `.pac` file of the ROM directly. It gave all ten files from the ROM
`1.0.0002.011`, and these are the files that ran on the tablet.
