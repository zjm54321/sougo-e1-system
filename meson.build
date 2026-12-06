project('sogou-e1', 'c', version: '1.0', meson_version: '>=1.3.0',
  default_options: ['c_std=c11', 'warning_level=0', 'prefix=/', 'libdir=lib', 'b_lundef=true'])

cc = meson.get_compiler('c')
if cc.get_id() != 'clang' or cc.version().split('.')[0] != '23'
  error('Tier 1 requires LLVM 23 Clang; use just test or just build-packages.')
endif
if cc.get_linker_id() != 'ld.lld'
  error('Tier 1 requires LLVM LLD; configure with -fuse-ld=lld.')
endif
python = find_program('python3')
bash = find_program('bash')
profile = get_option('profile')
build_id = get_option('build_id')
if build_id == ''
  build_id = run_command(files('scripts/version.sh'), '--profile', profile,
    '--field', 'build_id', check: true).stdout().strip()
endif
host_tests = get_option('enable_host_tests') and not meson.is_cross_build()
strict_c = ['-Wall', '-Wextra', '-Werror']
vendor_options = ['warning_level=0', 'werror=false']
shared_options = get_option('enable_asan_ubsan') ? ['b_lundef=false'] : []
add_global_arguments('-D_GNU_SOURCE', '-fno-math-errno', '-ffunction-sections',
  '-fdata-sections', '-DSOGOU_BUILD_ID="@0@"'.format(build_id), language: 'c')
if profile == 'release'
  add_global_arguments('-O3', '-flto=thin', language: 'c')
  add_global_link_arguments('-flto=thin', language: 'c')
else
  add_global_arguments('-O2', language: 'c')
endif
add_global_link_arguments('-fuse-ld=lld', '-Wl,--build-id=sha1', language: 'c')
test_env = environment()
if get_option('enable_asan_ubsan')
  if meson.is_cross_build()
    error('ASan/UBSan is a native host-test option.')
  endif
  sanitizer_flags = ['-fsanitize=address,undefined', '-fno-omit-frame-pointer']
  add_global_arguments(sanitizer_flags, language: 'c')
  add_global_link_arguments(sanitizer_flags, language: 'c')
endif
test_env.set('SOGOU_TEST_OUT', meson.project_build_root() / 'test-output')
threads = dependency('threads')
libm = cc.find_library('m')
libdl = cc.find_library('dl')
if meson.is_cross_build()
  zlib = cc.find_library('z')
  host_zlib_rpath = ''
else
  zlib = dependency('zlib')
  host_zlib_rpath = zlib.get_variable(pkgconfig: 'sharedlibdir',
    default_value: zlib.get_variable(pkgconfig: 'libdir'))
endif
install_rpath = '/opt/sogou/lib'
subdir('packages/ui')
subdir('packages/dsp')
subdir('packages/bootanim')
subdir('packages/minimal')
subdir('packages/umtprd')
summary({'Profile': profile, 'Build ID': build_id, 'Upstream sources': 'Meson wraps',
  'Host tests': host_tests, 'ASan/UBSan': get_option('enable_asan_ubsan')})
