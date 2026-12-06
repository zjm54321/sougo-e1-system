{
  description = "Sogou E1 Tier-2 LLVM 23 environment and Tier-1 Meson packages";
  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";
  inputs.lvgl = {
    url = "github:lvgl/lvgl/933b2352bfec08b231e289546286aa0ef63d5ef8";
    flake = false;
  };
  inputs.rnnoise = {
    url = "github:xiph/rnnoise/904a876dce1f9ab8860c0a5000ed151f9f6eef58";
    flake = false;
  };
  inputs.rnnoiseFix = {
    url = "github:xiph/rnnoise/372f7b4b76cde4ca1ec4605353dd17898a99de38";
    flake = false;
  };
  inputs.umtprd = {
    url = "github:viveris/uMTP-Responder/8f20c6f8d47d1057c9793aa23bd0a678d54084e3";
    flake = false;
  };

  outputs = { self, nixpkgs, lvgl, rnnoise, rnnoiseFix, umtprd }:
    let
      system = "x86_64-linux";
      pkgs = import nixpkgs { inherit system; };
      lib = pkgs.lib;
      cross = pkgs.pkgsCross.aarch64-multiplatform;
      llvm = pkgs.llvmPackages_23;
      python = pkgs.python3.withPackages (p: [ p.pillow p.pyelftools p.setuptools p.numpy p.scipy ]);
      pins = builtins.listToAttrs (map (line:
        let entry = builtins.match "([A-Z0-9_]+)=(.*)" line;
        in { name = builtins.elemAt entry 0; value = builtins.elemAt entry 1; }
      ) (lib.filter (line: builtins.match "([A-Z0-9_]+)=(.*)" line != null)
        (lib.splitString "\n" (builtins.readFile ./sources.lock))));
      rnnoiseModel = pkgs.fetchurl {
        url = pins.RNNOISE_MODEL_URL;
        sha256 = pins.RNNOISE_MODEL_SHA256;
      };
      nixNativeFile = pkgs.writeText "native-nix-clang.ini" ''
        [binaries]
        c = '${llvm.clang}/bin/clang'
        ar = '${llvm.bintools}/bin/ar'
        strip = '${llvm.bintools}/bin/strip'
        pkg-config = '${pkgs.pkg-config}/bin/pkg-config'

        [built-in options]
        c_link_args = ['-fuse-ld=lld', '--ld-path=${llvm.lld}/bin/ld.lld']
      '';
      nixCrossFile = pkgs.writeText "aarch64-nix-clang.ini" ''
        [binaries]
        c = '${cross.llvmPackages_23.stdenv.cc}/bin/aarch64-unknown-linux-gnu-clang'
        ar = '${llvm.bintools}/bin/ar'
        strip = '${llvm.bintools}/bin/strip'
        pkg-config = '${pkgs.pkg-config}/bin/pkg-config'

        [host_machine]
        system = 'linux'
        cpu_family = 'aarch64'
        cpu = 'cortex-a35'
        endian = 'little'

        [properties]
        needs_exe_wrapper = true

        [built-in options]
        c_args = ['-mcpu=cortex-a35', '-isystem', '${cross.zlib.dev}/include', '-isystem', '${cross.alsa-lib.dev}/include']
        c_link_args = ['-mcpu=cortex-a35', '-fuse-ld=lld', '--ld-path=${llvm.lld}/bin/ld.lld', '-L${cross.zlib.out}/lib', '-L${cross.alsa-lib.out}/lib', '-Wl,--dynamic-linker=/lib/ld-linux-aarch64.so.1']
      '';
      tools = with pkgs; [
        llvm.clang llvm.lld llvm.bintools
        cross.llvmPackages_23.stdenv.cc
        stdenv.cc cross.stdenv.cc cross.zlib.dev cross.zlib.out
        alsa-lib.dev cross.alsa-lib.dev cross.alsa-lib.out
        meson ninja just pkg-config python dtc bison flex bc openssl openssl.dev
        # nixpkgs provides U-Boot environment tools via ubootTools, not libubootenv.
        elfutils elfutils.dev gnumake perl e2fsprogs erofs-utils rauc ubootTools
        patchelf file zstd cpio lz4 debootstrap qemu dosfstools parted git curl
        rsync kmod patch squashfsTools autoconf automake libtool gettext
      ];
      crossEnv = ''
        export SOGOU_AARCH64_CC=${cross.llvmPackages_23.stdenv.cc}/bin/aarch64-unknown-linux-gnu-clang
        export SOGOU_AARCH64_ZLIB_INC=${cross.zlib.dev}/include
        export SOGOU_AARCH64_ZLIB_LIB=${cross.zlib.out}/lib
        export SOGOU_AARCH64_ALSA_INC=${cross.alsa-lib.dev}/include
        export SOGOU_AARCH64_ALSA_LIB=${cross.alsa-lib.out}/lib
        export SOGOU_LLVM_VERSION=23
        export SOGOU_MESON_NATIVE_FILE=${nixNativeFile}
        export SOGOU_MESON_CROSS_FILE=${nixCrossFile}
        # Portable Debian staging must not inherit Nix store runtime paths.
        export NIX_DONT_SET_RPATH=1
        export NIX_LDFLAGS=
        export NIX_LDFLAGS_FOR_TARGET=
      '';
      # A sandbox has no Git tag database: use deterministic source-snapshot
      # metadata. Live rootfs/OTA entrypoints use scripts/version.sh instead.
      sourceHash = self.shortRev or self.dirtyShortRev or "unknown";
      sourceDate = builtins.substring 2 6 (self.lastModifiedDate or "19700101000000");
      baseTag = "SE1A.${sourceDate}.001";
      buildId = profile: "${baseTag}-g${sourceHash}-${profile}";
      versionInfo = pkgs.writeTextDir "share/sogou-e1/version.json" (builtins.toJSON {
        base_tag = baseTag;
        git_hash = sourceHash;
        release = buildId "release";
        debug = buildId "debug";
      });
      stagedSources = ''
        cp -R ${lvgl} subprojects/lvgl
        cp -R ${rnnoise} subprojects/rnnoise
        cp -R ${umtprd} subprojects/umtprd
        chmod -R u+w subprojects/lvgl subprojects/rnnoise subprojects/umtprd
        cp -R subprojects/packagefiles/lvgl/. subprojects/lvgl/
        cp -R subprojects/packagefiles/rnnoise/. subprojects/rnnoise/
        cp -R subprojects/packagefiles/umtprd/. subprojects/umtprd/
        # This locked commit is the direct child/compile fix of RNNOISE_REV.
        for name in common.h vec.h vec_avx.h vec_neon.h x86/x86cpu.h; do
          cp "${rnnoiseFix}/src/$name" "subprojects/rnnoise/src/$name"
        done
        tar -xzf ${rnnoiseModel} -C subprojects/rnnoise
        test -s subprojects/rnnoise/src/rnnoise_data.c
      '';
      mesonPackage = { stdenv, targetPkgs, profile, hostTests ? false }:
        stdenv.mkDerivation {
          pname = if hostTests then "sogou-e1-host-tests" else "sogou-e1-packages-aarch64";
          version = buildId profile;
          src = lib.cleanSource self;
          nativeBuildInputs = [
            pkgs.meson pkgs.ninja pkgs.pkg-config pkgs.patchelf llvm.clang llvm.lld llvm.bintools python
          ] ++ lib.optionals (!hostTests) [
            cross.llvmPackages_23.stdenv.cc
          ];
          buildInputs = [ targetPkgs.zlib targetPkgs.alsa-lib ];
          preConfigure = stagedSources;
          mesonFlags = [
            "--native-file=${nixNativeFile}"
            "-Dwrap_mode=nodownload"
            "-Dbuild_id=${buildId profile}"
            "-Dprofile=${profile}"
            "-Denable_host_tests=${lib.boolToString hostTests}"
            "-Denable_asan_ubsan=${lib.boolToString hostTests}"
          ] ++ lib.optional (!hostTests) "--cross-file=${nixCrossFile}";
          doCheck = hostTests;
          enableParallelBuilding = true;
          enableParallelChecking = false;
          # Keep the native Nix store dependency closure and automatic fixups;
          # Debian staging uses `meson install --destdir` directly.
          passthru.buildId = buildId profile;
          meta.platforms = [ stdenv.hostPlatform.system ];
        };
      packagesRelease = mesonPackage {
        # Keep the build stdenv native: target stdenv splicing can bootstrap
        # compiler dependencies. Meson owns the target via the cross file.
        stdenv = pkgs.stdenvNoCC;
        targetPkgs = cross;
        profile = "release";
      };
      packagesDebug = mesonPackage {
        stdenv = pkgs.stdenvNoCC;
        targetPkgs = cross;
        profile = "debug";
      };
      hostTests = mesonPackage {
        stdenv = llvm.stdenv;
        targetPkgs = pkgs;
        profile = "debug";
        hostTests = true;
      };
      envCheck = pkgs.runCommand "sogou-build-env-check" { nativeBuildInputs = tools; } ''
        {
          clang --version
          aarch64-unknown-linux-gnu-clang --version
          meson --version
        } > "$out"
      '';
    in
    assert lvgl.rev == pins.LVGL_REV;
    assert rnnoise.rev == pins.RNNOISE_REV;
    assert rnnoiseFix.rev == pins.RNNOISE_FIX_REV;
    assert umtprd.rev == pins.UMTPRD_REV;
    {
      devShells.${system}.default = pkgs.mkShell {
        packages = tools;
        shellHook = crossEnv;
      };
      packages.${system} = {
        version-info = versionInfo;
        build-env-check = envCheck;
        packages-aarch64 = packagesRelease;
        packages-aarch64-debug = packagesDebug;
        host-tests = hostTests;
        default = packagesRelease;
      };
      checks.${system}.host-tests = hostTests;
    };
}
