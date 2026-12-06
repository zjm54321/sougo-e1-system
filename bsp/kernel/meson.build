kernel_inputs = run_command(python, list_inputs,
  meson.current_source_dir() / 'dts', meson.current_source_dir() / 'config',
  meson.current_source_dir() / 'drivers', meson.project_source_root() / 'bsp/assets/boot_logo',
  check: true).stdout().strip().split('\n')
kernel_build = custom_target('kernel-firmware',
  output: 'kernel.stamp',
  command: [python, files('build.py'), '--stamp', '@OUTPUT@'],
  depend_files: kernel_inputs + build_helpers + files('build.py', 'verify.py',
    '../../sources.lock', '../../system/alpine/prepare_ab_payloads.py'),
  env: firmware_env, build_by_default: false, console: true)
alias_target('kernel', kernel_build)
