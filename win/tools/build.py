"""build.py libc | boot | bridges | bridge-sources | webview | blox7 | studio7 | d3d9 [--clean]"""
import glob, hashlib, json, os, re, shlex, shutil, subprocess, sys
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
WIN = os.path.dirname(HERE)
OUT = os.path.join(WIN, 'out')
AOSP = os.environ.get('BLOX7_AOSP', 'D:/toolchains/aosp')
NDK = os.environ.get('BLOX7_NDK', 'D:/toolchains/android-ndk-r28c')
MINGW = os.environ.get('BLOX7_MINGW', 'D:/toolchains/llvm-mingw-20261020-msvcrt-x86_64')
LLVM = f'{NDK}/toolchains/llvm/prebuilt/windows-x86_64'
CLANG = f'{LLVM}/bin/clang.exe'
CLANGXX = f'{LLVM}/bin/clang++.exe'
VULKAN_HEADERS = os.path.join(os.path.dirname(WIN), 'third_party', 'Vulkan-Headers')
BIONIC = f'{AOSP}/bionic'
VISTA = ['-Wl,--major-subsystem-version,6', '-Wl,--minor-subsystem-version,0', '-Wl,--major-os-version,6',
         '-Wl,--minor-os-version,0']
READOBJ = f'{MINGW}/bin/llvm-readobj.exe'
XP_IMPORTS = os.path.join(HERE, 'xp_imports.txt')
XP = ['-Wl,--major-subsystem-version,5', '-Wl,--minor-subsystem-version,2', '-Wl,--major-os-version,5', '-Wl,--minor-os-version,2']
sys.path.insert(0, HERE)
import bp, direct3d9  # noqa: E402
from xpcheck import check_xp, pe_imports  # noqa: E402


_RESOURCE_DIR = []


def resource_dir():
    if not _RESOURCE_DIR:
        _RESOURCE_DIR.append(norm(subprocess.check_output([CLANG, '-print-resource-dir'], text=True).strip()))
    return _RESOURCE_DIR[0]


def norm(p):
    return os.path.normpath(p).replace('\\', '/')

LIBC_REPLACED = {
    'arch-x86_64/bionic/__bionic_clone.S',
    'arch-x86_64/bionic/_exit_with_stack_teardown.S',
    'arch-x86_64/bionic/__restore_rt.S',
    'arch-x86_64/bionic/syscall.S',
    'arch-x86_64/bionic/vfork.S',
    'arch-x86_64/string/sse2-memmove-slm.S',
    'bionic/vdso.cpp',
    'bionic/dl_iterate_phdr_static.cpp',
    'bionic/libc_init_static.cpp',
    'bionic/gwp_asan_wrappers.cpp',
    'bionic/spawn.cpp',
    'bionic/sysinfo.cpp',
    'bionic/clearenv.cpp',
    'upstream-openbsd/lib/libc/stdlib/getenv.c',
    'upstream-openbsd/lib/libc/stdlib/setenv.c',
}
LIBC_INCLUDES = [
    norm(os.path.join(WIN, 'libc', 'override')),
    f'{BIONIC}/libc/include', f'{BIONIC}/libc/kernel/uapi', f'{BIONIC}/libc/kernel/uapi/asm-x86',
    f'{BIONIC}/libc/kernel/android/uapi', f'{BIONIC}/libc', f'{BIONIC}/libc/async_safe/include',
    f'{BIONIC}/libc/platform', f'{AOSP}/core/libcutils/include', f'{BIONIC}/libc/stdio',
    f'{BIONIC}/libm/upstream-freebsd/lib/msun/src', os.path.join(OUT, 'include'), f'{AOSP}/gwp_asan',
    f'{BIONIC}/libc/system_properties/include', f'{AOSP}/core/property_service/libpropertyinfoparser/include',
]
COMMON = ['--target=x86_64-linux-android36', '-fPIC', '-O2', '-g', '-ffunction-sections', '-fdata-sections',
          '-fno-omit-frame-pointer', '-fno-stack-protector', '-mssse3', '-msse4.2', '-mpopcnt',
          '-D__ANDROID__', '-DANDROID', '-D__W32__=1', '-Wno-unused-command-line-argument',
          '-D_FORTIFY_SOURCE=2']


def libc_sources():
    mods = bp.load([f'{BIONIC}/libc/Android.bp', f'{BIONIC}/libm/Android.bp', f'{BIONIC}/libc/async_safe/Android.bp',
                    f'{BIONIC}/libc/system_properties/Android.bp', f'{BIONIC}/libdl/Android.bp',
                    f'{AOSP}/llvm-libc/Android.bp', f'{AOSP}/arm-optimized-routines/Android.bp'])
    libc = bp.collect('libc', mods, static=True)
    libm = bp.collect('libm', mods, static=True)
    extra = [bp.collect(name, mods, static=True) for name in ('libasync_safe', 'libsystemproperties')]
    units = []
    seen = set()
    for r in [libc, libm] + extra:
        for s, module, mflags in r['units']:
            if s.startswith(':'):
                continue
            rel = norm(os.path.relpath(s, f'{BIONIC}/libc'))
            if rel in LIBC_REPLACED or 'icu4x' in rel or (s, module) in seen:
                continue
            seen.add((s, module))
            units.append((module, norm(s), mflags))
    sysprops = next(u for u in units if u[0] == 'libsystemproperties')
    units.append(('libpropertyinfoparser', norm(f'{AOSP}/core/property_service/libpropertyinfoparser/property_info_parser.cpp'),
                  sysprops[2]))
    return units, libc, libm


def split_flags(flags):
    out = []
    for f in flags:
        out += shlex.split(f) if ' ' in f else [f]
    return out


def libc_flags(module, src, mflags):
    flags = list(COMMON) + ['-nostdinc']
    for d in LIBC_INCLUDES:
        flags += ['-isystem' if 'include' in d or 'kernel' in d else '-I', d]
    flags += ['-isystem', resource_dir() + '/include']
    if src.endswith(('.cpp', '.cc')):
        flags = ['-std=gnu++20', '-fno-exceptions', '-fno-rtti', '-nostdinc++'] + flags
    elif src.endswith('.c'):
        flags = ['-std=gnu11'] + flags
    r = mflags
    extra = [] if src.endswith('.S') else [f for f in split_flags(r['cflags'])
                                           if not f.startswith('-Werror') and f not in ('-Wexit-time-destructors',)]
    if src.endswith(('.cpp', '.cc')):
        extra += split_flags(r['cppflags'])
    elif src.endswith('.c'):
        extra += [f for f in split_flags(r['conlyflags']) if not f.startswith('-std=')]
    else:
        extra += split_flags(r['asflags']) + ['-D__ASSEMBLY__']
    for d in r['local_include_dirs'] + [r.get('module_dir', '')]:
        if d:
            flags += ['-I', norm(d)]
    for d in r['include_dirs']:
        if d.startswith(('bionic/', 'system/core/', 'external/')):
            flags += ['-I', norm(f'{AOSP}/' + d.replace('system/core/', 'core/').replace('external/', ''))]
    flags += ['-I', os.path.dirname(src)]
    return flags + extra + ['-Wno-error', '-w']


def scudo_units():
    cache = os.path.join(OUT, 'scudo.json')
    if os.path.exists(cache):
        with open(cache, encoding='utf-8') as f:
            d = json.load(f)
    else:
        d = bp.collect('libscudo', bp.load([f'{AOSP}/scudo/Android.bp']), static=True)
        os.makedirs(OUT, exist_ok=True)
        with open(cache, 'w', encoding='utf-8') as f:
            json.dump(d, f)
    return [norm(s) for s in d['srcs']], d


def scudo_flags(d):
    flags = ['-std=gnu++17', '-nostdinc'] + COMMON
    for inc in LIBC_INCLUDES:
        flags += ['-isystem', inc]
    flags += ['-isystem', resource_dir() + '/include']
    flags += ['-I', f'{AOSP}/scudo/standalone/include', '-I', f'{AOSP}/scudo/standalone', '-I', f'{AOSP}/scudo/config']
    flags += [f for f in d['cflags'] if not f.startswith('-Werror')] + d['cppflags'] + ['-w']
    return flags


def win_units():
    out = []
    for root in ('libc',):
        for dirpath, _, files in os.walk(os.path.join(WIN, root)):
            for f in files:
                if f.endswith(('.c', '.cpp', '.S')):
                    out.append(norm(os.path.join(dirpath, f)))
    return sorted(out)


def win_flags(src, libc):
    bionic_unit = next(u for u in libc['units'] if u[1] == 'libc_bionic')
    flags = libc_flags('libc_bionic', f'{BIONIC}/libc/bionic/x.cpp' if src.endswith('.cpp') else src, bionic_unit[2])
    flags = [f for f in flags if f != '-w'] + ['-Wall', '-Wextra', '-Wno-unused-parameter', '-Wno-missing-field-initializers',
                                               '-Wframe-larger-than=66000', '-Wno-non-c-typedef-for-linkage',
                                               '-I', f'{BIONIC}/libc/bionic', '-I', os.path.join(WIN, 'libc'),
                                               '-I', os.path.join(WIN, 'libc', 'gen')]
    if src.endswith('w32_vex.cpp'):
        flags.append(isa_scanner('BLOX7_SYSCALL_SCANNER', (('libc', 'w32_vex.cpp'),)))
    return flags


def compile_all(jobs, cc=CLANG, cxx=CLANGXX):
    """jobs are (src, obj, flags), gives back the objects or stops on the first errors"""
    def up_to_date(src, obj, deps):
        if not os.path.exists(obj) or not os.path.exists(deps):
            return False
        t = os.path.getmtime(obj)
        text = open(deps, encoding='utf-8', errors='replace').read().replace('\\\n', ' ')
        if ': ' not in text:
            return False
        files = [f.replace('\\ ', ' ') for f in re.split(r'(?<!\\)\s+', text.split(': ', 1)[1]) if f]
        for f in files:
            try:
                if os.path.getmtime(f) > t:
                    return False
            except OSError:
                return False
        return True

    def one(job):
        src, obj, flags = job
        stamp = obj + '.flags'
        deps = obj + '.d'
        key = hashlib.sha1(' '.join(flags).encode()).hexdigest()
        if up_to_date(src, obj, deps) and os.path.exists(stamp) and open(stamp).read() == key:
            return None
        os.makedirs(os.path.dirname(obj), exist_ok=True)
        compiler = cxx if src.endswith(('.cpp', '.cc')) else cc
        p = subprocess.run([compiler, '-c', src, '-o', obj, '-MMD', '-MF', deps] + flags, capture_output=True, text=True)
        if p.returncode:
            return f'--- {src}\n{p.stderr[-6000:]}'
        open(stamp, 'w').write(key)
        if p.stderr.strip() and '-w' not in flags:
            return f'(warnings) {src}\n{p.stderr}'
        return None
    errors = []
    with ThreadPoolExecutor(os.cpu_count() or 8) as ex:
        for msg in ex.map(one, jobs):
            if msg:
                errors.append(msg)
    hard = [e for e in errors if not e.startswith('(warnings)')]
    for e in errors:
        print(e)
    if hard:
        print(f'{len(hard)} of {len(jobs)} files failed')
        sys.exit(1)
    return [j[1] for j in jobs]


def obj_path(src, kind):
    return norm(os.path.join(OUT, 'obj', kind, hashlib.sha1((src + kind).encode()).hexdigest()[:8] + '_' + os.path.basename(src) + '.o'))


def port_headers():
    inc = os.path.join(OUT, 'include', 'android')
    os.makedirs(inc, exist_ok=True)
    for h in ('log.h',):
        shutil.copyfile(f'{LLVM}/sysroot/usr/include/android/{h}', os.path.join(inc, h))
    ids = []
    for line in open(f'{AOSP}/core/libcutils/include/private/android_filesystem_config.h'):
        m = re.match(r'#define AID_(\w+)\s+(\d+)', line)
        if m and not m.group(1).endswith(('_START', '_END')) and m.group(1) not in ('APP', 'USER'):
            ids.append((m.group(1).lower(), int(m.group(2))))
    with open(os.path.join(OUT, 'include', 'generated_android_ids.h'), 'w', newline='\n') as h:
        h.write('// Generated by win/tools/build.py from android_filesystem_config.h.\n#pragma once\n')
        h.write('#include <private/android_filesystem_config.h>\n\n')
        h.write('struct android_id_info {\n  const char name[17];\n  unsigned aid;\n};\n\n')
        h.write('static const struct android_id_info android_ids[] = {\n')
        for name, aid in ids:
            h.write(f'    {{"{name}", {aid}}},\n')
        h.write('};\n\n#define android_id_count (sizeof(android_ids) / sizeof(android_ids[0]))\n')


def build_libc():
    port_headers()
    gen = os.path.join(WIN, 'libc', 'gen')
    os.makedirs(gen, exist_ok=True)
    subprocess.check_call([sys.executable, '-I', os.path.join(HERE, 'gen-syscalls.py'), f'{BIONIC}/libc/SYSCALLS.TXT',
                           f'{BIONIC}/libc/kernel/uapi/asm-x86/asm/unistd_64.h',
                           os.path.join(gen, 'w32_syscalls.c'), os.path.join(gen, 'w32_syscalls.h')])
    units, libc, _ = libc_sources()
    jobs = [(src, obj_path(src, module), libc_flags(module, src, mflags)) for module, src, mflags in units]
    ssrcs, sd = scudo_units()
    jobs += [(s, obj_path(s, 'scudo'), scudo_flags(sd)) for s in ssrcs]
    jobs += [(s, obj_path(s, 'win'), win_flags(s, libc)) for s in win_units()]
    only = [a for a in sys.argv[2:] if not a.startswith('--')]
    if only:
        jobs = [j for j in jobs if any(o in j[0] for o in only)]
    objs = compile_all(jobs)
    if only:
        return
    version_script = os.path.join(OUT, 'libc.map')
    subprocess.check_call([sys.executable, '-I', os.path.join(HERE, 'gen-version-script.py'), BIONIC, version_script])
    builtins = f'{resource_dir()}/lib/linux/libclang_rt.builtins-x86_64-android.a'
    unwind = f'{resource_dir()}/lib/linux/x86_64/libunwind.a'
    rsp = os.path.join(OUT, 'libc.rsp')
    with open(rsp, 'w', encoding='utf-8') as f:
        f.write('\n'.join(f'"{o}"' for o in objs))
    cmd = [CLANGXX, '--target=x86_64-linux-android36', '-shared', '-nostdlib', '-fuse-ld=lld', '-o', os.path.join(OUT, 'libc.so'),
           '-Wl,-soname,libc.so', '-Wl,-Bsymbolic', '-Wl,-e,__w32_libc_start', '-Wl,--gc-sections', '-Wl,-z,max-page-size=4096',
           '-Wl,--hash-style=both', '-Wl,-z,now', '-Wl,--no-undefined', '-Wl,--build-id=sha1',
           f'-Wl,--version-script={version_script}', '-Wl,--undefined-version', f'@{rsp}', unwind, builtins]
    p = subprocess.run(cmd, capture_output=True, text=True)
    if p.returncode:
        lines = p.stderr.splitlines()
        undef = sorted({l.split('symbol: ')[1] for l in lines if 'undefined symbol:' in l})
        print('\n'.join(lines[:60]))
        if undef:
            print(f'{len(undef)} undefined:', ' '.join(undef))
        sys.exit(1)
    print('built', os.path.join(OUT, 'libc.so'))


def isa_scanner(name='BLOX7_ISA_SCANNER', extra=()):
    digest = hashlib.sha256()
    for part in (('boot', 'isa.c'), ('boot', 'isa.h'), ('include', 'w32boot.h')) + extra:
        with open(os.path.join(WIN, *part), 'rb') as f:
            digest.update(f.read().replace(b'\r\n', b'\n'))
    return f'-D{name}=0x{digest.hexdigest()[:16]}ull'


def boot_objects(folder, *names):
    objects = []
    for name in names:
        objects.append(os.path.join(folder, name + '.o'))
        subprocess.check_call([f'{MINGW}/bin/clang.exe', '-O2', '-Wall', '-Wextra', *([isa_scanner()] if name == 'isa' else []), '-c',
                               os.path.join(WIN, 'boot', name + '.c'), '-o', objects[-1]])
    return objects


def build_boot():
    os.makedirs(OUT, exist_ok=True)
    src = os.path.join(WIN, 'boot')
    res = os.path.join(OUT, 'boot.res.o')
    subprocess.check_call([f'{MINGW}/bin/llvm-windres.exe', '-I', src, '-O', 'coff', os.path.join(src, 'boot.rc'), res])
    cmd = [f'{MINGW}/bin/clang.exe', '-O2', '-Wall', '-Wextra', isa_scanner(), '-municode', '-mwindows', '-o',
           os.path.join(OUT, 'blox7.exe'),
           os.path.join(WIN, 'boot', 'blox7.c'), os.path.join(WIN, 'boot', 'boot.c'), os.path.join(WIN, 'boot', 'isa.c'),
           os.path.join(WIN, 'boot', 'vista.c'), os.path.join(WIN, 'boot', 'xp.c'), os.path.join(WIN, 'boot', 'xp_calls.c'),
           os.path.join(WIN, 'boot', 'xp_load.c'), os.path.join(WIN, 'boot', 'xp_crash.c'),
           os.path.join(WIN, 'boot', 'xp_cores.c'), res, *VISTA, '-static']
    subprocess.check_call(cmd)
    print('built', os.path.join(OUT, 'blox7.exe'))
    console = [c.replace('blox7.exe', 'blox7-console.exe') if c.endswith('blox7.exe') else c for c in cmd]
    console = [c for c in console if c != '-mwindows'] + ['-mconsole']
    subprocess.check_call(console)
    print('built', os.path.join(OUT, 'blox7-console.exe'))
    check_xp(READOBJ, XP_IMPORTS, os.path.join(OUT, 'blox7.exe'), os.path.join(OUT, 'blox7-console.exe'))


def build_bridge_sources():
    src = os.environ.get('BLOX7_DEPS_SRC', 'D:/toolchains/src-vista')
    work = os.path.join(OUT, 'bridge-ast')
    os.makedirs(work, exist_ok=True)
    gen = os.path.join(WIN, 'bridge', 'gen')
    with open(os.path.join(work, 'sdl.c'), 'w') as f:
        f.write('#define VK_NO_PROTOTYPES 1\n#include <vulkan/vulkan_core.h>\n#include <SDL3/SDL.h>\n#include <SDL3/SDL_vulkan.h>\n'
                '#include <SDL3_ttf/SDL_ttf.h>\n#include <SDL3_ttf/SDL_textengine.h>\n')
    with open(os.path.join(work, 'gl.c'), 'w') as f:
        f.write('#define GL_GLEXT_PROTOTYPES 1\n#include <GLES3/gl32.h>\n#include <GLES2/gl2ext.h>\n')
    for name, extra in (('sdl', [f'-I{src}/SDL/include', f'-I{src}/SDL_ttf/include', f'-I{VULKAN_HEADERS}/include']),
                        ('gl', [])):
        with open(os.path.join(work, f'{name}.json'), 'w', encoding='utf-8') as out:
            subprocess.check_call([CLANG, '--target=x86_64-linux-android28', '-fsyntax-only', '-Xclang', '-ast-dump=json']
                                  + extra + [os.path.join(work, f'{name}.c')], stdout=out)
    tool = [sys.executable, '-I', os.path.join(HERE, 'gen-bridge.py')]
    sdl_ast, gl_ast = os.path.join(work, 'sdl.json'), os.path.join(work, 'gl.json')
    subprocess.check_call(tool + [sdl_ast, 'SDL/include/SDL3/', 'SDL3.dll', os.path.join(gen, 'sdl3_bridge.c'),
                                  '--manual', 'SDL_GL_CreateContext,SDL_GL_MakeCurrent,SDL_GL_SwapWindow,SDL_IOFromFile,'
                                  'SDL_LoadFile,'
                                  'SDL_Vulkan_LoadLibrary,SDL_Vulkan_GetVkGetInstanceProcAddr,'
                                  'SDL_Vulkan_CreateSurface,SDL_Vulkan_DestroySurface',
                                  '--attach', 'SDL_WaitEventTimeout,SDL_WaitEvent,SDL_Delay,SDL_DelayNS,SDL_DelayPrecise'])
    subprocess.check_call([sys.executable, '-I', os.path.join(HERE, 'gen-vulkan-bridge.py'),
                           f'{VULKAN_HEADERS}/include/vulkan', f'{VULKAN_HEADERS}/registry/vk.xml',
                           os.path.join(gen, 'vulkan_bridge.c')])
    subprocess.check_call(tool + [sdl_ast, 'SDL_ttf/include/', 'SDL3_ttf.dll', os.path.join(gen, 'ttf_bridge.c'),
                                  '--manual', 'TTF_OpenFont'])
    gles = os.path.join(gen, 'gles_bridge.c')
    subprocess.check_call(tool + [gl_ast, 'GLES3/,GLES2/', 'opengl', gles, '--resolver', 'gles_bridge_resolve',
                                  '--include', 'GLES3/gl32.h,GLES2/gl2ext.h',
                                  '--hook', 'glShaderSource=gles_shader_source,glCompileShader=gles_compile_shader,'
                                  'glTexImage2D=gles_tex_image_2d,glTexSubImage2D=gles_tex_sub_image_2d,'
                                  'glCompressedTexImage2D=gles_compressed_tex_image_2d,'
                                  'glCompressedTexSubImage2D=gles_compressed_tex_sub_image_2d,'
                                  'glCompressedTexSubImage3D=gles_compressed_tex_sub_image_3d,'
                                  'glTexSubImage3D=gles_tex_sub_image_3d,glTexImage3D=gles_tex_image_3d,'
                                  'glTexImage3DOES=gles_tex_image_3d_oes,'
                                  'glCompressedTexImage3DOES=gles_compressed_tex_image_3d,'
                                  'glCompressedTexSubImage3DOES=gles_compressed_tex_sub_image_3d,'
                                  'glCopyTexImage2D=gles_copy_tex_image_2d,'
                                  'glCompressedTexImage3D=gles_compressed_tex_image_3d,'
                                  'glTexStorage2D=gles_tex_storage_2d,glTexStorage3D=gles_tex_storage_3d,'
                                  'glTexStorage2DEXT=gles_tex_storage_2d,glTexStorage3DEXT=gles_tex_storage_3d,'
                                  'glLinkProgram=gles_link_program,glBufferData=gles_buffer_data,'
                                  'glBufferSubData=gles_buffer_sub_data,glMapBufferRange=gles_map_buffer_range,'
                                  'glUnmapBuffer=gles_unmap_buffer,glClientWaitSync=gles_client_wait_sync,'
                                  'glFinish=gles_finish,glFlush=gles_flush,glReadPixels=gles_read_pixels,'
                                  'glBindFramebuffer=gles_bind_framebuffer,'
                                  'glFramebufferTextureLayer=gles_framebuffer_texture_layer,'
                                  'glFramebufferTexture3DOES=gles_framebuffer_texture_3d_oes,glBindImageTexture=gles_bind_image_texture,'
                                  'glCopyTexSubImage3D=gles_copy_tex_sub_image_3d,glCopyTexSubImage3DOES=gles_copy_tex_sub_image_3d,'
                                  'glTexSubImage3DOES=gles_tex_sub_image_3d,'
                                  'glDeleteFramebuffers=gles_delete_framebuffers,'
                                  'glCopyImageSubData=gles_copy_image_sub_data_core,glCopyImageSubDataEXT=gles_copy_image_sub_data,'
                                  'glCopyImageSubDataOES=gles_copy_image_sub_data,'
                                  'glGetPointerv=gles_get_pointerv,glGetPointervKHR=gles_get_pointerv,'
                                  'glGenerateMipmap=gles_generate_mipmap,glDeleteTextures=gles_delete_textures,'
                                  'glGetTexLevelParameteriv=gles_get_tex_level_parameteriv,'
                                  'glGetTexLevelParameterfv=gles_get_tex_level_parameterfv,'
                                  'glGetString=gles_get_string,glGetStringi=gles_get_stringi,'
                                  'glGetIntegerv=gles_get_integerv,glGetInteger64v=gles_get_integer64v,'
                                  'glGetFloatv=gles_get_floatv,glGetBooleanv=gles_get_booleanv,'
                                  'glTexParameterf=gles_tex_parameterf,'
                                  'glEnableVertexAttribArray=gles_enable_vertex_attrib_array,'
                                  'glDisableVertexAttribArray=gles_disable_vertex_attrib_array,'
                                  'glBindVertexArray=gles_bind_vertex_array,glBindVertexArrayOES=gles_bind_vertex_array,'
                                  'glDeleteVertexArrays=gles_delete_vertex_arrays,'
                                  'glDeleteVertexArraysOES=gles_delete_vertex_arrays,'
                                  'glCreateShader=gles_create_shader,glDeleteShader=gles_delete_shader,'
                                  'glShaderBinary=gles_shader_binary,glCreateProgram=gles_create_program,'
                                  'glDeleteProgram=gles_delete_program,glAttachShader=gles_attach_shader,'
                                  'glDetachShader=gles_detach_shader,glBindAttribLocation=gles_bind_attrib_location,'
                                  'glTransformFeedbackVaryings=gles_transform_feedback_varyings,'
                                  'glBindFragDataLocationEXT=gles_bind_frag_data_location,'
                                  'glBindFragDataLocationIndexedEXT=gles_bind_frag_data_location_indexed,'
                                  'glProgramParameteri=gles_program_parameteri,glProgramParameteriEXT=gles_program_parameteri,'
                                  'glProgramBinary=gles_program_binary,glProgramBinaryOES=gles_program_binary',
                                  '--before', '^gl(Multi)?Draw(?!Buffers)=gles_attrib_flush,^glGetVertexAttrib=gles_attrib_flush',
                                  '--manual', 'glDebugMessageCallback,glDebugMessageCallbackKHR,'
                                  'glInsertEventMarkerEXT,glPushGroupMarkerEXT,glPopGroupMarkerEXT'])
    with open(gles, encoding='utf-8') as f:
        lines = f.read().split('\n')
    lines.insert(1, '#define GL_GLEXT_PROTOTYPES 1')
    with open(gles, 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(lines))
    print('generated', gen)


def build_bridges():
    src = os.environ.get('BLOX7_DEPS_SRC', 'D:/toolchains/src-vista')
    flags = ['--target=x86_64-linux-android28', '-O2', '-fPIC', '-shared', '-fuse-ld=lld', '-Wl,--pack-dyn-relocs=relr',
             '-Wl,-z,now', '-Wall', '-Wextra', '-Wno-deprecated-declarations', '-Wl,--no-undefined', f'-L{OUT}',
             f'-I{src}/SDL/include', f'-I{src}/SDL_ttf/include', f'-I{VULKAN_HEADERS}/include', '-DVK_NO_PROTOTYPES',
             f'-I{WIN}/bridge']
    bridge = os.path.join(WIN, 'bridge')
    gles = os.path.join(OUT, 'libGLESv2.so.2')
    objdir = os.path.join(OUT, 'bridge-obj')
    os.makedirs(objdir, exist_ok=True)
    root = os.path.dirname(WIN)
    etc_objects = []
    for cc, extra in ((os.path.join(bridge, 'gles_etc.cc'), []),
                      (os.path.join(root, 'src', 'graphics', 'etc2_decoder.cc'), ['-mno-sse3'])):
        obj = os.path.join(objdir, os.path.basename(cc) + '.o')
        subprocess.check_call([CLANGXX, '--target=x86_64-linux-android28', '-std=c++17', '-O3', '-fvisibility=hidden', '-Wall',
                               '-Wextra', '-fPIC', *extra, '-c', f'-I{root}/include', '-o', obj, cc])
        etc_objects.append(obj)
    for soname, sources in (('libGLESv2.so.2', ['gen/gles_bridge.c', 'gles_manual.c'] + etc_objects + ['-lc++_static',
                                                                                                    '-lc++abi',
                                                                                                    '-Wl,--exclude-libs,ALL']),
                            ('libSDL3.so', ['gen/sdl3_bridge.c', 'sdl3_manual.c', 'gen/vulkan_bridge.c', 'vulkan_manual.c',
                                            gles]),
                            ('libSDL3_ttf.so', ['gen/ttf_bridge.c', 'ttf_manual.c', '-lSDL3'])):
        out = os.path.join(OUT, soname)
        files = [f if f.startswith('-') or os.path.isabs(f) else os.path.join(bridge, f) for f in sources]
        subprocess.check_call([CLANG] + flags + [f'-Wl,-soname,{soname}', '-o', out] + files)
        print('built', out)


def build_webview():
    sdk = os.environ.get('BLOX7_WEBVIEW2_SDK', 'D:/toolchains/src/webview2-sdk/pkg/build/native')
    root = os.path.dirname(WIN)
    out = os.path.join(OUT, 'blox7_webview_helper.exe')
    cmd = [f'{MINGW}/bin/clang++.exe', '-std=c++20', '-O2', '-Wall', '-Wextra', '-Wno-missing-field-initializers', '-municode',
           '-static', '-o', out,
           os.path.join(WIN, 'webview', 'blox7_webview_helper_win.cc'),
           os.path.join(root, 'src', 'webview', 'webview_helper_policy.cc'),
           os.path.join(WIN, 'webview2', 'wv2folder.cpp'), *boot_objects(OUT, 'vista', 'xp'),
           f'-isystem{sdk}/include', f'-I{root}/src', f'-I{root}/include', f'-I{OUT}/deps/include',
           '-Wl,--subsystem,windows', *VISTA,
           '-lole32', '-lws2_32', '-lgdi32', '-luser32', '-luuid', '-lcomctl32', '-lshell32', '-lversion']
    subprocess.check_call(cmd)
    check_xp(READOBJ, XP_IMPORTS, out)
    shutil.copyfile(f'{sdk}/x64/WebView2Loader.dll', os.path.join(OUT, 'WebView2Loader.dll'))
    print('built', out)


def write_default_config(gen):
    with open(os.path.join(os.path.dirname(WIN), 'src', 'runtime', 'runtime_config_bootstrap.cc'), encoding='utf-8') as f:
        source = f.read()
    start = source.index('R"yaml(') + len('R"yaml(')
    yaml = source[start:source.index(')yaml"', start)]
    with open(os.path.join(gen, 'default_config.h'), 'w', encoding='utf-8', newline='\n') as f:
        f.write('#pragma once\ninline constexpr char kDefaultConfig[] = R"blox7(' + yaml + ')blox7";\n')


def policy_flags(*policies):
    names = set()
    for policy in policies:
        with open(os.path.join(os.path.dirname(WIN), 'src', 'runtime', f'{policy}_policy.cc'), encoding='utf-8') as f:
            names |= set(re.findall(r'"((?:D|S)?F(?:Flag|Int|String|Log)[A-Za-z0-9_]+)"', f.read()))
    return names


def write_forced_flags(gen):
    names = policy_flags('performance', 'frame_rate', 'http_client', 'texture_memory', 'crash_report', 'graphics_launch',
                         'roblox_desktop_app')
    pins = direct3d9.pins()
    if any(name in names for name, _ in pins):
        sys.exit('Direct3D 9 pins a flag that another policy forces')
    included = os.path.exists(os.path.join(OUT, 'dist', 'bin', 'b7d3d9.dll'))
    with open(os.path.join(gen, 'forced_flags.h'), 'w', encoding='utf-8', newline='\n') as f:
        f.write('#pragma once\n#include <array>\n\ninline constexpr const char* kForcedFlags[] = {\n')
        f.write(''.join(f'    "{name}",\n' for name in sorted(names)))
        f.write('};\n\nstruct PinnedFlag {\n  const char* name;\n  const char* raw;\n};\n\n'
                f'inline constexpr bool kDirect3D9Included = {"true" if included else "false"};\n'
                f'inline constexpr std::array<PinnedFlag, {len(pins)}> kDirect3D9Pins = {{{{\n')
        for name, value in pins:
            raw = value if re.fullmatch(r'-?[0-9]+', value) and re.match(r'(?:D|S)?F(?:Int|Log)', name) else f'\\"{value}\\"'
            f.write(f'    {{"{name}", "{raw}"}},\n')
        f.write('}};\n')


def write_roots():
    if subprocess.call([sys.executable, '-I', os.path.join(HERE, 'trust-anchors.py')]):
        sys.exit(1)


def update_jobs(deps):
    includes = [f'-I{deps}/bearssl/inc', f'-I{deps}/zlib']
    flags = ['-O2', '-Wall', '-Wextra', '-ffunction-sections', '-fdata-sections'] + includes
    jobs = [(path, obj_path(path, 's7deps'), ['-O2', '-w', '-ffunction-sections', '-fdata-sections', f'-I{deps}/bearssl/src'] + includes)
            for path in sorted(norm(p) for p in glob.glob(f'{deps}/bearssl/src/**/*.c', recursive=True))]
    return jobs + [(norm(os.path.join(WIN, 'studio7', 'net.c')), obj_path('net', 's7'), flags),
                   (norm(os.path.join(WIN, 'update', 'update.c')), obj_path('update', 's7'), flags)]


def webview2_jobs(deps):
    lzma = f'{deps}/lzma/C'
    plain = ['-O2', '-w', '-ffunction-sections', '-fdata-sections']
    jobs = [(f'{lzma}/{name}.c', obj_path(f'{lzma}/{name}.c', 'wv2deps'), plain) for name in ('LzmaDec', 'Bcj2')]
    flags = ['-std=c++20', '-municode', '-O2', '-Wall', '-Wextra', '-ffunction-sections', '-fdata-sections',
             f'-I{deps}/bearssl/inc', f'-I{lzma}']
    return jobs + [(norm(os.path.join(WIN, 'webview2', name + '.cpp')), obj_path(name, 'wv2'), flags)
                   for name in ('wv2adapt', 'wv2folder', 'wv2setup', 'wv2unpack', 'wv2vista', 'wv2xp')]


def build_vista_layer(out, rc):
    os.makedirs(out, exist_ok=True)
    cc = f'{MINGW}/bin/clang.exe'
    src = os.path.join(WIN, 'webview2', 'vista')
    obj = compile_all([(norm(os.path.join(src, 'b7vista.c')), obj_path('b7vista', 'vista'),
                        ['-O2', '-Wall', '-Wextra', '-Werror', '-ffreestanding', '-fno-builtin', '-fno-stack-protector'])], cc)
    names = sorted(os.path.splitext(os.path.basename(p))[0] for p in glob.glob(os.path.join(src, '*.def')))
    with open(rc, encoding='utf-8') as f:
        listed = sorted(re.findall(r'"vista/(\w+)\.dll"', f.read()))
    if listed != names:
        sys.exit(f'{rc} embeds {listed}, win/webview2/vista has {names}')
    for name in names:
        code = obj + ['-Wl,--entry=DllMain', '-lkernel32', '-luser32'] if name == 'b7vista' else ['-Wl,--entry=', '-lkernel32']
        subprocess.check_call([cc, '-shared', '-nostdlib', '-Wl,--no-insert-timestamp', '-o', os.path.join(out, name + '.dll'),
                               os.path.join(src, name + '.def')] + code + VISTA)


def build_xp_layer(out):
    os.makedirs(out, exist_ok=True)
    cc = f'{MINGW}/bin/clang.exe'
    src = os.path.join(WIN, 'webview2', 'xp')
    flags = ['-O2', '-Wall', '-Wextra', '-Werror', '-ffunction-sections', '-fdata-sections']
    obj = compile_all([(norm(p), obj_path(p, 'xp'), flags) for p in sorted(glob.glob(os.path.join(src, '*.c')))], cc)
    res = os.path.join(out, 'b7xp.res.o')
    subprocess.check_call([f'{MINGW}/bin/llvm-windres.exe', '-I', src, '-O', 'coff', os.path.join(src, 'b7xp.rc'), res])
    dll = os.path.join(out, 'b7xp.dll')
    subprocess.check_call([cc, '-shared', '-static', '-s', '-Wl,--no-insert-timestamp', '-Wl,--gc-sections', '-Wl,--image-base,0x1f0000000',
                           '-o', dll, os.path.join(src, 'b7xp.def'), *obj, *boot_objects(out, 'xp'), res, '-luuid', *XP])
    check_xp(READOBJ, XP_IMPORTS, dll)


BLOX7_EARLY = {'advapi32.dll', 'kernel32.dll', 'msvcrt.dll', 'ws2_32.dll'}
BLOX7_LATE = {'crypt32.dll', 'gdi32.dll', 'setupapi.dll', 'shell32.dll', 'user32.dll'}


def check_blox7_imports(exe):
    early = {name.lower() for name in pe_imports(READOBJ, exe)} - BLOX7_LATE
    if early != BLOX7_EARLY:
        sys.exit(f'{exe} loads {sorted(early - BLOX7_EARLY)} at its start: nothing that brings user32.dll in may come before keep_vista_frames()')
    check_xp(READOBJ, XP_IMPORTS, exe)


def build_blox7():
    gen = os.path.join(OUT, 'blox7')
    os.makedirs(gen, exist_ok=True)
    subprocess.check_call([sys.executable, '-I', os.path.join(HERE, 'dist.py')])
    subprocess.check_call([sys.executable, '-I', os.path.join(HERE, 'pack-blox7.py'), os.path.join(OUT, 'dist'), gen])
    write_default_config(gen)
    write_forced_flags(gen)
    write_roots()
    src = os.path.join(WIN, 'blox7')
    build_vista_layer(os.path.join(gen, 'vista'), os.path.join(src, 'blox7.rc'))
    build_xp_layer(os.path.join(gen, 'xp'))
    res = os.path.join(gen, 'blox7.res.o')
    subprocess.check_call([f'{MINGW}/bin/llvm-windres.exe', '-I', src, '-I', gen, '-O', 'coff',
                           os.path.join(src, 'blox7.rc'), res])
    boot = boot_objects(gen, 'boot', 'isa', 'vista', 'xp', 'xp_calls', 'xp_load', 'xp_crash', 'xp_cores', 'x87')
    # windows can't tell Blox7.exe from the runtime's blox7.exe, so the launcher gets a folder of its own
    release = os.path.join(OUT, 'release')
    os.makedirs(release, exist_ok=True)
    exe = os.path.join(release, 'Blox7.exe')
    try:
        open(exe, 'ab').close()
    except PermissionError:
        exe = os.path.join(release, 'Blox7.new.exe')
        print('Blox7.exe is running, so this build goes to Blox7.new.exe')
    deps = os.environ.get('BLOX7_DEPS_SRC', 'D:/toolchains/src-vista')
    objects = os.path.join(gen, 'objects.rsp')
    with open(objects, 'w', encoding='utf-8') as f:
        f.write('\n'.join(f'"{o}"' for o in compile_all(update_jobs(deps) + webview2_jobs(deps),
                                                         f'{MINGW}/bin/clang.exe', f'{MINGW}/bin/clang++.exe')))
    cmd = [f'{MINGW}/bin/clang++.exe', '-std=c++20', '-O2', '-Wall', '-Wextra', '-municode', '-mwindows', '-I', gen,
           os.path.join(src, 'main.cpp'), os.path.join(src, 'runtime.cpp'), os.path.join(src, 'certs.cpp'),
           os.path.join(src, 'settings.cpp'), os.path.join(src, 'ui.cpp'), os.path.join(src, 'update.cpp'),
           os.path.join(src, 'paint_d2d.cpp'), os.path.join(src, 'paint_gdi.cpp'), os.path.join(src, 'picture.cpp'),
           os.path.join(src, 'opengl_probe.cpp'), os.path.join(src, 'xp.cpp'),
           os.path.join(src, 'platform_update.cpp'), os.path.join(src, 'graphics_card.cpp'),
           os.path.join(src, 'direct3d9.cpp'), os.path.join(src, 'direct3d9_probe.cpp'), f'-I{deps}/bearssl/inc', *boot, res,
           f'@{objects}',
           '-o', exe, '-static', '-lws2_32', '-lcrypt32', '-lsetupapi', '-luuid', '-ldelayimp', '-Wl,--gc-sections',
           *(f'-Wl,--delayload={name}' for name in sorted(BLOX7_LATE)), *XP]
    subprocess.check_call(cmd)
    check_blox7_imports(exe)
    print('built', exe, f'{os.path.getsize(exe) / 1048576:.1f} MB')


WIN7 = ['-Wl,--major-subsystem-version,6', '-Wl,--minor-subsystem-version,1', '-Wl,--major-os-version,6',
        '-Wl,--minor-os-version,1']
S7_LAYER = (('s7kernel', ('kernel', 'sync', 'time', 'file', 'version', 'compose', 'crt'),
             ('kernel32', 'bcrypt', 'ntdll'), 'DllMain'),
            ('s7user', ('user',), ('user32', 'gdi32', 'kernel32'), ''),
            ('s7ws2', ('net', 'crt'), ('ws2_32', 'kernel32'), ''),
            ('s7mf', ('media',), ('mfplat', 'kernel32'), ''),
            ('s7nomf', ('nomf',), ('kernel32',), ''),
            ('s7bcp', ('rng',), ('bcrypt',), ''),
            ('s7rt', ('winrt', 'crt'), ('ole32', 'kernel32'), ''),
            ('s7adv', ('adv',), ('kernel32',), ''))
S7_VISTA_LAYER = (('s7kernel', ('kernel', 'sync', 'time', 'file', 'version', 'compose', 'crt', 'vista'),
                   ('kernel32', 'bcrypt', 'ntdll'),
                   'DllMain'),
                  ('s7user', ('user', 'touch'), ('user32', 'gdi32', 'kernel32'), ''),
                  ('s7ws2', ('net', 'crt'), ('ws2_32', 'kernel32'), ''),
                  ('s7mf', ('media',), ('mfplat', 'kernel32'), ''),
                  ('s7nomf', ('nomf',), ('kernel32',), ''),
                  ('s7bcp', ('rng',), ('bcrypt',), ''),
                  ('s7rt', ('winrt', 'crt'), ('ole32', 'kernel32'), ''),
                  ('s7adv', ('adv',), ('kernel32',), ''),
                  ('s7shell', ('shell',), ('kernel32',), ''),
                  ('s7ole', ('ole',), ('ole32',), ''))


S7_NOTICES = """Studio7 third-party notices

Studio7 is not affiliated with or endorsed by Roblox Corporation or Microsoft. Roblox and the Roblox logo are
trademarks of Roblox Corporation. Windows is a trademark of Microsoft. Studio7 does not include Roblox Studio: it
downloads Roblox's own packages from Roblox's servers and checks each one against the checksums Roblox publishes.

Studio7.exe contains the software below, each under its own license.

 1. zlib - https://zlib.net
    Unpacks Roblox's packages.

 2. BearSSL - https://bearssl.org
    TLS 1.2 for the downloads. Windows decides which certificates are trusted, and when it doesn't have a
    site's root certificate, or that root has expired, BearSSL checks the site against the Mozilla CA
    certificate list below.

 3. Mozilla CA certificate list - https://curl.se/docs/caextract.html
    The root certificates for that check, inside Studio7.exe, from Mozilla's certdata.txt as curl publishes it,
    under the Mozilla Public License 2.0. Its source is at
    https://hg.mozilla.org/projects/nss/file/tip/lib/ckfw/builtins/certdata.txt. Studio7 also refuses the
    certificates Mozilla revoked in OneCRL.

 4. Microsoft Edge WebView2 Runtime - https://developer.microsoft.com/microsoft-edge/webview2/
    It isn't part of Studio7.exe: on Windows Vista, 7, 8 and 8.1, and on 10 and 11 when Windows has no WebView2,
    Studio7 downloads WebView2 Runtime 109.0.1518.140 from Microsoft and sets it up for Roblox Studio. It includes
    Microsoft Defender SmartScreen, which collects and sends your information to Microsoft as disclosed in
    Microsoft's Privacy Statement at https://aka.ms/privacy and the Microsoft Edge Privacy Whitepaper at
    https://learn.microsoft.com/en-us/microsoft-edge/privacy-whitepaper#smartscreen. On Windows 7 and 8.1 it may
    periodically check for updates, and download and install them without any additional notice.

 5. LZMA SDK - https://www.7-zip.org/sdk.html
    Unpacks WebView2 109 from Microsoft's file: LzmaDec.c and Bcj2.c from the LZMA SDK 25.01 by Igor Pavlov,
    unmodified, which is in the public domain.
"""


S7_LAYER_FLAGS = ['-O2', '-Wall', '-Wextra', '-Werror', '-ffreestanding', '-fno-builtin', '-fno-stack-protector',
                  '-fasynchronous-unwind-tables']


def build_studio7_layer(out):
    src = os.path.join(WIN, 'studio7', 'layer')
    os.makedirs(out, exist_ok=True)
    cc = f'{MINGW}/bin/clang.exe'
    flags = S7_LAYER_FLAGS
    names = sorted({name for _, parts, _, _ in S7_LAYER for name in parts})
    objs = dict(zip(names, compile_all([(norm(os.path.join(src, name + '.c')), obj_path(name, 's7layer'), flags)
                                        for name in names], cc)))
    primitives = os.path.join(out, 'bcryptprimitives.a')
    subprocess.check_call([f'{MINGW}/bin/llvm-dlltool.exe', '-m', 'i386:x86-64', '-d', os.path.join(src, 'bcryptprimitives.def'),
                           '-l', primitives])
    for dll, parts, libs, entry in S7_LAYER:
        subprocess.check_call([cc, '-shared', '-nostdlib', f'-Wl,--entry={entry}', '-Wl,--no-insert-timestamp', '-o',
                               os.path.join(out, dll + '.dll')] + [objs[name] for name in parts] +
                              [os.path.join(src, dll + '.def'), primitives] + ['-l' + lib for lib in libs] + WIN7)


def build_studio7_vista_layer(out):
    src = os.path.join(WIN, 'studio7', 'layer')
    os.makedirs(out, exist_ok=True)
    cc = f'{MINGW}/bin/clang.exe'
    flags = S7_LAYER_FLAGS + ['-DS7_VISTA']
    names = sorted({name for _, parts, _, _ in S7_VISTA_LAYER for name in parts})
    objs = dict(zip(names, compile_all([(norm(os.path.join(src, name + '.c')), obj_path(name, 's7layer-vista'), flags)
                                        for name in names], cc)))
    for dll, parts, libs, entry in S7_VISTA_LAYER:
        definition = os.path.join(src, 'vista', dll + '.def')
        if not os.path.exists(definition):
            definition = os.path.join(src, dll + '.def')
        subprocess.check_call([cc, '-shared', '-nostdlib', f'-Wl,--entry={entry}', '-Wl,--no-insert-timestamp', '-o',
                               os.path.join(out, dll + '.dll')] + [objs[name] for name in parts] +
                              [definition] + ['-l' + lib for lib in libs] + VISTA)


def build_studio7():
    deps = os.environ.get('BLOX7_DEPS_SRC', 'D:/toolchains/src-vista')
    src = os.path.join(WIN, 'studio7')
    gen = os.path.join(OUT, 'studio7')
    layer = os.path.join(gen, 'layer')
    cc, cxx = f'{MINGW}/bin/clang.exe', f'{MINGW}/bin/clang++.exe'
    build_studio7_layer(layer)
    build_studio7_vista_layer(os.path.join(gen, 'layer-vista'))
    build_vista_layer(os.path.join(gen, 'vista'), os.path.join(src, 'studio7.rc'))
    write_roots()
    rule = '=' * 110
    root = os.path.dirname(WIN)
    with open(os.path.join(root, 'NOTICE'), encoding='utf-8') as f:
        notices = f.read().replace('\r\n', '\n').strip('\n') + f'\n\n{rule}\n' + S7_NOTICES
    licenses = (('zlib', f'{deps}/zlib/LICENSE'), ('BearSSL', f'{deps}/bearssl/LICENSE.txt'),
                ('Mozilla CA certificate list', os.path.join(WIN, 'licenses', 'mpl-2.0.txt')),
                ('Microsoft Edge WebView2 Runtime', os.path.join(WIN, 'licenses', 'webview2-runtime.txt')))
    for number, (name, path) in enumerate(licenses, 1):
        with open(path, encoding='utf-8', errors='replace') as f:
            notices += f'\n{rule}\n{number}. {name}\n{rule}\n' + f.read().replace('\r\n', '\n').strip('\n') + '\n'
    with open(os.path.join(root, 'LICENSE'), encoding='utf-8') as f:
        terms = f.read().replace('\r\n', '\n').split('END OF TERMS AND CONDITIONS')[0].rstrip().strip('\n')
    notices += f'\n{rule}\nStudio7\'s license\n{rule}\n{terms}\n\n   END OF TERMS AND CONDITIONS\n'
    with open(os.path.join(gen, 'licenses.txt'), 'w', encoding='utf-8-sig', newline='\r\n') as f:
        f.write(notices)
    res = os.path.join(gen, 'studio7.res.o')
    subprocess.check_call([f'{MINGW}/bin/llvm-windres.exe', '-I', src, '-I', gen, '-O', 'coff', os.path.join(src, 'studio7.rc'), res])
    tool_res = os.path.join(gen, 's7tool.res.o')
    subprocess.check_call([f'{MINGW}/bin/llvm-windres.exe', '-I', src, '-O', 'coff', os.path.join(src, 's7tool.rc'), tool_res])

    includes = [f'-I{deps}/bearssl/inc', f'-I{deps}/zlib']
    flags = ['-O2', '-Wall', '-Wextra', '-ffunction-sections', '-fdata-sections'] + includes
    engine = ('bind', 'embed', 'install', 'links', 'luau', 'mods', 'pe', 'setup', 'stub', 'watch', 'zip', 's7tool')
    jobs = update_jobs(deps) + webview2_jobs(deps)
    jobs += [(f'{deps}/zlib/{name}.c', obj_path(f'{deps}/zlib/{name}.c', 's7deps'), ['-O2', '-w', '-ffunction-sections', '-fdata-sections'] + includes)
             for name in ('adler32', 'crc32', 'inffast', 'inflate', 'inftrees', 'zutil')]
    jobs += [(norm(os.path.join(src, name + '.c')), obj_path(name, 's7'), flags) for name in engine]
    window_parts = ('main', 'ui', 'pick', 'platform_update', 'media_pack')
    jobs += [(norm(os.path.join(src, name + '.cpp')), obj_path(name, 's7'), ['-std=c++20', '-municode'] + flags)
             for name in window_parts]
    objs = compile_all(jobs, cc, cxx)
    tool, window = objs[-len(window_parts) - 1], objs[-len(window_parts):]
    shared = os.path.join(gen, 'shared.rsp')
    with open(shared, 'w', encoding='utf-8') as f:
        f.write('\n'.join(f'"{o}"' for o in objs[:-len(window_parts) - 1]))
    libs = ['-lws2_32', '-lcrypt32', '-ladvapi32', '-lshell32', '-lversion', '-lpsapi', '-static', '-Wl,--gc-sections'] + VISTA
    release = os.path.join(OUT, 'release')
    os.makedirs(release, exist_ok=True)
    exe = os.path.join(release, 'Studio7.exe')
    try:
        open(exe, 'ab').close()
    except PermissionError:
        exe = os.path.join(release, 'Studio7.new.exe')
        print('Studio7.exe is running, so this build goes to Studio7.new.exe')
    subprocess.check_call([cxx, '-municode', '-mwindows'] + window + [f'@{shared}', res, '-o', exe] + libs)
    print('built', exe, f'{os.path.getsize(exe) / 1024:.0f} KB')
    subprocess.check_call([cxx, '-municode', '-mconsole', tool, f'@{shared}', tool_res, '-o', os.path.join(gen, 's7tool.exe')] + libs)

    test = os.path.join(gen, 'test')
    os.makedirs(test, exist_ok=True)
    dlls = [os.path.join(layer, name + '.dll') for name, _, _, _ in S7_LAYER]
    for dll in dlls:
        shutil.copyfile(dll, os.path.join(test, os.path.basename(dll)))
    subprocess.check_call([cc, '-O2', '-Wall', '-Wextra', '-shared', os.path.join(WIN, 'test', 's7loader.c'), '-o',
                           os.path.join(test, 'WebView2Loader.dll'), '-static'] + WIN7)
    linked = [dll for dll in dlls if os.path.basename(dll) != 's7nomf.dll']
    subprocess.check_call([cc, '-O2', '-Wall', '-Wextra', '-mconsole', os.path.join(WIN, 'test', 's7layer.c'), '-o',
                           os.path.join(test, 's7layer.exe')] + linked + ['-lgdi32', '-lole32', '-static'] + WIN7)
    subprocess.check_call([cc, '-O2', '-Wall', '-Wextra', '-mconsole', os.path.join(WIN, 'test', 's7compose.c'), '-o',
                           os.path.join(test, 's7compose.exe'), '-ld3d11', '-ldxgi', '-ldxguid', '-lgdi32',
                           '-static'] + WIN7)
    download = os.path.join(gen, 's7download.o')
    subprocess.check_call([cc, '-c', os.path.join(WIN, 'test', 's7download.c'), '-o', download] + flags)
    faked = (obj_path('net', 's7'), obj_path('setup', 's7'))
    rest = os.path.join(gen, 's7download.rsp')
    with open(rest, 'w', encoding='utf-8') as f:
        f.write('\n'.join(f'"{o}"' for o in objs[:-len(window_parts) - 1] if o not in faked))
    subprocess.check_call([cxx, '-mconsole', download, f'@{rest}', '-o', os.path.join(test, 's7download.exe')] + libs)
    watch = os.path.join(gen, 's7watch.o')
    subprocess.check_call([cc, '-c', os.path.join(WIN, 'test', 's7watch.c'), '-o', watch] + flags)
    subprocess.check_call([cxx, '-mconsole', watch, f'@{shared}', '-o', os.path.join(test, 's7watch.exe')] + libs)
    net = os.path.join(gen, 's7net.o')
    subprocess.check_call([cc, '-c', os.path.join(WIN, 'test', 's7net.c'), '-o', net] + flags)
    subprocess.check_call([cxx, '-mconsole', net, f'@{shared}', '-o', os.path.join(test, 's7net.exe')] + libs)

    vista_test = os.path.join(gen, 'test-vista')
    os.makedirs(vista_test, exist_ok=True)
    vista_dlls = [os.path.join(gen, 'layer-vista', name + '.dll') for name, _, _, _ in S7_VISTA_LAYER]
    for dll in vista_dlls:
        shutil.copyfile(dll, os.path.join(vista_test, os.path.basename(dll)))
    shutil.copyfile(os.path.join(test, 'WebView2Loader.dll'), os.path.join(vista_test, 'WebView2Loader.dll'))
    dep = os.path.join(vista_test, 'dep')
    os.makedirs(dep, exist_ok=True)
    make_dll = [cc, '-O2', '-Wall', '-Wextra', '-shared', '-nostdlib', '-Wl,--entry=', '-Wl,--no-insert-timestamp']
    subprocess.check_call(make_dll + ['-DS7_DEP_REAL', os.path.join(WIN, 'test', 's7dep.c'), '-o', os.path.join(dep, 'b7vista.dll')] +
                          VISTA)
    subprocess.check_call(make_dll + ['-DS7_DEP_REAL', os.path.join(WIN, 'test', 's7dep.c'), '-o', os.path.join(dep, 's7depdelay.dll')] +
                          VISTA)
    subprocess.check_call(make_dll + [os.path.join(WIN, 'test', 's7dep.c'), os.path.join(WIN, 'test', 's7depvalue.def'), '-o',
                                      os.path.join(dep, 's7depvalue.dll')] + VISTA)
    forwarder = os.path.join(gen, 's7depvalue.a')
    subprocess.check_call([f'{MINGW}/bin/llvm-dlltool.exe', '-m', 'i386:x86-64', '-d', os.path.join(WIN, 'test', 's7depvalue.def'),
                           '-l', forwarder])
    subprocess.check_call(make_dll + ['-DS7_DEP_TOP', os.path.join(WIN, 'test', 's7dep.c'), '-o',
                                      os.path.join(dep, 'EmbeddedBrowserWebView.dll'), forwarder] + VISTA)
    vista_linked = [dll for dll in vista_dlls if os.path.basename(dll) != 's7nomf.dll']
    subprocess.check_call([cc, '-O2', '-Wall', '-Wextra', '-mconsole', os.path.join(WIN, 'test', 's7layer.c'), '-o',
                           os.path.join(vista_test, 's7layer.exe')] + vista_linked + ['-lgdi32', '-lole32', '-static'] + VISTA)
    subprocess.check_call([cc, '-O2', '-Wall', '-Wextra', '-mconsole', os.path.join(WIN, 'test', 's7vista.c'), '-o',
                           os.path.join(vista_test, 's7vista.exe')] + vista_linked + ['-lole32', '-static'] + VISTA)
    print('built', os.path.join(gen, 's7tool.exe'), 'and the layer tests in', test, 'and', vista_test)


def build_d3d9():
    script = os.path.join(WIN, 'd3d9', 'build.py')
    if not os.path.exists(script):
        print('the source of the Direct3D 9 renderer is not here, nothing to build')
        return
    subprocess.check_call([sys.executable, '-I', script])


if __name__ == '__main__':
    what = sys.argv[1] if len(sys.argv) > 1 else 'libc'
    if '--clean' in sys.argv:
        shutil.rmtree(os.path.join(OUT, 'obj'), ignore_errors=True)
    {'libc': build_libc, 'boot': build_boot, 'bridges': build_bridges, 'bridge-sources': build_bridge_sources, 'webview': build_webview,
     'blox7': build_blox7, 'studio7': build_studio7, 'd3d9': build_d3d9}[what]()
