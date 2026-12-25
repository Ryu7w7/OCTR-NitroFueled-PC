"""Content that is part of the port: every player has it, so nobody sees it as something else online, and it is
allowed in public rooms and Ranked like the game's own (scripts/online_content.py), as the official tracks are.

One OCTR mod package per edition (tools/builtin_pack.py makes them from the authors' packages):
  - Hatsune Miku by GreenBlueBoost (6.2.0): a new racer with nine outfits;
  - Tacho's Grand Prix pack (1.2.1): kart cosmetics (venvs), outfits and a racer.
The credits of each model are in the package's own mod.json.

The package is not shipped in the download: scripts/components.py fetches it once from the port's mirror,
pinned by size and SHA-256, the first time the game starts with mods supported. Until then, or when it cannot be
had (no connection), the game starts without it. Its id is read from its own mod.json.

It goes into the launch like Tacho's own packages (scripts/tacho_cnk.py, scripts/mod_packages.py): not in the
mods folder nor in the launcher's Mods tab. A player's mod that replaces the same files is left out of the
launch (scripts/mod_packages.py); racer mods in other update archives are merged with it, on its registration
(scripts/racer_registry.py).
SPDX-License-Identifier: GPL-2.0-or-later
"""
import os
import re
from pathlib import Path

import components

# the content package (scripts/components.py) of each edition
PACKAGES = {'CUSA13795': 'content-usa', 'CUSA14876': 'content-eu'}


def root(data):
    """Where the components go: the data folder (Linux's, as the AppImage is read-only; 1.0.0's data\\ on Windows,
    kept by an update), or the port's own folder when that is the data folder too (0.9.9 and earlier)."""
    if os.name != 'nt':
        return Path(data)
    import data_folder
    layout = data_folder.split(components.ROOT)
    return layout[1] if layout else components.ROOT   # the installation's data\ (also for a tool's own session)


def digests():
    """The SHA-256 of every pinned package: their files are the port's own (scripts/online_content.py)"""
    return {components.COMPONENTS[name][0][2] for name in PACKAGES.values() if name in components.COMPONENTS}


def package_id(path):
    import mod_format
    inspected = mod_format.inspect_zip(path)
    if not inspected:
        raise ValueError(f'{Path(path).name}: not a mod package')
    return inspected[0]['id']


_ids = {}


def ids(data=None):
    """The ids of the packages already downloaded (those that can be in a launch)"""
    where = root(data or '.')
    for name in PACKAGES.values():
        path = where / components.COMPONENTS[name][0][0]
        if name not in _ids and path.is_file():
            try:
                _ids[name] = package_id(path)
            except (OSError, ValueError):
                pass
    return set(_ids.values())


def drop_older(path, log=print):
    """Deletes the downloads of this edition's other versions, beside the one in use (each is 400 MB)"""
    edition = re.fullmatch(r'(octr-content-[a-z]+-)[0-9.]+\.zip', path.name)
    if not edition:
        return
    for old in path.parent.glob(edition[1] + '*.zip'):
        if old.name != path.name and re.fullmatch(re.escape(edition[1]) + r'[0-9.]+\.zip', old.name):
            try:
                old.unlink()
                log(f'Built-in content: {old.name} deleted (an older version)')
            except OSError as error:
                log(f'Built-in content: {old.name} stays for now ({error})')


def active(env, data, title_id, log=print):
    """{id: package zip} of this launch. A package that cannot be downloaded whole stops the launch
    (components.MissingComponent): the game does not start without the port's content."""
    name = PACKAGES.get(title_id)
    if env.get('BB_BUILTIN_CONTENT', '1') == '0' or name not in components.COMPONENTS:
        return {}
    where = root(data)
    components.require(name, where, log=log)
    path = where / components.COMPONENTS[name][0][0]
    try:
        _ids[name] = package_id(path)
    except (OSError, ValueError) as error:
        log(f'Built-in content: {error}')
        raise components.MissingComponent(name) from error
    drop_older(path, log)
    return {_ids[name]: path}
