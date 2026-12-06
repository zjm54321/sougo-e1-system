app_module = shared_module('app', 'app_presenter.c', name_prefix: '', include_directories: ui_inc,
  c_args: ui_c + strict_c, link_with: m3, dependencies: libm,
  install: true, install_dir: 'apps' / app_id, install_rpath: install_rpath,
  override_options: shared_options)
package_targets += [app_module]
configure_file(input: 'manifest.json', output: 'manifest.json', copy: true)
install_data('manifest.json', install_dir: 'apps' / app_id)
