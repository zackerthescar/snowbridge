#!/usr/bin/env bash
# A private APPS_DIR for tests/guest-gl/{vm.sh,advance.py} (its path does not match other harnesses' pkill pattern).
# usage: tests/device/devapps.sh sl|lion [extra qemu args...]    -> guest/work/device; disk = copy of the default disk;
# snap/qemu is a wrapper that appends the extra args (e.g. -global vmware-svga.gl-present=on).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd); A=$ROOT/guest/work/device; OSN=$1; shift
mkdir -p "$A/snap"
[ -e "$A/base" ] || ln -s "$ROOT/guest/images/base" "$A/base"      # disks name their backing file relatively
[ -e "$A/bin" ] || ln -s "$ROOT/guest/work/apps/bin" "$A/bin"
[ -f "$A/$OSN.qcow2" ] || cp --reflink=auto "$ROOT/guest/images/$OSN.qcow2" "$A/$OSN.qcow2"
[ -f "$A/OVMF_VARS-$OSN.fd" ] || { cp "$ROOT/guest/images/OVMF_VARS-$OSN.fd" "$A/OVMF_VARS-$OSN.fd"; chmod u+w "$A/OVMF_VARS-$OSN.fd"; }
cp "$ROOT/.build/qemu-build/qemu-system-x86_64" "$A/snap/qemu.real"
cp "$ROOT/.build/host/libsnowbridge-host.so" "$A/snap/lib.built"
printf '#!/bin/sh\nexec "%s" "$@" %s\n' "$A/snap/qemu.real" "$*" >"$A/snap/qemu"
chmod +x "$A/snap/qemu"
(cd "$A/snap" && sha256sum qemu.real lib.built >SHA256SUMS)
