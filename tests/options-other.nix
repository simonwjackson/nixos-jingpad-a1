# Every part of the module that has a switch, switched the other way.
{
  hardware.jingpad-a1 = {
    boot.partition = "boot";
    trial.enable = false;
    usbGadget.enable = false;
    usbGadget.serialLogin = true;
    panel.maxLevel = 10;
    wireless.enable = false;
    gpu.enable = true;
    gpu.androidFiles = "/var/lib/other";
    denial.enable = true;
    denial.user = "nixos";
    denial.settings.power.idleDpmsTimeoutSeconds = 120;
    sensorHub.enable = true;
    sensorHub.rotateSwayOf = "nixos";
  };
}
