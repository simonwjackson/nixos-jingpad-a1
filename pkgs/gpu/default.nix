# The JingPad's graphics path (docs/graphics.md): what lets a normal Linux
# compositor draw with the tablet's PowerVR GPU and show the result on its
# display controller.
{ pkgs }:
{
  gbm-dumb = pkgs.callPackage ./gbm-dumb { };
}
