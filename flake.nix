{
  description = "SnowBridge: paravirtual OpenGL/OpenCL QEMU device for Mac OS X 10.6/10.7 guests on Linux hosts";

  inputs = {
    nixpkgs.url = "https://channels.nixos.org/nixpkgs-unstable/nixexprs.tar.zst";
  };

  outputs = { self, nixpkgs }:
    let
      system = "x86_64-linux";
      pkgs = import nixpkgs { inherit system; config.allowUnfree = true; };
      lib = pkgs.lib;

      hostDeps = with pkgs; [ libglvnd libGL libGLU mesa libgbm ocl-icd opencl-headers libplist vulkan-headers vulkan-loader ];

      devPython = pkgs.python3.withPackages (ps: with ps; [ pillow pytest ]);

      src = paths: lib.fileset.toSource { root = ./.; fileset = lib.fileset.unions paths; };

      # QEMU with the SnowBridge vmware-svga (src/device) in place of the stock one
      qemu = (pkgs.qemu.override {
        hostCpuTargets = [ "x86_64-softmmu" ];
        # NixOS with services.pipewire.jack puts its own libjack in LD_LIBRARY_PATH; it replaces the one QEMU was
        # linked with and QEMU dies at startup (undefined symbol pw_thread_loop_set_thread_utils).
        jackSupport = false;
      }).overrideAttrs (old: {
        pname = "qemu-snowbridge";
        postPatch = (old.postPatch or "") + ''
          bash ${./scripts/integrate-qemu.sh} . ${./src} copy
        '';
        doCheck = false;
      });

      # the in-process GL/CL executor the device dlopens
      executor = pkgs.stdenv.mkDerivation {
        pname = "snowbridge-host";
        version = self.shortRev or self.dirtyShortRev or "dev";
        src = src [ ./scripts/build-host.sh ./src/host ./src/device/sb-present.h ./third_party/vim ];
        nativeBuildInputs = with pkgs; [ pkg-config python3 ];
        buildInputs = hostDeps;
        dontConfigure = true;
        buildPhase = "IN_NIX_SHELL=1 bash scripts/build-host.sh";
        installPhase = "install -Dm755 .build/host/libsnowbridge-host.so $out/lib/libsnowbridge-host.so";
      };

      # what a boot needs at run time: scripts, OpenCore inputs and the guest payload
      guestSrc = src [ ./guest/mac ./guest/common ./guest/toolchain/patch-gl-reentrant-lock.py ./guest/kext/prebuilt ./third_party/vim/prebuilt ];
      openCore = pkgs.fetchurl {
        url = "https://github.com/acidanthera/OpenCorePkg/releases/download/1.0.8/OpenCore-1.0.8-RELEASE.zip";
        sha256 = "2011e8b7216ecb2645d97ea710df965947edd406846e92050b9bc4190be6d27b";
      };
      hfsPlus = pkgs.fetchurl {
        url = "https://raw.githubusercontent.com/acidanthera/OcBinaryData/c97da35bc2e0f3905c70a99c9e0ff22435cbf0a7/Drivers/HfsPlusLegacy.efi";
        sha256 = "a7185433aacf677268ccfd339b8adc27fa07f19149500a78d08bf79670c82c37";
      };
      launcher = os: pkgs.writeShellApplication {
        name = "snowbridge-${os}";
        runtimeInputs = [ qemu pkgs.python3 pkgs.dosfstools pkgs.mtools pkgs.coreutils ];
        text = ''
          # Everything here carries its own rpaths. NixOS' session LD_LIBRARY_PATH (pipewire-jack, gnome-shell) mixes
          # foreign library versions into QEMU, which then aborts at startup.
          unset LD_LIBRARY_PATH LD_PRELOAD
          export SNOWBRIDGE_SRC=${guestSrc}
          export QEMU=''${QEMU:-${qemu}/bin/qemu-system-x86_64}
          export GL_LIB=''${GL_LIB-${executor}/lib/libsnowbridge-host.so}
          export OVMF_FD=${pkgs.OVMF.fd}/FV
          export SNOWBRIDGE_OPENCORE_ZIP=${openCore}
          export SNOWBRIDGE_HFSPLUS=${hfsPlus}
          export GDK_BACKEND=''${GDK_BACKEND:-wayland,x11}
          exec bash ${guestSrc}/guest/mac/launch.sh ${os}
        '';
      };
      installPayload = pkgs.writeShellApplication {
        name = "snowbridge-install-payload";
        runtimeInputs = [ pkgs.python3 pkgs.openssh ];
        text = ''exec python3 ${guestSrc}/guest/mac/install-payload.py "$@"'';
      };
      app = drv: { type = "app"; program = lib.getExe drv; };
    in {
      packages.${system} = {
        inherit qemu executor;
        sl = launcher "sl";
        lion = launcher "lion";
        install-payload = installPayload;
        default = launcher "sl";
      };
      apps.${system} = {
        sl = app (launcher "sl");
        lion = app (launcher "lion");
        install-payload = app installPayload;
        default = app (launcher "sl");
      };

      devShells.${system}.default = pkgs.mkShell {
        inputsFrom = [ pkgs.qemu ];
        packages = with pkgs; hostDeps ++ [
          meson ninja pkg-config gcc gdb
          mesa-demos clinfo llvmPackages.clang-unwrapped llvmPackages.llvm llvmPackages.lld
          _7zz cpio ripgrep
          devPython
          # guest tooling
          OVMF.fd dmg2img xar p7zip mtools dosfstools acpica-tools libisoburn
          cdrkit qemu-utils socat
          rizin binutils file sshpass ffmpeg
        ];
        OVMF_FD = "${pkgs.OVMF.fd}/FV";
        QEMU_SRC_TARBALL = "${pkgs.qemu.src}";
        shellHook = ''
          export SNOWBRIDGE_ROOT=$PWD
        '';
      };
    };
}
