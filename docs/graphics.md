# Graphics

How a normal Linux compositor draws with the PowerVR GPU of the JingPad A1 and
shows the picture on its panel. The compositor here is
[Denial](https://github.com/denialwm/denial).

**State: this has not run on the tablet yet.** Each part ran as near to the
tablet as we could get without one ("What is proven"). sway has drawn with the
same GPU libraries into the same display memory on this tablet, with patches to
wlroots and another build of libhybris.

## The problem

The tablet has two graphics devices that do not know each other:

| Device | Driver | Can | Cannot |
|---|---|---|---|
| Display controller | `sprd` (kernel name `sprd-drm-drv`) | show one full-screen XRGB buffer, from its own 64 MiB of memory | draw; it has no render node and no Mesa driver |
| GPU, PowerVR GM9446 | `pvr` (module `pvrsrvkm`) | draw, OpenGL ES 3.2 | show anything |

Mesa has no driver for this GPU. The only user-space driver is the vendor's, and
it is made for Android's C library (bionic).

## The path

```
 deniald ── libgbm ──┬─ sprd_gbm.so (gbm-dumb) ──────── dumb buffers in display memory
                     └─ pvr_gbm.so  (gbm-gralloc) ───── the vendor's gralloc
         ── libEGL (GLVND) ── libhybris ── the vendor's EGL and GLES ── pvrsrvkm
         ── KMS ── sprd-drm: the buffer that the GPU drew into
```

1. Denial already separates the device that draws (`DENIAL_RENDER_DEVICE`) from
   the device that shows (`DENIAL_DRM_DEVICE`). It takes a buffer from the
   display and lets the GPU draw into it. No copy.
2. libgbm loads one backend for each device, by the name of the DRM driver.
   We give it the two that are missing.
3. libhybris loads the vendor's Android libraries into a normal Linux program.
   GLVND picks it as the EGL vendor.

Denial's EGL and KMS code stays as it is. One small patch changes how it reacts
to a full display memory ("Display memory").

| Package (`pkgs/gpu/`) | What it is |
|---|---|
| `gbm-dumb` | GBM backend on KMS dumb buffers. `GBM_DUMB_LOG=1` prints each buffer and the total |
| `gbm-gralloc` | GBM backend on the vendor's gralloc, for the GPU's node |
| `libhybris` | libhybris at a fixed upstream commit, as a GLVND vendor, with six patches of our own |
| `ion-on-dma-heaps` | `libion.so` for Android programs on a kernel without `/dev/ion` |
| `files` | `jingpad-gpu-files`: takes the vendor's 31 GPU libraries out of the tablet's own storage |
| `run` | `jingpad-gpu-run`: starts a program with the environment for all this |
| `path-check` | `gpu-path-check`: walks the path step by step without taking the screen |
| `deniald`, `denial` | Denial 0.7.7: upstream's release, with its compositor built from source with `denial/two-scanout-buffers.patch`. The patch applies to 0.7.5 too |
| `trial` | `jingpad-denial-trial`: Denial in place of the session on tty1, and back by itself |

## Use

```nix
hardware.jingpad-a1.gpu.enable = true;
```

The service `jingpad-gpu` takes the vendor's libraries out of the partition
`super` (the first time only, 11 MB, checked by hash), links them to
`/system/lib64` and `/vendor/lib64`, loads the kernel driver and starts its
firmware. When something is missing, it fails and says what. The clock stays at
384 MHz, the lowest step.

Then start a compositor with:

```sh
jingpad-gpu-run PROGRAM [ARGUMENT...]
jingpad-gpu-run --print              # what it sets
jingpad-gpu-run --software PROGRAM   # Mesa on the processor
```

What it sets, and why:

| Variable | Value | Why |
|---|---|---|
| `DENIAL_DRM_DEVICE`, `DENIAL_RENDER_DEVICE` | found by driver name | `card0` and `card1` change with the load order |
| `GBM_BACKENDS_PATH` | our two backends, then Mesa's | libgbm looks for `sprd_gbm.so` and `pvr_gbm.so` |
| `__EGL_VENDOR_LIBRARY_FILENAMES` | libhybris | only this program gets the vendor's EGL |
| `LIBEGL`, `LIBGLESV2` | the vendor's own libraries | Android's `libEGL.so` above them waits for Android's services for ever |
| `HYBRIS_EGLPLATFORM` | `null` | no windows; the program draws into buffers |
| `HYBRIS_LD_LIBRARY_PATH` | the ion library, `/vendor/lib64`, `/system/lib64` | the ion library is left out where `/dev/ion` exists |
| `DENIAL_NO_VULKAN` | `1` | Denial's Vulkan compositor asks for more than the vendor's Vulkan 1.1 has |
| `DENIAL_PLANES` | `off` | the display has one plane, for one kind of buffer |

A variable that is set already keeps its value.

## What Denial needs and what the tablet has

"Log" is the log of sway on this tablet with the vendor's driver on the vendor's
4.14 kernel (2026-11-25). The driver version there is `1.11@5516664`, the same
libraries as here. "Driver" is the source of the display driver in this
repository (mainline). Denial is 0.7.7, smithay is its pinned commit `24647fc8`.

| Need | Where | The tablet | Verdict |
|---|---|---|---|
| A GBM device for the display | `startup.rs`, `ScanoutAllocator::gbm` | no `sprd` backend in Mesa | `gbm-dumb` |
| A GBM device for the renderer | `startup.rs`, `GbmDevice::new(render_fd)` | no `pvr` backend in Mesa | `gbm-gralloc` |
| `EGL_KHR_platform_gbm` | smithay `egl/native.rs:152` | libhybris names it and cannot open such a display | patch `windowless-displays` |
| `eglGetPlatformDisplayEXT` and other EGL 1.5 functions | smithay `egl/ffi.rs:111` | the vendor's EGL is 1.4 | patches `egl-1.5-functions`, `bare-vendor-egl` |
| `EGL_EXT_device_*` | smithay `egl/device.rs` | not offered | fine: Denial then skips its check of the device, and clients get dma-buf protocol version 3 |
| dma-buf import with modifiers | smithay `egl/display.rs:749` | Log: `EGL_EXT_image_dma_buf_import`, `EGL_EXT_image_dma_buf_import_modifiers`, format `XR24` | has it |
| Draw into the display's buffer | `handler.rs`, FBO on an EGLImage | sway did exactly this on the tablet, on mainline too, at 49.6 Hz | has it |
| Native fences | smithay `egl/fence.rs:46`; Denial ends without them | Log: `EGL_ANDROID_native_fence_sync`, `EGL_KHR_fence_sync`, `EGL_KHR_wait_sync` | has it |
| Contexts without a surface, shared, high priority | `kms/src/egl_context.rs:68` | Log: `EGL_KHR_surfaceless_context`, `EGL_KHR_create_context`, `EGL_IMG_context_priority` | has it |
| OpenGL ES 3.0 or 3.2 | the same | Log: `Using OpenGL ES 3.2 build 1.11@5516664`, `PowerVR Rogue GM9446` | has it |
| `GL_OES_EGL_image`, `GL_OES_EGL_sync`, `GL_EXT_texture_format_BGRA8888` | smithay `gles/mod.rs:554`, `:670`, `:1233` | Log: all three | has it |
| `GL_EXT_unpack_subimage` | smithay `gles/mod.rs:677`, only below ES 3.0 | not in the log | not needed |
| `GL_EXT_disjoint_timer_query` | GPU times for Denial's audit | not in the log | no GPU times, nothing else |
| XR30 or XR24 for scanout | `kms_state.rs`, `SCANOUT_FOURCCS` | Driver: XR24 only | Denial falls back to XR24 |
| Framebuffers with a modifier | `kms_state.rs:1217` | Driver: linear only | Denial asks for linear; done so in the virtual machine |
| Exact size | the atomic check of the driver | Driver: 1512x2072, pitch 6048, no scaling, no rotation, only the panel's one mode | Denial draws rotation itself |
| Three buffers, six for a moment | `kms_state.rs`, `output_pool_length` | room for five, on 4.14 for two | the patch for Denial |
| Cursor plane | `hardware_cursor.rs` | none | Denial draws the cursor |
| `GAMMA_LUT` | `gamma_control.rs` | Driver: refuses every table with `EINVAL` | leave night light, software dimming and colour profiles off |

One hazard is not in any extension list. The vendor's libraries were built for
bionic, which keeps values at fixed places behind the thread pointer. glibc keeps
the program's own thread variables there. libhybris replaces the functions that
would use these places. Upstream's list leaves four such functions in the 31
libraries of the GPU path, our patch `bionic-thread-block` none
(`tests/gpu/bionic-thread-block.py`). What stays is the stack guard at offset
40, which the libraries only read. It must not change while one of their
functions runs. In the `deniald` binary that we looked at, that place holds a
variable that does not change during a vendor call. That is from reading, not
from a test.

## Display memory

The display takes buffers only from one region of its own. A full-screen buffer is
12,533,760 bytes.

| | Mainline kernel here | The vendor's 4.14 |
|---|---|---|
| Region | 64 MiB | 36 MiB (`carveout_fb`) |
| Taken by the kernel's own console | nothing | one buffer, from 1.65 s after the start on |
| Buffers for a compositor | five | **two** |
| Denial starts, it wants three | yes | only with our patch, with two |
| Another virtual terminal and back, or screens configured again: a new pool beside the old one | only with our patch | no, the screen stays black. Do not do it |

Without the patch, Denial stops at the third buffer, or, when it had a picture
before, tries again every 250 ms for ever. With the patch it takes two when there is
no room for a third, and three again the next time. The cost: with two buffers Denial
cannot start a frame while the one before is still waiting, so fast motion can lose
frames.

Do not set `DENIAL_RENDER_AHEAD=1`: it asks for four buffers.

A region of 96 MiB in the mainline device tree would make the patch unnecessary there.
That is not tried, and the display driver checks the addresses, so it must change too.

## Programs

Only the compositor uses the GPU. Denial takes `GBM_BACKEND` and
`__EGL_VENDOR_LIBRARY_FILENAMES` out of the environment of the programs that it
starts, and that is what we want here:

- **OpenGL programs** draw with Mesa on the processor (llvmpipe).
- **Denial's own programs** (Settings and others) are GPUI programs. They ask for
  Vulkan on a GPU first, refuse a Vulkan that is software, and then take OpenGL.
  Settings does so in the virtual machine, and draws with Mesa on the processor.
- **Android libraries in every program** is what a global installation would mean:
  bionic beside glibc in each browser. We do not do that.

This is slow and safe, and right for a first trial. Programs on the GPU need
two more parts, and neither is here:

- OpenGL: libhybris has a Wayland platform, and it needs the protocol
  `android_wlegl`, which Denial does not have.
- Vulkan: the vendor's driver is 1.1.114 without `VK_KHR_swapchain`, so it needs a
  loader file for Linux and a layer that adds windows. Its libraries are not in the
  list of `jingpad-gpu-files`.

`--software` is something else: there Denial itself draws with Mesa on the processor.
It needs a kernel with `CONFIG_UDMABUF=y` and Linux 6.0 or later. Mesa's software
renderer makes its fences from `/dev/udmabuf`, and Denial ends at its first frame
without fences. So it cannot work on the vendor's kernel.

## What is proven

| Claim | How | Where |
|---|---|---|
| Denial's real shell draws its home screen through `gbm-dumb`, on another device than the one that shows it, without a copy | virtual machine: `vkms` shows, `vgem` with llvmpipe draws; 1512x2072, linear XR24, with modifiers and fences; the picture is read from the plane | `tests/gpu/vm.nix` |
| With 64 MiB, the picture comes back after another virtual terminal, and the pool goes 3, 2, 3 | the same with a limit on the display's memory | `vm-small-memory` |
| Denial starts and goes on with room for two buffers, and without the system calls that the vendor's kernel does not have. A program moves on the screen and the two buffers take turns | the same, with a filter that gives `ENOSYS` | `vm-vendor-kernel` |
| `jingpad-denial-trial` brings sway back when Denial's time is over, and when `gpu-path-check` crashes, when Denial ends, hangs or shows no frame, or when the trial is stopped or killed | the same | `trial` |
| The same trial with arm64 programs: Denial 0.7.5 with our patch, from its first frame to the return of sway | an emulated arm64 machine, once; the first frame took 298 s there | by hand |
| `gpu-path-check` passes from the first step to the last | the virtual machines | all of them |
| All 31 vendor libraries load through our libhybris, with nothing else of Android there | an arm64 computer | `tests/gpu/vendor-libraries.nix` |
| The vendor's EGL opens a display for our GBM device, and ends with error `0x3001` and no crash, because that computer has no such GPU | the same | the same |
| The EGL layer: functions, extensions, fences, errors | arm64, with a small stand-in for the vendor's library | `tests/gpu/android` |
| The libraries come out of the stock system, and a wrong image gives an error | the stock ROM 1.0.0002.011 | by hand |
| The service `jingpad-gpu`: libraries, links, driver, and an error for each that is missing | a sandbox with stand-ins for the driver | by hand |

Not proven, because it needs the tablet:

- one frame of the PowerVR through this libhybris and these GBM backends
- the frame time
- the import of the buffers of client programs into the GPU
- how long it runs without a fault
- that the 4.14 display driver takes what Denial asks for. From its source: it names no
  layout for its planes, and Denial then asks for a linear one, which the driver takes

In the virtual machine, `--software` took 39 ms for a frame of the shell, the slowest 50
ms (5 frames, 4 processors of a computer). The tablet will be slower.

## First trial on the tablet

`jingpad-denial-trial` does all of it. As root, over SSH, with the present session on
tty1:

```sh
jingpad-denial-trial start --for 180
```

1. It opens the GPU, and stops here when a device is missing. The session goes on.
2. It keeps the tablet from going to sleep, and ends the session on tty1.
3. It runs `gpu-path-check`: this GPU, these libraries and the display's memory, without
   a compositor. **This is the most useful minute.** When a step fails, the trial ends.
4. It starts Denial on tty1 with settings of its own: no lock, no dark screen, portrait.
5. It looks for the first frame (60 s), takes a picture of the screen, and asks Denial
   every 5 s whether it is there.
6. It ends Denial and starts `getty@tty1` again. That also happens when Denial ends or
   hangs, when the SSH connection is gone, and when the script itself is killed.

`TRIAL_RESET` names a program with `bomb SECONDS normal` and `defuse`, for a timer in the
hardware that resets the tablet when the kernel hangs. Leave it out where the kernel
feeds that timer itself, as the mainline kernel here does.

The logs are in `/var/log/jingpad-denial-trial/last`:

| File | Read it for |
|---|---|
| `result` | one line, `PASS` or `FAIL` and why |
| `path-check.log` | the step that failed, and in the last line the time of a full frame |
| `denial.log` | the lines below |
| `first.png`, `end.png` | the screen, from Denial itself |
| `before.txt`, `free.txt`, `first.txt`, `end.txt`, `after.txt` | what the kernel says about the display, its memory and the GPU. `HWR Event Count` must stay 0 |
| `kernel.log` | faults of the GPU or the display |

When `gpu-path-check` fails:

| Step | Part | Next step |
|---|---|---|
| `no GBM backend` | `GBM_BACKENDS_PATH` | compare with `jingpad-gpu-run --print` |
| `no ... scanout buffer: Cannot allocate memory` | something else holds the display's memory | `free.txt`: which framebuffers are there? |
| `Permission denied` | a device node | the user needs the group `video` |
| `eglInitialize: error 0x3001` | the vendor's library does not find the GPU | `strace -f -e trace=openat,ioctl`: look for `/dev/dri/renderD*` and `/dev/pvr_sync`, and for `EACCES` |
| it crashes in or before `eglInitialize` | libhybris | `coredumpctl debug`; run again with `HYBRIS_LOGGING_LEVEL=debug` |
| `the renderer does not import the scanout buffer` | the driver's dma-buf import | `kernel.log`, lines with `PVR` |
| `the frame's fence does not signal` | the GPU stopped | `HWR Event Count`. Restart the tablet before you go on |
| `wrong pixels` | compression of frame buffers | `/vendor/etc/powervr.ini` must have `DisableFBCDC=1` |

What `denial.log` must have, in this order:

| Line | Means | When it does not come |
|---|---|---|
| `connected KMS output ... width=1512 height=2072` | it has the display | no seat from logind |
| `gbm-dumb: new 1512x2072 XR24 ...` | our backend gives the memory: three on mainline, two on 4.14 | `Cannot allocate memory` at the second: a session before it still holds buffers |
| `scene imported output-local scanout directly` | the GPU draws into display memory without a copy | it tries a copy and then Vulkan, and that will fail |
| `atomic TEST_ONLY accepted` | the display driver takes the buffer | the display driver refuses the shape, the layout or the address. `kernel.log` with `drm.debug=0x14` says which |
| `created hardware shared GLES context role="Flutter raster"` | contexts work | |
| `started Rust Flutter embedder` | the shell runs | |
| ` presentations=` above 0 | a frame was on the display | fences: `could not export the required Flutter native fence` |

| Likely failure, most likely first | Next step |
|---|---|
| a crash inside a vendor library | `coredumpctl debug`. The thread pointer hazard above is the first suspect: compare with `gpu-path-check`, which has other thread variables |
| the 4.14 display driver refuses Denial's first commit | the same trial on mainline, whose driver we know better |
| the picture is there, and wrong or torn | `--flutter-offscreen-blit` for `deniald`: Flutter draws into the GPU's own memory first |
| programs show nothing | their buffers do not import. `LIBGL_ALWAYS_SOFTWARE=1` for the program uses shared memory |
| frames are slow | `denial.log` has the times. The clock is at its lowest step on mainline |

After a `PASS`, one at a time: a touch; the screen off and on; a program; and 30
minutes (`--for 1800`) with a look at `HWR Event Count`. Another virtual terminal and
back only on mainline.

**On which kernel first?** The packages work the same on both. On 4.14 libhybris uses the
tablet's own ion library, and Denial gets two buffers. On mainline it gets three.

When the GPU path fails on mainline, `jingpad-gpu-run --software denial-session
--no-xwayland --software-rendering` shows whether everything else works: display, touch,
shell. Expect some frames per second.

sway needs patches to wlroots for this GPU, which are not here. Without them it works on
the processor: `WLR_RENDERER=pixman WLR_DRM_DEVICES=/dev/dri/cardN sway`, where `cardN` is
the card in `jingpad-gpu-run --print`.

## Licences

| Part | Licence |
|---|---|
| Everything in `pkgs/gpu` that is not named below | MIT, as the repository |
| libhybris | Apache 2.0, with parts under BSD, MIT and LGPL 2.1 |
| Our patches to libhybris | as the file that each one changes |
| Android headers, fetched and not copied | Apache 2.0 |
| The patch for Denial | GPL 3.0 or later, as Denial's compositor |
| The vendor's libraries and firmware | closed; not here. They come from your own tablet |
