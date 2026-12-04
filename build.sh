#!/bin/bash
# One-shot build for the XVR301-04G3 mainline Stage-1 image.
# Produces _new_sys/bin/{Program.mainline.bin,uImage.mainline,zImage.mainline,*.dtb,busybox,manifest.mainline.json}.
#
# NOTE: the firmware directory name contains a space, which Kbuild cannot handle,
# so heavy build trees live under a space-free BUILD_ROOT (default: a sibling
# 'm6-build' dir). Override with: M6_BUILD_ROOT=/path/without/spaces ./build.sh
set -euo pipefail
base=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
mkdir -p "$base/logs"
python3 "$base/scripts/build.py" 2>&1 | tee "$base/logs/build.log"
python3 "$base/scripts/verify_build.py" 2>&1 | tee "$base/logs/verify.log"
echo
echo "Artifacts: $base/bin/   (see docs/FLASHING.md to install over U-Boot)"
