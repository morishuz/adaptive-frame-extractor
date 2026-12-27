#!/usr/bin/env bash
# Build FFmpeg's CUDA filters with Clang. Leave the shared vcpkg checkout intact.
set -euo pipefail
vcpkg=${1:?pass the vcpkg checkout}
overlay=${2:?pass a new overlay directory}
baseline=$(python3 -c 'import json; print(json.load(open("vcpkg.json"))["builtin-baseline"])')
if ! git -C "$vcpkg" cat-file -e "$baseline:ports/ffmpeg"; then
  git -C "$vcpkg" fetch --depth=1 origin "$baseline"
fi
mkdir -p "$overlay"
mkdir "$overlay/ffmpeg"
git -C "$vcpkg" archive "$baseline:ports/ffmpeg" | tar -x -C "$overlay/ffmpeg"

# nvcodec alone enables NVDEC. vcpkg disables compiler autodetection.
port="$overlay/ffmpeg/portfile.cmake"
grep -q -- '--enable-cuda --enable-nvenc' "$port" || {
  echo "Review the FFmpeg nvcodec options in the new vcpkg baseline" >&2
  exit 1
}
sed -i.bak 's/--enable-cuda --enable-nvenc/--enable-cuda --enable-cuda-llvm --nvcc=clang-18 --enable-nvenc/' "$port"
mv "$port.bak" "$overlay/portfile.original"
