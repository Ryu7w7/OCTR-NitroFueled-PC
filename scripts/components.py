#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The port's optional parts, downloaded the first time they are needed instead of shipped in every package
(27/11: the package went from 145 MB to about 50 MB):

  dlss  bin/nvngx_dlss.dll (NVIDIA DLSS, 59 MB): when DLSS is chosen (bbport.ini temporal=dlss); only RTX cards use it
  dxc   bin/dxc/dxc.exe + dxcompiler.dll (the DirectX shader compiler, 24 MB): when the native renderer compiles
        its shaders the first time (scripts/native_shaders.py)
  content-usa, content-eu  content/packs/octr-content-<edition>-<version>.zip (329 MB): the port's own content
        package of the game's edition, before the first launch with mods (scripts/builtin_content.py, made by
        tools/builtin_pack.py); on Linux too, into the data folder

Each file is pinned here by size and SHA-256 and taken from the port's mirror (the Cloudflare R2 bucket that holds
the tracks: <mirror>components/<sha256>/<name>); a file that does not match is never used. A package that still
has a file (an older one, or a build with --bundle-components) downloads nothing.

On Linux (the AppImage, 27/11: 513 MB) DLSS's runtime too (bin/libnvidia-ngx-dlss.so.310.9.16, 59 MB), into the
data folder (--root: the AppImage itself is read-only); run.sh then points the DLSS bridge at it
(BB_DLSS_RUNTIME_DIR). The AppImage has its own DXC (BB_DXC).

    components.py ensure dlss|dxc [--root PORT]      what the game does; exit 0 when the part is there
"""
import argparse
import hashlib
import os
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MIRROR = 'https://dlctr.ryu7w7.xyz/components/'
# ... and the server's own copy, when the first cannot be reached (a Cloudflare outage, a network that blocks it):
# the same files, <sha256>/<name>, checked by their SHA-256 whichever one sends them
FALLBACK = 'https://octr.ryu7w7.xyz/components/'
USER_AGENT = 'SacredFire-content/1'   # Cloudflare refuses Python's own (scripts/track_content.py)

# name: [(path in the package, size, sha256)]
COMPONENTS = {
    'dlss': [('bin/nvngx_dlss.dll', 58956912, 'd00b5b0ab29c3ca101b70c3a5ecb3a01b7ef33766a3383a28a18623083e6123e')],
    'dxc': [('bin/dxc/dxc.exe', 1359640, 'aa7965b3763d9c710baaa5a28cedcc633449962a75d1391d161a85304a41b3e2'),
            ('bin/dxc/dxcompiler.dll', 22274872, '0689e2fee0a1c9df8662a59680469f24e2a3ad7ce6bbbcc9284f7a83172bfc59')],
    'content-usa': [('content/packs/octr-content-usa-1.5.16.zip', 435812851,
                     '2f8849b97a5cf3cea5345a1687700bad7f34035ebcde61689f4d327384baa327')],
    'content-eu': [('content/packs/octr-content-eu-1.5.16.zip', 437852555,
                    '654baaeea243de28e81a60a1937a2ab8bcb56b18d0bc0e26a1bf1384aa3e8d5a')],
}
# Linux's own (the same names): DLSS, and the content packages.
LINUX_COMPONENTS = {
    'dlss': [('bin/libnvidia-ngx-dlss.so.310.9.16', 59481944,
              '30982c937afed85c96b8d313323de9a650a2eec6de1bb0f714b21750f4ce98f6')],
    'content-usa': [('content/packs/octr-content-usa-1.5.16.zip', 435812851,
                     '2f8849b97a5cf3cea5345a1687700bad7f34035ebcde61689f4d327384baa327')],
    'content-eu': [('content/packs/octr-content-eu-1.5.16.zip', 437852555,
                    '654baaeea243de28e81a60a1937a2ab8bcb56b18d0bc0e26a1bf1384aa3e8d5a')],
}
if os.name != 'nt':
    COMPONENTS = LINUX_COMPONENTS
TITLES = {'dlss': 'NVIDIA DLSS', 'dxc': 'the shader compiler (DXC)', 'content-usa': "the port's new content", 'content-eu': "the port's new content"}


def mirror():
    url = os.environ.get('BB_COMPONENTS_URL') or MIRROR
    return url if url.endswith('/') else url + '/'


def mirrors():
    """where a part is taken from, in order: BB_COMPONENTS_URL (only that one) or the mirror, then the server"""
    return [mirror()] if os.environ.get('BB_COMPONENTS_URL') else [MIRROR, FALLBACK]


def update_version(manifest=None):
    """The version the launcher names while anything downloads from the mirror ("Downloading OCTR update
    v1.0.3"): the server's track list's own "version" when it has one, else the package's (bin/VERSION,
    v0.9.8-windows -> 0.9.8). Every download shows this one title with its bar: the launcher never names
    what comes down (a new track's name would give it away before its release)."""
    if isinstance(manifest, dict):
        given = str(manifest.get('version') or '').strip()
        if given and len(given) <= 32 and all(c.isalnum() or c in '.-_' for c in given):
            return given.lstrip('vV')
    try:
        text = (ROOT / 'bin' / 'VERSION').read_text(encoding='utf-8').strip()
    except OSError:
        return ''
    for suffix in ('-windows', '-linux'):
        if text.endswith(suffix):
            text = text[:-len(suffix)]
    return text.lstrip('vV')


def pack_version(path):
    """The version a part's file names (content/packs/octr-content-usa-1.4.9.zip -> 1.4.9), for the download
    bar: the content's own version, not the package's (12/12: "v0.9.8" for new content confused players)."""
    found = re.search(r'-(\d+(?:\.\d+)+)\.zip$', str(path))
    return found.group(1) if found else None


def progress(log, percent, version=None):
    """The launcher's download bar: "@progress update <percent> <version>", "@progress update done" (not in
    its log)."""
    if percent is None:
        log('@progress update done')
    else:
        log(f'@progress update {min(max(int(percent), 0), 100)} {update_version() if version is None else version}'.rstrip())


def file_sha(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for block in iter(lambda: f.read(1 << 20), b''):
            h.update(block)
    return h.hexdigest()


def present(name, root=ROOT):
    """Whether every file of a part is there, at its size (a size that differs: not the pinned file)."""
    return all((Path(root) / path).is_file() and (Path(root) / path).stat().st_size == size
               for path, size, _sha in COMPONENTS[name])


def download(url, target, size, sha, log, title, version=None):
    import urllib.request
    part = target.with_name(target.name + '.part')
    target.parent.mkdir(parents=True, exist_ok=True)
    h, done, shown = hashlib.sha256(), 0, -1
    request = urllib.request.Request(url, headers={'User-Agent': USER_AGENT})
    with urllib.request.urlopen(request, timeout=30) as reply, open(part, 'wb') as out:
        while True:
            block = reply.read(1 << 20)
            if not block:
                break
            out.write(block)
            h.update(block)
            done += len(block)
            percent = done * 100 // max(size, 1)
            if percent != shown:
                shown = percent
                progress(log, percent, version)
            if done > size:
                break
    if done != size or h.hexdigest() != sha:
        part.unlink(missing_ok=True)
        raise ValueError(f'{target.name}: the download is not the expected file ({done} bytes)')
    os.replace(part, target)


def ensure(name, root=ROOT, log=print, tries=2):
    """True when the part is there (downloaded now if it was not). Never raises: a part that cannot be had
    leaves the game without it (DLSS off, the native renderer not prepared) and says why."""
    if name not in COMPONENTS:
        return False
    if present(name, root):
        return True
    title = TITLES.get(name, name)
    total = sum(size for _p, size, _s in COMPONENTS[name])
    log(f'Components: downloading {title} ({total / 1e6:.0f} MB, once)')
    for path, size, sha in COMPONENTS[name]:
        target = Path(root) / path
        if target.is_file() and target.stat().st_size == size and file_sha(target) == sha:
            continue
        error = None
        for place, base in enumerate(mirrors()):
            if place:
                log(f'Components: {title} from the second mirror ({error})')
            for _ in range(tries):
                try:
                    download(f'{base}{sha}/{Path(path).name}', target, size, sha, log, title, pack_version(path))
                    error = None
                    break
                except (OSError, ValueError) as e:
                    error = e
            if not error:
                break
        if error:
            progress(log, None)   # the launcher's bar goes (the error says what happened)
            log(f'Components: {title} could not be downloaded ({error})')
            return False
    progress(log, None)   # "@progress update done": without it the bar stayed at 100 % with the game open
    log(f'Components: {title} ready')
    return True


class MissingComponent(Exception):
    """A part the launch needs did not arrive whole: the game does not start without it (12/12: a launch that
    went on without the content package opened without the Grand Prix; a game missing what the others have
    is not safe online)."""


MISSING_MESSAGE = (
    'OCTR could not download part of the update ({}). The game does not start without it.\n'
    'Check your internet connection (and that no antivirus or firewall blocks the launcher) and press Play again.\n'
    'OCTR no pudo descargar una parte de la actualización ({}). El juego no arranca sin ella.\n'
    'Revisa tu conexión a internet (y que ningún antivirus o firewall bloquee el launcher) y pulsa Jugar otra vez.')
TITLES_ES = {'dlss': 'NVIDIA DLSS', 'dxc': 'el compilador de shaders', 'content-usa': 'contenido del port',
             'content-eu': 'contenido del port'}


def missing_message(error):
    """MISSING_MESSAGE for a MissingComponent, its part named in each language"""
    name = error.args[0] if error.args else ''
    return MISSING_MESSAGE.format(TITLES.get(name, name), TITLES_ES.get(name, name))


def require(name, root=ROOT, log=print):
    """ensure, but a part that cannot be had raises MissingComponent (its title) instead of being left out."""
    if name not in COMPONENTS:
        return
    if not ensure(name, root, log):
        raise MissingComponent(name)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('action', choices=('ensure',))
    p.add_argument('name', choices=sorted(set(COMPONENTS) | {'dlss', 'dxc'}))
    p.add_argument('--root', type=Path, default=ROOT)
    a = p.parse_args()
    sys.exit(0 if ensure(a.name, a.root, log=lambda s: print(s, flush=True)) else 1)


if __name__ == '__main__':
    main()
