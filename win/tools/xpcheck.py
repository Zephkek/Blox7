"""stops a build whose programs use functions nobody has looked up in windows xp x64: one that is missing there and the program does not start.
the same for sahf after a status word, which the toolchain's math functions use and the first 64 bit pentium 4 lacks
usage: xpcheck.py <llvm-readobj> <names.txt> <program...>"""
import re
import struct
import subprocess
import sys

SAHF = re.compile(rb'\xdf\xe0(?:\xd9\xc0)?\x9e[\x70-\x7f]')


def pe_imports(readobj, path):
    imports, dll = {}, None
    for line in subprocess.check_output([readobj, '--coff-imports', path], text=True).splitlines():
        if m := re.match(r'\s*Name: (\S+)$', line):
            dll = m.group(1)
            imports.setdefault(dll, [])
        elif dll and (m := re.match(r'\s*Symbol: (\S+)', line)):
            imports[dll].append(m.group(1))
    return imports


def code_sections(path):
    with open(path, 'rb') as f:
        data = f.read()
    header = struct.unpack_from('<I', data, 60)[0]
    count, size = struct.unpack_from('<H12xH', data, header + 6)
    for i in range(count):
        length, start, flags = struct.unpack_from('<II12xI', data, header + 24 + size + 40 * i + 16)
        if flags & 0x20:
            yield data[start:start + length]


def check_xp(readobj, names, *programs):
    known = {}
    with open(names, encoding='ascii') as f:
        for line in f:
            dll, *listed = line.split()
            known.setdefault(dll, set()).update(listed)
    for program in programs:
        unknown = [f'{name} ({dll})' for dll, used in pe_imports(readobj, program).items() for name in used
                   if name not in known.get(dll.lower(), ())]
        if unknown:
            sys.exit(f'{program} uses {", ".join(sorted(unknown))}: not in {names}. '
                     'look them up in the files of windows xp x64 sp2, bring our own for what is missing, then add the names')
        if any(SAHF.search(code) for code in code_sections(program)):
            sys.exit(f'{program} uses sahf, probably in a math function of the toolchain. '
                     'link win/boot/x87.c, and add the function to it when it is a new one')


if __name__ == '__main__':
    check_xp(*sys.argv[1:])
