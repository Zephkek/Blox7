"""writes the export lists of studio7's shim dlls (win/studio7/layer/s7*.def, and win/studio7/layer/vista/s7*.def
for the windows vista build) from a windows 7 system32
usage: studio7-exports.py <system32 dir>"""
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
LAYER = os.path.join(os.path.dirname(HERE), 'studio7', 'layer')
OURS = {
    'kernel32': ('s7kernel', ['WaitOnAddress', 'WakeByAddressSingle', 'WakeByAddressAll', 'GetSystemTimePreciseAsFileTime',
                              'GetCurrentThreadStackLimits', 'CreateFile2', 'CopyFile2', 'PrefetchVirtualMemory',
                              'VerifyVersionInfoW'],
                 ['S7Anchor', 'DCompositionCreateDevice', 'DCompositionCreateDevice2', 'DCompositionCreateDevice3'],
                 ['WakeAllConditionVariable', 'WakeConditionVariable', 'LoadLibraryExW', 'LoadLibraryA',
                  'GetProcAddress']),
    'user32': ('s7user', ['GetDpiForWindow', 'GetDpiForSystem', 'GetSystemMetricsForDpi', 'AdjustWindowRectExForDpi',
                          'GetCurrentInputMessageSource'], [], ['RegisterClassExW', 'SendMessageW']),
    'ws2_32': ('s7ws2', ['GetAddrInfoExW', 'GetAddrInfoExCancel', 'GetAddrInfoExOverlappedResult'], [], []),
    'mfplat': ('s7mf', ['MFCreateDXGIDeviceManager', 'MFCreateDXGISurfaceBuffer'], [], ['MFTEnumEx']),
    'bcryptprimitives': ('s7bcp', ['ProcessPrng'], [], []),
    'advapi32': ('s7adv', ['EventSetInformation'], [], []),
}
VISTA = {
    'kernel32': ('s7kernel', ['TryAcquireSRWLockExclusive', 'TryAcquireSRWLockShared', 'GetActiveProcessorCount',
                              'GetCurrentProcessorNumberEx', 'GetLogicalProcessorInformationEx', 'GetThreadGroupAffinity',
                              'SetThreadGroupAffinity', 'FindFirstFileExW', 'FindFirstFileExA', 'LoadLibraryW'],
                 ('K32', 'psapi')),
    'user32': ('s7user', ['ChangeWindowMessageFilterEx', 'CloseTouchInputHandle', 'GetTouchInputInfo', 'IsTouchWindow',
                          'RegisterTouchWindow', 'UnregisterTouchWindow'], None),
    'shell32': ('s7shell', ['Shell_NotifyIconGetRect'], None),
    'ole32': ('s7ole', ['CoGetApartmentType'], None),
}


def exports(path):
    with open(path, 'rb') as f:
        d = f.read()
    pe = struct.unpack_from('<I', d, 0x3c)[0]
    count = struct.unpack_from('<H', d, pe + 6)[0]
    opt = pe + 24
    if struct.unpack_from('<H', d, opt)[0] != 0x20b:
        sys.exit(f'{path} is not a 64-bit dll')
    sections = [struct.unpack_from('<IIII', d, opt + struct.unpack_from('<H', d, pe + 20)[0] + 40 * i + 8)
                for i in range(count)]

    def at(rva):
        for size, va, raw_size, raw in sections:
            if va <= rva < va + max(size, raw_size):
                return rva - va + raw
        sys.exit(f'{path} has a bad export table')

    table = at(struct.unpack_from('<I', d, opt + 112)[0])
    base, _, names, _, name_rvas, ordinals = struct.unpack_from('<IIIIII', d, table + 16)
    out = []
    for i in range(names):
        start = at(struct.unpack_from('<I', d, at(name_rvas) + 4 * i)[0])
        out.append((d[start:d.index(b'\0', start)].decode('ascii'), base + struct.unpack_from('<H', d, at(ordinals) + 2 * i)[0]))
    return out


def write_def(folder, dll, shim, added, plain, replaced, real, moved=None):
    def target(name):
        if name in replaced:
            return 's7_' + name
        if moved and name.startswith(moved[0]):
            return f'{moved[1]}.{name[len(moved[0]):]}'
        return f'{dll}.{name}'

    lines = [f'LIBRARY {shim}', 'EXPORTS']
    lines += [f'    {name} = {target(name)} @{ordinal}' for name, ordinal in real if name not in added]
    free = max(ordinal for _, ordinal in real) + 1000
    lines += [f'    {name} = s7_{name} @{free + i}' for i, name in enumerate(added)]
    lines += [f'    {name} @{free + len(added) + i}' for i, name in enumerate(plain)]
    os.makedirs(folder, exist_ok=True)
    with open(os.path.join(folder, shim + '.def'), 'w', encoding='ascii', newline='\n') as f:
        f.write('\n'.join(lines) + '\n')
    print(f'{os.path.relpath(os.path.join(folder, shim), LAYER)}.def: {len(real)} names from {dll}.dll, '
          f'{len(added) + len(replaced)} of our own')


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    for dll, (shim, added, plain, replaced) in OURS.items():
        write_def(LAYER, dll, shim, added, plain, replaced, exports(os.path.join(sys.argv[1], dll + '.dll')))
    for dll, (shim, more, moved) in VISTA.items():
        _, added, plain, replaced = OURS.get(dll, (shim, [], [], []))
        write_def(os.path.join(LAYER, 'vista'), dll, shim, added, plain, replaced + more,
                  exports(os.path.join(sys.argv[1], dll + '.dll')), moved)


if __name__ == '__main__':
    main()
