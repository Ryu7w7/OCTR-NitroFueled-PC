#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""run.sh's share of run.py's cloud_sync_game: the account's trophies before the game and, after it,
the trophies and the save (scripts/cloud_sync.py). run.py does it in its own process on Windows; until
v0.9.9 the Linux launch did not do it at all, so nothing played there reached the account.

  cloud_launch.py before|after --config <bbport.ini> --progress <folder> --title CUSA13795

The server and the signed key come from the environment scripts/online_config.py prepared. Nothing here
stops a launch: a failure is one line, and the exit code is always 0.
"""
import argparse
import os
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
for folder in (ROOT, ROOT / 'scripts'):
    if str(folder) not in sys.path:
        sys.path.insert(0, str(folder))


def main(arguments=None):
    p = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    p.add_argument('when', choices=('before', 'after'))
    p.add_argument('--config', required=True, type=Path)
    p.add_argument('--progress', required=True, type=Path)
    p.add_argument('--title', required=True)
    a = p.parse_args(arguments)
    if os.environ.get('BB_ONLINE') != '1' or not os.environ.get('BB_ONLINE_KEYHASH'):
        return 0
    try:
        import run
        if run.ini_has(a.config, 'cloud_sync=0'):
            return 0
        # The server's clock, before signing (setup_online read it in another process).
        run.server_settings(os.environ.get('BB_ONLINE_SERVER'), os.environ.get('BB_ONLINE_HTTP_PORT', '8080'))
        run.cloud_sync_game(os.environ, a.config, a.progress, a.title, a.when == 'after')
    except Exception as error:  # noqa: BLE001 - the game matters more than the copy
        print(f'Cloud sync: not done ({type(error).__name__}: {error})', flush=True)
    return 0


if __name__ == '__main__':
    sys.exit(main())
