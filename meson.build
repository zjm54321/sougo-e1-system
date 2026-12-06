project('sogou-e1', 'c', version: '1.0', meson_version: '>=1.3.0',
  default_options: ['c_std=c11', 'warning_level=0', 'prefix=/', 'libdir=lib', 'b_lundef=true'])

cc = meson.get_compiler('c')
if cc.get_id() != 'clang' or cc.version() != '23.1.5'
  error('Tier 1 requires LLVM 23.1.5 Clang; use just test or just packages.')
endif
if cc.get_linker_id() != 'ld.lld'
  error('Tier 1 requires LLVM LLD; configure with -fuse-ld=lld.')
endif
python = find_program('python3')
profile = get_option('profile')
build_id = get_option('build_id')
if build_id == ''
  build_id = run_command(python, files('tools/build/version.py'), '--profile', profile,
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
package_targets = []
subdir('packages/ui')
subdir('packages/dsp')
subdir('packages/bootanim')
subdir('packages/minimal')
subdir('packages/umtprd')
subdir('packages/adbd')
packages_target = alias_target('packages', package_targets)
if get_option('enable_firmware')
  if not meson.is_cross_build()
    error('Firmware targets require an aarch64-linux-musl cross build.')
  endif
  firmware_env = environment()
  work_dir = run_command(python, '-c',
    'import os,sys; print(os.environ.get("SOGOU_WORK_DIR") or sys.argv[1]+"/.work")', meson.project_source_root(),
    check: true).stdout().strip()
  out_dir = run_command(python, '-c',
    'import os,sys; print(os.environ.get("SOGOU_OUT_DIR") or sys.argv[1]+"/out")', meson.project_source_root(),
    check: true).stdout().strip()
  firmware_env.set('SOGOU_WORK_DIR', work_dir)
  firmware_env.set('SOGOU_OUT_DIR', out_dir)
  firmware_env.set('SOGOU_PROFILE', profile)
  firmware_env.set('SOGOU_BUILD_ID', build_id)
  build_helpers = files('tools/build/common.py', 'tools/build/version.py', 'tools/build/list_inputs.py')
  list_inputs = files('tools/build/list_inputs.py')
  subdir('bsp')
  subdir('system')
endif
summary({'Profile': profile, 'Build ID': build_id, 'Upstream sources': 'Meson wraps',
  'Host tests': host_tests, 'ASan/UBSan': get_option('enable_asan_ubsan'),
  'Firmware targets': get_option('enable_firmware')})
