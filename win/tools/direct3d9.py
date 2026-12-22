"""the finished files of the Direct3D 9 renderer, whose source is closed: from BLOX7_D3D9, <BLOX7_DEPS_SRC>/d3d9-win or the last own build"""
import os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
WIN = os.path.dirname(HERE)
SRC = os.environ.get('BLOX7_DEPS_SRC', 'D:/toolchains/src-vista')
FILES = ('b7d3d9.dll', 'b7shaders.exe', 'libb7d3d9.so')
PINS = 'pins.txt'
NOTES = 'version.txt'


def number(header, name):
    with open(os.path.join(os.path.dirname(WIN), 'include', 'direct3d9', header), encoding='utf-8') as f:
        return re.search(rf'^#define {name} (\d+)u$', f.read(), re.M).group(1)


def folder():
    given = os.environ.get('BLOX7_D3D9')
    for place in [given] if given else [os.path.join(SRC, 'd3d9-win'), os.path.join(WIN, 'out', 'd3d9', 'finished')]:
        if os.path.exists(os.path.join(place, NOTES)):
            return place
    if given:
        sys.exit(f'BLOX7_D3D9 is {given}, there is no {NOTES} in it')
    return None


def check(place):
    with open(os.path.join(place, NOTES), encoding='utf-8') as f:
        notes = f.read()
    for what, wanted in (('interface', number('host.h', 'BLOX7_D3D9_VERSION')), ('shader table', number('table_file.h', 'B9SH_REVISION'))):
        found = re.search(rf'^{what} (\d+)$', notes, re.M)
        if not found or found.group(1) != wanted:
            sys.exit(f'{place} has {what} {found.group(1) if found else "unknown"}, this tree needs {what} {wanted}')


def pins():
    place = folder()
    if place is None:
        return []
    with open(os.path.join(place, PINS), encoding='utf-8') as f:
        return [tuple(line.rstrip('\n').split('\t')) for line in f]
