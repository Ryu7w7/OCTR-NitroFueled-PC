"""The native Vulkan renderer's shaders, built on the player's PC from their own game (bbport.ini
renderer=native; nothing derived from the game ships with OCTR).

tools/shaders/build_spirv.py does the work: the game's GCN programs (archives/shaders_ps4.pak and
the few in eboot.bin) -> HLSL (third_party/gcn2hlsl) -> SPIR-V (DXC, bin/dxc). About 5 minutes and
90 MB the first time; the result is byte-identical to the shaders the renderer was tested with.

<data>/native-shaders/<title>-<version>-g<GENERATION>/ holds hlsl/shaders.idx, spirv/, gcn/ (the
renderer reads each program's OrbShdr hash there), native/ and, later, the renderer's own
pipelines.bin and pipeline_cache.bin. complete.json marks a finished build: an interrupted one
is built again. GENERATION changes when the translator does, so every player rebuilds once."""
import json
import os
import shutil
import subprocess
import sys
import time
from pathlib import Path

GENERATION = 4  # 2: quad-uniform branches in pixel shaders (AMD fur); 3: channel order in the views;
#                 4: scalar buffer loads that overwrite their own offset (lit smoke, tiled lights)
# The editions whose engine the renderer knows (gpu/shim/bbport_native_vk.cpp, bbport_hook.h): USA
# and EU 1.21, the same engine structures with the two hooked functions 0x10 apart.
SUPPORTED = {('CUSA13795', '01.21'), ('CUSA14876', '01.21')}
# Pixel shaders compiled without DXC's optimizations: NVIDIA 610.88's shader compiler crashed on the
# fur pipeline built from the -O3 one (native/ takes the place of spirv/ in the renderer).
UNOPTIMIZED = ('Fur_3e704240_ps',)
MIN_SHADERS = 3000


def supported(title_id, app_version):
    return (title_id, app_version) in SUPPORTED


def shader_dir(data, title_id, app_version):
    return Path(data) / 'native-shaders' / f'{title_id}-{app_version}-g{GENERATION}'


def source_stamp(game=None):
    import hashlib
    port = Path(__file__).resolve().parent.parent
    files = [Path(__file__), *sorted((port/'tools/shaders').glob('*.py')),
             *sorted((port/'third_party/gcn2hlsl').glob('*.py'))]
    code = hashlib.sha256(b''.join(path.read_bytes() for path in files)).hexdigest()
    sources = []
    if game is not None:
        # By name, size and modification time, not by path: with any mod (or the port's new tracks) the game is
        # a view made anew each launch (scripts/mods.py, out/mod-game-*), whose files are hard links on Windows
        # without the symlink privilege, so their path and creation time changed every launch and the shaders
        # were built again each time (26/11, players' reports). A hard link or a copy keeps the same name, size
        # and modification time; a changed eboot.bin or shaders_ps4.pak does not.
        for path in (Path(game)/'eboot.bin', Path(game)/'archives/shaders_ps4.pak'):
            stat = path.stat()
            sources.append([path.name, stat.st_size, stat.st_mtime_ns])
    compiler = find_dxc(port)
    compiler_stamp = None
    if compiler:
        path = Path(compiler); stat = path.stat()
        compiler_stamp = [str(path.resolve()), stat.st_size, stat.st_mtime_ns, stat.st_ctime_ns]
    return {'code': code, 'game': sources, 'compiler': compiler_stamp}


def ready(folder, game=None):
    try:
        folder = Path(folder)
        kept = json.loads((folder/'complete.json').read_text(encoding='utf-8'))
        if kept.get('generation') != GENERATION or kept.get('sources') != source_stamp(game):
            return False
        from cache_cleanup import prune
        import re
        prefix = folder.name.rsplit('-g',1)[0]
        prune(folder, 'complete.json', re.escape(prefix)+r'-g[0-9]+')
        return True
    except (OSError, ValueError, TypeError, AttributeError):
        return False


def find_dxc(port):
    """DXC: BB_DXC, the package's bin/dxc, the Vulkan SDK's, or one on PATH."""
    exe = 'dxc.exe' if os.name == 'nt' else 'dxc'
    candidates = [os.environ.get('BB_DXC', ''), str(Path(port) / 'bin' / 'dxc' / exe)]
    if os.environ.get('VULKAN_SDK'):
        candidates.append(str(Path(os.environ['VULKAN_SDK']) / ('Bin' if os.name == 'nt' else 'bin') / exe))
    candidates.append(shutil.which('dxc') or '')
    return next((c for c in candidates if c and Path(c).is_file()), None)


def _unoptimized(port, dxc, folder):
    """native/<name>.spv for UNOPTIMIZED, from the same HLSL as spirv/ but with -O0."""
    sys.path.insert(0, str(Path(port) / 'tools' / 'shaders'))
    try:
        import build_spirv
    finally:
        sys.path.pop(0)
    native = folder / 'native'
    native.mkdir(exist_ok=True)
    for name in UNOPTIMIZED:
        hlsl = folder / 'hlsl' / f'{name}.hlsl'
        if not hlsl.is_file():
            continue
        src = native / f'{name}.hlsl'
        src.write_text(build_spirv.pin_locations(hlsl.read_text()))
        cmd = [dxc, '-spirv', '-T', 'ps_6_0', '-E', 'main', '-HV', '2018', '-fspv-target-env=vulkan1.1',
               '-fvk-b-shift', str(build_spirv.B_SHIFT), '0', '-fvk-t-shift', str(build_spirv.T_SHIFT), '0',
               '-fvk-s-shift', str(build_spirv.S_SHIFT), '0', '-fvk-u-shift', str(build_spirv.U_SHIFT), '0',
               '-O0', '-Fo', str(native / f'{name}.spv'), str(src)]
        subprocess.run(cmd, capture_output=True, check=True, creationflags=_no_console())
        src.unlink()


def _no_console():
    return 0x08000000 if os.name == 'nt' else 0  # CREATE_NO_WINDOW


def _percent(line):
    """(percent, stage) for a line of build_spirv.py, else None. The stages' shares follow their
    measured times: translating ~45% of the build, compiling ~50%."""
    def fraction(text):
        done, _, total = text.partition('/')
        return int(done) / int(total) if done.isdigit() and total.isdigit() and int(total) else 0.0
    if line.startswith('1/4'):
        return 1, 'extract'
    if line.startswith('2/4'):
        return 4, 'export'
    if line.startswith(('3/4', '1-2/4')):
        return 8, 'translate'
    if line.startswith('translated '):
        return 8 + int(44 * fraction(line.split()[1])), 'translate'
    if line.startswith('4/4'):
        return 52, 'compile'
    if line.startswith('compiled '):
        return 52 + int(46 * fraction(line.split()[1])), 'compile'
    return None


def _publish(work, folder, say, attempts=30):
    """The finished build (work, "<folder>.building") in its place. Windows can hold a just-written folder for a
    moment (an antivirus scanning the 3000 new files, OneDrive or the search indexer in Documents): the rename
    then fails with access denied (28/11, a player: "Launch failed: Windows did not let SacredFire write
    ...native-shaders\\CUSA13795-01.21-g4.building (Acceso denegado)", after a complete build). Tried again for
    about 15 s, then copied instead of renamed."""
    for attempt in range(attempts):
        shutil.rmtree(folder, ignore_errors=True)
        try:
            work.rename(folder)
            return
        except OSError as error:
            if getattr(error, 'winerror', None) not in (5, 32, 33) and not isinstance(error, PermissionError):
                raise
            if attempt == 0:
                say('Native Vulkan: waiting for Windows to release the new shader folder (an antivirus or OneDrive?)')
            time.sleep(0.5)
    say('Native Vulkan: the new shader folder stays locked; copying it instead')
    shutil.rmtree(folder, ignore_errors=True)
    shutil.copytree(work, folder)
    shutil.rmtree(work, ignore_errors=True)


def build(port, game, folder, say, python=None, progress=None):
    """Builds the shaders into `folder`; True when they are ready. `say` gets a few progress lines,
    `progress(percent, stage)` every step (stage: extract, export, translate, compile, finish)."""
    progress = progress or (lambda _percent, _stage: None)
    port, folder = Path(port), Path(folder)
    dxc = find_dxc(port)
    if not dxc:
        # Not in the package since 27/11 (scripts/components.py): downloaded once, before the first build;
        # a download that does not arrive whole raises components.MissingComponent (run.py stops the launch).
        import components
        components.require('dxc', port, log=say)
        dxc = find_dxc(port)
    if not dxc:
        say('Native Vulkan: DXC (the shader compiler) is missing from bin/dxc')
        return False
    work = folder.with_name(folder.name + '.building')
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    started = time.time()
    env = dict(os.environ, GCN2HLSL_NO_FXC='1', PYTHONIOENCODING='utf-8')
    cmd = [python or sys.executable, '-X', 'utf8', str(port / 'tools' / 'shaders' / 'build_spirv.py'),
           str(port / 'third_party' / 'gcn2hlsl'), str(game), str(work), '--dxc', str(Path(dxc).resolve())]
    process = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env, cwd=str(work),
                               creationflags=_no_console())
    for raw in process.stdout:
        line = raw.decode('utf-8', errors='replace').rstrip()
        step = _percent(line)
        if step:
            progress(*step)
        # the steps, every 500th translated shader, the result; not the per-file lines
        if line[:2] in ('1/', '2/', '3/', '4/', '1-') or line.startswith(('SPIR-V:', 'Done in')) or \
                (line.startswith('translated ') and line.split()[1].split('/')[0].isdigit()
                 and int(line.split()[1].split('/')[0]) % 500 == 0):
            say(f'Native Vulkan shaders: {line}')
    if process.wait() != 0:
        say('Native Vulkan: the shader build failed (see the lines above)')
        return False
    try:
        results = json.loads((work / 'spirv' / 'spirv.json').read_text(encoding='utf-8'))
    except (OSError, ValueError):
        results = {}
    good = sum(1 for r in results.values() if r.get('ok'))
    if good < MIN_SHADERS:
        say(f'Native Vulkan: only {good} shaders compiled')
        return False
    progress(99, 'finish')
    try:
        _unoptimized(port, dxc, work)
    except (OSError, subprocess.CalledProcessError) as error:
        say(f'Native Vulkan: the unoptimized fur shader was not built ({error}); the usual one is used')
    # keep what the renderer reads; the game's own shader files and the HLSL go
    shutil.rmtree(work / 'igz', ignore_errors=True)
    for f in (work / 'hlsl').iterdir():
        if f.suffix in ('.hlsl', '.dxbc'):
            f.unlink()
    (work / 'complete.json').write_text(json.dumps({'generation': GENERATION, 'sources': source_stamp(game), 'shaders': good,
                                                    'seconds': round(time.time() - started)}), encoding='utf-8')
    _publish(work, folder, say)
    ready(folder, game)  # Remove superseded generations only after publishing a complete build.
    say(f'Native Vulkan: {good} shaders ready in {time.time() - started:.0f} s')
    return True


def environment(folder, temporal):
    """The variables that start the native renderer (the lab's "native 100" set)."""
    env = {
        'BB_NATIVE_VK': '1', 'BB_VK_SHOW': '1', 'BB_VK_ALONE': '1', 'BB_VK_NATIVE_ONLY': '1',
        'BB_VK_EARLY_LABELS': '1',
        # NVIDIA 610.88 crashed compiling two fur pipelines at once: the engine now builds pipelines
        # that share a geometry shader one at a time on NVIDIA (BB_VK_SERIALIZE_GS), so the other
        # pipelines compile on several threads again
        'BB_VK_SHADERS': str(folder),
    }
    if temporal in ('fsr3', 'fsr4'):
        env['BB_TEMPORAL'] = 'fsr1'  # FSR 3 and FSR 4 live in shadPS4's rasterizer
    # DLSS has the native renderer's own path (gpu/shim/bbport_native_vk_dlss.cpp)
    return env


def main(argv=None):
    """run.sh's way in (run.py calls the functions above): prepares the shaders when needed and
    writes the native renderer's variables to --env-file (KEY=VALUE, each ending in a NUL byte);
    nothing is written when the game starts with Vulkan (shadPS4). "@progress" lines go to stdout
    for the launcher's progress window."""
    import argparse
    parser = argparse.ArgumentParser()
    for name in ('--data', '--game', '--title-id', '--app-version', '--env-file'):
        parser.add_argument(name, required=True)
    parser.add_argument('--temporal', default='')
    a = parser.parse_args(argv)
    say = lambda text: print(text, flush=True)  # noqa: E731
    if not supported(a.title_id, a.app_version):
        say(f'Native Vulkan: only the USA or EU 1.21 game (CUSA13795, CUSA14876) for now; this is {a.title_id} '
            f'{a.app_version}, so the game starts with Vulkan (shadPS4)')
        return 0
    folder = shader_dir(a.data, a.title_id, a.app_version)
    if not ready(folder, a.game):
        say('Native Vulkan: preparing its shaders from your game (only the first time, a few minutes)')
        last = [-1]

        def progress(percent, stage):
            if percent != last[0]:
                last[0] = percent
                say(f'@progress native-shaders {percent} {stage}')
        built = build(Path(__file__).resolve().parent.parent, a.game, folder, say, progress=progress)
        say(f'@progress native-shaders done {"ok" if built else "failed"}')
    if not ready(folder, a.game):
        say('Native Vulkan: its shaders are not ready, so the game starts with Vulkan (shadPS4)')
        return 0
    with open(a.env_file, 'wb') as out:
        for key, value in environment(folder, a.temporal).items():
            out.write(f'{key}={value}'.encode('utf-8') + b'\0')
    say('Graphics engine: native Vulkan')
    return 0


if __name__ == '__main__':
    sys.exit(main())
