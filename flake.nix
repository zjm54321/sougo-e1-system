{
  description = "E1 native Cargo checks and LLVM/musl firmware outputs";
  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";
    linux-rockchip = { url = "github:rockchip-linux/kernel/develop-6.1"; flake = false; };
    u-boot = { url = "github:u-boot/u-boot/master"; flake = false; };
    umtprd = { url = "github:viveris/uMTP-Responder/master"; flake = false; };
    adbd = { url = "github:happyme531/standalone-linux-adbd"; flake = false; };
    odas = { url = "github:introlab/odas/master"; flake = false; };
  };
  outputs = inputs@{ self, nixpkgs, ... }:
    let
      systems = [ "x86_64-linux" "aarch64-linux" ];
      each = nixpkgs.lib.genAttrs systems;
      make = system:
        let
          pkgs = import nixpkgs { inherit system; };
          lib = pkgs.lib;
          llvm = pkgs.llvmPackages_latest;
          cross = import nixpkgs {
            localSystem = system;
            crossSystem = { config = "aarch64-unknown-linux-musl"; useLLVM = true; };
          };
          targetLlvm = cross.llvmPackages_latest;
          src = lib.cleanSource self;
          uiPackage = "system-ui";
          modelArtifacts = map (model: {
            inherit (model) filename;
            source = pkgs.fetchurl { inherit (model) url; hash = model.sha256; };
          }) (builtins.fromJSON (builtins.readFile ./crates/rec-core/models.json)).models;
          models = pkgs.runCommandNoCC "e1-models" {} (
            ''mkdir -p "$out"'' + "\n" + lib.concatMapStringsSep "\n" (model:
              ''cp ${model.source} "$out/${model.filename}"''
            ) modelArtifacts
          );
          native = pkgs.rustPlatform.buildRustPackage {
            pname = "e1-workspace";
            version = "0.1.0";
            inherit src;
            cargoLock.lockFile = ./Cargo.lock;
            cargoLock.allowBuiltinFetchGit = true;
            stdenv = llvm.stdenv;
            nativeBuildInputs = [ pkgs.pkg-config ];
            buildInputs = [ pkgs.fontconfig pkgs.freetype ];
            nativeCheckInputs = [ pkgs.flac ];
            cargoBuildFlags = [ "--workspace" ];
            cargoTestFlags = [ "--workspace" ];
            doCheck = true;
            E1_MODEL_DIR = models;
          };
          xtask = native.overrideAttrs {
            pname = "e1-xtask";
            cargoBuildFlags = [ "-p" "xtask" ];
            cargoTestFlags = [ "-p" "xtask" ];
          };
          apps = cross.rustPlatform.buildRustPackage {
            pname = "e1-applications-aarch64";
            version = "0.1.0";
            inherit src;
            cargoLock.lockFile = ./Cargo.lock;
            cargoLock.allowBuiltinFetchGit = true;
            nativeBuildInputs = [ pkgs.pkg-config ];
            buildInputs = [ cross.fontconfig cross.freetype ];
            cargoBuildFlags = [
              "--workspace" "--exclude" "xtask" "--no-default-features"
              "--features" "rec-core/all-native-denoisers,${uiPackage}/fbdev"
            ];
            doCheck = false;
            CARGO_PROFILE_RELEASE_LTO = "thin";
          };
          umtprd = cross.stdenv.mkDerivation {
            pname = "e1-umtprd"; version = "locked"; src = inputs.umtprd;
            makeFlags = [ "CC=${cross.stdenv.cc.targetPrefix}cc" ];
            installPhase = ''mkdir -p "$out/bin"; install -m755 umtprd "$out/bin/umtprd"'';
          };
          odas = cross.stdenv.mkDerivation {
            pname = "e1-odas"; version = "locked"; src = inputs.odas;
            nativeBuildInputs = [ pkgs.cmake pkgs.pkg-config ];
            buildInputs = [ cross.alsa-lib cross.fftwFloat cross.libconfig ];
            installPhase = ''mkdir -p "$out/bin"; install -m755 bin/odaslive "$out/bin/odas"'';
          };
          adbd = cross.stdenv.mkDerivation {
            pname = "e1-adbd"; version = "locked"; src = inputs.adbd;
            nativeBuildInputs = [ pkgs.cmake pkgs.ninja pkgs.pkg-config ];
            buildInputs = [ cross.openssl cross.zstd cross.lz4 cross.libusb1 ];
            postUnpack = lib.concatMapStringsSep "\n" (vendor:
              let source = pkgs.fetchgit {
                inherit (vendor) url rev;
                hash = vendor.hash;
              }; in ''
                mkdir -p "$sourceRoot/${vendor.path}"
                cp -a ${source}/. "$sourceRoot/${vendor.path}/"
                chmod -R u+w "$sourceRoot/${vendor.path}"
              ''
            ) (builtins.fromJSON (builtins.readFile ./packages/adbd/vendor.json));
            postPatch = ''
              perl -0777 -i -pe '
                s/    bool is_usb = false;.*?(?=    LOG\(INFO\) << "adbd started";)/    if (access(USB_FFS_ADB_EP0, F_OK) != 0) {\n        PLOG(FATAL) << "FunctionFS endpoint missing";\n    }\n    usb_init();\n\n/s
                  or die "adbd USB-only patch context missing";
              ' vendor/adb/daemon/main.cpp
            '';
            cmakeFlags = [
              "-DANDROID_TOOLS_BUILD_ADBD_ONLY=ON" "-DANDROID_TOOLS_ADBD_USB=ON"
              "-DANDROID_TOOLS_ADBD_FULLY_STATIC=OFF" "-DANDROID_TOOLS_USE_BUNDLED_FMT=ON"
            ];
            installPhase = ''mkdir -p "$out/bin"; install -m755 vendor/adbd "$out/bin/adbd"'';
          };
          packages = pkgs.symlinkJoin {
            name = "e1-packages-aarch64";
            paths = [ apps umtprd adbd odas ];
            postBuild = ''
              mkdir -p "$out/share/e1"
              cp ${./board/rk3308-e1.toml} "$out/share/e1/board.toml"
              ln -s ${models} "$out/share/e1/models"
            '';
          };
          muslSysroot = pkgs.runCommandNoCC "e1-musl-libc-crt" {} ''
            mkdir -p "$out"
            ln -s ${lib.getDev cross.musl}/include "$out/include"
            ln -s ${lib.getLib cross.musl}/lib "$out/lib"
          '';
          llvmResource = pkgs.runCommandNoCC "e1-target-llvm-resource" {} ''
            mkdir -p "$out/lib"
            ln -s ${llvm.clang-unwrapped.lib}/lib/clang/${lib.versions.major llvm.llvm.version}/include "$out/include"
            cp -a ${targetLlvm.compiler-rt}/lib/. "$out/lib/"
          '';
          llvmRuntime = pkgs.symlinkJoin {
            name = "e1-target-llvm-runtime";
            paths = [ targetLlvm.libcxx targetLlvm.libunwind targetLlvm.compiler-rt ];
          };
          shell = (pkgs.mkShell.override { stdenv = pkgs.stdenvNoCC; }) {
            packages = with pkgs; [
              rustc cargo llvm.clang llvm.lld llvm.llvm just flac pkg-config fontconfig freetype dotnet-sdk
              dtc swig openssl rauc e2fsprogs erofs-utils fakeroot apk-tools curl git bc
              bison flex perl gnumake zstd cpio ubootTools cmake ninja alsa-lib lz4 kmod patch util-linux
            ];
            CARGO = "${pkgs.cargo}/bin/cargo"; RUSTC = "${pkgs.rustc}/bin/rustc";
            CC = "${llvm.clang}/bin/clang"; CXX = "${llvm.clang}/bin/clang++";
            CLANG = "${llvm.clang}/bin/clang"; LLD = "${llvm.lld}/bin/ld.lld";
            LLVM_AR = "${llvm.llvm}/bin/llvm-ar"; LLVM_OBJCOPY = "${llvm.llvm}/bin/llvm-objcopy";
            E1_MUSL_SYSROOT = muslSysroot;
            E1_LLVM_RESOURCE_DIR = llvmResource;
            E1_LLVM_RUNTIME_LIB = "${llvmRuntime}/lib";
            E1_LIBCXX_INCLUDE = "${lib.getDev targetLlvm.libcxx}/include/c++/v1";
            E1_KERNEL_SRC = inputs.linux-rockchip; E1_UBOOT_SRC = inputs.u-boot;
            E1_UMTPRD_SRC = inputs.umtprd; E1_ADBD_SRC = inputs.adbd; E1_ODAS_SRC = inputs.odas;
            E1_MODEL_DIR = models;
            NIX_DONT_SET_RPATH = "1"; NIX_LDFLAGS = ""; NIX_LDFLAGS_FOR_TARGET = "";
          };
        in { inherit native xtask packages shell; };
    in {
      checks = each (system: { workspace-tests = (make system).native; });
      packages = each (system: {
        xtask = (make system).xtask;
        packages-aarch64 = (make system).packages;
        default = (make system).packages;
      });
      devShells = each (system: { default = (make system).shell; });
    };
}
