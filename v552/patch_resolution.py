"""Version-checked v5.5.2 dynamic-resolution update-call hook."""
from pathlib import Path
import re
from prepare import DATA, EXEFS
ROOT=Path(__file__).resolve().parent
SITE=0x1850D08
TARGET=0x1AFE03C
BUILD='592c7051a4e620563d0296096d8f0ac500000000000000000000000000000000'
OLD='    c.x[30] = NXB + 0x1850d0cull; main_01AFE03C(c); // bl #0x1afe03c'
NEW='    if (!nx::sp2::dynamic_resolution_disabled_v552()) { c.x[30] = NXB + 0x1850d0cull; main_01AFE03C(c); } // PATCH-SP2-V552-DRS: main+1850D08'
def apply():
    nso=(EXEFS / 'main').read_bytes()
    assert nso[0x40:0x60].hex()==BUILD,'Unexpected game build for dynamic-resolution hook'
    flat=(DATA / 'analysis/main.bin').read_bytes()
    instruction=int.from_bytes(flat[SITE:SITE+4],'little')
    assert instruction==0x940AB4CD and SITE+((instruction&0x3ffffff)<<2)==TARGET,'Unexpected original BL instruction'
    p=ROOT/'gen/main/code_504.cpp';text=p.read_text()
    body=re.search(r'void main_01850C74\(.*?\n\}',text,re.S)
    assert body and body.group().count('main_01AFE03C(c)')==1
    assert 'c.x[19] + 0x554ull' in body.group() and 'c.x[19] + 0x5b0ull' in body.group()
    if NEW in body.group():return
    assert body.group().count(OLD)==1,'Generated hook anchor changed'
    text=text[:body.start()]+body.group().replace(OLD,NEW)+text[body.end():]
    include='#include "sp2_resolution_options.h"\n'
    if include not in text:text=include+text
    p.write_text(text)
if __name__=='__main__':apply()
