rnnoise_project = subproject('rnnoise',
  default_options: vendor_options + shared_options)
rnnoise_dep = rnnoise_project.get_variable('rnnoise_dep')
if meson.is_cross_build()
  alsa = cc.find_library('asound')
  host_alsa_rpath = ''
else
  alsa = dependency('alsa')
  host_alsa_rpath = alsa.get_variable(pkgconfig: 'libdir')
endif
dsp = executable('sogou-audio-dsp', 'sogou_audio_dsp.c',
  c_args: strict_c, dependencies: [rnnoise_dep, alsa, libm, threads],
  install: true, install_dir: '.', install_rpath: install_rpath,
  build_rpath: host_alsa_rpath)
package_targets += [rnnoise_project.get_variable('rnnoise'), dsp]
if host_tests
  dsp_env = environment()
  dsp_env.set('SOGOU_DSP_BINARY', dsp.full_path())
  dsp_env.set('DSP_OUT', meson.current_build_dir() / 'test-output')
  test('dsp-host', python, args: [files('verify_recorder.py')], env: dsp_env, timeout: 180)
endif
