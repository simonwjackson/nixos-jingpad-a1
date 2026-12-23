# Every part of the module that has a switch, switched the other way.
{
  hardware.jingpad-a1 = {
    boot.partition = "boot";
    trial.enable = false;
    usbGadget.enable = false;
    usbGadget.serialLogin = true;
    panel.maxLevel = 10;
    wireless.enable = false;
    sensorHub.enable = true;
    sensorHub.rotateSwayOf = "nixos";
  };
}
