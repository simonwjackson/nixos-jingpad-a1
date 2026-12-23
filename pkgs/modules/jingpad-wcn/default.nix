# Wi-Fi and Bluetooth: the driver of the SC2355 ("Marlin3") on PCIe (./README.md).
# sleep = the hooks for system sleep, only for the kernel variant "sleep".
{
  mkModule,
  sleep ? false,
}:
mkModule {
  name = "jingpad_wcn";
  src = ./src;
  build = ''
    mkdir module
    cp *.[ch] *.inc Kbuild module/
    kmake M="$PWD/module" W=1 KCFLAGS=-Werror ${if sleep then "WCN_SLEEP=y" else ""} modules
  '';
  check = ''
    info | grep -q 'parmtype=daily:bool'
    ${if sleep then "" else "! "}info | grep -q 'parmtype=sleep_d3hot:bool'
  '';
}
