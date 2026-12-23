# shellcheck shell=bash
# jingpad-gpu-files: take the vendor's GPU libraries out of the stock system.
#
#   jingpad-gpu-files SUPER TARGET
#
# SUPER is the partition "super" of the tablet (/dev/disk/by-partlabel/super)
# or a raw image of it. It is only read, and not mounted. TARGET gets the
# files of android-files.sha256 as system/lib64 and vendor/lib64, all of them
# or none. When they are there already, nothing happens.
#
# default.nix puts the path of the list in place of the mark.

if [ $# != 2 ]; then
  echo "usage: jingpad-gpu-files SUPER TARGET" >&2
  exit 2
fi
super=$1
target=$2
hashes=@hashes@

good() { (cd "$1" 2> /dev/null && sha256sum --check --status "$hashes"); }
if good "$target"; then exit 0; fi

# Where the volumes start in "super", in bytes, on the stock ROM
# 1.0.0002.011. The hashes tell when that is not so.
system="$super?offset=$((2048 * 512))"
vendor="$super?offset=$((4552704 * 512))"

mkdir -p "$(dirname "$target")"
work=$(mktemp -d "$target.XXXXXX")
trap 'rm -rf "$work"' EXIT
mkdir "$work/files"

# Android keeps its C library in a zip file with a file system in it, and
# links to it from /system/lib64.
runtime=$work/runtime.img
debugfs -R "dump /system/apex/com.android.runtime.release.apex $work/apex" "$system" 2> /dev/null
unzip -p "$work/apex" apex_payload.img > "$runtime"

while read -r _ file; do
  mkdir -p "$work/files/$(dirname "$file")"
  case $file in
    system/lib64/libc.so | system/lib64/libdl.so | system/lib64/libm.so)
      from="/lib64/bionic/${file##*/}" volume=$runtime ;;
    system/*) from=/$file volume=$system ;;
    vendor/*) from=${file#vendor} volume=$vendor ;;
  esac
  # debugfs succeeds always. The hashes decide.
  debugfs -R "dump $from $work/files/$file" "$volume" 2> /dev/null
done < "$hashes"

if ! (cd "$work/files" && sha256sum --check --quiet "$hashes"); then
  echo "jingpad-gpu-files: $super does not have the libraries of the stock ROM 1.0.0002.011" >&2
  exit 1
fi
chmod -R u=rwX,go=rX "$work/files"
rm -rf "$target"
mv "$work/files" "$target"
echo "$(wc -l < "$hashes") files in $target"
