# SnowBridge

Paravirtual OpenGL/OpenCL for Mac OS X 10.6 Snow Leopard and 10.7 Lion guests in QEMU/KVM on Linux: guest GL and CL run
on the host GPU. See `DESIGN.md`. Guest and protocol code comes from
[Virtual Intel Mac](https://github.com/nfzerox/VirtualIntelMacOnAppleSilicon) (MIT). Work in progress: see the "Open"
sections in `docs/`.

## Requirements
x86_64 Linux with KVM, Nix with flakes, a GPU with desktop OpenGL (developed on NVIDIA 620 / RTX 4090; Mesa works in the
executor tests). Guests are 1-2 vCPUs, 4 GB RAM by default.

## Quick start
```
nix run .#sl        # Snow Leopard in a window
nix run .#lion      # Lion
```
Both need an **installed guest disk** at `./guest/images/<sl|lion>.qcow2` or `~/.local/share/snowbridge/<sl|lion>.qcow2`
(or `DISK=/path`). No Apple software is distributed here.

Shut down from the guest's Apple menu. Closing the window (or Machine > Quit) powers the VM off. The first boot of a new
state directory takes a little longer; verbose boot text is shown before the desktop.

### Guest disks
1. Install from your own media (`guest/mac/README.md`: `mk-installers.py`, then `INSTALL=1`).
2. In the guest create an administrator user (scripts default to `kiloscale`; else set `GUEST_USER`), enable
   *System Preferences > Sharing > Remote Login*, and allow that user passwordless `sudo`.
3. Boot it (`nix run .#sl`) and install the guest graphics payload once, then reboot the guest:
   ```
   nix run .#install-payload -- --os sl      # or --os lion; SSH_KEY=... to avoid the password prompt
   ```
   It replaces Apple's `GLEngine` (keeping a backup; `--uninstall` restores it) and adds `VMsvga2GA.plugin`. The kernel
   extensions are injected by OpenCore at boot and are not written to the disk.

4. Optional: OpenCL on the host GPU. Until this step the guest keeps Apple's CPU OpenCL.
   The guest framework is built here with a cross toolchain that needs **your own 10.6.3 install DVD image** for the
   SDK (`SB_SL_DVD=/path/to/image`) and clones `cctools-port` from GitHub on first use:
   ```
   nix develop -c guest/opencl/build.sh                  # -> guest/work/opencl/{OpenCL-10.6,OpenCL-10.7,cltest}
   # with the guest booted (nix run .#sl):
   nix develop -c env OS=sl SSH_PORT=2222 REBOOT=1 guest/opencl/install.sh install    # lion: OS=lion SSH_PORT=2223
   ```
   It keeps Apple's binary as `OpenCL.apple` and rebuilds the dyld shared cache (a few minutes). `install.sh status` /
   `uninstall` check or revert. It uses the ssh key `guest/work/ssh/id_rsa`, user `kiloscale` and passwordless sudo.
   To check: copy `guest/work/opencl/cltest` into the guest and run `arch -x86_64 ./cltest -g -b` (and `-i386`).

### Options (environment variables)
| | |
|---|---|
| `RES=1920x1200` | resolution (default 1280x800, max 2560x1600) |
| `MEM=4G` `SMP=2` | guest memory / CPUs (SL 10.6.3 panics with 4) |
| `DISK=` `SNOWBRIDGE_STATE=` | disk image / directory for NVRAM, boot image, sockets |
| `EPHEMERAL=1` | discard all disk writes |
| `SSH_PORT=` | host port for guest ssh (sl 2222, lion 2223, localhost only) |
| `DISPLAY_OPT=sdl` / `none` | another QEMU display / headless (VNC unix socket in the state directory) |
| `GL_LIB=` | run without the host GL/CL executor |
| `SNOWBRIDGE_GL_DEVICE=mesa` | choose the host GPU for the executor (`docs/executor.md`) |

## Development
`nix develop`, `scripts/qemu-dev.sh` (QEMU), `scripts/build-host.sh` (executor), `guest/mac/run.sh` (boot with all knobs),
tests under `tests/`. Notes per component: `docs/device.md`, `docs/executor.md`.
