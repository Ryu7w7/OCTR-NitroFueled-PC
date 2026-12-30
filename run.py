#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""SacredFire on Windows: the counterpart of run.sh. Prepares the game image and starts
sacredfire.exe.

Same environment variables as run.sh (BB_GAME_DIR, BB_DATA_DIR, BB_USER_DIR, BB_CONFIG, BB_NEO,
BB_FPS, BB_MODS_*, BB_PATCHES_*, BB_CLEAR_SHADER_CACHE, BB_SAVE_LOG, ...). Extra arguments go to
sacredfire.exe. The in-game restart ends the game with RESTART_CODE and this script starts it
again (BB_RESTART_EXIT_CODE); `--after PID` (the older BB_RESTART_COMMAND way) waits for the
previous process to end first.
Works from the MSYS2 CLANG64 Python or a python.org Python.
"""
import ctypes
import hashlib
import hmac
import json
import os
from pathlib import Path
import re
import secrets
import shutil
import struct
import subprocess
import sys
import threading
import time
import traceback

if hasattr(sys.stdout, 'reconfigure'):
    sys.stdout.reconfigure(encoding='utf-8', errors='replace')
if hasattr(sys.stderr, 'reconfigure'):
    sys.stderr.reconfigure(encoding='utf-8', errors='replace')

PORT = Path(__file__).resolve().parent
TITLE_ID = 'CUSA13795'
APP_VERSION = '01.21'
RESTART_CODE = 75  # the game asks to be started again (in-game "Apply and restart")
RANGE_TAKEN_CODE = 25  # a program took part of the PS4 address range, a different place each start
RANGE_TAKEN_TRIES = 8
START_FAULT_CODE = 3  # a fault the game could not go on from (probe.c)
GPU_LOST_CODE = 23
START_FAULT_SECONDS = 45  # the title screen comes later than this
START_FAULT_TRIES = 2
# The longest folder the port works from: the engine and its GPU library open files up to 88 characters past it
# (saves, their backups, the shader cache) and Windows stops at 259, unless the player turned long paths on.
LONGEST_FOLDER = 170
UNSUPPORTED_GPU_CODE = 24  # no Vulkan 1.3 or no sparse buffers: GPU, driver or loader (gpu/.../vk_platform.h)
# Windows could not give the game its memory (RAM plus the page file): the game's "Runtime: cannot
# commit ... (error 1455)" line, after which it stops a moment later on a fault (code 3). The
# launchers tell the player to enlarge the page file instead of "code 3".
OUT_OF_MEMORY_CODE = 26
OUT_OF_MEMORY = re.compile(r'^Runtime: cannot commit \d+ MiB of guest memory \(error (1455|1450|8)\)')

sys.path.insert(0, str(PORT / 'scripts'))
import archive_patch  # noqa: E402  (scripts/)
import data_folder  # noqa: E402
import button_prompts  # noqa: E402
import season_art  # noqa: E402
import signed_in_name  # noqa: E402
import golden_odds  # noqa: E402
import ctr_tv_logo  # noqa: E402
import tacho_pack  # noqa: E402
import track_names  # noqa: E402
import track_content  # noqa: E402
import speed_mode  # noqa: E402
import tacho_cnk  # noqa: E402
import item_rules  # noqa: E402
import cup_stars  # noqa: E402
import online_mode  # noqa: E402
import perf_report  # noqa: E402
import native_shaders  # noqa: E402
import aspect_ratio  # noqa: E402
import patches  # noqa: E402
import boot_cache  # noqa: E402
import launch_lock  # noqa: E402
from run_log import LogLimit  # noqa: E402
import ryunet_session  # noqa: E402
sys.path.pop(0)

LOG = None  # last_run.log (or BB_SAVE_LOG's file): everything this launch prints
EARLY = None  # its lines until that file is open (the online setup, the tracks' download); None: not launching yet
PERF = None  # the performance diagnostic's collector (scripts/perf_report.py), fed the game's lines
# Vulkan's start-up, from the game's lines: when its window opened, whether the GPU was opened
# ("GPU: <name>, <n> MiB VRAM"), the layers installed. A player's game sat on a black window between
# the two (an overlay's Vulkan layer or a driver hanging): see watch_vulkan_start.
VULKAN_START = {'window': 0.0, 'ready': False, 'layers': ''}
VULKAN_START_SECONDS = 20


def fail(message, code=1):
    print(message, file=sys.stderr)
    if LOG:
        LOG.write(message + '\n')
        LOG.flush()
    else:
        keep_early_log(message)
    sys.exit(code)


def run_log_path(data):
    """last_run.log, or last_run_<nickname>.log once the launch knows the player's."""
    name = os.environ.get('BB_USER_NAME', os.environ.get('BB_ONLINE_NAME', ''))
    return Path(data) / (f'last_run_{name}.log' if name and name != OFFLINE_NAME else 'last_run.log')


def keep_early_log(message):
    """A launch that stops before its log is open (the tracks' download, an antivirus, the processor) leaves one too:
    after every such error the launcher said there was no log yet, and the player had nothing to send (25/12). Not when
    another game holds this folder: the log is that one's."""
    if EARLY is None:
        return
    try:
        with open(run_log_path(os.environ.get('BB_DATA_DIR') or PORT), 'w', encoding='utf-8', errors='replace') as log:
            log.write(f'--- SacredFire launch {time.strftime("%Y-%m-%d %H:%M:%S")} (it stopped before the game)\n'
                      f'{"".join(EARLY)}{message}\n')
    except OSError:
        pass


def blocked(exe, error):
    """Windows refused to start the game (WinError 5): an antivirus or Smart App Control blocked
    or quarantined it, usually right after an update replaced it with a new build."""
    fail(f'Windows did not let {exe.name} start ({error.strerror or error}). An antivirus or Smart App '
         f'Control blocked it, or moved it to quarantine. Restore it from the quarantine if needed, add '
         f'the game folder ({exe.parent.parent}) as an exclusion, and start the game again.\n'
         f'Windows no dejó iniciar {exe.name}. Un antivirus o el Control inteligente de aplicaciones lo '
         f'bloqueó o lo puso en cuarentena. Restáuralo si hace falta, agrega la carpeta del juego como '
         f'exclusión y vuelve a iniciar el juego.')


def wait_for(pid):
    kernel32 = ctypes.windll.kernel32
    SYNCHRONIZE = 0x00100000
    handle = kernel32.OpenProcess(SYNCHRONIZE, False, pid)
    if handle:
        kernel32.WaitForSingleObject(handle, 30000)
        kernel32.CloseHandle(handle)


def no_console():
    """Started without a console: console programs must not open their own window."""
    return 0 if ctypes.windll.kernel32.GetConsoleWindow() else subprocess.CREATE_NO_WINDOW


def parse_cpu_features(output):
    """Instruction sets `sacredfire.exe --cpu-features` reports missing ([] when complete)."""
    for line in output.splitlines():
        if line.startswith('CPU: missing '):
            return [name.strip() for name in line[len('CPU: missing '):].split(',') if name.strip()]
    return []


def isa_rewrite_wanted(missing, env):
    """BB_ISA_REWRITE=1 forces the ISA rewrite table, 0 disables it; otherwise the CPU decides."""
    policy = env.get('BB_ISA_REWRITE')
    if policy in ('0', '1'):
        return policy == '1'
    return bool(missing)


LOG_LIMIT = LogLimit()


CONSOLE = sys.stdout   # the real console/pipe: sys.stdout becomes ScriptLines once the log is open


class ScriptLines:
    """run.py's own output (the scripts' print(), the aspect ratio's and widescreen's reasons) into the run log
    too, through emit, a whole line at a time (LogLimit counts lines). Before 27/11 only the game's lines and
    say() reached last_run.log: a 21:9 that fell back to 16:9 said why on the console only (issue #267)."""
    def __init__(self):
        self.pending = ''

    def write(self, text):
        self.pending += text
        if '\n' in self.pending:
            done, _, self.pending = self.pending.rpartition('\n')
            emit(done + '\n')
        return len(text)

    def flush(self):
        try:
            CONSOLE.flush()
        except Exception:
            pass

    def __getattr__(self, name):
        return getattr(CONSOLE, name)


def emit(text):
    if PERF:  # before the lines that stay out of the log: the report's frame times are among them
        try:
            PERF.feed(text)
        except Exception:
            pass
    if ((text.startswith('Guest write check:') and os.environ.get('BB_GUEST_WRITE_TRACE') != '1') or
        (text.startswith('Perf: frames ') and os.environ.get('BB_PERF_LOG') != '1') or
        (text.startswith('Presenter: per second:') and os.environ.get('BB_PRESENTER_TRACE') != '1') or
        (text.startswith(('Graphics tab: show ', 'Graphics tab: hide ')) and os.environ.get('BB_GRAPHICS_TAB_TRACE') != '1')):
        return
    try:
        CONSOLE.write(text)
        CONSOLE.flush()
    except Exception:
        pass
    if LOG:
        try:
            LOG.write(LOG_LIMIT(text))
            LOG.flush()
        except Exception:
            pass
    elif EARLY is not None and len(EARLY) < 2000:
        EARLY.append(text)
    for line in text.splitlines():
        if line.startswith('Window: ') and not VULKAN_START['window']:
            VULKAN_START['window'] = time.time()
        elif line.startswith('GPU: ') and ' MiB VRAM' in line:
            VULKAN_START['ready'] = True
        elif line.startswith('Vulkan: starting'):
            VULKAN_START['layers'] = line.partition('layers installed: ')[2].strip()
        elif OUT_OF_MEMORY.match(line):
            VULKAN_START['out_of_memory'] = True


def say(message):
    emit(message + '\n')


def startup_call(label, function, *args, **kwargs):
    if os.environ.get('BB_STARTUP_TIMING') != '1':
        return function(*args, **kwargs)
    started = time.perf_counter()
    try:
        return function(*args, **kwargs)
    finally:
        say(f'Startup: {label} {time.perf_counter() - started:.3f} s')


def run_python(script, *args, capture=False, check=True):
    # -X utf8: the embeddable Python of the portable package ignores PYTHONUTF8, and the scripts
    # print the game's title (with its trademark sign) to a pipe.
    command = [sys.executable, '-X', 'utf8', str(PORT / script), *map(str, args)]
    result = startup_call(script, subprocess.run, command, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                            stderr=None if capture else subprocess.STDOUT, text=True,
                            encoding='utf-8', errors='replace', creationflags=no_console())
    if not capture and result.stdout:
        emit(result.stdout)
    if check and result.returncode:
        sys.exit(result.returncode)
    return result if capture else None


def retry_failed_start(code, seconds, tries, d3d11=False):
    """Whether to start the game again because it stopped on a fault while starting. Two such faults
    (a global object not there yet) are races: the same PCs start the next time. With DirectX 11 also
    when the GPU was lost then, which ended as such a fault up to v0.9.9."""
    return (code in ((START_FAULT_CODE, GPU_LOST_CODE) if d3d11 else (START_FAULT_CODE,)) and
            seconds < START_FAULT_SECONDS and tries < START_FAULT_TRIES)


def d3d11_on_demand(out):
    """The file that says to make each DirectX 11 shader when it is first needed, none ahead."""
    return out / 'd3d11-on-demand.txt'


def d3d11_note_compiler(out, fault, driver):
    """Intel's shader compiler (igc64.dll) crashes on some laptops while the engine makes every shader
    ahead, at every start: from then on none is made ahead there, until the driver changes. Whether
    that is what just happened."""
    note = d3d11_on_demand(out)
    if ((fault or {}).get('where') or '').startswith('igc64'):
        note.write_text(driver or '', encoding='utf-8')
        return True
    if driver and note.is_file() and note.read_text(encoding='utf-8') != driver:
        note.unlink()
    return False


def retry_taken_range(code, tries):
    """Whether to start the game again because the PS4 address range was taken: it fails in an
    instant, before the window opens, and the next start usually finds the range free."""
    return code == RANGE_TAKEN_CODE and tries < RANGE_TAKEN_TRIES


# tools/shaders/compile_d3d11.py VERSION (tests/test_d3d11_compile.py keeps them equal)
D3D11_COMPILED_VERSION = '3'
# The translation's (out/d3d11-shaders/hlsl/translated.txt): another one is translated again, its
# DXBC removed. 2 (v0.8.8): constant buffers declared as large as the shader reads.
D3D11_TRANSLATION_VERSION = '2'


def d3d11_step(script, args, pattern, start, span):
    """One step of prepare_d3d11_shaders: its "<word> N/M" lines move the launcher's progress bar
    from start to start + span percent. Whether it ended well."""
    command = [sys.executable, '-X', 'utf8', str(PORT / 'tools' / 'shaders' / script), *map(str, args)]
    last = -1
    process = subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                               text=True, encoding='utf-8', errors='replace', creationflags=no_console())
    for line in process.stdout:
        m = re.match(pattern + r' (\d+)/(\d+)', line)
        if m:
            percent = start + int(m[1]) * span // max(1, int(m[2]))
            if percent != last:
                last = percent
                emit(f'@progress native-shaders {percent} Direct3D 11\n')
        elif line.strip():
            emit('  ' + line)
    return process.wait() == 0


D3D11_ORDER = PORT / 'tools' / 'shaders' / 'd3d11_order.txt'


def prepare_d3d11_shaders(game, folder):
    """The Direct3D 11 engine's shaders, the first time, before the game starts: the game's programs
    translated to HLSL (tools/shaders/build_d3d11.py --translate-only, about 30 s), the shaders written
    for the PC (tools/shaders/native_d3d11.py) and every translation compiled to DXBC
    (tools/shaders/compile_d3d11.py, about 2-3 minutes since v0.8.8 declares the constant buffers
    as large as each shader reads: up to 30 minutes before). Kept, so later starts compile nothing.
    What fails here the game compiles again as it needs it (gpu/shim/d3d11/renderer.cpp, in the
    order of tools/shaders/d3d11_order.txt, a draw waiting for its shader). A folder an older version
    translated is translated again, one it compiled with other flags compiled again
    (compile_d3d11.py --forget). "@progress native-shaders" lines (the same as the native
    renderer's): the launchers show a progress window meanwhile."""
    hlsl = folder / 'hlsl'
    translated = (hlsl / 'shaders.idx').is_file()
    try:
        translated = translated and (hlsl / 'translated.txt').read_text().strip() == D3D11_TRANSLATION_VERSION
    except OSError:
        translated = False
    if not translated and (hlsl / 'shaders.idx').is_file():  # an older translation: none of it is kept
        for old in hlsl.glob('*.dxbc'):
            old.unlink(missing_ok=True)
        (hlsl / 'shaders.idx').unlink(missing_ok=True)
    try:  # compile_d3d11.py VERSION: the flags the DXBC in the folder were compiled with
        current = (hlsl / 'compiled.txt').read_text().strip() == D3D11_COMPILED_VERSION
    except OSError:
        current = False
    if translated and not current:
        run_python('tools/shaders/compile_d3d11.py', hlsl, '--forget', check=False)
    if translated and all(s.with_suffix('.dxbc').is_file() for s in hlsl.glob('*.hlsl')):
        return True
    say('Direct3D 11: preparing its shaders from your game (only the first time, about 3 minutes)')
    emit('@progress native-shaders 0 Direct3D 11\n')
    ok = translated or (d3d11_step('build_d3d11.py', [game, folder, '--translate-only'], 'translated', 0, 20)
                        and (hlsl / 'shaders.idx').is_file())
    if ok and not translated:
        run_python('tools/shaders/native_d3d11.py', hlsl, check=False)
        run_python('tools/shaders/compile_d3d11.py', hlsl, '--forget', check=False)
        (hlsl / 'translated.txt').write_text(D3D11_TRANSLATION_VERSION + '\n')
    if ok:  # what fails here, the game compiles again
        d3d11_step('compile_d3d11.py', [hlsl], 'compiled', 20, 80)
    emit(f'@progress native-shaders done {"ok" if ok else "failed"}\n')
    return ok


def find_executable(name):
    """bin/ (a packaged build), else out/ (built with build.sh)."""
    for candidate in (PORT / 'bin' / name, PORT / 'out' / name):
        if candidate.is_file():
            return candidate
    return None


def ini_has(path, line):
    try:
        return any(l.strip() == line for l in Path(path).read_text(encoding='utf-8', errors='replace').splitlines())
    except OSError:
        return False


def ini_value(path, key):
    try:
        for line in Path(path).read_text(encoding='utf-8', errors='replace').splitlines():
            name, sep, value = line.partition('=')
            if sep and not line.lstrip().startswith('#') and name.strip() == key:
                return value.strip()
    except OSError:
        pass
    return None


# bbport.ini render_res (or a DLSS quality with temporal=dlss) picks the game's rendering path
# (scripts/patches.py render_plan, docs/sacredfire/13-resolution.md): above 1080 and below it the
# PS4 Pro path; the larger GPU heap of native 4K also takes more than the Pro's 5568 MiB of direct
# memory.
def render_plan_of(config):
    sys.path.insert(0, str(PORT / 'scripts'))
    try:
        from patches import read_settings, render_plan
    finally:
        sys.path.pop(0)
    return render_plan(read_settings(Path(config)))


def apply_render_res(env, config):
    sys.path.insert(0, str(PORT / 'scripts'))
    try:
        from patches import read_settings, render_plan
    finally:
        sys.path.pop(0)
    plan = render_plan(read_settings(Path(config)))
    if plan is None:
        return
    env['BB_NEO'] = '1' if plan['pro'] else '0'
    if plan['heap'] and int(env.get('BB_DMEM_MB') or 0) < 7168:
        env['BB_DMEM_MB'] = '7168'
    path = 'PS4 Pro' if plan['pro'] else 'base PS4'
    say(f'Internal resolution: {plan["label"]} ({path} rendering path)')


# The server derives the player's ID from the nickname, so everyone left on a shared default
# name was the same player online (one wallet, and matchmaking evicting each other). These names
# are refused online; the launcher asks for a real one before it starts the game.
RESERVED_NICKS = {'ryupc', 'ryunet', 'player', 'jugador', 'guest'}
OFFLINE_NAME = 'Player'


def nick_ok(name):
    return (3 <= len(name) <= 16 and all(c.isascii() and (c.isalnum() or c in '_-') for c in name)
            and name.lower() not in RESERVED_NICKS)


def key_store():
    """Where this PC keeps its keys outside the game folders, so that a deleted, moved or
    re-downloaded folder keeps the nicknames: %APPDATA% on Windows (as the launcher keeps them),
    the XDG data folder (~/.local/share) on Linux. None when there is no such folder."""
    if os.name == 'nt':
        base = os.environ.get('APPDATA')
    else:
        base = os.environ.get('XDG_DATA_HOME') or (os.path.join(os.path.expanduser('~'), '.local', 'share')
                                                   if os.environ.get('HOME') else None)
    return Path(base) / 'CTR-NitroFueled-PC' if base else None


def valid_key(k):
    return len(k) == 64 and all(c in '0123456789abcdef' for c in k)


def known_keys():
    """Every key used on this PC (ryunet_online_keys.txt next to the backup; the Windows
    launcher's KnownKeys): a nickname this folder's key does not own may be another folder's."""
    store = key_store()
    try:
        lines = (store / 'ryunet_online_keys.txt').read_text(encoding='ascii', errors='replace').split()
    except (OSError, TypeError):
        return []
    keys = []
    for k in (line.strip().lower() for line in lines):
        if valid_key(k) and k not in keys:
            keys.append(k)
    return keys


def remember_key(key):
    store = key_store()
    if not store or not valid_key(key) or key in known_keys():
        return
    try:
        store.mkdir(parents=True, exist_ok=True)
        with open(store / 'ryunet_online_keys.txt', 'a', encoding='ascii') as f:
            f.write(key + '\n')
    except OSError:
        pass


def use_key(data, key):
    """This folder plays with another of this PC's keys from now on. True when saved."""
    try:
        (Path(data) / 'ryunet_online.key').write_text(key + '\n', encoding='ascii')
    except OSError:
        return False
    return True


def online_key(data):
    """This installation's secret: the server lets the first key to use a nickname keep it, so
    nobody else can play under it. Created once, next to run.py; the launcher reads the same
    file. Copying the folder to another PC keeps the nicknames; losing the file loses them."""
    path = Path(data) / 'ryunet_online.key'
    # A second copy outside the game folder (key_store).
    store = key_store()
    backup = store / 'ryunet_online.key' if store else None

    def read(p):
        try:
            k = p.read_text(encoding='ascii', errors='replace').strip().lower() if p else ''
        except OSError:
            return ''
        return k if valid_key(k) else ''

    key = read(path) or read(backup) or secrets.token_hex(32)
    if read(path) != key:
        try:
            path.write_text(key + '\n', encoding='ascii')
        except OSError as e:
            say(f'Could not save the online key ({e}): the nickname cannot be kept for this installation.')
            return ''
    if backup and not read(backup):
        try:
            backup.parent.mkdir(parents=True, exist_ok=True)
            backup.write_text(key + '\n', encoding='ascii')
        except OSError:
            pass
    remember_key(read(backup))
    remember_key(key)
    return key


def server_key(key, host):
    """What one server sees of the key: HMAC-SHA256(key, host). Each server gets a different
    value, so a server you try (or one an invite points to) cannot reuse it on another to take
    your nicknames. The launcher derives it the same way for its nickname check."""
    return hmac.new(bytes.fromhex(key), host.strip().lower().encode('utf-8'), hashlib.sha256).hexdigest()


def key_hash(skey):
    """What the server stores of a server key (nick_claims.go keyHash): the key of signatures."""
    return hashlib.sha256(skey.strip().lower().encode('ascii')).hexdigest()


# Seconds to add to this PC's clock to get the RyuNET server's. Signatures carry the time and the
# server takes them only within 5 minutes of its own clock: with the PC's clock off, every signed
# request was refused ("nickname signature out of time") and the nickname read as taken.
SERVER_CLOCK_OFFSET = 0
# Something on the way (an ISP's cache, an antivirus web shield) kept the server's answers and gave
# them back hours later: their Date made a right clock look hours off, and every signed request then
# went with the wrong time. Each request sends a fresh token (X-RyuNET-Clock) and the server answers
# with its time and that token (X-RyuNET-Time, its clock_stamp.go): a kept answer has an old one.
CLOCK = threading.local()  # .token: the last one this thread sent
SERVER_STAMPS = False      # the server sends X-RyuNET-Time: an answer without it is not its own


def clock_headers():
    """Headers for a request whose answer may set SERVER_CLOCK_OFFSET (note_server_clock)."""
    CLOCK.token = secrets.token_hex(8)
    return {'X-RyuNET-Clock': CLOCK.token, 'Cache-Control': 'no-cache'}


def note_server_clock(reply):
    """An answer of the RyuNET server (a urllib response or HTTPError) sets SERVER_CLOCK_OFFSET:
    its X-RyuNET-Time when it carries the token this thread just sent, else (a server older than
    that) its Date, unless a cache says it kept the answer (Age)."""
    global SERVER_CLOCK_OFFSET, SERVER_STAMPS
    import email.utils
    headers = getattr(reply, 'headers', None)
    if headers is None:
        return
    stamp = (headers.get('X-RyuNET-Time') or '').split()
    if stamp:
        SERVER_STAMPS = True
        if len(stamp) != 2 or not stamp[0].isdigit() or stamp[1] != getattr(CLOCK, 'token', None):
            return  # an answer kept on the way
        server = int(stamp[0])
    else:
        if SERVER_STAMPS or headers.get('Age'):
            return
        try:
            server = email.utils.parsedate_to_datetime(headers.get('Date', '')).timestamp()
        except (AttributeError, TypeError, ValueError, IndexError):
            return
    offset = round(server - time.time())
    # The header has whole seconds: a few seconds either way change nothing.
    SERVER_CLOCK_OFFSET = offset if abs(offset) > 5 else 0


def proof_header(khash, method, target):
    """X-RyuNET-Proof for one request (the server's nick_proof.go): signed with the key's hash, so
    the key never crosses the network, and good once, for a few minutes of the server's time."""
    ts, nonce = str(int(time.time()) + SERVER_CLOCK_OFFSET), secrets.token_hex(16)
    mac = hmac.new(khash.encode('ascii'), f'{ts}\n{nonce}\n{method}\n{target}'.encode('utf-8'),
                   hashlib.sha256).hexdigest()
    return f'1.{ts}.{nonce}.{mac}'


HTTPS_PORT = 443      # the server's nginx: /ryunet/ by HTTPS (tests point it elsewhere)
HTTPS_FAILED = set()  # servers whose HTTPS failed this run: their next requests go to the port


def machine_header():
    """This PC's anonymous fingerprint for the server's bans (scripts/machine_id.py), once."""
    global MACHINE
    if MACHINE is None:
        try:
            import machine_id
            MACHINE = machine_id.header()
        except Exception:  # never stops a launch
            MACHINE = ''
    return MACHINE


MACHINE = None


def bridge_port(port):
    """With the EOS bridge (eosbridge/: the launcher runs it when this network does not reach the
    server, and sets BB_ONLINE_BRIDGE="<udp>,<server port>:<local port>,..."): the port on
    127.0.0.1 that carries this server port there. None without it."""
    mapping = os.environ.get('BB_ONLINE_BRIDGE', '')
    if not mapping or not os.environ.get('BB_ONLINE_SERVER_IP'):
        return None
    for part in mapping.split(',')[1:]:
        server_port, _, local = part.partition(':')
        if server_port.strip() == str(port) and local.strip().isdigit():
            return int(local)
    return None


def ryunet_json(host, port, target, timeout, method='GET', headers=None, body=None, session=None):
    """A request to the RyuNET server and its JSON answer, with the reply (for its Date header).
    By HTTPS on the server's name first (443, where its nginx passes /ryunet/ to the server): a
    filter on the way cannot rewrite it, and networks that only let 80/443 out reach it. Then by
    plain HTTP on the port, by name and by address when something on the way answers for the
    name: an ISP's filter that redirects to its own warning page (Spectrum's Security Shield) or
    serves one. The game's own requests do the same (src/runtime_http.c). headers(method, target)
    makes each attempt's headers, so a signature is never sent twice. OSError when none works."""
    import ipaddress
    import socket
    import urllib.error
    import urllib.request

    class NoRedirect(urllib.request.HTTPRedirectHandler):
        def redirect_request(self, *args, **kwargs):
            return None  # the server never redirects: a redirect comes from something on the way

    opener = urllib.request.build_opener(NoRedirect)
    def urls():
        local = bridge_port(port)
        if local:  # this network does not reach the server: the EOS bridge carries it
            yield f'http://127.0.0.1:{local}{target}', False
            return
        try:
            ipaddress.ip_address(host)
        except ValueError:  # a certificate can vouch for a name, never a bare address
            if host not in HTTPS_FAILED:
                yield f'https://{host}' + (f':{HTTPS_PORT}' if HTTPS_PORT != 443 else '') + target, True
        yield f'http://{host}:{port}{target}', False
        # Resolve the filter-bypass address only if the named endpoints did not work.
        try:
            address = socket.gethostbyname(host)
            if address != host:
                yield f'http://{address}:{port}{target}', False
        except OSError:
            pass
    failure = OSError(f'{host}: no answer')
    for url, secure in urls():
        name = url.split('/')[2]
        request = urllib.request.Request(url, method=method,
                                         data=body if body is not None else (b'' if method == 'POST' else None),
                                         headers={**(headers(method, target) if headers else {}),
                                                  **clock_headers(),
                                                  **({'X-RyuNET-Machine': machine_header()} if machine_header() else {}),
                                                  **({'Content-Type': 'application/json'} if body is not None else {})})
        try:
            response = session.open(request, timeout, opener) if session else opener.open(request, timeout=timeout)
            with response as reply:
                if 'json' not in (reply.headers.get('Content-Type') or ''):
                    failure = OSError(f'{name}: answered by something on the way, not the server')
                    HTTPS_FAILED.update([host] if secure else [])
                    continue
                return json.loads(reply.read(1 << 16)), reply  # the theme carries the item rules
        except urllib.error.HTTPError as error:
            if secure and 'json' not in (error.headers.get('Content-Type') or ''):
                HTTPS_FAILED.add(host)  # not the server's answer (no /ryunet/ there yet): the port
                failure = OSError(f'{name}: HTTPS answered {error.code}')
                continue
            if 300 <= error.code < 400:
                failure = OSError(f'{name}: redirected to {error.headers.get("Location")}')
                continue
            raise
        except OSError as error:  # no 443, a certificate that does not verify, a clock far off
            if not secure:
                raise
            HTTPS_FAILED.add(host)
            failure = OSError(f'{name}: HTTPS failed ({error})')
    raise failure


def claim_nick(host, port, name, khash, session=None):
    """Registers this installation for a free nickname, before the game logs in with it (the
    game's own requests are signed and cannot register). The key's hash crosses the network only
    here, once. Nothing happens when the server cannot be reached or is older."""
    import urllib.parse
    q = urllib.parse.urlencode({'name': name})
    try:
        status, _ = ryunet_json(host, port, f'/ryunet/nick?{q}', 4, session=session,
                                headers=lambda m, t: {'X-RyuNET-Proof': proof_header(khash, m, t)})
        if status.get('status') != 'free':
            return
        claimed, _ = ryunet_json(host, port, f'/ryunet/nick/claim?{q}', 4, method='POST', session=session,
                                 headers=lambda m, t: {'X-RyuNET-Proof': proof_header(khash, m, t),
                                                       'X-RyuNET-Key-Hash': khash})
        say(f'Nickname {name}: {claimed.get("status")} on {host}')
    except (OSError, ValueError) as error:
        say(f'Nickname {name}: could not register it on {host} ({error})')


def follow_rename(host, port, name, khash, session=None):
    """The nickname this installation plays as when it was changed on the site (the server answers
    "renamed" to its own installations only), else None."""
    import urllib.parse
    try:
        status, _ = ryunet_json(host, port, f'/ryunet/nick?{urllib.parse.urlencode({"name": name})}', 4, session=session,
                                headers=lambda m, t: {'X-RyuNET-Proof': proof_header(khash, m, t)})
    except (OSError, ValueError):
        return None
    new = status.get('renamed') if isinstance(status, dict) else None
    return new if isinstance(new, str) and nick_ok(new) else None


def own_key(data, host, port, name, key, session=None):
    """The key to play with: the server may answer that this nickname needs a new one ("shared_key"), and it gets one
    of this PC's own (POST /ryunet/nick/rekey). The new one is written down among this PC's keys before it is asked for:
    if the answer is lost, the nickname check finds it there."""
    import urllib.parse
    khash = key_hash(server_key(key, host))
    signed = lambda m, t: {'X-RyuNET-Proof': proof_header(khash, m, t)}
    try:
        status, _ = ryunet_json(host, port, f'/ryunet/nick?{urllib.parse.urlencode({"name": name})}', 4, session=session,
                                headers=signed)
        if not isinstance(status, dict):
            return key
        if status.get('status') == 'taken':
            for other in known_keys():  # another key of this PC, as the launcher's own check
                if other != key:
                    ohash = key_hash(server_key(other, host))
                    answer, _ = ryunet_json(host, port, f'/ryunet/nick?{urllib.parse.urlencode({"name": name})}', 4, session=session,
                                            headers=lambda m, t: {'X-RyuNET-Proof': proof_header(ohash, m, t)})
                    if isinstance(answer, dict) and answer.get('status') == 'yours' and use_key(data, other):
                        return other
            say(f'Nickname {name}: it belongs to another player or PC on {host}. If it is yours, log in with Discord '
                'in the launcher to get it back.')
            return key
        if status.get('status') != 'yours' or status.get('shared_key') is not True:
            return key
        fresh = secrets.token_hex(32)
        remember_key(fresh)
        if fresh not in known_keys():
            return key  # it could not be written down
        fhash = key_hash(server_key(fresh, host))
        q = urllib.parse.urlencode({'name': name, 'bind': hashlib.sha256(fhash.encode('ascii')).hexdigest()})
        answer, _ = ryunet_json(host, port, f'/ryunet/nick/rekey?{q}', 6, method='POST', session=session,
                                headers=lambda m, t: {**signed(m, t), 'X-RyuNET-New-Key': fhash})
        if not isinstance(answer, dict) or answer.get('status') != 'changed' or not use_key(data, fresh):
            return key
        store = key_store()
        backup = store / 'ryunet_online.key' if store else None
        try:  # the PC's copy too, or the next new folder starts with the shared one
            if backup and backup.read_text(encoding='ascii', errors='replace').strip().lower() == key:
                backup.write_text(fresh + '\n', encoding='ascii')
        except OSError:
            pass
        say(f'Nickname {name}: it has a new key, of this PC only')
        return fresh
    except (OSError, ValueError) as error:
        say(f'Nickname {name}: could not check its key on {host} ({error})')
        return key


def set_ini_line(path, key, value):
    """key=value in an ini file: the line replaced, or added."""
    try:
        lines = Path(path).read_text(encoding='utf-8', errors='replace').splitlines()
    except OSError:
        lines = []
    out, done = [], False
    for line in lines:
        if line.partition('=')[0].strip() == key:
            if not done:
                out.append(f'{key}={value}')
                done = True
            continue
        out.append(line)
    if not done:
        out.append(f'{key}={value}')
    Path(path).write_text('\n'.join(out) + '\n', encoding='utf-8')


def server_settings(host, port, session=None, nick=None):
    """What the server announces for every player (GET /ryunet/theme): the season theme, which
    scripts/patches.py loads in every level (THEME_VALUES), and the seconds an online race goes on
    after the first player finishes (end_race_patches). With the nickname, also the Grand Prix
    items it has won (gp_won). Asked twice; {} when it does not answer."""
    import urllib.parse
    target = '/ryunet/theme' + (f'?nick={urllib.parse.quote(nick)}' if nick else '')
    for last in (False, True):
        try:
            settings, reply = ryunet_json(host, port, target, 4 if last else 3, session=session)
            break
        except (OSError, ValueError) as error:
            if last:
                say(f'The server did not answer with its settings ({error}); the game asks again by itself')
                return {}
    note_server_clock(reply)
    return settings if isinstance(settings, dict) else {}


def gp_locked_items(announced):
    """The season's Grand Prix items (the server's gp_items) this player has not won (gp_won): a save
    that has them did not get them from the server. [] when the server says nothing of them."""
    def ids(value):
        if not isinstance(value, list):
            return []
        return [v for v in value if isinstance(v, int) and not isinstance(v, bool) and 0 < v < 0x4000]
    won = set(ids(announced.get('gp_won')))
    return sorted(set(ids(announced.get('gp_items'))) - won)[:64]


RELEASES_API = 'https://api.github.com/repos/Ryu7w7/OCTR-NitroFueled-PC/releases/latest'


def parse_version(text):
    """(major, minor, patch, stage) as the launchers compare versions (launcher/appimage_update.py,
    launcher/windows/port_update.cpp): stage 0 a pre-release, 1 the release, 2 commits after it.
    A numbered test build (-test3) adds its number: they come one after the other."""
    m = re.match(r'^\s*[vV]?(\d{1,5})\.(\d{1,5})(?:\.(\d{1,5}))?(.*?)\s*$', text or '')
    if not m:
        return None
    suffix = m.group(4)
    while True:
        for drop in ('-dirty', '-windows', '-linux'):
            if suffix.endswith(drop):
                suffix = suffix[:-len(drop)]
                break
        else:
            break
    stage = 1 if not suffix else 2 if re.fullmatch(r'-\d+-g[0-9a-fA-F]+', suffix) else 0
    test = re.fullmatch(r'-test(\d{1,5})', suffix)
    return (int(m.group(1)), int(m.group(2)), int(m.group(3) or 0), stage) + ((int(test[1]),) if test else ())


def releases_url(version):
    """Where a newer version is asked for: GitHub, or the address a numbered test build carries in UPDATES (only the
    packages made for testers have one). Any other version follows GitHub, even with such a file."""
    if any((parse_version(version) or ())[4:]):
        for folder in (PORT / 'bin', PORT):
            try:
                url = (folder / 'UPDATES').read_text(encoding='ascii').strip()
            except (OSError, ValueError):
                continue
            if re.fullmatch(r'https://\S+', url):
                return url
    return RELEASES_API


def update_notice(env, version):
    """A release newer than this one: BB_UPDATE_AVAILABLE=<tag>, which the game shows as a notice
    (gpu/shim/bbport_overlay.cpp). Off with BB_UPDATE_CHECK=0; nothing when GitHub does not answer."""
    have = parse_version(version)
    if env.get('BB_UPDATE_CHECK') == '0' or not have:
        return
    import urllib.request
    try:
        request = urllib.request.Request(releases_url(version), headers={'Accept': 'application/vnd.github+json',
                                                                         'User-Agent': 'SacredFire-run.py'})
        with urllib.request.urlopen(request, timeout=3) as reply:
            tag = json.loads(reply.read(1 << 20)).get('tag_name', '')
    except (OSError, ValueError, AttributeError):
        return
    latest = parse_version(tag)
    if latest and latest > have:
        env['BB_UPDATE_AVAILABLE'] = tag
        say(f'A newer release is available: {tag} (update from the launcher)')


def setup_online(env, config, data):
    # The item-box rules come only from the server (below): items are drawn on each player's PC,
    # so a local setting would let one player pick their own odds.
    env.pop('BB_ITEM_RULES', None)
    ini_values = {}
    try:
        for l in Path(config).read_text(encoding='utf-8', errors='replace').splitlines():
            k, sep, v = l.partition('=')
            if sep and not k.startswith('#'):
                ini_values[k.strip()] = v.strip()
    except OSError:
        pass

    # Ignore the retired launcher toggle; the native selector owns this session's mode.
    env.pop('BB_SPEED_MODE', None)
    env['BB_PUBLIC_ITEMLESS'] = '0'

    name = env.get('BB_ONLINE_NAME', ini_values.get('online_name', ini_values.get('user_name', ''))).strip()
    # No online= line: on, as the launchers show it (issue #15: a bbport.ini the launcher wrote
    # without the line started the game offline while the launcher said online). Without a
    # nickname of its own such a game stays offline, as before, instead of stopping.
    online = env.get('BB_ONLINE', ini_values.get('online', '1' if nick_ok(name) else '0'))
    if online == '1' and not nick_ok(name):
        fail('Online play needs your own nickname: 3 to 16 letters, digits, _ or -, and not a default '
             'name like RyuPC. Set it in the launcher (Online tab) or as online_name= in bbport.ini.\n'
             'El juego online necesita tu propio apodo: de 3 a 16 letras, números, _ o -, y no un nombre '
             'por defecto como RyuPC. Ponlo en el launcher (pestaña Online) o como online_name= en bbport.ini.')
    env['BB_USER_NAME'] = name or OFFLINE_NAME

    if online != '1':
        return

    env['BB_ONLINE'] = '1'
    server = env.get('BB_ONLINE_SERVER', ini_values.get('online_server', 'octr.ryu7w7.xyz'))
    if not server or server.strip() == '':
        server = 'octr.ryu7w7.xyz'
    host = server
    auth_port = env.get('BB_ONLINE_HTTP_PORT', ini_values.get('online_http_port', '8080'))
    if ':' in server and not server.startswith('['):
        h, _, p = server.partition(':')
        if p.isdigit():
            host = h
            auth_port = p

    env['BB_ONLINE_SERVER'] = host
    env['BB_ONLINE_HTTP_PORT'] = auth_port  # the runtime's own requests (Friends tab)
    env['BB_ONLINE_NAME'] = name
    # The server's announcements (used below); its answer also tells its clock, before anything
    # is signed.
    with ryunet_session.Session() as session:
        announced = startup_call('online.server_settings', server_settings, host, auth_port, session=session, nick=name)
        if announced.get('itemless_matchmaking') == 1:
            env['BB_PUBLIC_ITEMLESS'] = '1'
        if SERVER_CLOCK_OFFSET:
            env['BB_ONLINE_CLOCK_OFFSET'] = str(SERVER_CLOCK_OFFSET)
            if abs(SERVER_CLOCK_OFFSET) > 60:
                minutes = round(abs(SERVER_CLOCK_OFFSET) / 60)
                say(f"This PC's clock is {minutes} min {'behind' if SERVER_CLOCK_OFFSET > 0 else 'ahead of'} "
                    "the server's: online uses the server's time, but sync it (Windows: Settings > Time > Sync now).")
        else:
            env.pop('BB_ONLINE_CLOCK_OFFSET', None)
        key = online_key(data)
        env.pop('BB_ONLINE_KEY', None)  # the key is not sent any more: requests are signed with its hash
        if key:
            env['BB_ONLINE_KEYHASH'] = key_hash(server_key(key, host))
            # A nickname changed on the site: this installation plays as the new one from now on.
            renamed = startup_call('online.follow_rename', follow_rename, host, auth_port, name, env['BB_ONLINE_KEYHASH'], session=session)
            if renamed and renamed != name:
                say(f'Nickname: {name} is now {renamed} (changed on the site)')
                name = renamed
                env['BB_ONLINE_NAME'] = env['BB_USER_NAME'] = name
                for key_name in ('online_name', 'user_name'):
                    try:
                        set_ini_line(config, key_name, name)
                    except OSError as error:
                        say(f'Nickname: could not save the new one in bbport.ini ({error})')
            key = startup_call('online.own_key', own_key, data, host, auth_port, name, key, session=session) or key
            env['BB_ONLINE_KEYHASH'] = key_hash(server_key(key, host))
            startup_call('online.claim_nick', claim_nick, host, auth_port, name, env['BB_ONLINE_KEYHASH'], session=session)
    # online_inventory=save: keep the Pit Stop items of this save (a "100%" save) online
    # instead of the ones bought on the server, which are tied to the nickname.
    if env.get('BB_ONLINE_INVENTORY', ini_values.get('online_inventory', 'server')).strip().lower() == 'save':
        env['BB_ONLINE_INVENTORY'] = 'save'
    else:
        env.pop('BB_ONLINE_INVENTORY', None)
    # Those players' saves keep no Grand Prix item the server did not give (src/runtime_save_inventory.c).
    locked = gp_locked_items(announced) if env.get('BB_ONLINE_INVENTORY') == 'save' else []
    if locked:
        env['BB_GP_LOCKED'] = ','.join(map(str, locked))
    else:
        env.pop('BB_GP_LOCKED', None)
    account_id = env.get('BB_ONLINE_ACCOUNT_ID', ini_values.get('online_account_id', ''))
    if account_id:
        env['BB_ONLINE_ACCOUNT_ID'] = account_id
    online_port = env.get('BB_ONLINE_PORT', ini_values.get('online_port', ''))
    if online_port:
        env['BB_ONLINE_PORT'] = online_port
    friends = env.get('BB_ONLINE_FRIENDS', ini_values.get('online_friends', ''))
    if friends:
        env['BB_ONLINE_FRIENDS'] = friends

    overrides_file = data / 'host_overrides.json'
    overrides = {
        "lavender-ps4-auth3.prod.demonware.net": f"http://{host}:{auth_port}",
        "lavender-ps4-auth3.cert.demonware.net": f"http://{host}:{auth_port}",
        "lavender-ps4-auth3.dev.demonware.net":  f"http://{host}:{auth_port}",
        "prod.umbrella.demonware.net": f"http://{host}:{auth_port}",
        "cert.umbrella.demonware.net": f"http://{host}:{auth_port}",
        "dev.umbrella.demonware.net":  f"http://{host}:{auth_port}",
        "prod.uno.demonware.net": f"http://{host}:{auth_port}",
        "cert.uno.demonware.net": f"http://{host}:{auth_port}",
        "dev.uno.demonware.net":  f"http://{host}:{auth_port}",
        "lavender-ps4-lobby.prod.demonware.net": host,
        "lavender-ps4-lobby.cert.demonware.net": host,
        "lavender-ps4-lobby.dev.demonware.net":  host,
        "stun.us.demonware.net": host,
        "stun.eu.demonware.net": host,
        "stun.jp.demonware.net": host,
        "stun.au.demonware.net": host,
        # Telemetry / CDN hosts the game contacts directly over HTTPS: keep
        # them local (the server answers 404, which the game tolerates) and
        # never touch the real servers.
        "pipes-prod-glutton.public.aws.demonware.net": f"http://{host}:{auth_port}",
        "objectstore.prod.demonware.net": f"http://{host}:{auth_port}",
        # Demonware friends API (eboot rodata ~0x1bef504, base http://friends.dev...):
        # list / invitation / pending / pair. Routed to the server's friends
        # handler; without this the game gets EHOSTUNREACH and shows no friends.
        "friends.dev.demonware.net": f"http://{host}:{auth_port}",
    }
    overrides_file.write_text(json.dumps(overrides, indent=2) + '\n', encoding='utf-8')
    say(f'RyuNET Online active -> server {host}:{auth_port}, user {name}')
    # Every player loads the theme the server announces (bbport.ini theme= only applies offline;
    # christmas: the title screen's, scripts/season_art.py), and the server's race-end countdown.
    theme = announced.get('theme')
    if not env.get('BB_THEME') and theme in ('default', 'halloween', 'golden', 'christmas'):
        env['BB_THEME'] = theme
        if theme != 'default':
            say(f'Season theme from the server: {theme}')
    # The season event apart from the theme (scripts/patches.py: 0 none, 1 Spooky ghosts, 2 golden Wumpa).
    hidden = announced.get('hidden_objects')
    if not env.get('BB_HIDDEN_OBJECTS') and isinstance(hidden, int) and not isinstance(hidden, bool) and 0 <= hidden <= 2:
        env['BB_HIDDEN_OBJECTS'] = str(hidden)
    odds = announced.get('golden_odds')
    if not env.get('BB_GOLDEN_ODDS') and isinstance(odds, list) and len(odds) == 3 and \
            all(isinstance(v, (int, float)) and not isinstance(v, bool) and 0 <= v <= 1 for v in odds):
        env['BB_GOLDEN_ODDS'] = ','.join(str(float(v)) for v in odds)
    # Without an answer, the last one: the host's countdown ends the race for the whole room, and the
    # game's own 20 s cut it short for players who still saw more (src/runtime_elimination.c asks too).
    end_race = announced.get('end_race_timeout')
    end_race_file = data / 'out' / 'end_race.txt'
    try:
        if end_race is None:
            end_race = float(end_race_file.read_text(encoding='ascii'))
        elif isinstance(end_race, (int, float)):
            end_race_file.parent.mkdir(parents=True, exist_ok=True)
            end_race_file.write_text(f'{end_race}\n', encoding='ascii')
    except (OSError, ValueError):
        pass
    if not env.get('BB_END_RACE_TIMEOUT') and isinstance(end_race, (int, float)) and 10 <= end_race <= 120:
        env['BB_END_RACE_TIMEOUT'] = str(end_race)
        say(f'Online race end countdown from the server: {end_race} s')
    # When the Grand Prix ends (scripts/patches.py: the menus' countdown, and "is over" from then on).
    gp_end = announced.get('gp_end')
    if not env.get('BB_GP_END') and isinstance(gp_end, int) and not isinstance(gp_end, bool) and gp_end > 0:
        env['BB_GP_END'] = str(gp_end)
    # The item-box rules (odds, cooldowns) the server's administrators chose, for every player
    # (scripts/item_rules.py); none: the game's own.
    items = announced.get('items')
    rules_file = data / 'out' / 'item_rules' / 'server.json'
    # The rules' id (server client_gate.go): the game sends it at login once they are applied
    # (BB_ITEM_RULES_ID, set where they are); "none": the server has no rules to apply.
    items_id = announced.get('items_id')
    env['BB_ITEM_RULES_SERVER_ID'] = items_id if isinstance(items_id, str) and items_id.isalnum() else ''
    if not (isinstance(items, dict) and items) and env['BB_ITEM_RULES_SERVER_ID']:
        env['BB_ITEM_RULES_SERVER_ID'] = 'none'
    if isinstance(items, dict) and items:
        rules_file.parent.mkdir(parents=True, exist_ok=True)
        rules_file.write_text(json.dumps(items, sort_keys=True), encoding='utf-8')
        env['BB_ITEM_RULES'] = str(rules_file)
        say(f'Item rules from the server: {items.get("name") or "custom"}')


def keep_corrupt_free_log():
    """The game goes on past a corrupt free (probe.c) and the next start writes over this log, the
    only record of what the block held: a copy stays beside it, the last one."""
    if LOG and PERF.corrupt_free:
        LOG.flush()
        log = Path(LOG.name)
        kept = log.with_name(f'{log.stem}_corrupt_free.log')
        shutil.copyfile(log, kept)
        say(f'A corrupt memory block was caught: the log is kept in {kept.name}')


def cloud_sync_game(env, config, progress, title_id, after):
    """The account's trophies (before and after the game) and save (after) on the server
    (scripts/cloud_sync.py). Online only, with a signed key; bbport.ini cloud_sync=0 turns it off.
    Never stops anything."""
    host, port = env.get('BB_ONLINE_SERVER'), env.get('BB_ONLINE_HTTP_PORT', '8080')
    khash, name = env.get('BB_ONLINE_KEYHASH'), env.get('BB_ONLINE_NAME')
    if env.get('BB_ONLINE') != '1' or not (host and khash and name) or title_id not in ('CUSA13795', 'CUSA14876'):
        return
    if ini_has(config, 'cloud_sync=0'):
        return

    def call(method, target, body=None, timeout=10):
        answer, _ = ryunet_json(host, port, target, timeout, method=method, body=body,
                                headers=lambda m, t: {'X-RyuNET-Proof': proof_header(khash, m, t)})
        return answer

    import cloud_sync
    try:
        cloud_sync.sync_trophies(call, name, progress, title_id, say=say)
    except (OSError, ValueError) as error:
        say(f'Trophies: not synced with the server ({error})')
    if after:
        try:
            cloud_sync.upload_save(call, name, progress, title_id, say=say)
        except (OSError, ValueError) as error:
            say(f'Cloud save: not uploaded ({error})')


def finish_perf_report(env, config, data, version, title_id, code):
    """The anonymous performance report of this launch: kept beside the logs (perf/), sent to the
    RyuNET server only when the player said yes (bbport.ini perf_reports=1, asked once by the
    launcher). Never stops anything: a failure is one line in the log."""
    if not PERF:
        return
    try:
        keep_corrupt_free_log()
        report = PERF.report({
            'octr': version[:40],
            'edition': title_id,
            'renderer': ('d3d11' if env.get('BB_D3D11') == '1' else
                         'native' if env.get('BB_VK_NATIVE_ONLY') == '1' else 'shadps4'),
            'online': env.get('BB_ONLINE') == '1',
            'settings': perf_report.settings_of(config),
            'exit': {'code': code, 'meaning': perf_report.exit_meaning(code)},
            'mods': perf_report.mods_in_use(data, env),
        })
        if not report.get('overall') and not report.get('fault'):
            return  # nothing drawn and no crash (a start stopped early): nothing to say
        path = perf_report.keep(report, data / 'perf')
        if perf_report.consent(config) != '1':
            return
        host = env.get('BB_ONLINE_SERVER') or perf_report.settings_value(config, 'online_server') or 'octr.ryu7w7.xyz'
        port = env.get('BB_ONLINE_HTTP_PORT', '8080')
        if ':' in host and not host.startswith('['):
            host, _, p = host.partition(':')
            port = p if p.isdigit() else port
        ryunet_json(host, port, '/ryunet/perf', 4, method='POST',
                    body=json.dumps(report, separators=(',', ':')).encode())
        say(f'Performance report sent (anonymous; a copy: {path.name} in perf/)')
    except Exception as error:  # no network, an old server: the report stays local
        say(f'Performance report not sent ({type(error).__name__}); a copy stays in perf/')


def watch_vulkan_start(process, env):
    """Waits for the game; True when Vulkan never finished starting (no GPU opened
    VULKAN_START_SECONDS after the window) and the game was closed to start again without the
    overlay layers. Once without them, a hang is only reported."""
    reported = False
    while True:
        try:
            process.wait(timeout=1)
            return False
        except subprocess.TimeoutExpired:
            pass
        opened = VULKAN_START['window']
        if not opened or VULKAN_START['ready'] or time.time() - opened < VULKAN_START_SECONDS:
            continue
        layers = VULKAN_START['layers'] or 'not listed'
        if not env.get('VK_LOADER_LAYERS_DISABLE'):
            say(f'--- Vulkan did not finish starting in {VULKAN_START_SECONDS} s (black window). Usually a '
                f'program that hooks into games (an overlay or recorder: OBS, RivaTuner/Afterburner, Overwolf, '
                f'Discord, ...) or a broken driver. Starting again without the overlay layers '
                f'(installed: {layers}).')
            process.kill()
            process.wait()
            return True
        if not reported:
            reported = True
            say('--- Vulkan still did not start without the overlay layers: the graphics driver is the likely '
                'cause. Reinstall the latest driver for your GPU (on a laptop, the one from its maker too), '
                'and close overlay and recording programs.')


def pump(stream):
    for raw in iter(stream.readline, b''):
        # The game writes CRLF; the log is a text file that adds its own CR.
        emit(raw.decode('utf-8', errors='replace').replace('\r\n', '\n'))


def main():
    args = sys.argv[1:]
    restarted = len(args) >= 2 and args[0] == '--after'
    if restarted:
        wait_for(int(args[1]))
        args = args[2:]
    os.chdir(PORT)  # as run.sh: relative paths are from the port
    # 1.0.0's folder (scripts/data_folder.py): the program in app\, the player's in data\ beside it.
    layout = data_folder.split(PORT)
    if layout and 'BB_DATA_DIR' not in os.environ:
        os.environ['BB_DATA_DIR'] = str(layout[1])
    try:
        with launch_lock.session(Path(os.environ.get('BB_DATA_DIR', PORT))):
            return launch(args, restarted)
    except PermissionError as error:
        # Windows would not let the launch rewrite one of its own files in out/ (seen 20/11 with
        # out/online-mode/cup-files.map): another SacredFire still open, or an antivirus holding it.
        name = error.filename or ''
        fail(f'Launch failed: Windows did not let SacredFire write {name} ({error.strerror or error}). '
             'Another SacredFire or launcher may still be open in the background: look in the system tray '
             'and in Task Manager (sacredfire.exe), close it and start again. If it keeps happening, an '
             'antivirus or Controlled folder access is blocking the game folder: add it as an exclusion.\n'
             f'No se pudo iniciar: Windows no dejó a SacredFire escribir {name}. Puede que otro SacredFire o '
             'launcher siga abierto en segundo plano: búscalo en la bandeja del sistema y en el Administrador '
             'de tareas (sacredfire.exe), ciérralo y vuelve a iniciar. Si sigue pasando, un antivirus o el '
             'Acceso controlado a carpetas bloquea la carpeta del juego: agrégala como exclusión.')
    except (OSError, ValueError, RuntimeError, boot_cache.prepare.GameCheckError) as error:
        fail('Launch failed: ' + str(error))


# MSYS2's FFmpeg and what it brought (x265, AV1, JPEG XL, SVG...), 92 DLLs, 129 MB: from 27/11 the game is built
# without the PS4's video player (gpu/CMakeLists.txt SACREDFIRE_AVPLAYER; CTR's videos are Bink), and an update
# copied over an older package leaves them in bin\. Removed once bin\sacredfire.exe no longer imports FFmpeg.
FFMPEG_DLLS = """
    avcodec-63.dll avformat-63.dll avutil-61.dll libaom.dll libbluray-4.dll libbrotlicommon.dll libbrotlidec.dll
    libbrotlienc.dll libbz2-1.dll libcairo-2.dll libcrypto-3-x64.dll libdatrie-1.dll libdav1d-7.dll
    libdeflate.dll libexpat-1.dll libffi-8.dll libfontconfig-1.dll libfreetype-6.dll libfribidi-0.dll
    libgdk_pixbuf-2.0-0.dll libgio-2.0-0.dll libglib-2.0-0.dll libgme.dll libgmodule-2.0-0.dll libgmp-10.dll
    libgnutls-30.dll libgobject-2.0-0.dll libgraphite2.dll libgsm.dll libharfbuzz-0.dll libhogweed-7.dll
    libhwy.dll libidn2-0.dll libintl-8.dll libjbig-0.dll libjpeg-8.dll libjxl.dll libjxl_cms.dll
    libjxl_threads.dll liblc3-1.dll liblcms2-2.dll liblerc.dll liblzma-5.dll libmodplug-1.dll libmp3lame-0.dll
    libnettle-9.dll libogg-0.dll libomp.dll libopencore-amrnb-0.dll libopencore-amrwb-0.dll libopenjp2-7.dll
    libp11-kit-0.dll libpango-1.0-0.dll libpangocairo-1.0-0.dll libpangoft2-1.0-0.dll libpangowin32-1.0-0.dll
    libpcre2-8-0.dll libpixman-1-0.dll libpng16-16.dll librav1e.dll librsvg-2-2.dll librtmp-1.dll
    libsharpyuv-0.dll libsoxr.dll libspeex-1.dll libsrt.dll libssh.dll libsvtav1enc-4.dll libtasn1-6.dll
    libthai-0.dll libtheoradec-2.dll libtheoraenc-2.dll libtiff-6.dll libunistring-5.dll libunwind.dll libva.dll
    libva_win32.dll libvorbis-0.dll libvorbisenc-2.dll libvpl-2.dll libvpx-1.dll libwebp-7.dll libwebpmux-3.dll
    libx264-165.dll libx265-217.dll libxml2-16.dll libzstd.dll libzvbi-0.dll swresample-7.dll swscale-10.dll
    xvidcore.dll zlib1.dll
""".split()


def remove_obsolete_files():
    """Files an older package left that a newer one no longer carries (an update copies the new
    package's files over the old ones and removes none): v0.8.5 builds Zydis into sacredfire.exe
    (no bin/libzydis.dll) and ships iced-x86's modules as bytecode only, so its old sources go (Python
    would keep importing a .py beside its .pyc, and its Code.py is what antivirus heuristics flagged)."""
    stale = [PORT / 'bin' / 'libzydis.dll']
    iced = PORT / 'python' / 'Lib' / 'site-packages' / 'iced_x86'
    if (iced / 'Code.pyc').is_file():
        stale += [p for p in iced.glob('*.py') if p.with_suffix('.pyc').is_file()]
        stale += list(iced.glob('*.pyi'))
    # v0.8.5's tidier folder: the third-party list in licenses\, the Steam artwork in art\, no docs\
    # (only where the new places are there, so a source checkout keeps its own).
    stale_folders = []
    if (PORT / 'licenses' / 'THIRD-PARTY.txt').is_file():  # a v0.8.5+ package, not a source checkout
        stale += [PORT / 'THIRD-PARTY.txt', PORT / 'tools' / 'merge_update.py']
        stale_folders.append(PORT / 'docs')
    if (PORT / 'art' / 'steamgrid').is_dir():
        stale_folders.append(PORT / 'steamgrid')
    try:
        exe = (PORT / 'bin' / 'sacredfire.exe').read_bytes()
        if b'avcodec-' not in exe and b'avformat-' not in exe:
            stale += [PORT / 'bin' / name for name in FFMPEG_DLLS]
    except OSError:
        pass
    # The Steam shortcut's background: a 1.5 MB fondo.jpg since 27/11 (the launcher takes it first).
    if (PORT / 'art' / 'steamgrid' / 'fondo.jpg').is_file():
        stale.append(PORT / 'art' / 'steamgrid' / 'fondo.png')
    removed = 0
    for path in stale:
        try:
            path.unlink()
            removed += 1
        except FileNotFoundError:
            pass
        except OSError as error:
            say(f'Could not remove the old {path.name}: {error}')
    for folder in stale_folders:
        if folder.is_dir():
            shutil.rmtree(folder, ignore_errors=True)
            removed += 1
    if removed:
        say(f'Removed {removed} file(s) an older version left behind')


def check_folder(folder):
    """A folder too deep says so: it used to end in "check your internet connection" (the tracks' files are there,
    Windows does not open them), or to start without the Grand Prix."""
    size = len(os.path.abspath(folder))
    if size <= LONGEST_FOLDER:
        return
    fail(f'This folder has too long a name for Windows: {size} characters, and SacredFire needs {LONGEST_FOLDER} or less.\n'
         f'  {folder}\n'
         'Move the whole launcher folder to a shorter one, such as C:\\OCTR, and start it from there. Your settings and '
         'saves are inside it and move with it.\n'
         f'La ruta de esta carpeta es demasiado larga para Windows: {size} letras, y SacredFire necesita {LONGEST_FOLDER} o menos.\n'
         'Mueve la carpeta completa del launcher a una más corta, por ejemplo C:\\OCTR, y ábrelo desde ahí. Tus ajustes y '
         'partidas van dentro de ella y se mueven con ella.')


def launch(args, restarted=False):
    global LOG, EARLY
    EARLY = []
    env = os.environ
    for folder in (PORT, env.get('BB_DATA_DIR') or PORT):
        check_folder(folder)
    env.setdefault('BB_WINDOW_ICON', str(PORT / 'launcher/io.github.sacredfire.Launcher.png'))
    # The game's title font for the room's members by team (the overlay's own font otherwise).
    env.setdefault('BB_TEAM_FONT', str(PORT / 'art/ctr-title.ttf'))
    remove_obsolete_files()
    data = Path(env.get('BB_DATA_DIR', PORT))
    from mod_components import deep_work
    out = deep_work(data / 'out')
    out.mkdir(parents=True, exist_ok=True)
    layout = data_folder.split(PORT)
    if layout and data.resolve() == layout[1].resolve():
        # 1.0.0's folder: the player's data in data\ beside the program, so the patch files are in data\patches
        # (the package's kept there beside the player's own) and the downloads in data\content. Another data
        # folder (a tool's own session, scripts/mod_shaders.py) keeps the port's, as before.
        data_folder.prepare(PORT, data, log=say)
        env.setdefault('BB_PATCHES_DIR', str(data / 'patches'))
        env.setdefault('BB_MOD_LIBRARY_DIR', str(data / 'patches'))
        env.setdefault('BB_CONTENT_DIR', str(data / 'content'))
    env.setdefault('BB_CONFIG', str(data / 'bbport.ini'))
    config = env['BB_CONFIG']
    # A portable package ships bbport.default.ini, so a new version unzipped over an old one keeps
    # the player's bbport.ini.
    if not Path(config).exists() and (PORT / 'bbport.default.ini').is_file():
        shutil.copyfile(PORT / 'bbport.default.ini', config)

    if 'BB_LANGUAGE' not in env:
        try:
            for l in Path(config).read_text(encoding='utf-8', errors='replace').splitlines():
                k, _, v = l.partition('=')
                if k.strip() in ('game_language', 'language') and v.strip():
                    env['BB_LANGUAGE'] = v.strip()
                    break
        except OSError:
            pass

    if 'BB_ASYNC_SUBMIT' not in env:
        v = ini_value(config, 'async_submit')
        if v is not None:
            env['BB_ASYNC_SUBMIT'] = v

    setup_online(env, config, data)
    # The port's new tracks come from the server, not in the download (scripts/track_content.py):
    # what is missing or changed, before anything reads the content folder.
    # They are part of the game: without all of them, whole, it does not start.
    try:
        startup_call('track_content.sync', track_content.sync, config, log=say)
    except (track_content.RequiredContent, OSError, ValueError, KeyError) as error:
        fail(track_content.REQUIRED_MESSAGE.format(error, error))

    probe = Path(env['BB_PROBE']) if env.get('BB_PROBE') else find_executable('sacredfire.exe')
    if not probe or not probe.is_file():
        fail('sacredfire.exe not found: build it with build.sh in the MSYS2 CLANG64 shell.')
    # A source build runs with the MSYS2 CLANG64 DLLs (SDL3, FFmpeg, ...).
    if not (probe.parent / 'SDL3.dll').is_file():
        clang64 = Path(env.get('MSYS2_ROOT', r'C:\msys64')) / 'clang64' / 'bin'
        if clang64.is_dir():
            env['PATH'] = f'{clang64}{os.pathsep}{env.get("PATH", "")}'
    # Instruction sets this CPU lacks (MOVBE, BMI1, LZCNT): the ISA rewrite covers them; exit 20
    # is a set nothing covers.
    try:
        features = subprocess.run([str(probe), '--cpu-features'], stdin=subprocess.DEVNULL,
                                  stdout=subprocess.PIPE, text=True, creationflags=no_console())
    except PermissionError as error:
        blocked(probe, error)
    if features.returncode == 20:
        print(features.stdout, end='', flush=True)
        keep_early_log(features.stdout.strip())
        sys.exit(20)
    missing = parse_cpu_features(features.stdout)

    # The output of every launch also goes to last_run.log (an in-game restart appends to it);
    # BB_SAVE_LOG=1 writes logs/<time>.log instead.
    if env.get('BB_SAVE_LOG') == '1':
        logs = data / 'logs'
        logs.mkdir(parents=True, exist_ok=True)
        stamp = time.strftime('%Y%m%d_%H%M%S')
        if env.get('BB_FRAME_STATS') == '1':
            env.setdefault('BB_FRAME_LOG', str(logs / f'{stamp}.frames.csv'))
            env.setdefault('BB_READBACK_LOG', str(logs / f'{stamp}.readbacks.csv'))
        LOG = open(logs / f'{stamp}.log', 'w', encoding='utf-8', errors='replace')
        LOG_LIMIT.SAME = LOG_LIMIT.MAX = float('inf')  # asked for everything
        say(f'Log: {logs / (stamp + ".log")}')
    else:
        try:
            LOG = open(run_log_path(data), 'a' if restarted else 'w', encoding='utf-8', errors='replace')
        except OSError:
            LOG = open(data / f'last_run_{os.getpid()}.log', 'w', encoding='utf-8', errors='replace')
        LOG_LIMIT.written = LOG.tell()
    say(f'--- SacredFire launch {time.strftime("%Y-%m-%d %H:%M:%S")}{" (restart)" if restarted else ""}')
    LOG.write(LOG_LIMIT(''.join(EARLY)))   # the console has them already
    EARLY = None
    if not isinstance(sys.stdout, ScriptLines):
        sys.stdout = ScriptLines()
    aspect_ratio.MESSAGES = aspect_ratio.widescreen.MESSAGES = sys.stdout   # they kept the console

    # BB_GAME_DIR: the merged CTR dump (update 1.21 copied over the base game).
    game_dir_env = env.get('BB_GAME_DIR')
    if game_dir_env:
        game = Path(game_dir_env)
    elif (PORT / f'{TITLE_ID}-1.21' / 'eboot.bin').is_file():
        game = PORT / f'{TITLE_ID}-1.21'
    elif (PORT / TITLE_ID / 'eboot.bin').is_file():
        game = PORT / TITLE_ID
    else:
        game = Path(env.get('BB_GAME_DIR', PORT / 'orig' / TITLE_ID))
    if not (game / 'eboot.bin').is_file():
        if (game / 'Image0' / 'eboot.bin').is_file():
            fail(f'{game} has the PS4 PKG Tool layout (Image0 and Sc0): prepare it in the launcher first.')
        fail(f'No eboot.bin in {game} (set BB_GAME_DIR to your {TITLE_ID} folder).')
    from mod_components import deep_game, plain_path
    game = deep_game(game)
    # The game check compares the executable image with the supported one (CTR NF 1.21).
    check = startup_call('game_check', subprocess.run, [sys.executable, '-X', 'utf8', str(PORT / 'scripts' / 'game_check.py'), str(game)],
                           stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           text=True, encoding='utf-8', errors='replace', creationflags=no_console())
    if check.returncode:
        fail(check.stdout.strip() or 'Game check failed.', 2)
    # The last line is the profile; before it, what the check says about the files (an empty archive).
    *notes, profile = check.stdout.strip().splitlines() or ['ctr']
    for note in notes:
        say(note)
    env['BB_GAME_PROFILE'] = profile
    # The game's own title ID and version (the EU edition, CUSA14876 1.00, has its own patches).
    info = run_python('scripts/game_check.py', '--info', game, capture=True).stdout.split()
    title_id, app_version = (info + [TITLE_ID, APP_VERSION][len(info):])[:2]
    say(f'Game profile: {env["BB_GAME_PROFILE"]}')
    if 'BB_LANGUAGE' in env:
        say(f'Game language ID: {env["BB_LANGUAGE"]}')

    import mod_packages
    source_game = game          # the game's own files, before any mod (scripts/online_content.py)
    import components
    try:
        game, config = startup_call('mod_packages.prepare', mod_packages.prepare, PORT, data, env, game, config,log=say)
    except components.MissingComponent as error:
        fail(components.missing_message(error))
    except (ValueError, RuntimeError, OSError) as error:
        fail('Mod launch blocked: ' + str(error) + '\nChoose compatible settings or disable the indicated mod in Mods.')
    original_game = game.resolve()
    import mod_file_paths
    mod_file_paths.configure(env)
    import mods
    mods.remove_stale_views(out, game, log=say)
    if env.get('BB_MODS_ENABLED', '1') == '0' and (os.environ.get('BB_NO_FILE_LINKS') == '1'
                                                   or not mods.links_available(out, game)):
        # A drive without links (FAT32/exFAT, 12/12): no view of the game; the new tracks go through
        # the runtime's file map with the packages' files. Loose mods still need the view.
        say('Game drive without file links: the new tracks are read through the file map')
        game = startup_call('mods.file_map_view', mods.file_map_view, game, out,
                            track_content.level_archives(), env)
        mod_file_paths.configure(env)
    else:
        game = Path(run_python('scripts/mods.py', game, '--out', out,
                               '--mods-dir', env.get('BB_MODS_DIR', data / 'mods'),
                               '--config', env.get('BB_MODS_CONFIG', data / 'mods.json'),
                               '--enabled', env.get('BB_MODS_ENABLED', '1'), capture=True).stdout.strip())
    # The Options menu's Graphics tab, the main menu's Quit Game and the new tracks' lists
    # (scripts/graphics_tab.py): an extra archive the runtime serves as archives/update3.pak (no copy
    # of the game folder), or after a mod's own update archives (update4.pak...): made from the mods'
    # view, so a track mod's lists keep its tracks and get the port's (25/11: a mod's update3.pak turned
    # the tab and the new tracks off). USA/EU 1.21: the engine validates the region's hooks
    # (gpu/shim/bbport_graphics_tab.cpp), and without them the runtime leaves the menus alone.
    env.pop('BB_GRAPHICS_TAB_ARCHIVE', None)
    env.pop('BB_GRAPHICS_TAB_SLOT', None)
    result = None
    if title_id in ('CUSA13795', 'CUSA14876') and app_version == '01.21':
        result = run_python('scripts/graphics_tab.py', game, '--out', out, '--settings', config,
                            capture=True, check=False)
        for line in result.stdout.splitlines():
            name, sep, value = line.partition('=')
            if sep and re.fullmatch(r'archives/update[0-9]+\.pak', name):
                env['BB_GRAPHICS_TAB_ARCHIVE'] = value.strip()
                env['BB_GRAPHICS_TAB_SLOT'] = name.partition('/')[2]
            elif line.strip():
                say(line.strip())
        if result.returncode:
            say(f'Graphics tab: off (scripts/graphics_tab.py stopped with code {result.returncode})')
    # The port's tracks are in that archive: without it the game would start without them (26/11: a player
    # entered online without Neo Bowser City). They are part of the game, as track_content.sync says.
    if track_content.packages() and not env.get('BB_GRAPHICS_TAB_ARCHIVE'):
        incomplete = track_content.INCOMPLETE.search(result.stdout) if result else None
        if incomplete:
            fail(track_content.INCOMPLETE_MESSAGE.format(incomplete[1], incomplete[1]))
        fail(track_content.NOT_ADDED_MESSAGE.format('graphics_tab.py', 'graphics_tab.py'))
    # The tracks' own files are served before any mod's of the same name (runtime_file.c), and without
    # them (or the archive with their lists) the game is "modified" online: every player has the same
    # tracks, whatever mods are on (26/11: a character mod's update3.pak hid Neo Bowser City).
    env.pop('BB_CONTENT_FILES', None)
    env.pop('BB_CONTENT_REQUIRED', None)
    content_files = [(r.as_posix(), str(s)) for r, s in track_content.level_archives()]
    if content_files:
        env['BB_CONTENT_FILES'] = '|'.join(f'{r}={s}' for r, s in content_files if '|' not in r + s)
        env['BB_CONTENT_REQUIRED'] = '1'
    mod_view = game if game.resolve() != original_game else None
    try:
        try:
            boot = startup_call('boot_cache.ensure', boot_cache.ensure, game, out, log=say)
        except (StopIteration, KeyError, IndexError) as error:
            fail('Boot preparation failed: ' + str(error))
        # A failed rewrite prints its reason and the game starts without the table.
        isa_args = []
        if isa_rewrite_wanted(missing, env):
            isa_out = boot / 'isa'
            result = run_python('scripts/isa_rewrite.py', boot / 'boot-linked.bin', '--out', isa_out,
                                capture=True, check=False)
            emit(result.stdout)
            if result.returncode == 0:
                isa_args = ['--isa-rewrite', str(isa_out / 'isa-rewrite.bin')]
        # Symbol names for the eboot's host-side imports (shadPS4's aerolib list, fetched once).
        run_python('tools/gen_import_names.py', '--out', out, '--boot-dir', boot,
                   *(['--aerolib', PORT / 'out' / 'aerolib.inl'] if (PORT / 'out' / 'aerolib.inl').is_file() else []))
        # DLC (optional): the player's add-on packages in dlc\ (BB_DLC_DIR), reported installed.
        run_python('scripts/content_profile.py', game, '--out', out, '--sku', env.get('BB_CONTENT_SKU', 'full'),
                   '--dlc-dir', env.get('BB_DLC_DIR') or data / 'dlc')  # empty: dlc\, as run.sh
        # The shader recipe (shaders/recipe.zip): prepared for this GPU at the first start, from the
        # game's own shaders, so new tracks and racers do not stop the game to compile them.
        # BB_SHADER_RECIPE=0 leaves it out; another path uses that recipe.
        recipe_setting = env.get('BB_SHADER_RECIPE', '')
        recipe = Path(recipe_setting) if recipe_setting not in ('', '0') else PORT / 'shaders' / 'recipe.zip'
        if recipe_setting != '0' and recipe.is_file():
            run_python('scripts/gcn_shaders.py', game, '--out', out)
            env['BB_SHADER_RECIPE'] = str(recipe)
            env['BB_GCN_SHADERS'] = str(out / 'gcn_shaders.bin')
        else:
            env.pop('BB_SHADER_RECIPE', None)
            env.pop('BB_GCN_SHADERS', None)
        # Every race track in the online playlist, at the same weight (scripts/online_playlist.py),
        # always: public rooms draw from the same pool for everyone. The game reads it through an
        # archive patch; the archives stay as they are. When it cannot be built, the game's own.
        env.pop('BB_ARCHIVE_PATCHES', None)
        # The port's new tracks are drawn in every room since v0.9.9 (v0.9.8, the server's minimum, has them).
        # BB_TRACKS_ONLINE=0 brings back Ranked only (src/runtime_online_mode.c vote_pick_map skips them elsewhere).
        try:
            ranked_only = [] if os.environ.get('BB_TRACKS_ONLINE', '1') != '0' else \
                sorted({track_content.zone(m) for _folder, m in track_content.packages()})
        except (OSError, ValueError, KeyError):
            ranked_only = []
        env['BB_RANKED_ONLY_TRACKS'] = ','.join(ranked_only)
        # those that older versions do not have: a private room with one of them in it does not start them
        try:
            env['BB_NEWER_TRACKS'] = ','.join(track_content.newer_zones())
        except (OSError, ValueError, KeyError):
            env['BB_NEWER_TRACKS'] = ''
        run_python('scripts/online_playlist.py', game, '--out', out)
        playlist_patch = out / 'online_playlist.bbpatch'
        base_patches = {}
        if playlist_patch.is_file():
            base_patches[archive_patch.read(playlist_patch)[1]] = playlist_patch
        # Xbox button prompts (bbport.ini button_prompts, scripts/button_prompts.py): the fonts'
        # button image through archive patches, each keeping the playlist's for the same archive.
        try:
            base_patches.update(startup_call('button_prompts.prepare', button_prompts.prepare, game, out, config, env, base_patches))
        except (OSError, ValueError) as error:
            say(f'Button prompts: {error}; PlayStation buttons')
        # A seasonal title screen (bbport.ini title_theme, scripts/season_art.py): the start screen's
        # background through archive patches, each keeping the ones before for the same archive.
        try:
            base_patches.update(startup_call('season_art.prepare', season_art.prepare, game, out, config, env, base_patches))
        except (OSError, ValueError) as error:
            say(f"Title theme: {error}; the game's own")
        # Online, the nickname bottom left of the menus' button bar, as the Xbox One game shows the
        # gamertag (scripts/signed_in_name.py): one menu script's console switch, by archive patch.
        try:
            base_patches.update(startup_call('signed_in_name.prepare', signed_in_name.prepare, game, out, config, env, base_patches))
        except (OSError, ValueError) as error:
            say(f'Nickname in the menus: {error}; not shown')
        # The golden Wumpa season event: how often it comes out in a race (scripts/golden_odds.py), by archive patch.
        try:
            base_patches.update(startup_call('golden_odds.prepare', golden_odds.prepare, game, out, config, env, base_patches))
        except (OSError, ValueError, KeyError) as error:
            say(f"Golden Wumpa: {error}; the game's own odds")
        # The port's own CTR TV logo (bbport.ini ctr_tv_logo, scripts/ctr_tv_logo.py), by archive patch.
        try:
            base_patches.update(startup_call('ctr_tv_logo.prepare', ctr_tv_logo.prepare, game, out, config, env, base_patches))
        except (OSError, ValueError) as error:
            say(f"CTR TV logo: {error}; the game's own")
        # The port's new tracks (scripts/track_content.py): their names in their own level archives,
        # by archive patch (their lists and files are in the port's update3.pak).
        try:
            base_patches.update(startup_call('track_content.prepare', track_content.prepare, game, out, config, env, base_patches))
        except (OSError, ValueError, KeyError) as error:
            say(f'Tracks: {error}; their names as their authors left them')
        # Pack Tacho (scripts/tacho_pack.py): its HUD, leaders list and Options page files by
        # archive patch; the 21:9 and 32:9 layouts change its Options page over them (issue #267).
        # It has no off switch; a changed pack stops the launch (every player has the same rules).
        try:
            tacho_patches, tacho_env = startup_call('tacho_pack.prepare', tacho_pack.prepare, game, out, config, env, base_patches)
            base_patches.update(tacho_patches)
            env.update(tacho_env)
        except tacho_pack.Modified as error:
            fail(f'Pack Tacho: {error}')
        except (OSError, ValueError, KeyError) as error:
            say(f"Pack Tacho: {error}; the game's own files")
        # Discord presence (the launchers): the game writes what the player does to BB_PRESENCE_FILE
        # (src/runtime_presence.c), and the tracks' own names go beside it (scripts/track_names.py).
        presence = Path(env.setdefault('BB_PRESENCE_FILE', str((out / 'presence' / 'presence.txt').resolve())))
        try:
            startup_call('track_names.prepare', track_names.prepare, game, presence.parent)
        except (OSError, ValueError, KeyError) as error:
            say(f'Track names for Discord: {error}')
        # and the tracks' pictures (the content bucket's presence/ folder)
        try:
            startup_call('track_names.presence_images', track_names.presence_images, presence.parent)
        except (OSError, ValueError, KeyError) as error:
            say(f'Track pictures for Discord: {error}')
        env.setdefault('BB_NEO', '0')
        # The aspect ratio (bbport.ini aspect_ratio, scripts/aspect_ratio.py): the render
        # path and the patches read its settings (the player's, with the ones it was made for),
        # and it adds its archive patches, executable patch and HUD scale. Read again at a restart.
        layout_saved = {}
        mod_file_map = {}   # 'mods': BB_MOD_FILE_MAP before the first pass (None: no map)

        def apply_layout():
            env.pop('BB_SPEED_MODE', None)
            # Every pass starts from the mods' file map (or none), as the first one did: online mode
            # below replaces BB_MOD_FILE_MAP with its own map (the mods' files and its own), and a
            # second pass (a restart from the menu, a start that stopped and is tried again) read that
            # one as its input: online mode then rebuilt, removed its old map and read it next
            # ("[WinError 2] ... out/online-mode/cup-files.map", 20/11).
            first_map = mod_file_map.setdefault('mods', env.get('BB_MOD_FILE_MAP'))
            if first_map is None:
                env.pop('BB_MOD_FILE_MAP', None)
            else:
                env['BB_MOD_FILE_MAP'] = first_map
            for key, value in layout_saved.items():
                if value is None:
                    env.pop(key, None)
                else:
                    env[key] = value
            layout_saved.clear()
            layout = startup_call('aspect_ratio.prepare', aspect_ratio.prepare, game, out, config, env, title_id, app_version, base_patches, boot_dir=boot)
            if mod_packages.ACTIVE and aspect_ratio.selection(aspect_ratio.read_ini(config)) and not layout \
                    and not tacho_cnk.only_built_in(env):
                raise ValueError('The selected mods cannot use this aspect ratio; see the preparation message above.')
            if layout:
                layout_saved.update({key: env.get(key) for key in layout['env']})
                env.update(layout['env'])
            archives = aspect_ratio.archive_list(base_patches, layout)
            if env.get('BB_MOD_ARCHIVE_PLAN'):
                from mod_overlays import for_launch
                builtins = {archive_patch.read(p)[1]: Path(p) for p in archives.split('|') if p} if archives else {}
                composed = for_launch(game, out / 'mod-overlays', env['BB_MOD_ARCHIVE_PLAN'], builtins)
                archives = '|'.join(str(p) for p in composed.values())
            # Cup stars for Very Hard, Extreme and Nightmare (scripts/cup_stars.py, src/runtime_cup_stars.c):
            # three hidden stars in the cup list's file, over the layout's and the mods' copy of it.
            try:
                archives = startup_call('cup_stars.with_stars', cup_stars.with_stars, game, out, archives or '', log=say)
            except (OSError, ValueError, KeyError, IndexError, struct.error) as error:
                say(f'Cup stars: {error}; the extra difficulties have none')
            # Item-box rules (scripts/item_rules.py): the server's, which setup_online saved, last:
            # over every systemData.igz copy the game loads, a mod's included.
            env.pop('BB_ITEM_RULES_ID', None)
            try:
                rules_path = env.get('BB_ITEM_RULES')
                rules = json.loads(Path(rules_path).read_text(encoding='utf-8')) if rules_path else None
                before = archives
                archives = startup_call('item_rules.with_rules', item_rules.with_rules, game, out, rules, archives, log=say)
                server_id = env.get('BB_ITEM_RULES_SERVER_ID', '')
                if server_id == 'none' or (server_id and rules and archives != before):
                    env['BB_ITEM_RULES_ID'] = server_id
            except (OSError, ValueError, KeyError, TypeError) as error:
                say(f"Item rules: {error}; the game's own odds")
            env.pop('BB_PRIVATE_ARCHIVE_PATCHES', None)
            env.pop('BB_NSANE_ARCHIVE_PATCHES', None)
            env.pop('BB_ONLINE_MODE_HOOK', None)
            # Private Itemless AI follows the game's own Time Trial ghosts (scripts/tt_reference.py,
            # src/runtime_race_options.c); without them it keeps the native route guidance.
            env.pop('BB_TT_REFERENCE', None)
            if title_id in ('CUSA13795', 'CUSA14876') and app_version == '01.21':
                tt = run_python('scripts/tt_reference.py', game, '--out', out / 'tt-reference',
                                capture=True, check=False)
                if tt.returncode == 0 and (out / 'tt-reference/reference.bin').is_file():
                    env['BB_TT_REFERENCE'] = str((out / 'tt-reference/reference.bin').resolve())
                else:
                    say('Time Trial references not prepared: the AI keeps its native route guidance')
            if env.get('BB_ONLINE') == '1' or env.get('BB_SPEED_SOLO_TEST') == '1':
                if title_id in ('CUSA13795', 'CUSA14876') and app_version == '01.21':
                    base = [Path(p) for p in archives.split('|') if p]
                    if env.get('BB_ONLINE') == '1':
                        base, env['BB_ONLINE_MODE_HOOK'] = startup_call('online_mode.prepare', online_mode.prepare,
                            game, out / 'online-mode', boot / 'eboot.elf', base)
                        env['BB_MOD_FILE_MAP'] = str((out / 'online-mode/cup-files.map').resolve())
                        env.setdefault('BB_MOD_SOURCE_GAME', str(game))
                        env['BB_KNOWN_HEROES'] = startup_call('online_mode.known_heroes', online_mode.known_heroes, game)
                    try:
                        normal_patches, speed_patches, track_count = startup_call('speed_mode.prepare', speed_mode.prepare,
                            game, out / 'speed-mode', base)
                    except (ValueError, OSError, KeyError, IndexError) as error:
                        # a damaged game file stops Speed Mode only: online plays as before
                        say(f'ITEMLESS not available: {error}')
                        archives = '|'.join(map(str, base))
                    else:
                        archives = '|'.join(map(str, normal_patches))
                        env['BB_PRIVATE_ARCHIVE_PATCHES'] = '|'.join(map(str, speed_patches))
                        env['BB_NSANE_ARCHIVE_PATCHES'] = '|'.join(map(str, speed_mode.nsane_view(out / 'speed-mode')))
                        say(f'ITEMLESS: HUD prepared; native Time Trial track rules cover {track_count} tracks')
            if env.get('BB_ONLINE') != '1' and title_id in ('CUSA13795', 'CUSA14876') and app_version == '01.21':
                try:  # Tacho: the Sound page's menu music (online, online_mode.py serves it)
                    startup_call('tacho_cnk.offline_map', tacho_cnk.offline_map, game, out, env)
                except (OSError, ValueError, KeyError) as error:
                    say(f"Menu music: only the game's own ({error})")
            if archives:
                env['BB_ARCHIVE_PATCHES'] = archives
            else:
                env.pop('BB_ARCHIVE_PATCHES', None)
            return (layout['config'], layout['patches_dir']) if layout else (config, None)

        settings, layout_patches = apply_layout()
        if mod_packages.ACTIVE:
            startup_call('mod_packages.preflight', mod_packages.preflight, Path(env['BB_PATCHES_DIR']).parent, settings, Path(env['BB_PATCHES_CONFIG']),
                                   [layout_patches] if layout_patches else [], title_id, app_version, game=game)
        apply_render_res(env, settings)
        say(f'PS4 Pro mode: {env["BB_NEO"]} (BB_NEO=1 turns it on)')
        user_dir = Path(env.get('BB_USER_DIR', data / 'user')).resolve()
        if env.get('BB_CLEAR_SHADER_CACHE', '0') == '1':
            shutil.rmtree(user_dir / 'cache' / title_id, ignore_errors=True)
            say('Shader cache: cleared for this launch (BB_CLEAR_SHADER_CACHE=1)')
        env.setdefault('BB_PREUPLOAD', '1')
        # The PC memory model (dma-buf guest memory) is Linux only: the 0.3 model on Windows.
        env['BB_GUEST_IN_PLACE'] = '0'
        env.setdefault('BB_UFFD', '0')
        env.setdefault('BB_COPY_GPU_BUFFERS', '1')
        env.setdefault('BB_GPU_WRITE_TWINS', '1')
        env.setdefault('BB_GPU_WRITE_TWINS_MAX', '65536')
        fps = env.get('BB_FPS', '30')
        user_vblank = env.get('BB_VBLANK_HZ')

        version = ''
        for candidate in (probe.parent / 'VERSION', PORT / 'VERSION'):
            if candidate.is_file():
                version = candidate.read_text().strip()
                break
        say(f'SacredFire {version or "unknown version"}')
        update_notice(env, version)
        env['BB_OCTR_VERSION'] = version.removeprefix('v').split('-')[0] if version else ''  # the game's login says it
        env['BB_MACHINE_ID'] = machine_header()  # this PC's anonymous fingerprint, for bans
        # The graphics engine (bbport.ini renderer): the native Vulkan renderer's
        # shaders are built from this game the first time (scripts/native_shaders.py, ~5 minutes).
        # Anything that stops it starts the game with shadPS4's Vulkan, as before.
        renderer_changes = {}

        def apply_renderer():
            # Drop only generated overrides; explicit user environment survives a restart.
            for key, previous in renderer_changes.items():
                if previous is None:
                    env.pop(key, None)
                else:
                    env[key] = previous
            renderer_changes.clear()
            previous = env.copy()
            # NVIDIA DLSS (nvngx_dlss.dll, 59 MB) is not in the package since 27/11 (scripts/components.py): the
            # first launch with DLSS chosen downloads it; a download that does not arrive whole stops the launch.
            if ini_value(config, 'temporal') == 'dlss' and os.name == 'nt':
                import components
                try:
                    components.require('dlss', PORT, log=say)
                except components.MissingComponent as error:
                    fail(components.missing_message(error))
            if ini_value(config, 'renderer') == 'd3d11':
                env['BB_D3D11'] = '1'
                shaders = out / 'd3d11-shaders' / 'hlsl'
                prepare_d3d11_shaders(game, out / 'd3d11-shaders')  # quick when ready
                if (shaders / 'shaders.idx').is_file():
                    env.setdefault('BB_D3D11_SHADERS', str(shaders))
                    env.setdefault('BB_D3D11_ORDER', str(D3D11_ORDER))  # what the game compiles first
                    say('Direct3D 11')
                    if d3d11_on_demand(out).is_file():
                        env.setdefault('BB_D3D11_PRELOAD', '0')
                        say('Direct3D 11: shaders are made as the game needs them (the graphics driver '
                            'crashed making them ahead; a newer driver may not)')
                else:
                    say('Direct3D 11: no shaders in out/d3d11-shaders, so no picture of the game')
            if (ini_value(config, 'renderer') or 'shadps4') == 'native' and 'BB_NATIVE_VK' not in env:
                if not native_shaders.supported(title_id, app_version):
                    say(f'Native Vulkan: only the USA or EU 1.21 game (CUSA13795, CUSA14876) for now; this is {title_id} '
                        f'{app_version}, so the game starts with Vulkan (shadPS4)')
                else:
                    shaders = native_shaders.shader_dir(data, title_id, app_version)
                    if not native_shaders.ready(shaders, game):
                        say('Native Vulkan: preparing its shaders from your game (only the first time, a few minutes)')
                        # "@progress" lines: the launchers show a window with a progress bar meanwhile
                        last = [-1]

                        def progress(percent, stage):
                            if percent != last[0]:
                                last[0] = percent
                                emit(f'@progress native-shaders {percent} {stage}\n')
                        import components
                        try:
                            built = native_shaders.build(PORT, game, shaders, say, progress=progress)
                        except components.MissingComponent as error:
                            emit('@progress native-shaders done failed\n')
                            fail(components.missing_message(error))
                        emit(f'@progress native-shaders done {"ok" if built else "failed"}\n')
                    if native_shaders.ready(shaders, game):
                        import portal_lens
                        portal_lens.ensure(PORT, shaders, native_shaders.find_dxc(PORT), say)
                        env.update(native_shaders.environment(shaders, ini_value(config, 'temporal') or ''))
                        say('Graphics engine: native Vulkan')
                    else:
                        say('Native Vulkan: its shaders are not ready, so the game starts with Vulkan (shadPS4)')
            renderer_changes.update({key: previous.get(key) for key, value in env.items()
                                     if previous.get(key) != value})

        apply_renderer()
        # The GPU library builds its path table when it loads: the user directory must exist.
        user_dir.mkdir(parents=True, exist_ok=True)
        env['BB_GPU_USER_DIR'] = str(user_dir)
        # The in-game "Apply and restart" ends the game with RESTART_CODE; it is started again
        # here, with the patches chosen in the menu, in the same console and log.
        env['BB_RESTART_EXIT_CODE'] = str(RESTART_CODE)
        env.pop('BB_RESTART_COMMAND', None)
        command = [str(probe), str(boot / 'boot-linked.bin'), '--import-names', str(out / 'import_names.txt'),
                   '--content-profile', str(out / 'content.bin'), '--patches', str(out / 'patches.bin'),
                   '--app0', str(plain_path(game)), '--user', str(user_dir),
                   '--timeout', env.get('BB_TIMEOUT', '0'), *isa_args, *args]
        progress_dir = Path(env.get('BB_PROGRESS_DIR') or user_dir)
        startup_call('online.cloud_sync', cloud_sync_game, env, config, progress_dir, title_id, False)
        first = True
        range_tries = start_tries = 0
        global PERF
        PERF = perf_report.Collector()
        while True:
            if not first:  # the in-game menu may have changed render_res
                settings, layout_patches = apply_layout()
                apply_render_res(env, settings)
                apply_renderer()
                if mod_packages.ACTIVE:
                    startup_call('mod_packages.preflight', mod_packages.preflight, Path(env['BB_PATCHES_DIR']).parent, settings, Path(env['BB_PATCHES_CONFIG']),
                                           [layout_patches] if layout_patches else [], title_id, app_version, game=game)
            first = False
            run_python('scripts/patches.py', '--patches-dir', env.get('BB_PATCHES_DIR', 'patches'),
                       *(['--strict-overlap'] if mod_packages.ACTIVE else []),
                       *(['--patches-dir', layout_patches] if layout_patches else []),
                       '--patches-config', env.get('BB_PATCHES_CONFIG', data / 'patches.json'),
                       '--app-version', app_version, '--title-id', title_id, '--out', out, '--boot-dir', boot,
                       '--settings', settings)
            # What this launch plays online with (scripts/online_content.py): public matchmaking and
            # Ranked take the game's own files and character mods only, private rooms anything. The
            # game tells RyuNET (X-RyuNET-Content) and refuses public play itself when "modified".
            env.pop('BB_ONLINE_CONTENT', None)
            if env.get('BB_ONLINE') == '1':
                result = run_python('scripts/online_content.py', '--game', source_game, '--view', game, '--out', out,
                                    *(['--file-map', env['BB_MOD_FILE_MAP']] if env.get('BB_MOD_FILE_MAP') else []),
                                    *(['--archive-plan', env['BB_MOD_ARCHIVE_PLAN']] if env.get('BB_MOD_ARCHIVE_PLAN') else []),
                                    *(['--layout-dir', layout_patches] if layout_patches else []),
                                    '--patches-dir', env.get('BB_PATCHES_DIR', 'patches'),
                                    '--app-version', app_version, '--title-id', title_id, capture=True, check=False)
                lines = [line for line in result.stdout.splitlines() if line.strip()]
                content = lines[0].partition('=')[2] if result.returncode == 0 and lines and lines[0].startswith('class=') else 'unknown'
                env['BB_ONLINE_CONTENT'] = content
                say({'clean': 'Online content: the game\'s own files (public matchmaking and Ranked allowed)',
                     'characters': 'Online content: character mods only (public matchmaking and Ranked allowed)',
                     'modified': 'Online content: modified (private rooms only):'}.get(
                         content, 'Online content: could not be checked (scripts/online_content.py stopped)'))
                for reason in lines[1:6]:
                    say('  ' + reason)
            # Ultrawide: videos and cutscenes at 16:9 (src/runtime_cinematic.c) unless turned off.
            for key in ('BB_CINEMATIC_16X9', 'BB_CUTSCENE'):
                env.pop(key, None)
            plan = render_plan_of(settings)
            if plan and plan.get('output') and not ini_has(settings, 'ultrawide_cinematics=0'):
                env['BB_CINEMATIC_16X9'] = '1'
                env['BB_CUTSCENE'] = run_python('scripts/patches.py', '--print-cutscene', '--out', out, '--boot-dir', boot,
                                                capture=True).stdout.strip()
            # Ultrawide: the title and customization screens fill the width (src/runtime_frontend.c).
            env.pop('BB_FRONTEND_FOV', None)
            if plan and plan.get('output') and not ini_has(settings, 'ultrawide_frontend=0'):
                env['BB_FRONTEND_FOV'] = run_python('scripts/patches.py', '--print-frontend', '--out', out, '--boot-dir', boot,
                                                    capture=True).stdout.strip()
            # Disable Motion Blur: the eboot patch stops the camera's blur; the blur shaders go too
            # (objects moving on their own: the crowd, plants; bb_motion_blur.h)
            env['BB_NO_MOTION_BLUR'] = '1' if ini_has(config, 'patch_no_motion_blur=1') else '0'
            # Started from Steam (a non-Steam shortcut), Steam turns on its Fossilize layer, which
            # records every pipeline the game builds: thousands at start, so the window stayed
            # black for minutes. Steam never ships a shader cache for a shortcut, so it only costs.
            # The overlay layer (Shift+Tab) stays.
            env['DISABLE_VK_LAYER_VALVE_steam_fossilize_1'] = '1'
            applied = patches.applied_game_patches(out)  # None: an older compile, trusted
            if user_vblank:
                env['BB_VBLANK_HZ'] = user_vblank
            elif ini_has(config, 'patch_60fps=1') and (applied is None or 'patch_60fps' in applied):
                # The game's own limiter paces frames; a 60 Hz vblank would quantize late frames.
                env['BB_VBLANK_HZ'] = '480'
                say('60 FPS patch on: virtual vblank 480 Hz')
            elif ini_has(config, 'patch_60fps=1'):
                # The patch was skipped (its code is not in this build of the update): the game
                # still waits for vblanks at 30 FPS, and a 480 Hz vblank would run it 8 times fast.
                env['BB_VBLANK_HZ'] = {'uncap': '480', '90': '90'}.get(fps, '60')
                say('60 FPS patch: not applied (see "Patches: skipped" above); the game runs at '
                    'its own 30 FPS with a 60 Hz vblank')
            else:
                env['BB_VBLANK_HZ'] = {'uncap': '480', '90': '90'}.get(fps, '60')
            # No stdin: an inherited pipe (Git Bash, MSYS2) cost the game its console output.
            try:
                start_time = time.monotonic()
                process = subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                           stderr=subprocess.STDOUT, creationflags=no_console())
            except PermissionError as error:
                blocked(probe, error)
            reader = threading.Thread(target=pump, args=(process.stdout,), daemon=True)
            VULKAN_START.update(window=0.0, ready=False, out_of_memory=False)
            reader.start()
            hung = watch_vulkan_start(process, env)
            code = process.wait()
            reader.join(timeout=5)
            if hung:
                # the loader's own switch: no implicit layer this time (the system is not changed)
                env['VK_LOADER_LAYERS_DISABLE'] = '~implicit~'
                say(f'--- SacredFire launch {time.strftime("%Y-%m-%d %H:%M:%S")} (without overlay layers)')
                continue
            if code not in (0, RESTART_CODE) and VULKAN_START.get('out_of_memory'):
                # no point starting again: the memory is still missing
                say(f'--- the game ended with code {code}')
                say('--- Windows ran out of memory for the game (error 1455: RAM plus the page file are too small). '
                    'Enlarge the page file (System > Advanced system settings > Performance > Advanced > Virtual '
                    'memory: "Automatically manage", or at least 8192 MB on C:), restart the PC, and close other '
                    'programs and overlays before playing.')
                finish_perf_report(env, config, data, version, title_id, code)
                cloud_sync_game(env, config, progress_dir, title_id, True)
                mod_packages.finish(code)
                return OUT_OF_MEMORY_CODE
            if retry_taken_range(code, range_tries):
                range_tries += 1
                say(f'--- SacredFire launch {time.strftime("%Y-%m-%d %H:%M:%S")} '
                    f'(the memory the game needs was taken: try {range_tries + 1} of {RANGE_TAKEN_TRIES + 1})')
                continue
            d3d11 = env.get('BB_D3D11') == '1'
            if d3d11 and PERF and d3d11_note_compiler(out, PERF.fault, PERF.gpu.get('driver')):
                env['BB_D3D11_PRELOAD'] = '0'
                say('Direct3D 11: the graphics driver crashed making a shader; from now on they are made as '
                    'the game needs them')
            if retry_failed_start(code, time.monotonic() - start_time, start_tries, d3d11):
                start_tries += 1
                finish_perf_report(env, config, data, version, title_id, code)  # each failed start is counted
                PERF = perf_report.Collector()
                say(f'--- SacredFire launch {time.strftime("%Y-%m-%d %H:%M:%S")} '
                    f'(the game stopped while starting: try {start_tries + 1} of {START_FAULT_TRIES + 1})')
                continue
            if code != RESTART_CODE:
                say(f'--- the game ended with code {code}')
                finish_perf_report(env, config, data, version, title_id, code)
                cloud_sync_game(env, config, progress_dir, title_id, True)
                if code == RANGE_TAKEN_CODE:
                    say('--- Another program keeps taking the memory the game needs (see the "Module from '
                        'outside" lines above): close overlays and tuning tools, and exclude the game folder '
                        'from your antivirus.')
                if code == UNSUPPORTED_GPU_CODE and env.get('BB_D3D11') == '1':
                    say('--- DirectX 11 could not start on this PC (the STOP line above says why). Update the '
                        'graphics driver, or choose another graphics engine in the launcher.')
                elif code == UNSUPPORTED_GPU_CODE:
                    say('--- This GPU or its driver lacks what the game needs from Vulkan (version 1.3 and '
                        'sparse buffers; the STOP line above says which). Update the graphics driver; if it '
                        'is already the latest, the GPU is too old for this system.')
                mod_packages.finish(code)
                return code
            say(f'--- SacredFire launch {time.strftime("%Y-%m-%d %H:%M:%S")} (restart from the menu)')
    finally:
        if mod_view:
            import mods
            mods.remove_view(mod_view)   # its links only, never the game's files


if __name__ == '__main__':
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(130)
    except Exception:   # a fault of the port's own: in the log too, so that the player has it to send
        fail(traceback.format_exc().rstrip())
