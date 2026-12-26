#!/usr/bin/env bash
# Private app-test VM (tests/guest-gl). Frozen QEMU + executor copies, own overlay/vars/ESP/QMP, ssh 2293 (sl) / 2294 (lion).
#   tests/guest-gl/vm.sh snap     copy the current QEMU binary and libsnowbridge-host.so to guest/work/apps/snap/
#   tests/guest-gl/vm.sh run      boot (inside nix develop). OS=sl|lion RES=WxH (default 1280x800: firmware mode + panel) EVENT_SCANOUT=0|1 GPU_PRESENT=1
#   tests/guest-gl/vm.sh ssh ...  |  tests/guest-gl/vm.sh scp src... kiloscale@127.0.0.1:dest
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
W=${APPS_DIR:-$ROOT/guest/work/apps}; SNAP=${SNAP:-$W/snap}; OSN=${OS:-sl}   # APPS_DIR / SNAP: private copies for concurrent users
mkdir -p "$SNAP"
PORT=${SSH_PORT:-$([ "$OSN" = sl ] && echo 2293 || echo 2294)}
case ${1:-run} in
snap)
    cp "$ROOT/.build/qemu-build/qemu-system-x86_64" "$SNAP/qemu"
    # Executor: built from committed HEAD (others edit the working tree). SNAP_TREE=work builds a private copy
    # of the current working tree instead (label results with it).
    rm -rf "$W/head-src"; mkdir -p "$W/head-src"
    if [ "${SNAP_TREE:-head}" = work ]; then
        (cd "$ROOT" && tar -c --exclude=.build --exclude=guest DESIGN.md flake.nix scripts src third_party) | tar -x -C "$W/head-src"
        echo "working tree of $(git -C "$ROOT" log -1 --format=%h), $(date +%T)" >"$SNAP/COMMIT"
    else
        git -C "$ROOT" archive HEAD | tar -x -C "$W/head-src"
        git -C "$ROOT" log -1 --format='%h %s' >"$SNAP/COMMIT"
    fi
    bash "$W/head-src/scripts/build-host.sh" >"$W/head-build.log" 2>&1
    cp "$W/head-src/.build/host/libsnowbridge-host.so" "$SNAP/libsnowbridge-host.so"
    (cd "$SNAP" && sha256sum qemu libsnowbridge-host.so | tee SHA256SUMS; cat COMMIT) ;;
ssh)  shift; SSH_PORT=$PORT exec "$ROOT/guest/opencl/ssh.sh" "$@" ;;
scp)  shift; SSH_PORT=$PORT exec "$ROOT/guest/opencl/ssh.sh" scp "$@" ;;
run)
    : "${OVMF_FD:?run inside nix develop}"
    DISK=${DISK:-$W/$OSN.qcow2}; VARS=$W/OVMF_VARS-$OSN.fd; ESP=$W/esp-$OSN.img
    [ -f "$DISK" ] || cp --reflink=auto "$ROOT/guest/work/cl/$OSN.qcow2" "$DISK"   # OpenCL + GL payload already installed
    [ -f "$VARS" ] || { cp "$ROOT/guest/work/cl/OVMF_VARS-$OSN.fd" "$VARS"; chmod u+w "$VARS"; }
    # ESP is rebuilt each boot (same recipe as guest/mac/run.sh, incl. the firmware resolution)
    RES=${RES:-1280x800}; PANEL_W=${RES%x*}; PANEL_H=${RES#*x}
    python3 "$ROOT/guest/mac/build-esp.py" --os "$OSN" $([ "${VIM:-1}" = 1 ] && echo --vim) --resolution "${PANEL_W}x${PANEL_H}@32" --output "$ESP" --timeout 3 ${GPU_PRESENT:+--gpu-presentation} >"$W/esp-$OSN.log" 2>&1
    [ "$OSN" = sl ] && export VIM_PASSTHROUGH_OPENGL_MAX_VRAM_MB=${VIM_PASSTHROUGH_OPENGL_MAX_VRAM_MB:-2047}
    svga="vmware-svga,addr=0x4,passthrough-opengl-bridge=on,vgamem_mb=512,passthrough-opengl-panel-width=$PANEL_W,passthrough-opengl-panel-height=$PANEL_H,gl-library=$SNAP/libsnowbridge-host.so"
    [ "${EVENT_SCANOUT:-0}" = 1 ] && svga+=",event-scanout=on"
    svga+="${SVGA_EXTRA:+,$SVGA_EXTRA}"   # e.g. SVGA_EXTRA=gl-present=on
    video=("$svga"); [ "${VIM:-1}" = 1 ] || video=("VGA,addr=0x1")   # VIM=0: stock VGA, no VIM kexts (control)
    rm -f "$W/$OSN.qmp" "$W/$OSN.vnc"
    exec systemd-run --user --scope --quiet -p MemoryMax=8G -p MemorySwapMax=0 --unit="apps-vm-$OSN-$$" "$SNAP/qemu" \
      -L "$ROOT/.build/qemu-build/pc-bios" -L "$ROOT/.build/qemu-src/pc-bios" \
      -enable-kvm -machine q35,accel=kvm -cpu Penryn,vendor=GenuineIntel,+invtsc,vmware-cpuid-freq=on,kvm=on \
      -smp "${SMP:-$([ "$OSN" = lion ] && echo 1 || echo 2)}" -m "${MEM:-4G}" \
      -global ICH9-LPC.acpi-pci-hotplug-with-bridge-support=off \
      -device isa-applesmc,osk="ourhardworkbythesewordsguardedpleasedontsteal(c)AppleComputerInc" -smbios type=2 \
      -drive if=pflash,format=raw,readonly=on,file="$OVMF_FD/OVMF_CODE.fd" -drive if=pflash,format=raw,file="$VARS" \
      -drive if=none,id=esp,format=raw,file="$ESP" -device nvme,drive=esp,serial=SBFIRMWAREESP,bootindex=0,addr=0x7 \
      -drive if=none,id=hd0,format=qcow2,file="$DISK",discard=unmap -device ide-hd,drive=hd0,bus=ide.1,bootindex=1 \
      -device usb-ehci,id=ehci,addr=0x2 -device usb-kbd,bus=ehci.0 -device usb-tablet,bus=ehci.0 \
      -netdev user,id=n0,hostfwd=tcp:127.0.0.1:$PORT-:22 -device e1000-82545em,netdev=n0,addr=0x3 \
      -qmp unix:"$W/$OSN.qmp",server,nowait -monitor none -serial file:"$W/$OSN.serial.log" \
      -vga none -device "${video[0]}" -vnc unix:"$W/$OSN.vnc" -display "${DISPLAY_OPT:-none}" ;;
*) sed -n '2,8p' "$0"; exit 2 ;;
esac
