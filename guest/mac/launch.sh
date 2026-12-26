#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# `nix run .#sl` / `.#lion`: boot a guest on the SnowBridge device in a window.  QEMU, GL_LIB, OVMF_FD and
# SNOWBRIDGE_SRC come from the flake.  State (disk, NVRAM, ESP, sockets): $SNOWBRIDGE_STATE, else ./guest/images
# if it holds the disk, else ~/.local/share/snowbridge.  All run.sh knobs apply (RES, MEM, SMP, DISK, EPHEMERAL ...).
set -euo pipefail
OSNAME=$1
STATE=${SNOWBRIDGE_STATE:-}
if [ -z "$STATE" ]; then
  if [ -f "$PWD/guest/images/$OSNAME.qcow2" ]; then STATE=$PWD/guest/images
  else STATE=${XDG_DATA_HOME:-$HOME/.local/share}/snowbridge; fi
fi
mkdir -p "$STATE"
DISK=${DISK:-$STATE/$OSNAME.qcow2}
if [ ! -f "$DISK" ] && [ "${INSTALL:-0}" != 1 ]; then
  echo "no guest disk at $DISK" >&2
  echo "Put an installed Mac OS X disk there (or set DISK=), see README.md 'Guest disks'." >&2
  exit 1
fi
export OSNAME DISK SNOWBRIDGE_STATE=$STATE SNOWBRIDGE_CACHE=${XDG_CACHE_HOME:-$HOME/.cache}/snowbridge
# zoom-to-fit=off: open the window at the guest's size (QEMU otherwise scales into its initial 640x480 window because
# this device accepts window-size hints); View > Zoom To Fit turns scaling back on.
# SB_GL_PRESENT=1 (experimental): zero-copy presentation of the guest's GPU frames.  GL scanout needs a Wayland window:
# QEMU's gtk,gl=on aborts on X11 with NVIDIA (docs/device.md), so there the frames are read back into a plain window.
if [ "${SB_GL_PRESENT:-0}" = 1 ]; then
  export EXTRA="${EXTRA:-} -global vmware-svga.gl-present=on"
  if [ -z "${DISPLAY_OPT:-}" ]; then
    if [ -n "${WAYLAND_DISPLAY:-}" ] && [[ ${GDK_BACKEND:-wayland} == wayland* ]]; then
      DISPLAY_OPT=gtk,gl=on,zoom-to-fit=off
      echo "SnowBridge: gl-present: Wayland window with GL scanout." >&2
    else
      echo "SnowBridge: gl-present: not a Wayland session: no GL window (QEMU gtk,gl=on aborts on X11); reading frames back." >&2
    fi
  fi
fi
export DISPLAY_OPT=${DISPLAY_OPT:-gtk,zoom-to-fit=off}
if [ "$DISPLAY_OPT" = none ]; then export VNC=${VNC-unix}; else export VNC=${VNC-}; fi
echo "SnowBridge: $OSNAME, disk $DISK; ssh: port ${SSH_PORT:-$([ "$OSNAME" = sl ] && echo 2222 || echo 2223)} on 127.0.0.1." >&2
echo "Shut down from the guest's Apple menu; closing the window powers the VM off." >&2
exec bash "$SNOWBRIDGE_SRC/guest/mac/run.sh"
