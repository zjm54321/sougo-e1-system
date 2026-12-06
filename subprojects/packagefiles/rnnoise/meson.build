project('rnnoise', 'c', version: '0.2', meson_version: '>=1.3.0',
  default_options: ['c_std=c11', 'warning_level=0'])

cc = meson.get_compiler('c')
fs = import('fs')
if fs.is_file('src/rnnoise_data.c')
  # nixpkgs stages the hash-pinned archive here before offline configuration.
  rnnoise_model_sources = files('src/rnnoise_data.c')
  rnnoise_model_inc = include_directories('src')
else
  model = subproject('rnnoise-model')
  rnnoise_model_sources = model.get_variable('rnnoise_model_sources')
  rnnoise_model_inc = model.get_variable('rnnoise_model_inc')
endif
rnnoise_sources = files(
  'src/denoise.c',
  'src/rnn.c',
  'src/pitch.c',
  'src/kiss_fft.c',
  'src/celt_lpc.c',
  'src/nnet.c',
  'src/nnet_default.c',
  'src/parse_lpcnet_weights.c',
  'src/rnnoise_tables.c',
)
rnnoise_inc = include_directories('include', 'src')
rnnoise = shared_library('rnnoise',
  rnnoise_sources + rnnoise_model_sources,
  soversion: '0', include_directories: [rnnoise_inc, rnnoise_model_inc],
  c_args: ['-DRNNOISE_BUILD', '-w'], dependencies: cc.find_library('m'),
  install: true, install_dir: 'lib', install_rpath: '/opt/sogou/lib')
rnnoise_dep = declare_dependency(link_with: rnnoise,
  include_directories: include_directories('include'))
