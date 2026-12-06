uboot_inputs = run_command(python, list_inputs,
  meson.current_source_dir(), check: true).stdout().strip().split('\n')
uboot_build = custom_target('uboot-firmware',
  output: 'uboot.stamp',
  command: [python, files('build.py'), '--stamp', '@OUTPUT@'],
  depend_files: uboot_inputs + build_helpers + files('../../sources.lock'),
  # The charging verifier consumes the current board DTB and LOADER resource.
  depends: kernel_build,
  env: firmware_env, build_by_default: false, console: true)
alias_target('uboot', uboot_build)
