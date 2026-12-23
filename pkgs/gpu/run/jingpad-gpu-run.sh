# shellcheck shell=bash
# jingpad-gpu-run: run a compositor with the tablet's graphics path.
#
#   jingpad-gpu-run PROGRAM [ARGUMENT...]             PowerVR GPU
#   jingpad-gpu-run --software PROGRAM [ARGUMENT...]  Mesa on the processor
#   jingpad-gpu-run --print [--software]              what it would set
#
# --force leaves out the check that the GPU driver is up. A variable that is
# set already keeps its value. docs/graphics.md says what each one is for.
#
# default.nix puts the values for @gbm@, @eglVendor@ and @ion@ here.

mode=gpu
force=
print=
while [ $# -gt 0 ]; do
  case $1 in
    --software) mode=software ;;
    --force) force=1 ;;
    --print) print=1 ;;
    --) shift; break ;;
    -*) echo "jingpad-gpu-run: unknown option $1" >&2; exit 2 ;;
    *) break ;;
  esac
  shift
done
if [ $# = 0 ] && [ -z "$print" ]; then
  echo "usage: jingpad-gpu-run [--software] [--force] PROGRAM [ARGUMENT...]" >&2
  exit 2
fi

names=()
give() { # NAME VALUE
  export "$1=${!1:-$2}"
  names+=("$1")
}

# The first DRM node of a kind (card, renderD) with a kernel driver. The
# numbers change with the order in which the drivers load.
node() { # KIND DRIVER
  local at
  for at in "${SYSFS_DRM:-/sys/class/drm}/$1"*; do
    [[ ${at##*/} =~ ^$1[0-9]+$ ]] || continue
    if [ "$(basename "$(readlink -f "$at/device/driver")")" = "$2" ]; then
      echo "/dev/dri/${at##*/}"
      return
    fi
  done
}

display=$(node card sprd-drm-drv)
gpu=$(node renderD pvrsrvkm)
[ -z "$display" ] || give DENIAL_DRM_DEVICE "$display"
# The shell and its frames in GLES: the vendor's Vulkan is 1.1.
give DENIAL_NO_VULKAN 1
# The display has one plane that takes one buffer layout from one region of
# memory. Client buffers never fit, so do not try them.
give DENIAL_PLANES off

if [ "$mode" = software ]; then
  # Mesa's own GBM on the display device. Not MESA_LOADER_DRIVER_OVERRIDE,
  # which deniald sets for --software-rendering and which is not enough on a
  # device without a render node.
  give GBM_ALWAYS_SOFTWARE 1
  give LIBGL_ALWAYS_SOFTWARE 1
  [ -z "$display" ] || give DENIAL_RENDER_DEVICE "$display"
  if [ ! -w /dev/udmabuf ]; then
    echo "jingpad-gpu-run: no /dev/udmabuf (CONFIG_UDMABUF): Mesa has no native fences, and Denial ends with its first frame" >&2
  fi
else
  if [ -z "$gpu" ] && [ -z "$force" ]; then
    echo "jingpad-gpu-run: no render node from pvrsrvkm. Is the GPU driver loaded (jingpad-gpu.service)?" >&2
    exit 1
  fi
  [ -z "$gpu" ] || give DENIAL_RENDER_DEVICE "$gpu"
  give GBM_BACKENDS_PATH @gbm@/lib/gbm:/run/opengl-driver/lib/gbm
  give __EGL_VENDOR_LIBRARY_FILENAMES @eglVendor@
  # The vendor's own libraries. Android's libEGL.so above them waits for
  # Android's services.
  give LIBEGL /vendor/lib64/egl/libEGL_POWERVR_ROGUE.so
  give LIBGLESV2 /vendor/lib64/egl/libGLESv2_POWERVR_ROGUE.so
  give HYBRIS_EGLPLATFORM null
  libraries=/vendor/lib64:/system/lib64
  # The vendor kernel has ION itself.
  [ -e /dev/ion ] || libraries=@ion@/lib:$libraries
  give HYBRIS_LD_LIBRARY_PATH "$libraries"
fi

if [ -n "$print" ]; then
  for name in "${names[@]}"; do printf '%s=%s\n' "$name" "${!name}"; done
  exit 0
fi
exec "$@"
