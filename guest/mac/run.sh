#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Boot a Mac OS X guest under QEMU/KVM + OVMF + OpenCore.  Use via run-sl.sh / run-lion.sh.
#
#   OSNAME=sl|lion         (set by wrappers)
#   INSTALL=1              attach the installer disk(s)
#   PCI slots are pinned (EHCI 0x2, e1000 0x3, vmware-svga 0x4 [VGA 0x1 with VIM=0]).
#   VIM=1 (default)        SnowBridge device only: .build/qemu-build QEMU, ESP with VIM's VMsvga2 kexts injected
#                          (opencore-<os>-vim.img), `-device vmware-svga,passthrough-opengl-bridge=on,vgamem_mb=512`.
#   GL_LIB=path            executor .so (default .build/host/libsnowbridge-host.so if present; GL_LIB= disables)
#   GPU_PRESENT=1          ESP with VIM's AccelCaps=15 + GPU presentation (default: CPU-primary publication, AccelCaps 11)
#   VGAMEM_MB=512 PANEL_W=1280 PANEL_H=800 EVENT_SCANOUT=1
#   VIM=0                  stock `-device VGA` + stock QEMU (control)
#   MEM=4G SMP=2 DISK=path VNC=:7 (unix socket if VNC=unix) HEADLESS=1 (default)
#   BOOT_ARGS="..."        override OpenCore boot-args (default "-v keepsyms=1 debug=0x100 arch=<ARCH>")
#   PICKER_TIMEOUT=N       OpenCore picker timeout in s (default 3 = auto-boot default entry; 0 with INSTALL=1)
#   MEMORY_MAX=8G NO_SCOPE=1  QEMU runs under `systemd-run --user --scope -p MemoryMax=8G -p MemorySwapMax=0`
#   EPHEMERAL=1            run with -snapshot: nothing is written to the disk images (collect.sh default)
#   REBUILD_ESP=0          reuse the existing ESP image instead of regenerating it
#   SNAP=name              start with -loadvm name (qcow2 internal snapshot)
#   EXTRA="..."            extra qemu args
# Runtime files: guest/images/<os>.qcow2, OVMF_VARS-<os>.fd, QMP socket guest/images/<os>.qmp
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
IMG=${SNOWBRIDGE_STATE:-$ROOT/guest/images}   # disks, NVRAM, ESPs, sockets, serial log
OSNAME=${OSNAME:?}
: "${OVMF_FD:?run inside nix develop}"
MEM=${MEM:-4G}; SMP=${SMP:-$([ "${INSTALL:-0}" = 1 ] && [ "$OSNAME" = lion ] && echo 1 || echo 2)}  # SL 10.6.3 panics with 4; the Lion installer hangs with 2
DISK=${DISK:-$IMG/$OSNAME.qcow2}
VARS=$IMG/OVMF_VARS-$OSNAME.fd
QMP=${QMP:-$IMG/$OSNAME.qmp}
OSK="ourhardworkbythesewordsguardedpleasedontsteal(c)AppleComputerInc"

# SnowBridge device (VIM's vmware-svga) is the default; VIM=0 boots the stock VGA + stock QEMU as a control.
if [ "${VIM:-1}" = 1 ]; then
    QEMU=${QEMU:-$ROOT/.build/qemu-build/qemu-system-x86_64}
    ESP=$IMG/opencore-$OSNAME-vim.img
    # RES=WxH: firmware (OpenCore GOP) mode the guest starts in + panel the device advertises (max 2560x1600)
    if [ -n "${RES:-}" ]; then PANEL_W=${RES%x*}; PANEL_H=${RES#*x}; fi
    PANEL_W=${PANEL_W:-1280}; PANEL_H=${PANEL_H:-800}
    VIMARG="--vim --resolution ${PANEL_W}x${PANEL_H}@32"
else
    QEMU=${QEMU:-qemu-system-x86_64}
    ESP=$IMG/opencore-$OSNAME.img
    VIMARG=
fi
# only the default configuration may use the default image path (other tools copy it)
if [ -n "${GPU_PRESENT:-}${BOOT_ARGS:-}${PICKER_TIMEOUT:-}${SB_ACCEL_KEXT:-}${SB_TABLET_FIX:-}" ] || [ "${ARCH:-x86_64}" != x86_64 ] || [ "${INSTALL:-0}" = 1 ] \
   || [ "${PANEL_W:-1280}x${PANEL_H:-800}" != 1280x800 ]; then ESP=${ESP%.img}-custom.img; fi
python3 "$HERE/build-esp.py" --os "$OSNAME" -o "$ESP" $([ "${REBUILD_ESP:-1}" = 0 ] && echo --check) ${VIMARG:+$VIMARG}${GPU_PRESENT:+ --gpu-presentation} ${BOOT_ARGS:+--boot-args "$BOOT_ARGS"} --timeout "${PICKER_TIMEOUT:-$([ "${INSTALL:-0}" = 1 ] && echo 0 || echo 3)}" $([ "${ARCH:-x86_64}" = i386 ] && echo --arch32)
[ -f "$DISK" ] || qemu-img create -f qcow2 "$DISK" 60G
[ -f "$VARS" ] || cp "$OVMF_FD/OVMF_VARS.fd" "$VARS" && chmod u+w "$VARS"

# The OpenCore ESP is firmware-only: as NVMe (OVMF has a driver, 10.6/10.7 have none; virtio-blk made ExitBootServices fail) it is invisible to the guest, so
# macOS never shows "The disk you inserted was not readable".  VIM=0 keeps the old ide-hd.
if [ "${VIM:-1}" = 1 ] && [ "${ESP_VIRTIO:-1}" = 1 ]; then ESP_DEV="nvme,drive=esp,serial=SBFIRMWAREESP,bootindex=0,addr=0x7"
else ESP_DEV="ide-hd,drive=esp,bus=ide.0,bootindex=0"; fi
args=(
  -enable-kvm -machine q35,accel=kvm
  -cpu Penryn,vendor=GenuineIntel,+invtsc,vmware-cpuid-freq=on,kvm=on${CPU_EXTRA:-}
  -smp "$SMP",cores="$SMP" -m "$MEM"
  -global ICH9-LPC.acpi-pci-hotplug-with-bridge-support=off
  -device isa-applesmc,osk="$OSK"
  -smbios type=2
  -drive if=pflash,format=raw,readonly=on,file="$OVMF_FD/OVMF_CODE.fd"
  -drive if=pflash,format=raw,file="$VARS"
  -drive if=none,id=esp,format=raw,file="$ESP"
  -device "$ESP_DEV"
  -drive if=none,id=hd0,format=qcow2,file="$DISK",discard=unmap
  -device ide-hd,drive=hd0,bus=ide.1,bootindex=1
  -device usb-ehci,id=ehci,addr=0x2 -device usb-kbd,bus=ehci.0 -device usb-tablet,bus=ehci.0
  -netdev user,id=n0,hostfwd=tcp:127.0.0.1:${SSH_PORT:-$(case $OSNAME in sl) echo 2222;; lion) echo 2223;; *) echo 2224;; esac)}-:22 -device e1000-82545em,netdev=n0,addr=0x3
  -qmp unix:"$QMP",server,nowait
  -monitor none -serial "${SERIAL:-file:$IMG/$OSNAME.serial.log}"
)
if [ "${INSTALL:-0}" = 1 ]; then
  case $OSNAME in
    sl) args+=(-drive if=none,id=inst,format=raw,file="$IMG/sl-install.gpt.img",snapshot=on
               -device ide-hd,drive=inst,bus=ide.2,bootindex=2) ;;
    sierra) args+=(-drive if=none,id=inst,format=raw,file="$IMG/sierra-install.raw",snapshot=on
                   -device ide-hd,drive=inst,bus=ide.2,bootindex=2) ;;
    lion) args+=(-drive if=none,id=inst,format=raw,file="$IMG/lion-base.gpt.img",snapshot=on
                 -device ide-hd,drive=inst,bus=ide.2,bootindex=2
                 -drive if=none,id=esd,format=raw,file="$IMG/lion-esd.gpt.img",snapshot=on
                 -device ide-hd,drive=esd,bus=ide.3) ;;
  esac
fi
if [ "${VIM:-1}" = 1 ]; then
  # Reference: VIMSession.m ("-vga vmware", vmware-svga.passthrough-opengl-bridge=on, vgamem_mb=512, panel w/h/scale).
  # GL_LIB = in-process executor (ABI 2); empty => no executor, the guest sees no GL stream (2D only).
  GL_LIB=${GL_LIB-$(for c in "$ROOT/.build/host/libsnowbridge-host.so"; do [ -f "$c" ] && echo "$c"; done)}
  # RES=WxH: OpenCore/GOP firmware mode (what the guest starts in) and the panel the device advertises (<=2560x1600)
  svga="vmware-svga,addr=${SVGA_ADDR:-0x4},passthrough-opengl-bridge=on,vgamem_mb=${VGAMEM_MB:-512},passthrough-opengl-panel-width=${PANEL_W},passthrough-opengl-panel-height=${PANEL_H}"
  # VIM caps the advertised VRAM for Snow Leopard (its GL compositor converts MB->bytes in 32 bits)
  [ "$OSNAME" = sl ] && [ -n "${VIM_PASSTHROUGH_OPENGL_MAX_VRAM_MB-2047}" ] && export VIM_PASSTHROUGH_OPENGL_MAX_VRAM_MB=${VIM_PASSTHROUGH_OPENGL_MAX_VRAM_MB-2047}
  [ -n "$GL_LIB" ] && svga+=",gl-library=$GL_LIB"
  [ "${EVENT_SCANOUT:-0}" = 1 ] && svga+=",event-scanout=on"
  args+=(-vga none -device "$svga")
else
  args+=(-vga none -device VGA,addr=0x1)
fi
if [ "${EPHEMERAL:-0}" = 1 ]; then args+=(-snapshot); fi   # discard all disk writes (also lets runs coexist with overlays on the same base)
# A headless VM still needs a display listener: with no UI attached QEMU never refreshes the console from the
# SVGA/VGA firmware framebuffer, and VMsvga2 then claims a stale 640x480 "firmware mode". Default: private VNC unix socket.
case "${VNC-unix}" in unix) args+=(-vnc "unix:$IMG/$OSNAME.vnc") ;; "") ;; *) args+=(-vnc "$VNC") ;; esac
args+=(-display "${DISPLAY_OPT:-none}")
[ "${SNAP:-}" ] && args+=(-loadvm "$SNAP")
# shellcheck disable=SC2206
args+=(${EXTRA:-})
echo "$QEMU ${args[*]}" >&2
# Lead's rule: every VM runs in its own memory-capped scope so a runaway QEMU is OOM-killed alone.
if [ "${NO_SCOPE:-0}" != 1 ] && command -v systemd-run >/dev/null; then
  exec systemd-run --user --scope --quiet -p MemoryMax="${MEMORY_MAX:-8G}" -p MemorySwapMax=0 \
       --unit="guestmac-$OSNAME-$$" "$QEMU" "${args[@]}"
fi
exec "$QEMU" "${args[@]}"
