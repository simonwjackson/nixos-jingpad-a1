# jingpad-gpu-run finds the devices by driver, in any order, and lets the
# caller's own settings win.
{ runCommand, gpu }:
runCommand "jingpad-gpu-run-test" { nativeBuildInputs = [ gpu.run ]; } ''
  card() { # NAME DRIVER
    mkdir -p "drivers/$2" "devices/$1/device"
    ln -s "$PWD/drivers/$2" "devices/$1/device/driver"
  }
  card card0 pvrsrvkm
  card renderD128 pvrsrvkm
  card card1 sprd-drm-drv
  card card1-DSI-1 sprd-drm-drv
  export SYSFS_DRM=$PWD/devices

  expect() { # FILE LINE
    grep -qxF -- "$2" "$1" || { echo "no \"$2\" in:"; cat "$1"; exit 1; }
  }
  jingpad-gpu-run --print > gpu
  expect gpu DENIAL_DRM_DEVICE=/dev/dri/card1
  expect gpu DENIAL_RENDER_DEVICE=/dev/dri/renderD128
  expect gpu DENIAL_NO_VULKAN=1
  expect gpu LIBEGL=/vendor/lib64/egl/libEGL_POWERVR_ROGUE.so
  backends=$(grep ^GBM_BACKENDS_PATH= gpu | cut -d= -f2 | cut -d: -f1)
  test -e "$backends/sprd_gbm.so" -a -e "$backends/pvr_gbm.so"
  test -e "$(grep ^__EGL_VENDOR gpu | cut -d= -f2)"
  test -e "$(grep ^HYBRIS_LD_LIBRARY_PATH= gpu | cut -d= -f2 | cut -d: -f1)/libion.so"

  jingpad-gpu-run --software --print > software 2> warning
  expect software DENIAL_RENDER_DEVICE=/dev/dri/card1
  expect software GBM_ALWAYS_SOFTWARE=1
  ! grep -q -e ^GBM_BACKENDS_PATH -e ^LIBEGL software
  grep -q CONFIG_UDMABUF warning

  DENIAL_PLANES=on jingpad-gpu-run --print > own
  expect own DENIAL_PLANES=on
  test "$(jingpad-gpu-run sh -c 'echo "$DENIAL_DRM_DEVICE $1"' - argument)" = "/dev/dri/card1 argument"

  rm -r devices/renderD128
  ! jingpad-gpu-run true 2> error
  grep -q jingpad-gpu.service error
  touch $out
''
