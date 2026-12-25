#!/usr/bin/env bash
# Install (or remove) the SnowBridge OpenCL.framework replacement in a running 10.6/10.7 guest over ssh.
#   guest/opencl/install.sh install     replace /System/Library/Frameworks/OpenCL.framework/Versions/A/OpenCL
#   guest/opencl/install.sh uninstall   put Apple's original back
#   guest/opencl/install.sh status
# Env: OS=sl|lion  SSH_PORT  (see guest/opencl/ssh.sh; default = the private test VM), NO_CACHE=1 skips the
#      dyld shared cache rebuild, REBOOT=1 reboots the guest afterwards.
# What happens in the guest (all under sudo, the account has NOPASSWD):
#   Versions/A/OpenCL.apple   untouched copy of Apple's binary (kept forever, used by `uninstall`)
#   Versions/A/OpenCS         Apple's binary with its install name changed to .../OpenCS (same length, patched
#                             on the host with cctools install_name_tool). Our OpenCL dlopen()s it for the stock
#                             CPU OpenCL, and on 10.7+ re-exports Apple's _gcl* symbols from it.
#   Versions/A/OpenCL         our fat (x86_64 + i386) binary: OpenCL-10.6 on 10.6.x, OpenCL-10.7 on 10.7.x
#   /var/db/dyld/dyld_shared_cache_{x86_64,i386} rebuilt with `update_dyld_shared_cache -force`, because the
#   framework is part of the shared cache; stale caches would keep serving Apple's code. A reboot (or at least
#   newly started processes) is needed to use the new cache.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
SSH="$ROOT/guest/opencl/ssh.sh"
BIN=${SB_OPENCL_OUT:-$ROOT/guest/work/opencl}
FW=/System/Library/Frameworks/OpenCL.framework/Versions/A
cmd=${1:-status}
vers=$($SSH sw_vers -productVersion | tr -d '\r')
case $vers in
    10.6*) variant=10.6 ;;
    10.7*) variant=10.7 ;;
    *) echo "unsupported guest OS $vers" >&2; exit 1 ;;
esac
echo "guest: Mac OS X $vers -> OpenCL-$variant"

is_ours() { [ "$($SSH "grep -c -a PassthroughOpenCL $FW/OpenCL || true" | tr -d '\r')" != 0 ]; }

rebuild_cache() {
    [ "${NO_CACHE:-0}" = 1 ] && { echo "skipping dyld cache rebuild (NO_CACHE=1)"; return; }
    echo "rebuilding dyld shared cache (takes a few minutes)..."
    $SSH "sudo update_dyld_shared_cache -force 2>&1 | tail -25"
    $SSH "ls -la /var/db/dyld/ | grep -i shared"
}

case $cmd in
status)
    $SSH "ls -la $FW/ | grep -i 'OpenC'; file $FW/OpenCL" || true
    if is_ours; then echo "installed: SnowBridge OpenCL"; else echo "installed: Apple original"; fi ;;
install)
    [ -f "$BIN/OpenCL-$variant" ] || { echo "build first: guest/opencl/build.sh" >&2; exit 1; }
    . "${SB_TOOLCHAIN:-$ROOT/.build/toolchain}/env.sh"
    tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
    if ! $SSH "test -f $FW/OpenCL.apple"; then
        if is_ours; then echo "OpenCL is ours but no OpenCL.apple backup exists; refusing" >&2; exit 1; fi
        echo "backing up Apple's OpenCL as OpenCL.apple"
        $SSH "sudo cp -p $FW/OpenCL $FW/OpenCL.apple"
    fi
    $SSH scp "kiloscale@127.0.0.1:$FW/OpenCL.apple" "$tmp/OpenCS" 2>/dev/null || \
        { $SSH "cp $FW/OpenCL.apple /tmp/OpenCL.apple.copy"; $SSH scp "kiloscale@127.0.0.1:/tmp/OpenCL.apple.copy" "$tmp/OpenCS"; }
    # fat Apple binary: change LC_ID_DYLIB OpenCL -> OpenCS (identical length, fits the header padding)
    sb-install_name_tool -id "$FW/OpenCS" "$tmp/OpenCS"
    $SSH scp "$tmp/OpenCS" "$BIN/OpenCL-$variant" "kiloscale@127.0.0.1:/tmp/"
    $SSH "sudo cp /tmp/OpenCS $FW/OpenCS && sudo cp /tmp/OpenCL-$variant $FW/OpenCL.new && \
          sudo chown root:wheel $FW/OpenCS $FW/OpenCL.new && sudo chmod 755 $FW/OpenCS $FW/OpenCL.new && \
          sudo mv $FW/OpenCL.new $FW/OpenCL && rm -f /tmp/OpenCS /tmp/OpenCL-$variant /tmp/OpenCL.apple.copy"
    $SSH "ls -la $FW/ | grep -i 'OpenC'; file $FW/OpenCL $FW/OpenCS"
    rebuild_cache
    [ "${REBOOT:-0}" = 1 ] && $SSH "sudo shutdown -r now" || echo "reboot the guest (or start new processes) to use the new cache" ;;
uninstall)
    $SSH "test -f $FW/OpenCL.apple" || { echo "no OpenCL.apple backup: nothing to restore" >&2; exit 1; }
    $SSH "sudo cp -p $FW/OpenCL.apple $FW/OpenCL && sudo rm -f $FW/OpenCS"
    rebuild_cache ;;
*) sed -n '2,12p' "$0"; exit 2 ;;
esac
