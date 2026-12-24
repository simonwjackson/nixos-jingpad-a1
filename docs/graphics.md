# Graphics

How a normal Linux compositor draws with the PowerVR GPU of the JingPad A1 and
shows the picture on its panel. The compositor here is
[Denial](https://github.com/denialwm/denial).

**State: it runs on the tablet with the vendor's 4.14 kernel** (2026-12-23, six trials,
nine minutes together, no GPU fault). A person watched the first one: the picture was clean,
the colours were right, touch worked, and swiping was slow. Without the shell's glass and
with the pacing patch it moves at the panel's rate, 48.9 frames per second ("Frame rate");
nobody has watched that yet. With linux-perpetua it moves at 46.7, in one trial with the panel dark
([On mainline](#on-mainline)).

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

Denial's EGL and KMS code stays as it is. Two small patches are for a small display
memory ("Display memory", "Frame rate").

| Package (`pkgs/gpu/`) | What it is |
|---|---|
| `gbm-dumb` | GBM backend on KMS dumb buffers. `GBM_DUMB_LOG=1` prints each buffer and the total |
| `gbm-gralloc` | GBM backend on the vendor's gralloc, for the GPU's node |
| `libhybris` | libhybris at a fixed upstream commit, as a GLVND vendor, with six patches of our own |
| `ion-on-dma-heaps` | `libion.so` for Android programs on a kernel without `/dev/ion` |
| `files` | `jingpad-gpu-files`: takes the vendor's 31 GPU libraries out of the tablet's own storage |
| `run` | `jingpad-gpu-run`: starts a program with the environment for all this |
| `path-check` | `gpu-path-check`: walks the path step by step without taking the screen |
| `deniald`, `denial` | Denial 0.7.7: upstream's release, with its compositor built from source with the two patches in `denial/`. They apply to 0.7.5 too |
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
no room for a third, and three again the next time.

Do not set `DENIAL_RENDER_AHEAD=1`: it asks for four buffers.

A region of 96 MiB in the mainline device tree would make the patch unnecessary there.
That is not tried, and the display driver checks the addresses, so it must change too.

## The session

```nix
hardware.jingpad-a1.denial = {
  enable = true;
  user = "alice";
};
```

Denial then starts with the tablet, on tty1, for that user and without a password.

| What | How, and why |
|---|---|
| The start | `jingpad-denial.service` makes a login of its own (`PAMName`), as the trial does. So it works with every login shell, and `systemctl restart jingpad-denial` brings it back |
| The GPU | through `jingpad-gpu-run`, after `jingpad-gpu.service`. When that one failed, Denial draws on the processor. That is slow, and the journal says so |
| Its programs | draw on the processor (`LIBGL_ALWAYS_SOFTWARE`). X11 programs do not start: Xwayland is off, because nobody has tried it here |
| Settings | the ones [below](#settings-for-this-tablet), as the system's defaults in `/etc/xdg/denial/settings.json`. Yours go into `denial.settings` |
| Sleep | none. Nobody has seen this tablet wake up. So Denial does not ask for it, `systemd` refuses it, and `logind` ignores the cover and the power key |
| The power key | turns the panel off and on. That is Denial's own setting |
| Another Denial | `denial.package`. Its compositor needs the two patches in `pkgs/gpu/denial`, which apply to 0.7.5 and 0.7.7 |
| A try without a new system | lines `NAME=VALUE` in `/var/lib/jingpad/denial.env`, then `systemctl restart jingpad-denial` |

**It has run on the tablet** (2026-12-24, linux-perpetua, after a hand-over, with the panel dark
and nobody there): Denial started by itself 18 s after the kernel, and pictures taken from it
show its first-run page, the home screen, a terminal and Settings. The panel went off after 5
minutes without a touch, and the power key turned it off and on. Nobody has used it with a
finger.

The touchscreen's driver is bound again each time the panel gets its power, one or two seconds
after the picture ([recovery](recovery.md#the-screen)).

**Why defaults and not a copy into the home directory at the first start:** Denial writes only
what the user changed into `~/.config/denial/settings.json`, and takes the rest from the
system's file. So both can change, and a better default reaches everybody who did not choose
something else.

### Speed of the programs

Programs draw on the processor, and that has a price at their start. Mesa compiles their
shaders on one processor before the first picture. Denial's Settings needed 20 to 50 s for that
on the tablet, on 2026-12-24.

| What the session does about it | Why |
|---|---|
| The device tree of the boot image says how fast each processor is (`boot.nix`) | the four A55 need 3.3 times as long as the four A75 for the same work (measured). Without the numbers Linux takes all eight for equal, and a program can stay on a slow one |
| `DENIAL_BIG_CPUS`, `DENIAL_LITTLE_CPUS` | the shell itself draws on the fast ones |
| `VK_LOADER_DRIVERS_DISABLE` | a GPUI program loads each of Mesa's Vulkan drivers to look for a GPU. None is for this one |

Mesa keeps what it has compiled in `~/.cache/mesa_shader_cache`. On another arm64 computer
Settings needed about 1 s of processor time with an empty cache and 0.3 s with a filled one. A
new Mesa begins with an empty one. The number of threads (`LP_NUM_THREADS`) changed nothing,
and with `softpipe` Settings does not start. What the first two rows change on the tablet is not
measured yet.

## Settings for this tablet

`pkgs/gpu/denial/settings.json`: no glass, panels that nothing shows through, and no sleep.
`denial.enable` installs it as the system's defaults. For a session of your own, do it like
this. A user can still change each value in Denial's Settings.

```nix
environment.etc."xdg/denial/settings.json" = {
  source = "${nixos-jingpad-a1}/pkgs/gpu/denial/settings.json";
  mode = "0444";
};
```

`mode` is needed: it makes NixOS copy the file. Without it the file is a link, and Denial
does not read a link ("refusing non-regular settings file" in its log).

| Setting | Value | Why |
|---|---|---|
| `appearance.transparencyMode` | `off` | the glass costs this GPU two frames of three. `glass`, Denial's default, turns it on again |
| `power.powerButtonAction` | `dpms` | the power key turns the panel off and on. It does not end a sleep |
| `power.idleSuspendEnabled` | `false` | no sleep |
| `appearance.panelOpacity` | `1.0` | with Denial's default of 0.5 and no blur, the clock and the icons of the home screen show through the notification shade. An opaque panel is also the cheapest one: nothing to blur |

`tests/gpu/shade.nix` looks at both halves of the shade. In the trial, `--glass` turns the
glass on.

## Frame rate

Five trials of 60 s on the tablet, 4.14, with a finger that moves the shell the same way
each time (`jingpad-denial-trial start --for 60 --swipe`, 2026-12-23):

| | Frames per second | From frame to frame | A frame takes | of that, processor | then GPU |
|---|---|---|---|---|---|
| A: glass, without the pacing patch | 13.8 | 80.3 ms | 51.7 ms | 12 ms | 42 ms |
| B: glass, with it | 16.6 | 60.5 ms | 46.9 ms | 10 ms | 39 ms |
| C: no glass, with it | **48.9** | 20.2 ms | 11.1 ms | 3 ms | 7 ms |
| D: as E, without the pacing patch | 28.8 | 40.3 ms | 14.6 ms | 7 ms | 8 ms |
| E: no glass, an opaque shade, with it | **48.9** | 20.2 ms | 10.5 ms | 3 ms | 7 ms |

D and E have the settings above. C had Denial's default for the shade.

The panel shows 49.57 pictures per second. The two parts are medians of their own, so they
do not add up exactly.

**It takes both: no glass, and the pacing patch.** Either one alone stays below 30 frames.

**The glass is the larger cost.** Four fifths of its time is the GPU: Denial draws a second,
full-screen layer with four samples per pixel (104 MB with its depth buffer) and blurs
what is behind it. Without glass none of that is there.

**Single long frames are rarer and not gone.** In C, 8 of 45 seconds had a frame of more
than 20 ms, the worst 67 ms; in E 7 of 45, the worst 51 ms. With glass every second had one, the worst 144 ms. Some wait
for the processor (up to 37 ms) and some for the GPU (up to 48 ms). The cause is not known.

### The pacing patch

`draw-when-the-flip-returns-a-buffer.patch` is for a pool of two buffers. One is on the
screen and the other waits for its flip. Denial's clock ticks in that time, finds no
buffer, and the frame waits for the next tick. The patch starts it when the flip gives the
buffer back.

**On the tablet, without glass, it takes 28.8 frames per second to 48.9** (D and E, which
differ only in the patch). With glass it gave little, 13.8 to 16.6, because those frames
are too long anyway. So a pool of two buffers needs the patch.

A virtual machine whose display has the vendor driver's traits shows the same, and why
(without glass, `tests/gpu/pacing.nix`):

| Display | Denial | Frames per second |
|---|---|---|
| Two buffers, flips without a time | without the patch | 26.9 |
| The same | with it | 43 to 47 |
| Three buffers, flips without a time | without | 47.7 |
| Two buffers, mainline's flips | without | 35.9 |
| The same | with | 45.8 |
| Three buffers, mainline's flips | without | 45.6 |

So the pool of two is what halves the rate, and not the missing times
(`physical_presentations=0`), the refused realtime priorities (refused in every row) or a
slow processor.

### On mainline

One trial with [linux-perpetua](perpetua.md) 7.3.7, the settings and the patches of E, the
same finger, the panel dark, 102 s (2026-12-24): **46.7 frames per second**, 20.2 ms from
frame to frame. A frame takes 13.2 ms: 5.3 ms of the processor, then 7.3 ms of the GPU. One in
20 takes more than 22.2 ms. No GPU fault. The GPU stays at 384 MHz there, its lowest clock,
and three buffers fit. Not tried with the 7.3.6 kernel.

- **With glass it should not work.** B needed 39 ms of the GPU on 4.14, where the clock can
  go up to 800 MHz. B's clock was not logged.
- Three buffers do not need the pacing patch. After a switch of the virtual terminal
  Denial has two for a while, and then it helps.

### A third buffer

A third buffer on 4.14 is possible in theory: `drm_kms_helper.fbdev_emulation=0` on the
kernel's command line gives the console's buffer back, and the panel then has no text
console. Not tried.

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
| **On the tablet, 4.14:** 48.9 frames per second without glass and with the pacing patch; 28.8 without the patch, 16.6 with glass. The GPU stays at 384 MHz | five trials with the same finger, nobody watching | "Frame rate" |
| A shade that can be read, with the settings above | a virtual machine: 1 of 255 steps of the home screen's brightness is left in the shade, 53 with Denial's default | `shade` |
| **On the tablet, 4.14:** `gpu-path-check` passes all 14 steps, 3.19 ms for a full frame. Denial 0.7.5 shows its first frame within 7 s and runs for 190 s without a GPU fault. Touch works. sway comes back | a trial with a person watching, once | `trial` |
| The pacing patch doubles the rate with two buffers | a virtual machine | `pacing-vendor-kernel`, `pacing-mainline` |
| `jingpad-denial-trial` brings sway back when Denial's time is over, and when `gpu-path-check` crashes, when Denial ends, hangs or shows no frame, or when the trial is stopped or killed. After a crash of the kernel the logs are on the disk | a virtual machine with the vendor display's traits and systemd 262 | `trial` |
| The same trial with arm64 programs: Denial 0.7.5 with our patch, from its first frame to the return of sway | an emulated arm64 machine, once; the first frame took 298 s there | by hand |
| `gpu-path-check` passes from the first step to the last | the virtual machines | all of them |
| All 31 vendor libraries load through our libhybris, with nothing else of Android there | an arm64 computer | `tests/gpu/vendor-libraries.nix` |
| The vendor's EGL opens a display for our GBM device, and ends with error `0x3001` and no crash, because that computer has no such GPU | the same | the same |
| The EGL layer: functions, extensions, fences, errors | arm64, with a small stand-in for the vendor's library | `tests/gpu/android` |
| The libraries come out of the stock system, and a wrong image gives an error | the stock ROM 1.0.0002.011 | by hand |
| The service `jingpad-gpu`: libraries, links, driver, and an error for each that is missing | a sandbox with stand-ins for the driver | by hand |

Not proven, because it needs the tablet:

- how the shell feels under a real finger without glass
- Denial for longer than two minutes on a mainline kernel
- the import of the buffers of client programs into the GPU
- more than 190 seconds at a time

In the virtual machine, `--software` took 39 ms for a frame of the shell, the slowest 50
ms (5 frames, 4 processors of a computer). The tablet will be slower.

## First trial on the tablet

`jingpad-denial-trial` does all of it. As root, over SSH, with the present session on
tty1:

```sh
jingpad-denial-trial start --for 180
jingpad-denial-trial start --for 60 --swipe   # measure the frame rate, nobody has to touch
```

1. It opens the GPU, and stops here when a device is missing. The session goes on.
2. It keeps the tablet from going to sleep, hides the sound devices, and ends the session
   on tty1.
3. It runs `gpu-path-check`: this GPU, these libraries and the display's memory, without
   a compositor. As root: 4.14 lets only the display's master or root export a buffer. **This is the most useful minute.** When a step fails, the trial ends.
4. It starts Denial on tty1 with settings of its own: no lock, no dark screen, portrait.
5. It looks for the first frame (60 s), takes a picture of the screen, writes the logs to
   the disk, and asks Denial every 5 s whether it is there.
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
| `trial.log` | the steps, and at the end the frames per second, the time of processor and GPU, and the GPU's clocks |
| `denial.log`, after a crash `denial-first.log` | the lines below |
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
| `source="drm_feedback"` | a frame was on the display | fences: `could not export the required Flutter native fence` |

| Likely failure, most likely first | Next step |
|---|---|
| a crash inside a vendor library | `coredumpctl debug`. The thread pointer hazard above is the first suspect: compare with `gpu-path-check`, which has other thread variables |
| the 4.14 display driver refuses Denial's first commit | the same trial on mainline, whose driver we know better |
| the picture is there, and wrong or torn | `--flutter-offscreen-blit` for `deniald`: Flutter draws into the GPU's own memory first |
| programs show nothing | their buffers do not import. `LIBGL_ALWAYS_SOFTWARE=1` for the program uses shared memory |
| frames are slow | the end of `trial.log`: is the time in the processor or in the GPU, and at which clock? Is the glass off? |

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

## Sound on the vendor's kernel

**Do not let a sound server run on 4.14.** Denial asks for PulseAudio, PipeWire starts,
and WirePlumber opens every stream of the card to see what it can do. The vendor's
driver answers one of them (`FE_DAI_ID_FM_CAPTURE_AP`) with a bus error, and the kernel
panics. That happened in the third trial, 20 s after the first frame. Every program that
may open the device can do it.

The trial hides `/dev/snd`. For a session that stays, take the streams away from
everybody but root, in the system's configuration:

```nix
services.udev.packages = [
  (pkgs.writeTextDir "lib/udev/rules.d/72-no-sound.rules" ''
    SUBSYSTEM=="sound", KERNEL=="pcm*", TAG-="uaccess", GROUP="root", MODE="0600"
  '')
];
```

| Way | Protects against | Cost |
|---|---|---|
| **This rule** | every program of the user | no sound. It must be in a file before number 73, so `services.udev.extraRules` is too late |
| A WirePlumber rule that turns the card off | WirePlumber only | no sound, and any other program can still open that stream |
| `services.pipewire.enable = false` | sound servers only | the same |

The rule is tested in a virtual machine with another sound card, not on the tablet.
Which streams are safe is not known: the panic came at the first bad one. The real fix is
in the vendor's kernel: leave that stream out of the card. The mainline kernel here has
none of this, because its sound card is another driver and off by default.

## Licences

| Part | Licence |
|---|---|
| Everything in `pkgs/gpu` that is not named below | MIT, as the repository |
| libhybris | Apache 2.0, with parts under BSD, MIT and LGPL 2.1 |
| Our patches to libhybris | as the file that each one changes |
| Android headers, fetched and not copied | Apache 2.0 |
| The patch for Denial | GPL 3.0 or later, as Denial's compositor |
| The vendor's libraries and firmware | closed; not here. They come from your own tablet |
