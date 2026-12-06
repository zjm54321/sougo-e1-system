alpine_inputs = run_command(python, list_inputs,
  meson.current_source_dir(), check: true).stdout().strip().split('\n')
alpine_helpers = build_helpers + files('../../tools/build/make_ext4.py')
rootfs_build = custom_target('rootfs-firmware',
  output: 'rootfs.stamp',
  command: [python, files('build_rootfs.py'), '--profile', profile,
    '--meson-build-dir', meson.project_build_root(), '--stamp', '@OUTPUT@'],
  depend_files: alpine_inputs + alpine_helpers + files('../keys/rauc-ca.cert.pem',
    '../../bsp/uboot/patches/0002-sogou-e1-rauc-ab-and-redundant-env.patch',
    '../../bsp/assets/boot_logo/boot_anim.sba'),
  depends: package_targets + [kernel_build],
  env: firmware_env, build_by_default: false, console: true)
alias_target('rootfs', rootfs_build)

# Key preparation is explicit, never an implicit side effect of a firmware build.
rauc_keys = custom_target('rauc-keys',
  output: 'rauc-keys.stamp',
  command: [python, files('prepare_rauc_keys.py'), '--stamp', '@OUTPUT@'],
  depend_files: alpine_helpers, env: firmware_env,
  build_by_default: false, build_always_stale: true, console: true)

ota_build = custom_target('ota-firmware',
  output: 'ota.stamp',
  command: [python, files('pack_ota.py'), '--profile', profile, '--ota-only', '--stamp', '@OUTPUT@'],
  depend_files: alpine_inputs + alpine_helpers + files('../keys/rauc-release.cert.pem',
    '../../tools/flasher/gen_gpt_ab.py', '../../tools/flasher/gen_gpt.py'),
  depends: [kernel_build, uboot_build, rootfs_build],
  env: firmware_env, build_by_default: false, console: true)
alias_target('ota', ota_build)
