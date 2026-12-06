app_module = shared_module('app', files('app_settings.c', 'page_storage_battery.c',
  'page_sound_display.c', 'page_system_about.c', 'page_network_conn.c'),
  name_prefix: '', include_directories: ui_inc, c_args: ui_c + strict_c,
  link_with: m3, dependencies: libm, install: true,
  install_dir: 'apps' / app_id, install_rpath: install_rpath,
  override_options: shared_options)
package_targets += [app_module]
configure_file(input: 'manifest.json', output: 'manifest.json', copy: true)
install_data('manifest.json', install_dir: 'apps' / app_id)
