meson.override_dependency('lvgl-config', declare_dependency(
  include_directories: include_directories('.'),
  compile_args: ['-DLV_CONF_INCLUDE_SIMPLE']))
lvgl_project = subproject('lvgl', default_options: vendor_options +
  ['enable_asan_ubsan=' + get_option('enable_asan_ubsan').to_string()])
lvgl_dep = lvgl_project.get_variable('lvgl_dep')
ui_inc = [include_directories('.', 'include', 'libm3', 'systemui'),
  lvgl_project.get_variable('lvgl_inc')]
ui_c = ['-DLV_CONF_INCLUDE_SIMPLE']
m3 = shared_library('sogou_m3',
  files('libm3/m3_theme.c', 'libm3/hw_hal.c', 'libm3/font_cjk.c'),
  include_directories: ui_inc, c_args: ui_c + strict_c,
  dependencies: [lvgl_dep, libm, threads], install: true, install_dir: 'lib',
  install_rpath: install_rpath, override_options: shared_options)
ui = executable('sogou-m3-ui',
  files('systemui/main.c', 'systemui/shell_screens.c', 'systemui/boot_anim.c'),
  include_directories: ui_inc, c_args: ui_c + strict_c, link_with: m3,
  dependencies: [zlib, libdl, libm, threads], export_dynamic: true,
  install: true, install_dir: '.', install_rpath: install_rpath,
  build_rpath: host_zlib_rpath)
led_haptic = executable('sogou-led-haptic', 'libm3/hw_hal.c', include_directories: ui_inc,
  c_args: ui_c + strict_c + ['-DSOGOU_FEEDBACK_TOOL'],
  link_args: ['-Wl,--gc-sections'],
  dependencies: [libm, threads], install: true, install_dir: '.',
  install_rpath: install_rpath)
package_targets += [m3, ui, led_haptic]
foreach app_id : ['recorder', 'library', 'bt-mic', 'settings', 'presenter']
  subdir('apps' / app_id)
endforeach
if host_tests
  test('ui-stress', ui, args: ['--stress-test', '--apps-dir',
    meson.current_build_dir() / 'apps'], env: test_env, timeout: 180)
endif
