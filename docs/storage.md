# Storage

NixOS is one ext4 image in a file on Android's data partition:
`/data/jingpad/root.img`. So the partition table stays as it is, Android stays usable,
and NixOS goes away when the file does.

## The partitions

The tablet has 50 partitions and two more disks for the bootloader. **Only three may ever
be written:**

| Partition | Who writes it |
| --- | --- |
| `userdata` | NixOS, only inside the blocks of its own file. The rescue during `install` and `remove` |
| `recovery`, `boot` | `jingpad flash` and `jingpad-write-boot-image`, when you call them |

There is one small write besides: the ramdisk clears the 2 KiB command in `misc` when it
says `boot-recovery`.

**Never write any other partition.** These ones nobody can bring back, not even with the
ROM:

| Partition | What is lost |
| --- | --- |
| `prodnv` | the addresses of Wi-Fi and Bluetooth, the serial number, calibration |
| `miscdata`, `persist` | what the factory stored |
| `nr_fixnv1`, `nr_fixnv2`, `nr_runtimenv1`, `nr_runtimenv2`, `nr_deltanv` | the calibration of the modem |
| `uboot`, `sml`, `trustos`, `teecfg`, `vbmeta*`, and the two disks without partitions | the start itself. The tablet can then need its boot ROM mode, which has gone wrong before |

The ramdisk makes all of these read-only in the kernel until the next start. That stops
accidents. It does not stop a program with root that wants to write.

## Why a file, and how

Android's data partition is an f2fs with features that this kernel does not fully share.
So NixOS does not mount it. The ramdisk

1. mounts the partition read-only,
2. asks where the blocks of `root.img` are,
3. compares them with the list that was made at the installation
   (`root.extents`, beside the file),
4. unmounts it again, and
5. makes a disk of only these blocks with the device mapper.

NixOS writes to that disk. The f2fs around it is never open while NixOS runs. The file is
pinned, so Android's cleaning does not move it. When the list and the file differ, the
ramdisk refuses to start NixOS.

| | State |
| --- | --- |
| The disk of blocks, writable, under NixOS | ✅ Ran on the tablet, several starts, after a handover from the vendor's kernel. The f2fs around it did not change by one byte |
| The file made by the vendor's kernel | ✅ That is how the tablet's file was made |
| The file made by **this** kernel (`jingpad install`) | 🧪 Only in the virtual tablet, on an f2fs from the program version of Android 10 |
| Android after it | Not tried |

`install` and `remove` are the only times that this kernel writes Android's f2fs. They
stop before the first write when

- the f2fs has a feature that Android 10 does not use on this tablet,
- Android did not close it well, or it reports an error, or
- the file would leave less than 4 GiB free.

## Size and speed

The size is fixed at the installation (`--gib`, 16 by default). To change it, save your
data, then `jingpad remove` and `jingpad install`. The file is written in full once,
because blocks that were never written read as something else for f2fs.

The root has no `discard`: a freed block inside the file must stay with the file.

## Other ways, not built

| Way | For | Against |
| --- | --- | --- |
| Give `userdata` to NixOS alone, with its own filesystem | Simpler: no file, no f2fs, no mapping. All 233 GB | Android starts only after a factory reset, and is then a guest that can erase NixOS |
| A smaller `userdata` and a new partition | Both systems are apart | A write to the partition table, which holds the bootloader's partitions too. A mistake there has no way back here |
| The microSD card | Nothing on the internal storage | The driver for it is in a test kernel only, and ran once |

For somebody who does not want Android back, the first one is the better design. It
would be an option beside the file, with its own command in the rescue. If you want to
build it, begin with `open_root` in `device/functions`.
