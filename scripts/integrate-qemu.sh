#!/usr/bin/env bash
# Drop the SnowBridge device (VIM's modified vmware-svga) into a QEMU 11.1.x source tree.
# usage: integrate-qemu.sh <qemu-src-dir> <snowbridge-src-dir> [copy|symlink]
# Stock hw/display/vmware_vga.c is kept once as vmware_vga.c.stock.
set -euo pipefail
Q=$1; S=$2; MODE=${3:-copy}
D="$Q/hw/display"
[ -e "$D/vmware_vga.c.stock" ] || cp -L "$D/vmware_vga.c" "$D/vmware_vga.c.stock"
place() { # src dst
  rm -f "$2"
  if [ "$MODE" = symlink ]; then ln -s "$(realpath "$1")" "$2"; else cp "$1" "$2"; chmod u+w "$2"; fi
}
for f in vmware_vga.c vmware_passthrough_opengl.inc vmware_passthrough_opengl_notify.inc \
         vmware_passthrough_opengl_transport.h vim-vram-memory.h \
         sb-present.h sb-present-probe.h sb_present_gl.inc; do
  place "$S/device/$f" "$D/$f"
done
mkdir -p "$Q/include/hw/display"
for f in "$S"/device/include/hw/display/*.h; do place "$f" "$Q/include/hw/display/$(basename "$f")"; done
# trace event used by the VIM cursor code, absent from stock 11.1.2
grep -q '^vmware_cursor_define' "$D/trace-events" || \
  sed -i '/^vmware_update_rect_delayed_flush/a vmware_cursor_define(uint32_t w, uint32_t h, uint32_t hot_x, uint32_t hot_y) "%dx%d hotspot %d,%d"' "$D/trace-events"
