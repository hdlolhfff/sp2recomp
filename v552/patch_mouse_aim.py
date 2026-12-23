"""Add the direct mouse hook to the verified USA v5.5.2 camera update."""
from pathlib import Path

from prepare import DATA, EXEFS, MAIN_BUILD

ROOT = Path(__file__).resolve().parent
SITE = 0x103F5C4
EXPECTED = bytes.fromhex('e82240b9 1f0d0071')
ANCHOR = 'L_103F5C4:;\n'
CALL = '    nx::sp2::apply_direct_mouse_aim(c); // main+103F5C4\n'
INCLUDE = '#include "sp2_mouse_aim.h"\n'


def apply():
    with (EXEFS / 'main').open('rb') as executable:
        executable.seek(0x40)
        if executable.read(32).hex() != MAIN_BUILD:
            raise ValueError('Direct mouse aim requires the USA v5.5.2 executable')
    with (DATA / 'analysis/main.bin').open('rb') as image:
        image.seek(SITE)
        if image.read(len(EXPECTED)) != EXPECTED:
            raise ValueError('Direct mouse aim instruction site does not match')
    source = ROOT / 'gen/main/code_334.cpp'
    text = source.read_text()
    if text.count(ANCHOR) != 1:
        raise ValueError('Direct mouse aim generated anchor does not match')
    if CALL not in text:
        source.write_text(INCLUDE + text.replace(ANCHOR, ANCHOR + CALL, 1))


if __name__ == '__main__':
    apply()
