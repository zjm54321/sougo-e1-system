minimal = executable('sogou-minimal', 'sogou_minimal.c', c_args: strict_c,
  install: true, install_dir: '.', install_rpath: install_rpath)
package_targets += [minimal]
if host_tests
  minimal_host = executable('minimal-host-test', 'test-host.c', c_args: strict_c)
  test('minimal-host', python, args: [files('test_host.py'), minimal_host.full_path()],
    depends: minimal_host, env: test_env, timeout: 60)
endif
