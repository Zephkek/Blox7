"""writes what webview2 109 needs to run on windows vista: win/webview2/vista/*.def (a forwarder dll for each
system dll the runtime imports something vista lacks from, and b7vista.def, the functions b7vista.c implements)
and win/webview2/wv2vista.h (the import names blox7 renames in the runtime's files, where the dlls go, and where
msedgewebview2.exe names the dll its sandbox hooks kernel32!BaseThreadInitThunk in: blox7 writes there the dll that
really holds that function, an extended kernel's kernel32 only forwards it)
usage: webview2-vista.py <webview2 109 folder> <windows 7 sp1 system32> <vista sp2 system32>..."""
import hashlib
import os
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
WV2 = os.path.join(os.path.dirname(HERE), 'webview2')
LAYER = os.path.join(WV2, 'vista')
OUT = os.path.join(WV2, 'wv2vista.h')
SHIMS = {'kernel32': 'kernel7', 'user32': 'user7', 'shell32': 'shell7', 'cfgmgr32': 'cfgmgr7', 'powrprof': 'power7',
         'secur32': 'secur7', 'credui': 'cred7', 'mf': 'm7', 'mfplat': 'mfplt7', 'mfreadwrite': 'mfread7'}
WRAPPED = {'kernel32': {'FindFirstFileExA', 'FindFirstFileExW'}}
OURS = 'b7vista'
HOOK = ('msedgewebview2.exe', 'kernel32.dll', 'BaseThreadInitThunk')


def fail(text):
    sys.exit('webview2-vista: ' + text)


class Pe:
    def __init__(self, path):
        self.path = path
        with open(path, 'rb') as f:
            self.d = f.read()
        d = self.d
        pe = struct.unpack_from('<I', d, 0x3C)[0]
        if d[pe:pe + 4] != b'PE\0\0':
            fail(f'{path} is not a pe file')
        self.machine, count = struct.unpack_from('<HH', d, pe + 4)
        opt = pe + 24
        self.x64 = struct.unpack_from('<H', d, opt)[0] == 0x20B
        first = opt + struct.unpack_from('<H', d, pe + 20)[0]
        self.sections = [struct.unpack_from('<IIII', d, first + 40 * i + 8) for i in range(count)]
        self.code = [s for i, s in enumerate(self.sections)
                     if struct.unpack_from('<I', d, first + 40 * i + 36)[0] & 0x20000000]
        dirs = opt + (112 if self.x64 else 96)
        self.dirs = [struct.unpack_from('<II', d, dirs + 8 * i) for i in range(16)]

    def at(self, rva):
        for size, va, raw_size, raw in self.sections:
            if va <= rva < va + max(size, raw_size):
                return rva - va + raw
        fail(f'{self.path}: rva {rva:#x} is in no section')

    def text(self, rva):
        start = self.at(rva)
        return self.d[start:self.d.index(b'\0', start)].decode('ascii')

    def rva(self, offset):
        for size, va, raw_size, raw in self.sections:
            if raw <= offset < raw + raw_size:
                return offset - raw + va
        return None

    def references(self):
        out = {}
        for size, va, raw_size, raw in self.code:
            code = self.d[raw:raw + min(size, raw_size)]
            for m in re.finditer(rb'[\x48\x4c]\x8d[\x05\x0d\x15\x1d\x25\x2d\x35\x3d]', code):
                at = m.start()
                target = va + at + 7 + struct.unpack_from('<i', code, at + 3)[0]
                out.setdefault(target, []).append((va + at, code[at:at + 3]))
        return out

    def names(self, table):
        out, step = [], 8 if self.x64 else 4
        flag = 1 << (63 if self.x64 else 31)
        while True:
            thunk = struct.unpack_from('<Q' if self.x64 else '<I', self.d, self.at(table))[0]
            if not thunk:
                return out
            out.append(f'#{thunk & 0xFFFF}' if thunk & flag else self.text((thunk & 0x7FFFFFFF) + 2))
            table += step

    def imports(self):
        out = []
        rva = self.dirs[1][0]
        while rva:
            first, _, _, name, iat = struct.unpack_from('<IIIII', self.d, self.at(rva))
            if not name:
                break
            out.append(('static', self.text(name), self.at(name), self.names(first or iat)))
            rva += 20
        rva = self.dirs[13][0]
        while rva:
            fields = struct.unpack_from('<IIIIIIII', self.d, self.at(rva))
            if not fields[1]:
                break
            if not fields[0] & 1:
                fail(f'{self.path} has an old-style delay import table')
            out.append(('delay', self.text(fields[1]), self.at(fields[1]), self.names(fields[4])))
            rva += 32
        return out

    def exports(self):
        rva = self.dirs[0][0]
        if not rva:
            return set()
        _, _, names, _, name_rvas = struct.unpack_from('<IIIII', self.d, self.at(rva) + 16)
        return {self.text(struct.unpack_from('<I', self.d, self.at(name_rvas) + 4 * i)[0]) for i in range(names)}


def sandbox_hook(folder):
    module, dll, function = HOOK
    pe = Pe(os.path.join(folder, module))
    refs = pe.references()
    wanted = {pe.rva(m.start()) for m in re.finditer(re.escape(function.encode() + b'\0'), pe.d)}
    hits = []
    for m in re.finditer(re.escape(dll.encode('utf-16le') + b'\0\0'), pe.d):
        rva = pe.rva(m.start())
        if m.start() % 2 or rva is None:
            continue
        for at, opcode in refs.get(rva, []):
            following = pe.d[pe.at(at + 7):pe.at(at + 7) + 7]
            target = at + 14 + struct.unpack_from('<i', following, 3)[0]
            if opcode == b'\x48\x8d\x15' and following[:3] == b'\x4c\x8d\x05' and target in wanted:
                if len(refs[rva]) != 1:
                    fail(f'{module}: the name the sandbox hooks {function} in is used elsewhere too')
                hits.append(m.start())
    if len(hits) != 1:
        fail(f'{module}: found {len(hits)} places where the sandbox hooks {dll}!{function}')
    return hits[0]


def system_exports(folder):
    present = {name.lower(): name for name in os.listdir(folder)}
    table = {}
    for dll in list(SHIMS) + ['psapi']:
        real = present.get(dll + '.dll')
        table[dll] = Pe(os.path.join(folder, real)).exports() if real else set()
    return table


def fixed_files():
    with open(os.path.join(WV2, 'wv2files.h'), encoding='utf-8') as f:
        text = f.read()
    rows = re.findall(r'\{L"([^"]+)", \d+, \d+, ([01]),\s+"([0-9a-f]{64})"\}', text)
    if not rows:
        fail('no files in wv2files.h')
    return [(name.replace('\\\\', '\\'), digest) for name, fixed, digest in rows if fixed == '1']


def main():
    if len(sys.argv) < 4:
        fail(__doc__)
    folder, win7 = sys.argv[1], system_exports(sys.argv[2])
    vistas = [system_exports(path) for path in sys.argv[3:]]
    vista = {dll: set.intersection(*(v[dll] for v in vistas)) for dll in vistas[0]}
    if not vista['kernel32'] or not win7['kernel32']:
        fail('a system32 folder has no kernel32.dll')
    patches, wanted, folders = [], {dll: set() for dll in SHIMS}, {}
    for name, digest in fixed_files():
        if not name.lower().endswith(('.dll', '.exe')):
            continue
        path = os.path.join(folder, name)
        with open(path, 'rb') as f:
            if hashlib.sha256(f.read()).hexdigest() != digest:
                fail(f'{name} is not the file wv2files.h pins')
        pe = Pe(path)
        if pe.machine != 0x8664:
            continue
        entries = [(kind, dll, offset, fns) for kind, dll, offset, fns in pe.imports()
                   if dll.lower()[:-4] in SHIMS and dll.lower().endswith('.dll')]
        short = {dll.lower()[:-4] for _, dll, _, fns in entries
                 if any(not fn.startswith('#') and fn not in vista[dll.lower()[:-4]] for fn in fns)}
        for kind, dll, offset, fns in entries:
            base = dll.lower()[:-4]
            if base not in short:
                continue
            shim = SHIMS[base] + '.dll'
            if len(shim) > len(dll) or pe.d[offset:offset + len(dll) + 1] != dll.encode() + b'\0':
                fail(f'{name}: cannot rename {dll}')
            patches.append((name, offset, dll, shim))
            wanted[base].update(fns)
            folders.setdefault(os.path.dirname(name), set()).add(SHIMS[base])
    ours = []
    for dll, fns in wanted.items():
        if not fns:
            continue
        ordinals = sorted(int(fn[1:]) for fn in fns if fn.startswith('#'))
        lines = [f'LIBRARY {SHIMS[dll]}', 'EXPORTS']
        lines += [f'    b7_ordinal_{n} = {dll}.#{n} @{n} NONAME' for n in ordinals]
        number = max(ordinals, default=0) + 1
        for fn in sorted(fn for fn in fns if not fn.startswith('#')):
            if fn in WRAPPED.get(dll, ()) or (fn not in vista[dll] and fn in win7[dll] and
                                              not (dll == 'kernel32' and fn.startswith('K32'))):
                target = f'{OURS}.{fn}'
                ours.append(fn)
            elif fn not in vista[dll] and dll == 'kernel32' and fn.startswith('K32'):
                if fn[3:] not in vista['psapi']:
                    fail(f'psapi has no {fn[3:]}')
                target = f'psapi.{fn[3:]}'
            else:
                target = f'{dll}.{fn}'
            lines.append(f'    {fn} = {target} @{number}')
            number += 1
        with open(os.path.join(LAYER, SHIMS[dll] + '.def'), 'w', encoding='ascii', newline='\n') as f:
            f.write('\n'.join(lines) + '\n')
        print(f'{SHIMS[dll]}.def: {len(fns)} names from {dll}.dll')
    if len(set(ours)) != len(ours):
        fail('two system dlls want the same function from b7vista')
    with open(os.path.join(LAYER, OURS + '.def'), 'w', encoding='ascii', newline='\n') as f:
        f.write('\n'.join([f'LIBRARY {OURS}', 'EXPORTS'] + [f'    {fn} = b7_{fn}' for fn in sorted(ours)]) + '\n')
    print(f'{OURS}.def: {len(ours)} functions of our own')

    lines = ['#pragma once', '', 'struct wv2_vista_patch {', '  const wchar_t* module;', '  unsigned offset;',
             '  const char* from;', '  const char* to;', '};', '',
             'static const struct wv2_vista_patch wv2_vista_patches[] = {']
    for name, offset, dll, shim in sorted(patches, key=lambda p: (p[0].lower(), p[1])):
        quoted = name.replace('\\', '\\\\')
        lines.append(f'    {{L"{quoted}", {offset}, "{dll}", "{shim}"}},')
    lines += ['};', '', 'struct wv2_vista_shim {', '  const wchar_t* folder;', '  const wchar_t* name;', '};', '',
              'static const struct wv2_vista_shim wv2_vista_shims[] = {']
    for where in sorted(folders, key=str.lower):
        quoted = where.replace('\\', '\\\\')
        for shim in [OURS] + sorted(folders[where]):
            lines.append(f'    {{L"{quoted}", L"{shim}.dll"}},')
    module, dll, function = HOOK
    lines += ['};', '', 'struct wv2_vista_hook {', '  const wchar_t* module;', '  unsigned offset;', '  const char* dll;',
              '  const char* function;', '};', '',
              'static const struct wv2_vista_hook wv2_vista_thread_hook = {',
              f'    L"{module}", {sandbox_hook(folder)}, "{dll}", "{function}"}};', '']
    if max(len(line) for line in lines) > 120:
        fail('a line of the header is over 120 columns')
    with open(OUT, 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(lines))
    files = len({p[0] for p in patches})
    print(f'wrote {OUT}: {len(patches)} renames in {files} files, shims in {len(folders)} folders')


if __name__ == '__main__':
    main()
