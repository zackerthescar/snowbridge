#!/usr/bin/env bash
# Private OpenCL test VM (agent "opencl"): own qcow2 overlay of the read-only base image, own OVMF vars,
# ESP copy, QMP socket and ssh port. Headless, one VM at a time, 8G memory cap (systemd scope).
#   OS=sl|lion          guest (default sl)
#   VIM=0|1             0: stock VGA + stock QEMU (OpenCL falls back to Apple's CPU OpenCL)
#                       1: SnowBridge vmware-svga + passthrough bridge (needs the device's QEMU and ESP, see $VIM_ESP)
#   SSH_PORT (2290 sl / 2291 lion)   QMP=guest/work/cl/<os>.qmp   MEM=4G   SMP (sl 2, lion 1)   GL_LIB=executor .so
#   RESET=1             throw the overlay away first (back to the clean base image)
# Files: guest/work/cl/{<os>.qcow2,OVMF_VARS-<os>.fd,esp-<os>.img,<os>.qmp,<os>.serial.log,<os>.pid}
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OSN=${OS:-sl}
W=$ROOT/guest/work/cl; mkdir -p "$W"
BASE=$ROOT/guest/images/base/$OSN.qcow2
DISK=$W/$OSN.qcow2
: "${OVMF_FD:?run inside nix develop}"
[ "${RESET:-0}" = 1 ] && rm -f "$DISK"
[ -f "$DISK" ] || qemu-img create -q -f qcow2 -b "$BASE" -F qcow2 "$DISK"
if [ "${VIM:-0}" = 1 ]; then
    QEMU=${QEMU:-$ROOT/.build/qemu-build/qemu-system-x86_64}; SRC_ESP=${VIM_ESP:-$ROOT/guest/images/opencore-$OSN-vim.img}
else
    QEMU=${QEMU:-qemu-system-x86_64}; SRC_ESP=${STOCK_ESP:-$ROOT/guest/images/opencore-$OSN.img}
fi
ESP=$W/esp-$OSN-vim$VIM.img
[ -f "$ESP" ] || cp --reflink=auto "$SRC_ESP" "$ESP"
VARS=$W/OVMF_VARS-$OSN.fd
[ -f "$VARS" ] || { cp "${SRC_VARS:-$ROOT/guest/images/OVMF_VARS-$OSN.fd}" "$VARS"; chmod u+w "$VARS"; }
QMP=${QMP:-$W/$OSN.qmp}
SSH_PORT=${SSH_PORT:-$([ "$OSN" = sl ] && echo 2290 || echo 2291)}
SMP=${SMP:-$([ "$OSN" = lion ] && echo 1 || echo 2)}
OSK="ourhardworkbythesewordsguardedpleasedontsteal(c)AppleComputerInc"
args=(
  -enable-kvm -machine q35,accel=kvm
  -cpu Penryn,vendor=GenuineIntel,+invtsc,vmware-cpuid-freq=on,kvm=on
  -smp "$SMP",cores="$SMP" -m "${MEM:-4G}"
  -global ICH9-LPC.acpi-pci-hotplug-with-bridge-support=off
  -device isa-applesmc,osk="$OSK" -smbios type=2
  -drive if=pflash,format=raw,readonly=on,file="$OVMF_FD/OVMF_CODE.fd"
  -drive if=pflash,format=raw,file="$VARS"
  -drive if=none,id=esp,format=raw,file="$ESP" -device ide-hd,drive=esp,bus=ide.0,bootindex=0
  -drive if=none,id=hd0,format=qcow2,file="$DISK",discard=unmap -device ide-hd,drive=hd0,bus=ide.1,bootindex=1
  -device usb-ehci,id=ehci,addr=0x2 -device usb-kbd,bus=ehci.0 -device usb-tablet,bus=ehci.0
  -netdev user,id=n0,hostfwd=tcp:127.0.0.1:$SSH_PORT-:22 -device e1000-82545em,netdev=n0,addr=0x3
  -qmp unix:"$QMP",server,nowait -monitor none -serial "file:$W/$OSN.serial.log"
  -pidfile "$W/$OSN.pid" -display none
)
if [ "${VIM:-0}" = 1 ]; then
    GL_LIB=${GL_LIB-$(for c in "$ROOT/.build/host/libsnowbridge-host.so"; do [ -f "$c" ] && echo "$c"; done)}
    svga="vmware-svga,addr=0x4,passthrough-opengl-bridge=on,vgamem_mb=512,passthrough-opengl-panel-width=1280,passthrough-opengl-panel-height=800"
    [ -n "$GL_LIB" ] && svga+=",gl-library=$GL_LIB"
    args+=(-vga none -device "$svga")
else
    args+=(-vga none -device VGA,addr=0x1)
fi
# shellcheck disable=SC2206
args+=(${EXTRA:-})
echo "$QEMU ${args[*]}" >&2
exec systemd-run --user --scope --quiet -p MemoryMax="${MEMORY_MAX:-8G}" -p MemorySwapMax=0 --unit="cl-vm-$OSN-$$" "$QEMU" "${args[@]}"
