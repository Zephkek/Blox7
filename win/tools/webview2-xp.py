"""writes what webview2 109 needs to run on windows xp x64: win/webview2/xp/b7xp.def (every function the runtime's
files take from a system dll that lacks something on xp: forwarded, ours, or one that says it isn't there) and
win/webview2/wv2xp.h (the words blox7 changes in the runtime's files so that they take those functions from
b7xp.dll, an address of its own for each dll, and the sha-256 of each finished file)
usage: webview2-xp.py <webview2 109 folder> <windows xp x64 sp2 system32>"""
import hashlib
import importlib
import os
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
WV2 = os.path.join(os.path.dirname(HERE), 'webview2')
LAYER = os.path.join(WV2, 'xp')
OUT = os.path.join(WV2, 'wv2xp.h')
vista = importlib.import_module('webview2-vista')

OURS = 'b7xp'
NAME = b'b7xp.dll\0\0\0\0'
FIRST_BASE, BASE_STEP = 0x200000000, 0x1000000
DIRECTWRITE = 'dwritemin.dll'
CRT = 'api-ms-win-crt-'
ENCLAVE_CRT = 'ucrtbase_enclave.dll'
ORDINALS = {'ws2_32.dll': 0, 'shell32.dll': 2000, 'd3d12.dll': 4000}
RENAMED = {'_crt_atexit': 'atexit'}
REFUSED = {
    'advapi32.dll': 'no_service', 'api-ms-win-core-psm-appnotify-l1-1-0.dll': 'no_service',
    'api-ms-win-core-winrt-error-l1-1-0.dll': 'no_function', 'api-ms-win-core-winrt-l1-1-0.dll': 'no_interface',
    'api-ms-win-core-winrt-string-l1-1-0.dll': 'no_interface', 'bcrypt.dll': 'no_cipher',
    'bluetoothapis.dll': 'no_interface', 'cfgmgr32.dll': 'no_service', 'credui.dll': 'no_service',
    'd3d11.dll': 'no_direct3d', 'd3d12.dll': 'no_direct3d', 'd3d9.dll': 'no_direct3d9ex', 'dbghelp.dll': 'no_function',
    'dwmapi.dll': 'no_composition', 'dxgi.dll': 'no_direct3d', 'dxva2.dll': 'no_interface', 'esent.dll': 'no_database',
    'iphlpapi.dll': 'no_service', 'mf.dll': 'no_interface', 'mfplat.dll': 'no_interface',
    'mfreadwrite.dll': 'no_interface', 'mfsensorgroup.dll': 'no_interface', 'ncrypt.dll': 'no_key_storage',
    'ndfapi.dll': 'no_interface', 'pdh.dll': 'no_service', 'powrprof.dll': 'no_service', 'propsys.dll': 'no_interface',
    'rstrtmgr.dll': 'no_service', 'secur32.dll': 'no_service', 'setupapi.dll': 'no_function',
    'shell32.dll': 'no_interface', 'uiautomationcore.dll': 'no_interface', 'urlmon.dll': 'no_interface',
    'wer.dll': 'no_interface', 'wevtapi.dll': 'no_function', 'wininet.dll': 'no_service', 'winusb.dll': 'no_function'}
REFUSED_ALONE = {
    'FreeMibTable': 'nothing', 'InternetFreeCookies': 'nothing', 'SspiFreeAuthIdentity': 'nothing',
    'SspiLocalFree': 'nothing', 'UiaReturnRawElementProvider': 'no_function', 'Wow64GetThreadContext': 'no_function',
    'WerRegisterRuntimeExceptionModule': 'no_interface',
    'PowerRegisterForEffectivePowerModeNotifications': 'no_interface',
    'PowerUnregisterFromEffectivePowerModeNotifications': 'no_interface'}


def fail(text):
    sys.exit('webview2-xp: ' + text)


class Pe(vista.Pe):
    def descriptors(self):
        rva = self.dirs[1][0]
        while rva:
            first, _, _, name, iat = struct.unpack_from('<IIIII', self.d, self.at(rva))
            if not name:
                break
            yield self.at(rva) + 12, name, self.text(name).lower(), [first, iat] if first else [iat]
            rva += 20
        rva = self.dirs[13][0]
        while rva:
            attributes, name, _, _, names = struct.unpack_from('<IIIII', self.d, self.at(rva))
            if not name:
                break
            if not attributes & 1:
                fail(f'{self.path} has an old-style delay import table')
            yield self.at(rva) + 4, name, self.text(name).lower(), [names]
            rva += 32

    def every_export(self):
        rva, size = self.dirs[0]
        if not rva:
            return set()
        base, count, names, functions = struct.unpack_from('<IIII', self.d, self.at(rva) + 16)
        table = struct.unpack_from(f'<{count}I', self.d, self.at(functions))
        return self.exports() | {f'#{base + i}' for i, function in enumerate(table) if function}


def ours():
    found = set()
    for name in sorted(os.listdir(LAYER)):
        if name.endswith('.c'):
            with open(os.path.join(LAYER, name), encoding='utf-8') as f:
                text = f.read()
            found |= set(re.findall(r'^(?!static)[^\s#].*\bb7_(\w+)\([^;{]*\)\s*\{', text, re.M))
            found |= set(re.findall(r'^ELSEWHERE\(\w+, (\w+)\);', text, re.M))
    return found


def shared():
    with open(os.path.join(os.path.dirname(WV2), 'boot', 'xp.h'), encoding='utf-8') as f:
        named = set(re.findall(r'\bxp_(\w+)\(', f.read()))
    with open(os.path.join(os.path.dirname(WV2), 'boot', 'xp.c'), encoding='utf-8') as f:
        return named, set(re.findall(r'^THUNK\((\w+)\);', f.read(), re.M))


def move(data, pe, base):
    size = struct.unpack_from('<I', data, pe.opt + 56)[0]
    old = struct.unpack_from('<Q', data, pe.opt + 24)[0]
    rva, length = pe.dirs[5]
    at = pe.at(rva)
    end = at + length
    while at < end:
        page, block = struct.unpack_from('<II', data, at)
        if not block:
            break
        for entry in struct.unpack_from(f'<{(block - 8) // 2}H', data, at + 8):
            if entry >> 12 == 0:
                continue
            place = pe.at(page + (entry & 0xFFF))
            value = struct.unpack_from('<Q', data, place)[0]
            if entry >> 12 != 10 or entry & 0xFFF > 0xFF8 or not 0 <= value - old <= size:
                fail(f'{pe.path}: a relocation blox7 cannot do')
            struct.pack_into('<Q', data, place, value - old + base)
        at += block
    struct.pack_into('<Q', data, pe.opt + 24, base)


def main():
    if len(sys.argv) != 3:
        fail(__doc__)
    folder, system = sys.argv[1], sys.argv[2]
    present = {name.lower(): os.path.join(system, name) for name in os.listdir(system)}
    exports = {}

    def there(dll, fn):
        if dll not in exports:
            exports[dll] = Pe(present[dll]).every_export() if dll in present else set()
        return fn in exports[dll]

    pes, own_files = [], set()
    for name, digest in vista.fixed_files():
        if not name.lower().endswith(('.dll', '.exe')):
            continue
        own_files.add(os.path.basename(name).lower())
        pe = Pe(os.path.join(folder, name))
        if hashlib.sha256(pe.d).hexdigest() != digest:
            fail(f'{name} is not the file wv2files.h pins')
        if pe.machine != 0x8664:
            continue
        pe.opt = struct.unpack_from('<I', pe.d, 0x3C)[0] + 24
        imports = [(dll.lower(), fns) for _, dll, _, fns in pe.imports()]
        crt = any(dll.startswith(CRT) for dll, _ in imports)
        if (crt and name.lower() != DIRECTWRITE) or any(dll == ENCLAVE_CRT for dll, _ in imports):
            continue
        pes.append((name, pe, imports))
    if not there('kernel32.dll', 'CreateFileW') or not there('ws2_32.dll', '#1'):
        fail('the system32 folder is not complete')

    short, files = set(), []
    for name, pe, imports in pes:
        lacking = {dll for dll, fns in imports if dll not in own_files and any(not there(dll, fn) for fn in fns)}
        if lacking:
            short |= lacking
            files.append((name, pe, imports))
    wanted = {}
    for name, pe, imports in files:
        for dll, fns in imports:
            if dll in short:
                wanted.setdefault(dll, set()).update(fns)

    written, (named, linked) = ours(), shared()
    lines, seen, counts, used = [], {}, {}, set()
    for dll in sorted(wanted):
        base = dll.rsplit('.', 1)[0]
        for fn in sorted(wanted[dll], key=lambda fn: (not fn.startswith('#'), int(fn[1:]) if fn[0] == '#' else 0, fn)):
            if fn.startswith('#'):
                if there(dll, fn):
                    kind, target = 'forwarded', f'{base}.{fn}'
                else:
                    kind, target = 'refused', f'b7_{REFUSED[dll]}'
                number = ORDINALS[dll] + int(fn[1:])
                lines.append(f'    {base}_{fn[1:]} = {target} @{number} NONAME')
                counts[kind] = counts.get(kind, 0) + 1
                continue
            crt = fn if there('msvcrt.dll', fn) else RENAMED.get(fn)
            if fn in written:
                kind, target = 'ours', f'b7_{fn}'
                used.add(fn)
            elif fn in named:
                kind, target = 'ours', f'xp_{fn}'
            elif there(dll, fn) and dll.endswith('.dll'):
                kind, target = 'forwarded', f'{base}.{fn}'
            elif fn in linked:
                kind, target = 'ours', fn
            elif dll == 'kernel32.dll' and fn.startswith('K32') and there('psapi.dll', fn[3:]):
                kind, target = 'forwarded', f'psapi.{fn[3:]}'
            elif dll.startswith(CRT) and crt and there('msvcrt.dll', crt):
                kind, target = 'forwarded', f'msvcrt.{crt}'
            elif fn in REFUSED_ALONE or dll in REFUSED:
                kind, target = 'refused', f'b7_{REFUSED_ALONE.get(fn, REFUSED.get(dll))}'
            else:
                fail(f'nothing answers for {dll}!{fn}')
            if seen.setdefault(fn, target) != target:
                fail(f'two system dlls have a {fn}')
            lines.append(f'    {fn} = {target}')
            counts[kind] = counts.get(kind, 0) + 1
            if kind == 'refused':
                print(f'  not on windows xp: {dll}!{fn} ({target[3:]})')
    by_name = sorted(written - used - set(REFUSED.values()) - set(REFUSED_ALONE.values()))
    lines += [f'    {fn} = b7_{fn}' for fn in by_name]
    print('  ours, only asked for by name:', ' '.join(by_name))
    with open(os.path.join(LAYER, OURS + '.def'), 'w', encoding='ascii', newline='\n') as f:
        f.write('\n'.join([f'LIBRARY {OURS}', 'EXPORTS'] + lines) + '\n')
    print(f'{OURS}.def:', ', '.join(f'{n} {kind}' for kind, n in sorted(counts.items())))

    files.sort(key=lambda row: (-len(row[1].d), row[0].lower()))
    rows, edits, base = [], [], FIRST_BASE
    for index, (name, pe, _) in enumerate(files):
        data, spot = bytearray(pe.d), None
        entries = [entry for entry in pe.descriptors() if entry[2] in short]
        for _, rva, dll, _ in entries:
            if spot is None and len(dll) + 1 >= len(NAME):
                spot = rva
        if spot is None:
            fail(f'{name} has no import name with room for {OURS}.dll')
        words = {pe.at(spot) + i: struct.unpack_from('<I', NAME, i)[0] for i in range(0, len(NAME), 4)}
        for offset, _, dll, tables in entries:
            words[offset] = spot
            for table in tables if ORDINALS.get(dll) else ():
                while struct.unpack_from('<Q', pe.d, pe.at(table))[0]:
                    value = struct.unpack_from('<Q', pe.d, pe.at(table))[0]
                    if value >> 63:
                        words[pe.at(table)] = (value & 0xFFFF) + ORDINALS[dll]
                    table += 8
        for offset, word in sorted(words.items()):
            old = struct.unpack_from('<I', pe.d, offset)[0]
            if old != word:
                edits.append((index, offset, old, word))
                struct.pack_into('<I', data, offset, word)
        place = 0
        if name.lower().endswith('.dll'):
            place = base
            base += -(-struct.unpack_from('<I', pe.d, pe.opt + 56)[0] // BASE_STEP) * BASE_STEP
            move(data, pe, place)
        rows.append((name.replace('\\', '\\\\'), place, hashlib.sha256(data).hexdigest()))
    text = ['#pragma once', '', 'struct wv2_xp_file {', '  const wchar_t* name;', '  unsigned long long base;',
            '  const char* sha256;', '};', '', 'static const struct wv2_xp_file wv2_xp_files[] = {']
    for name, place, digest in rows:
        text += [f'    {{L"{name}", {place:#x},', f'     "{digest}"}},']
    text += ['};', '', 'struct wv2_xp_edit {', '  unsigned file;', '  unsigned offset;', '  unsigned from;',
             '  unsigned to;', '};', '', 'static const struct wv2_xp_edit wv2_xp_edits[] = {']
    cells = [f'{{{file}, {offset:#x}, {old:#x}, {word:#x}}},' for file, offset, old, word in edits]
    text += ['    ' + ' '.join(cells[i:i + 2]) for i in range(0, len(cells), 2)] + ['};', '']
    if max(len(line) for line in text) > 120:
        fail('a line of the header is over 120 columns')
    with open(OUT, 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(text))
    print(f'wrote {OUT}: {len(edits)} changed words in {len(files)} files')


if __name__ == '__main__':
    main()
