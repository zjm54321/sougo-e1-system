if meson.is_cross_build()
  adbd_source = run_command(python, '-c',
    'import os,sys; print(os.environ.get("SOGOU_ADBD_SOURCE") or (os.environ.get("SOGOU_WORK_DIR") or sys.argv[1]+"/.work")+"/adbd")',
    meson.project_source_root(), check: true).stdout().strip()
  adbd_cxx = run_command(python, '-c',
    'import os; print(os.environ.get("SOGOU_AARCH64_CXX") or "aarch64-unknown-linux-musl-clang++")',
    check: true).stdout().strip()
  adbd_strip = find_program('llvm-strip', 'strip')
  adbd = custom_target('adbd-functionfs',
    output: ['adbd', 'adbd-licenses.txt'],
    command: [python, files('build.py'), '--source', adbd_source,
      '--output', '@OUTPUT0@', '--cc', cc.cmd_array()[0], '--cxx', adbd_cxx,
      '--strip', adbd_strip, '--profile', profile],
    depend_files: files('build.py', 'prepare.py', 'vendor.json', '../../sources.lock'),
    install: true, install_dir: ['bin', 'share/licenses/adbd'])
  package_targets += [adbd]
endif
