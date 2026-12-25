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

      hostDeps = with pkgs; [ libglvnd libGL libGLU mesa libgbm ocl-icd opencl-headers libplist ];

      devPython = pkgs.python3.withPackages (ps: with ps; [ pillow pytest ]);
    in {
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
