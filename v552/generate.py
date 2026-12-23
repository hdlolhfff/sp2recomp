"""Generate the two version-specific modules, one at a time to bound memory."""
from pathlib import Path
import subprocess
import sys

from prepare import EXEFS, prepare

ROOT = Path(__file__).resolve().parent
(ROOT / 'logs').mkdir(exist_ok=True)
prepare()
for name, base in (('main', '0x4000000000'), ('sdk', '0x4010000000')):
    log = ROOT / 'logs' / (name + '-generate.log')
    print(f'Generating {name}; log: {log}', flush=True)
    with log.open('w') as output:
        subprocess.run([
            sys.executable, '-u', '-m', 'recomp', str(EXEFS / name),
            str(ROOT / 'gen' / name), '--name', name, '--base', base,
        ], cwd=ROOT, stdout=output, stderr=subprocess.STDOUT, check=True)
    print((ROOT / 'gen' / name / 'report.txt').read_text(), flush=True)

from patch_tutorial_skip import apply
apply()

from patch_visual_mods import apply as apply_visual_mods
apply_visual_mods()
from patch_resolution import apply as apply_resolution
apply_resolution()
from patch_yaz0_guard import apply as apply_yaz0_guard
apply_yaz0_guard()
from patch_mouse_aim import apply as apply_mouse_aim
apply_mouse_aim()
