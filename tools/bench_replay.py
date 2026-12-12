"""The same race on every engine: plays a replay (BB_BENCH_REPLAY, src/runtime_replay_play.c) from a
portable package with throwaway data, uncapped and offline, and reports the frame times between
"Bench: start" and "Bench: done" (the per-second "Perf:" lines, read as scripts/perf_report.py does),
plus the engines' own per-second statistics of that stretch.

Usage: python tools/bench_replay.py --port <package folder> --game <game folder> --replay <file.crr>
           [--renderer native|d3d11|shadps4 ...] [--runs N] [--out <folder>] [--env KEY=VALUE ...]
Writes <out>/<renderer>-<n>.log and prints one line per run and a summary.
SPDX-License-Identifier: GPL-2.0-or-later
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'scripts'))
import perf_report  # noqa: E402

PERF = re.compile(r'^Perf: frames (\d+) ms ([\d.]+) worst ([\d.]+)')


def settings(port, renderer, extra):
    base = (port / 'bbport.default.ini').read_text(encoding='utf-8', errors='replace').splitlines()
    forced = {'renderer': renderer, 'fps_limit': '0', 'online': '0', 'fullscreen': '0', 'borderless': '0',
              'perf_reports': '0', 'cloud_sync': '0', 'online_name': '', 'user_name': 'Bench'}
    forced.update(extra)
    lines = [line for line in base if line.partition('=')[0].strip() not in forced]
    return '\n'.join(lines + [f'{k}={v}' for k, v in forced.items()]) + '\n'


def run_once(port, game, replay, renderer, out, index, extra_ini, extra_env, timeout):
    data = out / f'data-{renderer}'
    replays = data / 'user' / 'savedata' / '1' / 'CUSA13795' / 'RaceReplay'
    replays.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(replay, replays / replay.name)
    (data / 'bbport.ini').write_text(settings(port, renderer, extra_ini), encoding='utf-8')
    log = out / f'{renderer}-{index}.log'
    env = dict(os.environ, BB_DATA_DIR=str(data), BB_GAME_DIR=str(game), BB_BENCH_REPLAY=replay.name,
               BB_LANGUAGE='1', BB_USER_NAME='Bench', BB_ONLINE='0', **extra_env)
    python = port / 'python' / 'python.exe'
    started = time.time()
    with log.open('w', encoding='utf-8', errors='replace') as sink:
        child = subprocess.Popen([str(python), '-X', 'utf8', str(port / 'run.py')], cwd=str(port), env=env,
                                 stdout=sink, stderr=subprocess.STDOUT)
        game_log = None
        try:
            while time.time() - started < timeout:
                time.sleep(2)
                if child.poll() is not None:
                    break
                game_log = game_log or next(iter(sorted(data.glob('last_run*.log'))), None)
                if game_log and 'Bench: done' in game_log.read_text(encoding='utf-8', errors='replace'):
                    break
        finally:
            subprocess.run(['taskkill', '/PID', str(child.pid), '/T', '/F'], capture_output=True)
            child.wait()
    text = (game_log or log).read_text(encoding='utf-8', errors='replace')
    if 'Bench: start' not in text or 'Bench: done' not in text:
        return {'renderer': renderer, 'run': index, 'error': 'no complete run', 'log': str(game_log or log)}
    stretch = text.split('Bench: start', 1)[1].split('Bench: done', 1)[0]
    (out / f'{renderer}-{index}.stretch.log').write_text(stretch, encoding='utf-8')
    collector = perf_report.Collector()
    collector.feed(stretch)
    report = collector.report({})
    frames = ms = 0.0
    worst = 0.0
    for line in stretch.splitlines():
        m = PERF.match(line)
        if m:
            frames += int(m[1]); ms += float(m[2]); worst = max(worst, float(m[3]))
    overall = report.get('overall') or {}
    return {'renderer': renderer, 'run': index, 'avg_fps': round(1000 * frames / ms, 1) if ms else None,
            'low_1pct_fps': overall.get('low_1pct_fps'), 'slow_frames_pct': overall.get('slow_frames_pct'),
            'worst_ms': worst, 'seconds': round(ms / 1000, 1)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port', type=Path, required=True)
    parser.add_argument('--game', type=Path, required=True)
    parser.add_argument('--replay', type=Path, required=True)
    parser.add_argument('--renderer', action='append')
    parser.add_argument('--runs', type=int, default=1)
    parser.add_argument('--out', type=Path, default=ROOT / 'out' / 'bench')
    parser.add_argument('--ini', action='append', default=[], help='KEY=VALUE for bbport.ini')
    parser.add_argument('--env', action='append', default=[], help='KEY=VALUE for the environment')
    parser.add_argument('--timeout', type=float, default=900)
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    extra_ini = dict(kv.split('=', 1) for kv in args.ini)
    extra_env = dict(kv.split('=', 1) for kv in args.env)
    results = []
    for renderer in args.renderer or ['native', 'd3d11']:
        for index in range(1, args.runs + 1):
            result = run_once(args.port.resolve(), args.game.resolve(), args.replay.resolve(), renderer,
                              args.out.resolve(), index, extra_ini, extra_env, args.timeout)
            print(json.dumps(result), flush=True)
            results.append(result)
    (args.out / 'results.json').write_text(json.dumps(results, indent=1), encoding='utf-8')


if __name__ == '__main__':
    main()
