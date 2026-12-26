"""Crossworld's portals with the native Vulkan renderer: the picture winds around the portal (src/runtime_crossworld.c,
bend_picture). The game's last pass over the picture (ComposeScene) has a lens with three numbers and a fourth one it never
reads: here that one turns the picture around the lens's middle, and what falls out of it is then its mirror image.
At 0, always but near a portal, the shader does what the game's does.

The eight shaders with the lens are translated again from the player's own programs (<shaders>/gcn, about 5 s, once) and
put in <shaders>/native, which the renderer prefers to its translations (scripts/native_shaders.py). Without them there is
only the lens. This file is not one of the native shaders' sources: a change here does not build them all again.
SPDX-License-Identifier: GPL-2.0-or-later"""
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

VERSION = 1
MARK = 'portal_lens.json'
# the place in the picture, from the lens's middle and in its size, is scaled and put back: x and y in either order
_SCALE = r'( +)(v\d+) = asuint\(mad\(asfloat\((v\d+)\), asfloat\((v\d+)\), asfloat\((s\d+)\)\)\);\n'
_BACK = r' +(v\d+) = asuint\(asfloat\((s\d+)\) \* asfloat\((v\d+)\)\);\n'
_PLACE = r' +(v\d+) = asuint\(mad\(asfloat\((v\d+)\), asfloat\((v\d+)\), asfloat\((s\d+)\)\)\);\n'
LENS = re.compile(_SCALE + _BACK + _BACK + _PLACE + _PLACE)


def twisted(text):
    """the shader with the fourth number; None: it has no lens"""
    for m in LENS.finditer(text):
        margin, scale, _, _, first, a, size_a, in_a, b, size_b, in_b, out_a, _, by_a, _, out_b, _, by_b, _ = m.groups()
        numbers = re.findall(rf' {first} = (cb0\[(\d+)\])\.x;', text[:m.start()])
        if not numbers or by_a != scale or by_b != scale or (a, b) != (in_a, in_b) or size_a == size_b:
            continue
        curve, at = numbers[-1][0] + '.w', int(numbers[-1][1])
        across = re.findall(rf' (s\d+) = cb0\[{at - 1}\]\.x;', text[:m.start()])
        if not across or across[-1] not in (size_a, size_b):
            continue
        x, y = (in_a, in_b) if across[-1] == size_a else (in_b, in_a)
        turn = (f'{margin}{{ float tx_ = asfloat({x}), ty_ = asfloat({y}), tr_ = saturate(1.0 - tx_ * tx_ - ty_ * ty_), '
                f'ta_ = asfloat({curve}) * tr_ * tr_, tc_ = cos(ta_), ts_ = sin(ta_);\n'
                f'{margin}  if (asfloat({curve}) != 0.0) {{ {x} = asuint(tx_ * tc_ - ty_ * ts_); {y} = asuint(tx_ * ts_ + ty_ * tc_); }} }}\n')
        mirror = ''.join(f'{v} = asuint(clamp(1.0 - abs(1.0 - abs(asfloat({v}))), 0.002, 0.998)); ' for v in (out_a, out_b))
        after = m.start() + m.group(0).index('\n') + 1
        return text[:after] + turn + text[after:m.end()] + f'{margin}if (asfloat({curve}) != 0.0) {{ {mirror}}}\n' + text[m.end():]
    return None


def _build(port, dxc, folder, python):
    sys.path.insert(0, str(port / 'tools' / 'shaders'))
    try:
        import build_spirv as b
    finally:
        sys.path.pop(0)
    hidden = getattr(subprocess, 'CREATE_NO_WINDOW', 0)
    made = []
    with tempfile.TemporaryDirectory(dir=folder, prefix='lens-') as work:
        work = Path(work)
        subprocess.run([python, '-X', 'utf8', str(port / 'third_party' / 'gcn2hlsl' / 'gcn2hlsl.py'), str(folder / 'gcn'),
                        str(work), 'ComposeScene'], cwd=work, check=True, capture_output=True, timeout=120, creationflags=hidden,
                       env=dict(os.environ, GCN2HLSL_NO_FXC='1', PYTHONIOENCODING='utf-8'))
        for source in sorted(work.glob('ComposeScene_*_ps.hlsl')):
            text = twisted(source.read_text())
            if text is None:
                continue
            source.write_text(b.pin_locations(text))
            spv = source.with_suffix('.spv')
            subprocess.run([str(dxc), '-spirv', '-T', 'ps_6_0', '-E', 'main', '-HV', '2018', '-fspv-target-env=vulkan1.1',
                            '-fvk-b-shift', str(b.B_SHIFT), '0', '-fvk-t-shift', str(b.T_SHIFT), '0',
                            '-fvk-s-shift', str(b.S_SHIFT), '0', '-fvk-u-shift', str(b.U_SHIFT), '0',
                            '-O3', '-Fo', str(spv), str(source)], check=True, capture_output=True, timeout=120, creationflags=hidden)
            made.append(spv)
        (folder / 'native').mkdir(exist_ok=True)
        for spv in made:
            shutil.move(str(spv), folder / 'native' / spv.name)
    return [spv.stem for spv in made]


def ensure(port, folder, dxc, say, python=None):
    """Makes them when they are not there yet. A failure only leaves the lens as the game's: told, and tried again next time."""
    port, folder = Path(port).resolve(), Path(folder).resolve()
    mark = folder / 'native' / MARK
    try:
        kept = json.loads(mark.read_text(encoding='utf-8'))
        if kept['version'] == VERSION and all((folder / 'native' / f'{name}.spv').is_file() for name in kept['shaders']):
            return True
    except (OSError, ValueError, KeyError, TypeError):
        pass
    if not (folder / 'gcn' / 'index.json').is_file():
        return False
    import components
    try:
        if not dxc:
            import native_shaders
            components.require('dxc', port, log=say)
            dxc = native_shaders.find_dxc(port)
        if not dxc:
            return False
        names = _build(port, Path(dxc).resolve(), folder, python or sys.executable)
        mark.write_text(json.dumps({'version': VERSION, 'shaders': names}), encoding='utf-8')
    except (OSError, ValueError, KeyError, subprocess.SubprocessError, components.MissingComponent) as error:
        say(f"Native Vulkan: Crossworld's portals without their winding ({error})")
        return False
    say(f"Native Vulkan: {len(names)} shaders for Crossworld's portals")
    return True


if __name__ == '__main__':  # run.sh: the folder of the shaders; run.py calls ensure
    import native_shaders
    root = Path(__file__).resolve().parent.parent
    ensure(root, sys.argv[1], native_shaders.find_dxc(root), lambda text: print(text, flush=True))
