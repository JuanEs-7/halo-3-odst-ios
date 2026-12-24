#!/usr/bin/env python3
"""Builds the iOS app.

  build.py --out DIR [--llvm BIN]            everything up to DIR/Halo3ODST.ipa (macOS with Xcode)
  build.py --out DIR --simulator             DIR/Payload/Halo3ODST.app for the simulator, on an Apple silicon Mac
  build.py --out DIR --check ZIG_LIB         compiles all but the UIKit code and links it against public Darwin stubs,
                                             on any system (ZIG_LIB: the lib folder of a Zig release)

The game's code is MS-ABI C++ and Mach-O has no such target. It goes through LLVM bitcode: clang for
aarch64-pc-windows-msvc-elf, as for Android, then ms-retarget and llc for arm64-apple-ios. Needs Clang, llc, lld and the
LLVM headers and libraries of one release (verified with 22.1), CMake, Ninja, and Python with Pillow.
"""
import argparse
import hashlib
import io
import json
import os
import plistlib
import re
import shlex
import shutil
import subprocess
import sys
import urllib.request
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
PORT = os.path.dirname(os.path.dirname(HERE))
REPO = os.path.dirname(PORT)
IOS = os.path.join(PORT, 'sdk/apple/ios')
MINIMUM = '16.0'
TRIPLE = 'arm64-apple-ios' + MINIMUM
SDK, PLATFORM, RUNTIME = 'iphoneos', 'ios', 'libclang_rt.ios.a'
CPU = 'apple-a12'

# Host units with an iOS version of their own, or none (Linux's window, input, dialogs, fonts and entry).
REPLACED = '''window_linux input_linux display_linux entry_linux hd_font_linux clipboard_linux guide_linux
              keyboard_ui_linux minidump_linux'''.split()
HOST_UNITS = ['sdk/runtime/optional_android.c', 'sdk/apple/host/port_apple.c', 'sdk/apple/host/minidump_apple.c',
              'sdk/apple/ios/main_ios.c', 'sdk/apple/ios/window_ios.c', 'sdk/apple/ios/input_ios.c',
              'sdk/apple/ios/disc_import.c']
APP_UNITS = ['app_ios.m', 'controls_ios.m', 'audio_ios.m']
# As CMakeLists.txt adds to halo3_sdk for Android.
TITLE_UNITS = ['probe/extra/%s.cpp' % name for name in '''achievements_exit_flush guide_ingame_ui guide_menu
    high_hz_interpolation hs_odst_translation invite_lobby marty_prime odst_loading_screen start_menu_pc_settings
    ui_mouse odst_hd_logo'''.split()] + ['probe/android_title.cpp']
# Mach-O orders initializers by their objects, not by priority: the image's address map and the stack cookie come before
# any of the game's constructors.
FIRST = ['tag_address.c', 'crt_linux.c']
# The Performance shaders are not in the repository, but the release this source is of has them in its Android app.
SHADERS_IN = 'https://github.com/summers-aaron/halo-3-odst/releases/download/v0.3.1/Halo3ODST-Android-arm64.apk'
SHADERS = 'odst_shaders_performance.pack'
SHADERS_SHA256 = '630d49e999a0f31f0f39001dfef3d4722c3caee1743c909a9b5b4d68ab8f1f32'
FRAMEWORKS = '''AVFoundation AudioToolbox CoreFoundation Foundation GameController Metal QuartzCore Security UIKit
                UniformTypeIdentifiers'''.split()


def run(*command, **options):
    return subprocess.run(command, check=True, **options)


def output(*command):
    return run(*command, stdout=subprocess.PIPE, text=True).stdout.strip()


def check_disk():
    """The game's headers include others that differ only in case (PPCIntrinsics.h, ppcintrinsics.h)."""
    if os.path.exists(os.path.join(PORT, 'SDK/INCLUDE/PPCINTRINSICS.H')):
        sys.exit("The sources must be on a case-sensitive volume: see 'On a Mac' in port/build/ios/README.md.")


def units(out, llvm):
    """The game, SDK and host units with their flags, from CMakeLists.txt."""
    config = os.path.join(out, 'config')
    run('cmake', '-G', 'Ninja', '-S', os.path.join(PORT, 'build'), '-B', config,
        '-DCMAKE_TOOLCHAIN_FILE=' + os.path.join(HERE, 'game-flags.cmake'), '-DCMAKE_BUILD_TYPE=Release',
        '-DCMAKE_EXPORT_COMPILE_COMMANDS=ON', '-DCMAKE_C_COMPILER=' + os.path.join(llvm, 'clang'),
        '-DCMAKE_CXX_COMPILER=' + os.path.join(llvm, 'clang++'), stdout=subprocess.DEVNULL)
    groups = {}
    with open(os.path.join(config, 'compile_commands.json')) as file:
        for entry in json.load(file):
            group = re.search(r'halo3_(game|sdk|runtime|data|gpu)\.dir', entry['command'])
            if group:
                arguments = shlex.split(entry['command'])
                at = arguments.index('-o')
                del arguments[at:at + 2]
                arguments.remove('-c')
                arguments.remove(entry['file'])
                groups.setdefault(group.group(1), []).append((entry['file'], arguments))
    return config, groups


def replaced_game_units():
    with open(os.path.join(PORT, 'build/sdk-replaced-units.txt')) as file:
        return {os.path.join(REPO, line.strip()) for line in file if line.startswith('src')}


def generated(out):
    """The images and glyphs the sources embed."""
    folder = os.path.join(out, 'generated')
    if not os.path.exists(os.path.join(folder, 'superintendent_blinking.png')):
        os.makedirs(folder, exist_ok=True)
        run(sys.executable, '-B', '-W', 'ignore', os.path.join(PORT, 'tools/pack_keycaps.py'), folder)
        run('bash', os.path.join(PORT, 'probe/render-menu-logos.sh'), folder)
    return folder


def build_retarget(out, llvm):
    tool = os.path.join(out, 'ms-retarget')
    source = os.path.join(HERE, 'ms-retarget.cpp')
    if not os.path.exists(tool) or os.path.getmtime(tool) < os.path.getmtime(source):
        config = os.path.join(llvm, 'llvm-config')
        flags = [f for f in output(config, '--cxxflags', '--ldflags', '--libs').split()]
        run('c++', '-O1', source, '-o', tool, *flags, '-Wl,-rpath,' + output(config, '--libdir'))
    return tool


def quote(arguments):
    return ' '.join(shlex.quote(a) for a in arguments).replace('$', '$$')


class Ninja:
    def __init__(self, out):
        self.out = out
        self.objects = []
        self.lines = ['rule run', '  command = $command', '  description = $description', '  depfile = $depfile',
                      '  deps = gcc', '']

    def add(self, source, command, depends):
        name = os.path.relpath(source, REPO).replace('/', '_')
        base = os.path.join('objects', name)
        self.objects.append(base + '.o')
        needs = ' '.join([source] + depends)
        self.lines += ['build %s.o: run %s' % (base, needs), '  command = ' + command(base),
                       '  description = ' + os.path.relpath(source, REPO), '  depfile = %s.d' % base, '']

    def build(self):
        os.makedirs(os.path.join(self.out, 'objects'), exist_ok=True)
        with open(os.path.join(self.out, 'build.ninja'), 'w') as file:
            file.write('\n'.join(self.lines) + '\n')
        run('ninja', '-C', self.out, '--quiet', '-k', '0')


def compile_all(out, llvm, sdk, check):
    config, groups = units(out, llvm)
    folder = generated(out)
    tool = build_retarget(out, llvm)
    ninja = Ninja(out)
    duplicates = os.path.join(HERE, 'duplicate-definitions.txt')
    maps = [os.path.join(PORT, 'sdk/runtime/ms_libc_linux64.map'), os.path.join(HERE, 'game-symbols.map')]
    llc = quote([os.path.join(llvm, 'llc'), '-O2', '-mcpu=' + CPU, '-relocation-model=pic', '-filetype=obj'])

    def through_bitcode(arguments, source, retarget):
        front = quote(arguments + ['-w', '-emit-llvm', '-c', source])

        def command(base):
            return ' && '.join([
                '%s -MMD -MF %s.d -MT %s.o -o %s.bc' % (front, base, base, base),
                '%s %s.bc %s.ios.bc' % (quote([tool] + retarget), base, base),
                '%s %s.ios.bc -o %s.o' % (llc, base, base)])
        return command

    # The game and the SDK code built against its headers.
    skip = replaced_game_units()
    clock = os.path.join(REPO, 'src/blamlibxbox/main_time.cpp')
    flags = ['--target=aarch64-pc-windows-msvc-elf', '-ffixed-x18', '-femulated-tls', '-fvisibility=hidden',
             '-Xclang', '-mrelocation-model', '-Xclang', 'pic', '-Xclang', '-pic-level', '-Xclang', '2']
    game = groups['game'] + groups['sdk']
    title = groups['sdk'][0][1] + ['-iquote', os.path.join(PORT, 'sdk'), '-iquote', os.path.join(PORT, 'probe/extra'),
                                   '--embed-dir=' + folder, '-DODST_RELEASE_BUILD=1']
    game += [(os.path.join(PORT, name), title) for name in TITLE_UNITS]
    retarget = ['--triple', TRIPLE, '--weaken', duplicates]
    for path in maps:
        retarget += ['--libc-map', path]
    for source, arguments in game:
        if source in skip:
            continue
        own = [a for a in arguments[1:] if not a.startswith('--target=') and a != '-fPIC']
        if source == clock:
            own += ['-DQueryPerformanceCounter=port_ios_frame_counter',
                    '-Dport_sleep_until_counter=port_ios_sleep_until_frame_counter']
        ninja.add(source, through_bitcode(arguments[:1] + flags + own, source, retarget), [tool, duplicates] + maps)

    # Host code.
    if check:
        libc = ['-nostdlibinc', '-isystem', os.path.join(check, 'libc/include/any-darwin-any')]
        with open(os.path.join(HERE, 'check-libcxx-config.txt')) as file:
            defines = file.read().split()
        libcxx = ['-nostdinc++', '-isystem', os.path.join(check, 'libcxx/include')] + defines
    else:
        libc = ['-isysroot', sdk]
        libcxx = ['-nostdinc++', '-isystem', os.path.join(sdk, 'usr/include/c++/v1')]
    flags = ['--target=' + TRIPLE, '-mcpu=' + CPU, '-D_DARWIN_C_SOURCE', '-DPORT_IOS=1', '-I' + folder,
             '--embed-dir=' + folder, '-I' + os.path.join(PORT, 'sdk/apple/include'),
             '-include', os.path.join(PORT, 'sdk/apple/port_apple_compat.h')]
    unwanted = ('-moutline-atomics', '-mstackrealign', '-Werror', '-fPIC')
    host = [u for g in ('runtime', 'data', 'gpu') for u in groups[g]
            if os.path.splitext(os.path.basename(u[0]))[0] not in REPLACED]
    plain = next(a for f, a in host if f.endswith('/config_linux.c'))
    host += [(os.path.join(PORT, name), plain) for name in HOST_UNITS]
    for source, arguments in host:
        own = [a for a in arguments[1:] if not a.startswith('--target=') and a not in unwanted]
        system = (libcxx if source.endswith('.cpp') else []) + libc
        ninja.add(source, through_bitcode(arguments[:1] + flags + own + system, source, ['--host']), [tool])

    # The app's own Objective-C, which Xcode's compiler builds. It shares only platform_ios.h with the rest.
    if not check:
        clang = output('xcrun', '--sdk', SDK, '--find', 'clang')
        app = [clang, '-target', TRIPLE, '-isysroot', sdk, '-fobjc-arc', '-O2', '-Wall', '-Werror=objc-method-access',
               '-Werror=implicit-function-declaration', '-c']
        for name in APP_UNITS:
            source = os.path.join(IOS, name)
            ninja.add(source, lambda base, source=source: '%s -MMD -MF %s.d -MT %s.o -o %s.o' % (
                quote(app + [source]), base, base, base), [])
    ninja.build()
    return sorted(ninja.objects, key=lambda o: next((i for i, n in enumerate(FIRST) if o.endswith(n + '.o')), len(FIRST)))


def link(out, llvm, sdk, check, objects):
    listing = os.path.join(out, 'objects.txt')
    with open(listing, 'w') as file:
        file.writelines(os.path.join(out, o) + '\n' for o in objects)
    program = os.path.join(out, 'Halo3ODST')
    lld = [os.path.join(llvm, 'ld64.lld'), '-arch', 'arm64', '-filelist', listing, '-o', program, '-lSystem']
    if not check:
        version = output('xcrun', '--sdk', SDK, '--show-sdk-version')
        runtime = output('xcrun', '--sdk', SDK, 'clang', '-target', TRIPLE, '--print-libgcc-file-name')
        runtime = os.path.join(os.path.dirname(runtime), RUNTIME)
        for name in FRAMEWORKS:
            lld += ['-framework', name]
        run(*lld, '-platform_version', PLATFORM, MINIMUM, version, '-syslibroot', sdk, '-lc++', '-lobjc', runtime,
            '-map', os.path.join(out, 'Halo3ODST.map'))
        return program

    # Zig's libSystem.tbd is macOS's. Read as iOS's, it is enough to tell what no Apple library has.
    library = os.path.join(out, 'stubs/usr/lib')
    os.makedirs(library, exist_ok=True)
    with open(os.path.join(check, 'libc/darwin/libSystem.tbd')) as file:
        stub = re.sub(r'arm64e\.x1-\w+,?\s*', '', file.read()).replace('arm64e-macos', 'arm64-ios')
    with open(os.path.join(library, 'libSystem.tbd'), 'w') as file:
        file.write(re.sub(r',\s*\]', ' ]', stub))
    expected = [a for name in ('main', 'port_audio_host_open', 'port_ios_audio_set_active') for a in ('-U', '_' + name)]
    run(*lld, *expected, '-u', '_port_ios_start_game', '-platform_version', 'ios', MINIMUM, MINIMUM, '-syslibroot',
        os.path.join(out, 'stubs'), '--error-limit=0')
    return program


def shaders(out):
    path = os.path.join(out, SHADERS)
    if not os.path.exists(path):
        with urllib.request.urlopen(SHADERS_IN) as response:
            pack = zipfile.ZipFile(io.BytesIO(response.read())).read('assets/' + SHADERS)
        if hashlib.sha256(pack).hexdigest() != SHADERS_SHA256:
            sys.exit('Unexpected shader pack in ' + SHADERS_IN)
        with open(path, 'wb') as file:
            file.write(pack)
    return path


def package(out, program, moltenvk, simulator):
    app = os.path.join(out, 'Payload/Halo3ODST.app')
    if os.path.exists(app):
        shutil.rmtree(app)
    os.makedirs(os.path.join(app, 'Frameworks'))
    shutil.copy(program, app)
    if not simulator:
        run('xcrun', 'strip', '-x', os.path.join(app, 'Halo3ODST'))
    with open(os.path.join(HERE, 'Info.plist'), 'rb') as file:
        info = plistlib.load(file)
    version = subprocess.run(['git', '-C', REPO, 'rev-list', '--count', 'HEAD'], stdout=subprocess.PIPE, text=True).stdout
    info['CFBundleVersion'] = version.strip() or '1'
    info['CFBundleShortVersionString'] = '1.0.' + info['CFBundleVersion']  # SideStore offers an update when it grows
    info['DTPlatformName'] = SDK
    with open(os.path.join(app, 'Info.plist'), 'wb') as file:
        plistlib.dump(info, file, fmt=plistlib.FMT_BINARY)
    seeds = os.path.join(PORT, 'packaging/android/assets')
    for name in os.listdir(seeds):
        if name.endswith('.bin'):
            shutil.copy(os.path.join(seeds, name), app)
    shutil.copy(shaders(out), app)
    for scale in (2, 3):
        size = str(60 * scale)
        run('rsvg-convert', '-w', size, '-h', size, '--background-color', '#0a0f1c', '-o',
            os.path.join(app, 'Icon60@%dx.png' % scale), os.path.join(PORT, 'packaging/halo3-odst.svg'))
    framework = os.path.join(app, 'Frameworks/MoltenVK.framework')
    shutil.copytree(moltenvk, framework)
    if simulator:
        run('codesign', '-f', '-s', '-', framework)
        run('codesign', '-f', '-s', '-', app)
        return
    # Whoever installs the app signs it again as themselves. An ad-hoc signature carries the entitlements until then.
    run('codesign', '-f', '-s', '-', framework)
    run('codesign', '-f', '-s', '-', '--entitlements', os.path.join(HERE, 'entitlements.plist'), app)
    ipa = os.path.join(out, 'Halo3ODST.ipa')
    with zipfile.ZipFile(ipa, 'w', zipfile.ZIP_DEFLATED) as archive:
        for folder, _, files in os.walk(os.path.join(out, 'Payload')):
            for name in files:
                path = os.path.join(folder, name)
                archive.write(path, os.path.relpath(path, out))
    print(ipa)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--out', required=True)
    parser.add_argument('--llvm', default=os.path.dirname(shutil.which('ld64.lld') or ''))
    parser.add_argument('--moltenvk', help='MoltenVK.framework for ios-arm64, or for the simulator')
    parser.add_argument('--simulator', action='store_true')
    parser.add_argument('--check', metavar='ZIG_LIB')
    options = parser.parse_args()
    if not options.check and not options.moltenvk:
        parser.error('--moltenvk is needed to package the app')
    if options.simulator:
        global TRIPLE, SDK, PLATFORM, RUNTIME
        TRIPLE += '-simulator'
        SDK, PLATFORM, RUNTIME = 'iphonesimulator', 'ios-simulator', 'libclang_rt.iossim.a'
    out = os.path.abspath(options.out)
    os.makedirs(out, exist_ok=True)
    sdk = None if options.check else output('xcrun', '--sdk', SDK, '--show-sdk-path')
    check_disk()
    objects = compile_all(out, options.llvm, sdk, options.check)
    program = link(out, options.llvm, sdk, options.check, objects)
    if options.check:
        print('linked %d objects: every symbol but the UIKit side\'s is there' % len(objects))
    else:
        package(out, program, os.path.abspath(options.moltenvk), options.simulator)


if __name__ == '__main__':
    main()
