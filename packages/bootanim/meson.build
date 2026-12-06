bootanim = executable('sogou-bootanim', 'sogou_bootanim.c', c_args: strict_c,
  dependencies: zlib, install: true, install_dir: '.', install_rpath: install_rpath,
  build_rpath: host_zlib_rpath)
package_targets += [bootanim]
if host_tests
  bootanim_host = executable('bootanim-host-player', 'sogou_bootanim.c',
    c_args: strict_c + ['-DBOOTANIM_HOST_TEST'], dependencies: zlib,
    build_rpath: host_zlib_rpath)
  test('bootanim-host', python, args: [files('test_host.py'), bootanim_host.full_path()],
    depends: bootanim_host, timeout: 60)
endif
