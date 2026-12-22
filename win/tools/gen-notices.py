"""writes THIRD-PARTY-NOTICES.txt (utf-8 + crlf, win7 notepad is picky)
usage: gen-notices.py <out>"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
WIN = os.path.dirname(HERE)
ROOT = os.path.dirname(WIN)
SRC = os.environ.get('BLOX7_DEPS_SRC', 'D:/toolchains/src-vista')
AOSP = os.environ.get('BLOX7_AOSP', 'D:/toolchains/aosp')
LIC = os.path.join(WIN, 'licenses')
TP = os.path.join(ROOT, 'third_party')

LLVM = f'{AOSP}/scudo/LICENSE.TXT'

PARTS = [
    ('Mocktail', 'https://github.com/komaruworld/mocktail',
     'The Android runtime Blox7 is built on (blox7.so, its helper programs and Android-side libraries). Blox7 '
     'itself is under the same license.', [f'{ROOT}/LICENSE']),
    ('Android bionic', 'https://android.googlesource.com/platform/bionic',
     'The C library, math library and dynamic-linker interface in libc.so.', [f'{AOSP}/bionic/libc/NOTICE']),
    ('Scudo', 'https://llvm.org/docs/ScudoHardenedAllocator.html', 'The memory allocator in libc.so.', [LLVM]),
    ('LLVM libc', 'https://libc.llvm.org', 'String and memory routines in libc.so. Same license as Scudo above.', []),
    ('Arm Optimized Routines', 'https://github.com/ARM-software/optimized-routines', 'Math routines in libc.so.',
     [f'{AOSP}/arm-optimized-routines/LICENSE']),
    ('LLVM libc++ and libc++abi', 'https://libcxx.llvm.org',
     'The C++ standard library (libc++_shared.so), from the Android NDK r28c. Same license as Scudo above.', []),
    ('zlib', 'https://zlib.net', 'Compression (libz.so, and inside blox7.so and the updater).',
     [f'{SRC}/zlib/LICENSE']),
    ('minizip', 'https://github.com/madler/zlib/tree/master/contrib/minizip',
     'ZIP reading for the updater. Under the zlib license above; parts carry the Info-ZIP license below.',
     [f'{SRC}/zlib/contrib/minizip/LICENSE.Info-Zip']),
    ('BoringSSL', 'https://boringssl.googlesource.com/boringssl', 'TLS and cryptography.', [f'{SRC}/boringssl/LICENSE']),
    ('curl', 'https://curl.se', 'HTTP downloads.', [f'{SRC}/curl/COPYING']),
    ('BearSSL', 'https://bearssl.org', 'TLS for the check for a newer Blox7.exe and for the WebView2 109 download, '
     'inside Blox7.exe. Windows decides '
     'which certificates are trusted, and when it doesn\'t have a site\'s root certificate, or that root has expired, '
     'BearSSL checks the site against the Mozilla CA certificate list below.', [f'{SRC}/bearssl/LICENSE.txt']),
    ('libyaml', 'https://github.com/yaml/libyaml', 'Reading config.yaml.', [f'{SRC}/libyaml/License']),
    ('Capstone', 'https://www.capstone-engine.org', 'Disassembly for the updater\'s compatibility checks.',
     [f'{SRC}/capstone/LICENSE.TXT', f'{SRC}/capstone/LICENSE_LLVM.TXT']),
    ('utf8proc', 'https://juliastrings.github.io/utf8proc/', 'Unicode text handling.', [f'{SRC}/utf8proc/LICENSE.md']),
    ('FreeType', 'https://freetype.org', 'Font rendering, inside SDL3_ttf.dll, used under the FreeType '
     'License.', [f'{SRC}/freetype/docs/FTL.TXT']),
    ('HarfBuzz', 'https://harfbuzz.github.io', 'Text shaping, inside SDL3_ttf.dll.', [f'{LIC}/harfbuzz.txt']),
    ('JSON for Modern C++', 'https://github.com/nlohmann/json', 'JSON parsing.', [f'{SRC}/json/LICENSE.MIT']),
    ('libpng', 'http://www.libpng.org/pub/png/libpng.html', 'PNG images.', [f'{SRC}/libpng/LICENSE']),
    ('FFmpeg', 'https://ffmpeg.org', 'H.264, HEVC and AAC decoding for Roblox videos, AAC encoding and color '
     'conversion for video captures (libavcodec.so, libavutil.so and libswscale.so). FFmpeg 8.1.3, unmodified, '
     'built as shared libraries with only the H.264, HEVC and AAC decoders, the AAC encoder and libswscale, and no '
     'GPL parts, under the LGPL 2.1 or later. Its source is at https://ffmpeg.org/releases/ffmpeg-8.1.3.tar.xz '
     'and the build options are in Blox7\'s win/tools/deps.py.',
     [f'{SRC}/ffmpeg/LICENSE.md', f'{SRC}/ffmpeg/COPYING.LGPLv2.1']),
    ('OpenH264', 'https://www.openh264.org', 'H.264 encoding for video captures, inside libmediandk.so. OpenH264 '
     '2.7.0, unmodified, built from source (not Cisco\'s binary), under the BSD 2-clause license below.',
     [f'{SRC}/openh264/LICENSE']),
    ('SDL3', 'https://libsdl.org', 'Windows, input, audio and graphics setup (SDL3.dll). SDL 3.4.20 built from its '
     'source release with three changes: a wait for events no longer misses a wake-up from another thread, taken from '
     'SDL 3.4.22, threads get their names without raising an exception, and it runs on Windows XP, with pads and '
     'sound devices that are plugged in later.', [f'{SRC}/sdl3-win/LICENSE.txt']),
    ('SDL3_ttf', 'https://github.com/libsdl-org/SDL_ttf', 'Text rendering (SDL3_ttf.dll).',
     [f'{SRC}/sdl3ttf-win/LICENSE.txt']),
    ('ANGLE', 'https://chromium.googlesource.com/angle/angle', 'OpenGL ES on Direct3D 11 (libEGL.dll and '
     'libGLESv2.dll), used when the graphics driver can\'t give OpenGL ES 3.0 itself. Built from the Chromium 109 '
     'branch with only the Direct3D 11 backend, plus changes to how it maps and updates buffers, keeps compiled '
     'shaders and shows frames. libGLESv2.dll also contains LLVM libc++ (license above) and the parts listed after '
     'this one.', [f'{SRC}/angle-win/LICENSE']),
    ('Chromium base and zlib', 'https://chromium.googlesource.com/chromium/src',
     'Chromium\'s SHA-1 code and its zlib changes, inside libGLESv2.dll.', [f'{SRC}/angle-win/LICENSE.chromium']),
    ('zlib (in ANGLE)', 'https://chromium.googlesource.com/chromium/src/third_party/zlib',
     'Compression inside libGLESv2.dll, the zlib 1.2.12 copy Chromium keeps.', [f'{SRC}/angle-win/LICENSE.zlib']),
    ('Abseil', 'https://abseil.io', 'C++ support code inside libGLESv2.dll.', [f'{SRC}/angle-win/LICENSE.abseil-cpp']),
    ('astc-encoder', 'https://github.com/ARM-software/astc-encoder', 'ASTC texture decoding inside libGLESv2.dll.',
     [f'{SRC}/angle-win/LICENSE.astc-encoder']),
    ('xxHash', 'https://github.com/Cyan4973/xxHash', 'Hashing inside libGLESv2.dll.', [f'{SRC}/angle-win/LICENSE.xxhash']),
    ('SMHasher', 'https://github.com/aappleby/smhasher', 'MurmurHash inside libGLESv2.dll, which is in the public '
     'domain.', [f'{SRC}/angle-win/LICENSE.smhasher']),
    ('Direct3D shader compiler', 'https://learn.microsoft.com/windows/win32/directx-sdk--august-2009-',
     'd3dcompiler_47.dll from the Windows SDK, which ANGLE and b7shaders.exe use to compile shaders. Microsoft lets apps ship it '
     'next to themselves, under the Windows SDK license terms.', []),
    ('OGRE', 'https://www.ogre3d.org', 'Device setup and device loss handling for the Direct3D 9 renderer, inside '
     'b7d3d9.dll: the few parts of OGRE 14.6.4 that do this, changed for Blox7. Its MIT License is printed '
     'with Blox7\'s notice at the top of this file. b7d3d9.dll also contains LLVM libc++, libc++abi and '
     'libunwind, same license as Scudo above.', []),
    ('Microsoft WebView2 SDK', 'https://developer.microsoft.com/microsoft-edge/webview2/',
     'WebView2Loader.dll, which starts the web view Roblox\'s sign-in pages run in.',
     [f'{SRC}/webview2-sdk/pkg/LICENSE.txt', f'{SRC}/webview2-sdk/pkg/NOTICE.txt']),
    ('Microsoft Edge WebView2 Runtime', 'https://developer.microsoft.com/microsoft-edge/webview2/',
     'The web view itself. It isn\'t part of Blox7.exe: on Windows 7, 8 and 8.1 Blox7 downloads WebView2 Runtime '
     '109.0.1518.140 from Microsoft and sets it up in its own folder. It includes Microsoft Defender SmartScreen, '
     'which collects and sends your information to Microsoft as disclosed in Microsoft\'s Privacy Statement at '
     'https://aka.ms/privacy and the Microsoft Edge Privacy Whitepaper at '
     'https://learn.microsoft.com/en-us/microsoft-edge/privacy-whitepaper#smartscreen. On Windows 7 and 8.1 it may '
     'periodically check for updates, and download and install them without any additional notice.',
     [f'{LIC}/webview2-runtime.txt']),
    ('LZMA SDK', 'https://www.7-zip.org/sdk.html', 'Unpacks WebView2 109 from Microsoft\'s file, inside Blox7.exe: '
     'LzmaDec.c and Bcj2.c from the LZMA SDK 25.01 by Igor Pavlov, unmodified, which is in the public domain.', []),
    ('shaderc', 'https://github.com/google/shaderc', 'glslc.exe, which compiles custom effect shaders, from the '
     'Android NDK r28c.', [f'{LIC}/shaderc.txt']),
    ('glslang', 'https://github.com/KhronosGroup/glslang', 'The GLSL front end inside glslc.exe and b7shaders.exe.',
     [f'{LIC}/glslang.txt']),
    ('SPIRV-Cross', 'https://github.com/KhronosGroup/SPIRV-Cross', 'Turns shaders into HLSL inside b7shaders.exe.',
     [f'{LIC}/spirv-cross.txt']),
    ('SPIRV-Tools', 'https://github.com/KhronosGroup/SPIRV-Tools', 'The SPIR-V optimizer inside glslc.exe.',
     [f'{LIC}/spirv-tools.txt']),
    ('SPIRV-Headers', 'https://github.com/KhronosGroup/SPIRV-Headers', 'SPIR-V definitions inside glslc.exe.',
     [f'{LIC}/spirv-headers.txt']),
    ('mcpelauncher-linker', 'https://github.com/minecraft-linux/mcpelauncher-linker', 'The linker interface '
     'Blox7\'s code is written against.', [f'{TP}/mcpelauncher-linker/LICENSE']),
    ('libjnivm', 'https://github.com/ChristopherHX/libjnivm', 'The Java Native Interface Roblox\'s code talks to.',
     [f'{TP}/libjnivm/LICENSE']),
    ('Vulkan-Headers', 'https://github.com/KhronosGroup/Vulkan-Headers', 'Vulkan definitions.',
     [f'{LIC}/vulkan-headers.txt']),
    ('JNI headers (OpenJDK 17u)', 'https://github.com/openjdk/jdk17u', 'jni.h and jni_md.h, under the GPL 2.0 with '
     'the Classpath exception.', [f'{TP}/jni/LICENSE', f'{TP}/jni/ASSEMBLY_EXCEPTION']),
    ('AssetStudio Texture2DDecoderNative', 'https://github.com/Perfare/AssetStudio', 'ETC1 texture decoding in '
     'blox7.so.', [f'{LIC}/assetstudio-texture2ddecoder.txt']),
    ('Mozilla CA certificate list', 'https://curl.se/docs/caextract.html', 'The trusted root certificates '
     '(root/etc/ssl/certs/ca-certificates.crt, and inside Blox7.exe for the BearSSL check above), from Mozilla\'s '
     'certdata.txt as curl publishes it, under the Mozilla Public License 2.0. Its source is at '
     'https://hg.mozilla.org/projects/nss/file/tip/lib/ckfw/builtins/certdata.txt. Blox7.exe also refuses the '
     'certificates Mozilla revoked in OneCRL.', [f'{LIC}/mpl-2.0.txt']),
]

HEADER = """Blox7 third-party notices

Blox7 is made of the software below, each under its own license. The full license texts follow the list.

Blox7 is not affiliated with or endorsed by Roblox Corporation or Microsoft. Roblox and the Roblox logo are
trademarks of Roblox Corporation. Windows is a trademark of Microsoft. Blox7 does not include Roblox: it
downloads Roblox's own Android app from its publisher's releases and verifies it against Roblox's signing
certificate.
"""


def wrap(text, width=110):
    out, line = [], ''
    for word in text.split():
        if line and len(line) + 1 + len(word) > width:
            out.append(line)
            line = word
        else:
            line = (line + ' ' + word).strip()
    if line:
        out.append(line)
    return '\n'.join(out)


def main():
    rule = '=' * 110
    with open(f'{ROOT}/NOTICE', encoding='utf-8') as f:
        notice = f.read().replace('\r\n', '\n').strip('\n')
    parts = [notice, '', rule, HEADER, '']
    for i, (name, url, what, _) in enumerate(PARTS, 1):
        parts.append(f'{i:2}. {name} - {url}')
        parts.append(wrap(what, 104).replace('\n', '\n    ').join(['    ', '']))
    parts.append('')
    for i, (name, url, what, files) in enumerate(PARTS, 1):
        if not files:
            continue
        parts.append(rule)
        parts.append(f'{i}. {name}')
        parts.append(rule)
        for path in files:
            if not os.path.exists(path):
                sys.exit('missing license file: ' + path)
            with open(path, encoding='utf-8', errors='replace') as f:
                parts.append(f.read().replace('\r\n', '\n').strip('\n'))
            parts.append('')
    text = '\n'.join(parts).rstrip('\n') + '\n'
    with open(sys.argv[1], 'w', encoding='utf-8-sig', newline='\r\n') as f:
        f.write(text)
    print('notices:', len(PARTS), 'parts,', os.path.getsize(sys.argv[1]) // 1024, 'KB')


if __name__ == '__main__':
    main()
