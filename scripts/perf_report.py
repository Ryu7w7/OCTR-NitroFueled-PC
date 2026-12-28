"""The anonymous performance diagnostic (bbport.ini perf_reports=1, asked once by the launcher).

The game logs one "Perf:" line every 5 seconds (gpu/shim/bbport_perf.h): a histogram of its frame
times. run.py feeds every line the game prints to a Collector, which groups those lines by track
("LOADING LEVEL"), and when the game ends builds a small report:

- the hardware and system: GPU model and driver, VRAM, CPU model and threads, RAM, OS;
- the build and the settings that change performance (resolution, upscaler, FPS limit, layout...),
  the renderer (shadPS4's Vulkan or the native one), the edition, online or not;
- per track: seconds played, average FPS, 1% low, share of slow frames, loading frames;
- how the game ended (its exit code: 23 is a lost GPU device), where (the track or the menus), and
  for a crash its signature: the kind of fault and the function it happened in (the runtime's
  "Fault:" line, without addresses, paths or thread numbers); for a lost GPU device what the
  driver said of it (VK_EXT_device_fault) and the GPU command it stopped in (the breadcrumbs:
  draw/dispatch kind and shader hashes), without addresses;
- for a crash in the game's code, the game's functions that called it (offsets in the game's
  executable) and the name of the game's thread; for a block the game's allocator found corrupt
  (and survived), the kind of each word around it (a small number, a pointer, text: never its
  contents) and the callers;
- the names of the mods in use (their folders), to tell crashes of mods from the game's.

Nothing personal goes into it: no nickname, key, IP, paths, friends or room. The report is always
kept beside the logs (perf/, the last 10) and is sent to the RyuNET server only with consent."""
import json
import os
import platform
import re
import secrets
import time
from pathlib import Path

EDGES = [5.0, 7.0, 8.5, 10.0, 12.0, 14.0, 16.0, 17.5, 20.0, 25.0, 33.4, 50.0, 100.0, 250.0]
REPORT_VERSION = 1
KEEP = 10
# bbport.ini keys that change performance; nothing else of the file is read into the report.
SETTINGS = ('render_res', 'output_res', 'upscaler', 'temporal', 'fps_limit', 'present_mode', 'preset',
            'msaa', 'live_resolution', 'aspect_ratio', 'aspect_output', 'widescreen_layout', 'widescreen_output', 'fullscreen', 'borderless',
            'patch_60fps', 'patch_no_motion_blur', 'patch_pro_1080p', 'async_pipelines', 'model_lod')
EXIT_CODES = {0: 'normal', 23: 'gpu_device_lost', 24: 'gpu_unsupported', 25: 'address_range_taken', 75: 'restart'}

_PERF = re.compile(r'^Perf: frames (\d+) ms ([\d.]+) worst ([\d.]+) long (\d+) h ([\d,]+)\s*$')
_LEVEL = re.compile(r"LOADING LEVEL: '([^']+)'")
_LOADED = re.compile(r'level finished loading in ([\d.]+) secs')
_GPU = re.compile(r'^GPU: (.+?), (\d+) MiB VRAM; (.+?), Vulkan ([\d.]+)\s*$')
# The DirectX 11 engine's (bbport_d3d11.cpp LogAdapter); the driver is there from v0.9.10 on
_GPU_D3D11 = re.compile(r'^GPU: (.+?), (\d+) MiB VRAM; (?:driver ([\d.]+), )?Direct3D 11, feature level (\w+)\s*$')
# probe.c's fatal_exception and runtime_kernel.c: the first one is the crash
_FAULT_ACCESS = re.compile(r'^Fault: (read|write|execute) access to (?:0x)?([0-9a-fA-F]+) at (.+?) \(thread \d+\)')
_FAULT_ABORT = re.compile(r'^Fault: abort\(\) called \((.*)\) at (.+?) \(thread \d+\)')
_FAULT_OTHER = re.compile(r'^Fault: exception (0x[0-9a-fA-F]+) at (.+?) \(thread \d+\)')
# probe.c's fault() on Linux: in the game, in a library (its path is not kept), or in neither
_FAULT_LINUX = re.compile(r'^(?:Guest fault \(signal (\d+)\) at (guest offset 0x[0-9a-f]+)|Host fault \(signal (\d+)\) in (.+\+0x[0-9a-f]+) \(.*\)|'
                          r'Fault \(signal (\d+)\) at RIP \S+), address (\(nil\)|0x[0-9a-f]+)')
_FRAME_LINUX = re.compile(r'^  tid=[0-9a-f]{16} rip=[0-9a-f]{16} image-relative=([0-9a-f]{16}) ')
_SIGNALS = {'4': 'illegal instruction', '5': 'trap', '7': 'bus error', '11': 'memory access'}
_GUEST_STOP = re.compile(r'^STOP: guest raised debug exception code=(0x[0-9a-fA-F]+)')
# bbport_d3d11.cpp StopIfLost and Stop; the reason is GetDeviceRemovedReason's
_D3D11_LOST = re.compile(r'^STOP: Direct3D 11: the GPU was lost \((0x[0-9a-f]+), reason (0x[0-9a-f]+)\)')
_D3D11_STOP = re.compile(r'^STOP: Direct3D 11: (.+?) failed \((0x[0-9a-f]+)\)')
# our own C++ exception reached the game's code, which cannot take it (exit code 541541187): where it called us
_UNCAUGHT = re.compile(r'^libunwind:\s+pc not in table, pc=0x([0-9a-fA-F]+)')
# renderer.cpp GfxNoteCrash: which shaders a driver that crashed had (Intel's compiler, igc64.dll)
_CRASH_SHADERS = re.compile(r'^D3D11: shaders at the crash: drawing((?: \w+)*); given to the driver last:((?: \w+\*?)*) \(')
_D3D11_REASONS = {'0x887a0001': 'invalid call', '0x887a0005': 'removed', '0x887a0006': 'hung', '0x887a0007': 'reset',
                  '0x887a0020': 'driver internal error'}
_CORRUPT_FREE = re.compile(r'^Runtime: bailing corrupt free at guest offset (0x[0-9a-fA-F]+)')
# probe.c heap_summary: the kinds of the words around the first corrupt block, and its callers
_CORRUPT_WORDS = re.compile(r'^Runtime: corrupt block words \(block-0x40\.\.\+0x18\):((?: \S+)*); callers:((?: 0x[0-9a-f]+)*)\s*$')
_WORD_KIND = re.compile(r'0|n[0-9a-f]{1,5}|img\+[0-9a-f]{1,8}|b[+-][0-9a-f]{1,5}|txt|ptr|\?|unread')
# probe.c fatal_exception, after the "Fault:" line: the guest callers and the guest thread's name
_FAULT_CALLERS = re.compile(r'^  guest code addresses on the stack \(callers, newest first\):')
_CALLER = re.compile(r' 0x([0-9a-f]{1,8})@rsp')
_FAULT_THREAD = re.compile(r'^  guest thread: (.+)$')
# The game's own out-of-memory stop (0xa95710): "OOM [pool]{id,name}->bytes", then a write to 0x13.
# Which pool ran out and the request's size: what to enlarge (production's top crash, v0.8.8).
_OOM = re.compile(r'OOM \[(-?\d+)\]\{(-?\d+),([A-Za-z0-9_ .:/-]{0,40})\}->(\d+)')
# vk_breadcrumbs.cpp: a lost GPU device's report
_DEVICE_LOST = re.compile(r'^GPU breadcrumbs at device lost \(([^)]*)\)')
_DEVICE_FAULT = re.compile(r'^GPU fault info: (.+?) \(\d+ addresses, \d+ vendor records\)')
_DEVICE_ADDRESS = re.compile(r'^  (invalid read|invalid write|invalid execute|instruction pointer \w+|none|unknown) at GPU address')
_DEVICE_FREED = re.compile(r'^    inside (\S+) ')
_DEVICE_STUCK = re.compile(r'^    #\d+ STUCK: (.+)$')
_DEVICE_BETWEEN = re.compile(r'the GPU finished #\d+ but did not start #\d+')
_HEX_ADDRESS = re.compile(r'(?:0x[0-9a-fA-F]{6,}|\(guest memory now[^)]*\))')
_PATH = re.compile(r'([A-Za-z]:)?[\\/][^\s:;,()]+')
_IP = re.compile(r'\b\d{1,3}(?:\.\d{1,3}){3}\b')


def scrub(text, limit=100):
    """A crash text without paths or addresses that could name the player (a user folder)."""
    return _IP.sub('<ip>', _PATH.sub('<path>', text)).strip()[:limit]


def fault_of(line):
    """The crash signature of a "Fault:"/"STOP:" line, else None. `where` is a guest offset or a
    module and offset (probe.c describe_address: the file name only); a bare pointer is dropped."""
    m = _FAULT_ACCESS.match(line)
    if m:
        return {'kind': m[1] + ' access', 'target': _target(int(m[2], 16)), 'where': _where(m[3])}
    m = _FAULT_ABORT.match(line)
    if m:
        return {'kind': 'abort', 'reason': scrub(m[1]), 'where': _where(m[2])}
    m = _FAULT_OTHER.match(line)
    if m:
        return {'kind': 'exception ' + m[1].lower(), 'where': _where(m[2])}
    m = _FAULT_LINUX.match(line)
    if m:
        signal = m[1] or m[3] or m[5]
        address = 0 if m[6] == '(nil)' else int(m[6], 16)
        found = {'kind': _SIGNALS.get(signal, 'signal ' + signal),
                 'where': m[2] or (scrub(m[4].rsplit('/', 1)[-1], 120) if m[4] else 'unknown')}
        if signal in ('7', '11'):
            found['target'] = _target(address)
        return found
    m = _GUEST_STOP.match(line)
    if m:
        return {'kind': 'guest debug exception ' + m[1].lower()}
    m = _D3D11_LOST.match(line)
    if m:
        reason = m[1] if m[2] == '0x00000000' else m[2]  # Present can say it before the device does
        return {'kind': 'gpu device lost', 'where': 'Direct3D 11',
                'cause': f'{_D3D11_REASONS.get(reason, "unknown")} ({reason})'}
    m = _D3D11_STOP.match(line)
    if m:
        return {'kind': 'Direct3D 11 stopped', 'where': scrub(m[1], 60), 'cause': m[2]}
    return None


def _target(address):
    return ('null+0x%x' % address if address < 0x10000 else
            'invalid pointer' if address >> 47 else 'other')


def _where(text):
    text = text.strip()
    if re.fullmatch(r'(0x)?[0-9a-fA-F]{6,}', text):
        return 'unknown'  # an address outside the game and every module
    return scrub(text, 120)


def short_level(path):
    """octane/t131_coco_park/t131_coco_park -> t131_coco_park; menus and screens as 'menus'."""
    name = path.replace('\\', '/').rstrip('/').split('/')[-1].lower()
    if name.startswith('octane_') or not name:
        return 'menus'
    return re.sub(r'[^a-z0-9_]', '', name)[:48] or 'other'


class Level:
    def __init__(self):
        self.frames = 0
        self.ms = 0.0
        self.worst = 0.0
        self.long = 0
        self.hist = [0] * len(EDGES)

    def add(self, frames, ms, worst, long_frames, hist):
        self.frames += frames
        self.ms += ms
        self.worst = max(self.worst, worst)
        self.long += long_frames
        for i, n in enumerate(hist[:len(EDGES)]):
            self.hist[i] += n

    def percentile_ms(self, share):
        """The upper edge of the bucket holding the slowest `share` of frames (1% low: 0.01)."""
        if not self.frames:
            return None
        limit = self.frames * (1.0 - share)
        seen = 0
        for edge, n in zip(EDGES, self.hist):
            seen += n
            if seen >= limit:
                return edge
        return EDGES[-1]

    def summary(self):
        p99 = self.percentile_ms(0.01)
        p999 = self.percentile_ms(0.001)
        slow = sum(n for edge, n in zip(EDGES, self.hist) if edge > 33.4)
        return {
            'seconds': round(self.ms / 1000.0, 1),
            'avg_fps': round(self.frames * 1000.0 / self.ms, 1) if self.ms else None,
            'low_1pct_fps': round(1000.0 / p99, 1) if p99 else None,
            'low_01pct_fps': round(1000.0 / p999, 1) if p999 else None,
            'slow_frames_pct': round(100.0 * slow / self.frames, 2) if self.frames else None,
            'worst_ms': round(self.worst, 1),
            'loading_frames': self.long,
            'hist': self.hist,
        }


class Collector:
    """Fed every line the game prints (from run.py's reader thread)."""

    def __init__(self):
        self.level = 'start'
        self.levels = {}
        self.loads = {}  # level -> the game's own load times in seconds ("level finished loading")
        self.gpu = {}
        self.fault = None  # the crash's signature (fault_of), the first one only
        self.corrupt_free = False  # probe.c kept the game going past a corrupt free
        self.heap = None  # the first corrupt block's word kinds and callers (heap_summary)
        self.oom = None  # the game's out-of-memory stop: its pool and the request's size
        self.fault_detail = 0  # lines left to read the stored crash's callers and thread from
        self.started = time.time()

    def device_lost(self, line):
        """A lost GPU device's report into the fault: where it was noticed, the driver's
        description, the kind of bad access, a buffer freed while the GPU used it, and the command
        the GPU stopped in. True when the line was one of these."""
        m = _DEVICE_LOST.match(line)
        if m:
            if self.fault is None or self.fault.get('kind') == 'corrupt free':
                self.fault = {'kind': 'gpu device lost', 'where': scrub(m[1], 40)}
            return True
        lost = self.fault is not None and self.fault.get('kind') == 'gpu device lost'
        m = _DEVICE_FAULT.match(line)
        if m:
            if self.fault is None:
                self.fault = {'kind': 'gpu device lost', 'where': 'unknown'}
            if self.fault.get('kind') == 'gpu device lost':
                self.fault.setdefault('cause', scrub(m[1], 100))
            return True
        if not lost:
            return False
        m = _DEVICE_ADDRESS.match(line)
        if m:
            self.fault.setdefault('gpu_access', m[1])
            return True
        m = _DEVICE_FREED.match(line)
        if m:
            self.fault.setdefault('freed', scrub(m[1], 40))
            return True
        m = _DEVICE_STUCK.match(line)
        if m:
            self.fault.setdefault('stuck', scrub(_HEX_ADDRESS.sub('', m[1]), 120))
            return True
        if _DEVICE_BETWEEN.search(line):
            self.fault.setdefault('stuck', 'between commands (barriers or a render pass start)')
            return True
        return False

    def feed(self, text):
        for line in text.splitlines():
            m = _PERF.match(line)
            if m:
                hist = [int(x) for x in m[5].split(',') if x]
                self.levels.setdefault(self.level, Level()).add(int(m[1]), float(m[2]), float(m[3]),
                                                                int(m[4]), hist)
                continue
            m = _LEVEL.search(line)
            if m:
                self.level = short_level(m[1])
                continue
            m = _LOADED.search(line)
            if m:
                self.loads.setdefault(self.level, []).append(round(float(m[1]), 2))
                continue
            m = _CORRUPT_FREE.match(line)
            if m:
                self.corrupt_free = True
                self.fault = self.fault or {'kind': 'corrupt free', 'where': 'guest offset ' + m[1]}
                continue
            m = _OOM.search(line) if self.oom is None and 'OOM [' in line else None
            if m:
                self.oom = {'pool': int(m[1]), 'id': int(m[2]), 'name': m[3], 'bytes': int(m[4])}
                continue
            m = _CORRUPT_WORDS.match(line)
            if m:
                if self.heap is None:
                    self.heap = {'words': [w if _WORD_KIND.fullmatch(w) else '?' for w in m[1].split()[:12]],
                                 'callers': m[2].split()[:12]}
                continue
            if (self.fault is None or self.fault['kind'] == 'corrupt free') and line.startswith(('Fault', 'Guest fault', 'Host fault', 'STOP: ')):
                crash = fault_of(line)
                if crash:  # a crash says more than what it survived
                    self.fault = crash
                    self.fault_detail = 60
                continue
            m = _UNCAUGHT.match(line) if self.fault is None else None
            if m:
                pc = int(m[1], 16) - 0x800000000
                self.fault = {'kind': 'uncaught C++ exception',
                              'where': f'guest offset 0x{pc:x}' if 0 <= pc < 1 << 32 else 'unknown'}
                continue
            if self.fault_detail:
                self.fault_detail -= 1
                if _FAULT_CALLERS.match(line):
                    self.fault.setdefault('callers', ['0x' + c for c in _CALLER.findall(line)[:12]])
                    continue
                m = _FRAME_LINUX.match(line)
                if m:  # Linux: the frame chain, the crash itself first
                    offset = '0x%x' % int(m[1], 16)
                    chain = self.fault.setdefault('callers', [])
                    if int(m[1], 16) < 0x10000000 and len(chain) < 12 and 'guest offset ' + offset != self.fault.get('where'):
                        chain.append(offset)
                    continue
                m = _CRASH_SHADERS.match(line)
                if m:
                    if not self.fault.get('where', '').startswith(('guest ', 'sacredfire')):
                        self.fault.setdefault('shaders', {'drawing': m[1].split()[:2], 'last': m[2].split()[:16]})
                    continue
                m = _FAULT_THREAD.match(line)
                if m:
                    self.fault.setdefault('thread', scrub(m[1], 40))
                    self.fault_detail = 0
                    continue
            if self.device_lost(line):
                continue
            if not self.gpu:
                m = _GPU.match(line)
                if m:
                    self.gpu = {'model': m[1][:80], 'vram_mib': int(m[2]), 'driver': m[3][:60],
                                'vulkan': m[4][:16]}
                    continue
                m = _GPU_D3D11.match(line)
                if m:
                    self.gpu = {'model': m[1][:80], 'vram_mib': int(m[2]), 'driver': (m[3] or '')[:60],
                                'd3d11': m[4][:16]}

    def report(self, meta):
        tracks = {name: lv.summary() for name, lv in self.levels.items() if lv.frames}
        for name, seconds in self.loads.items():
            tracks.setdefault(name, {})['load_seconds'] = seconds[:20]
        everything = Level()
        for lv in self.levels.values():
            everything.add(lv.frames, lv.ms, lv.worst, lv.long, lv.hist)
        return {
            'report_version': REPORT_VERSION,
            'id': secrets.token_hex(8),  # one per report (to drop duplicates), never per player
            'minutes': round((time.time() - self.started) / 60.0, 1),
            'gpu': self.gpu,
            **system_info(),
            **meta,
            'overall': everything.summary() if everything.frames else None,
            'tracks': tracks,
            'ended_in': self.level,
            **({'fault': dict(self.fault, **({'heap': self.heap} if self.heap else {}),
                              **({'oom': self.oom} if self.oom else {}))} if self.fault else {}),
        }


def _windows_cpu():
    try:
        import winreg
        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r'HARDWARE\DESCRIPTION\System\CentralProcessor\0') as k:
            return str(winreg.QueryValueEx(k, 'ProcessorNameString')[0]).strip()
    except OSError:
        return platform.processor()


def _windows_ram_mib():
    import ctypes

    class Status(ctypes.Structure):
        _fields_ = [('dwLength', ctypes.c_ulong), ('dwMemoryLoad', ctypes.c_ulong),
                    ('ullTotalPhys', ctypes.c_ulonglong), ('ullAvailPhys', ctypes.c_ulonglong),
                    ('ullTotalPageFile', ctypes.c_ulonglong), ('ullAvailPageFile', ctypes.c_ulonglong),
                    ('ullTotalVirtual', ctypes.c_ulonglong), ('ullAvailVirtual', ctypes.c_ulonglong),
                    ('ullAvailExtendedVirtual', ctypes.c_ulonglong)]
    s = Status()
    s.dwLength = ctypes.sizeof(Status)
    if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(s)):
        return int(s.ullTotalPhys // (1 << 20))
    return None


def _linux_value(path, key):
    try:
        for line in Path(path).read_text(encoding='utf-8', errors='replace').splitlines():
            k, _, v = line.partition(':' if path.startswith('/proc') else '=')
            if k.strip() == key:
                return v.strip().strip('"')
    except OSError:
        pass
    return None


def system_info():
    """CPU, RAM and OS, as anyone's system information tool shows them (no serials, no names)."""
    if os.name == 'nt':
        cpu, ram = _windows_cpu(), _windows_ram_mib()
        os_name = f'Windows {platform.release()} ({platform.version()})'
    else:
        cpu = _linux_value('/proc/cpuinfo', 'model name') or platform.processor()
        kb = _linux_value('/proc/meminfo', 'MemTotal')
        ram = int(kb.split()[0]) // 1024 if kb and kb.split()[0].isdigit() else None
        distro = _linux_value('/etc/os-release', 'PRETTY_NAME') or 'Linux'
        deck = ' (Steam Deck)' if 'steamdeck' in (_linux_value('/etc/os-release', 'VARIANT_ID') or '') else ''
        os_name = f'{distro}{deck}, kernel {platform.release()}'
    return {'cpu': {'model': (cpu or '')[:80], 'threads': os.cpu_count()}, 'ram_mib': ram,
            'os': os_name[:120]}


def settings_of(config):
    values = {}
    try:
        for line in Path(config).read_text(encoding='utf-8', errors='replace').splitlines():
            k, sep, v = line.partition('=')
            if sep and k.strip() in SETTINGS:
                values[k.strip()] = v.strip()[:24]
    except OSError:
        pass
    return values


def consent(config):
    """'1' sends, '0' does not, '' not asked yet (the launcher asks once): nothing is sent."""
    return settings_value(config, 'perf_reports')


def settings_value(config, key):
    try:
        for line in Path(config).read_text(encoding='utf-8', errors='replace').splitlines():
            k, sep, v = line.partition('=')
            if sep and k.strip() == key:
                return v.strip()
    except OSError:
        pass
    return ''


def keep(report, folder):
    """Writes the report to folder/<time>.json and keeps the last KEEP; its path."""
    folder = Path(folder)
    folder.mkdir(parents=True, exist_ok=True)
    path = folder / time.strftime('%Y%m%d_%H%M%S.json')
    path.write_text(json.dumps(report, indent=1), encoding='utf-8')
    for old in sorted(folder.glob('*.json'))[:-KEEP]:
        try:
            old.unlink()
        except OSError:
            pass
    return path


def mods_in_use(data, env=None):
    """The names of the mods this launch used, at most 20: the Mods page's packages
    (scripts/mod_packages.py names them in BB_MOD_PACKAGES_USED) and loose mods folders
    (scripts/mods.py's choice). Up to v0.7.5 only the loose ones were read, and packages turn
    loose mods off (BB_MODS_ENABLED=0), so reports never named a mod."""
    env = os.environ if env is None else env
    names = [n for n in (env.get('BB_MOD_PACKAGES_USED') or '').split(',') if n]
    if env.get('BB_MODS_ENABLED', '1') != '0':
        try:
            import mods
            names += mods.selected(env.get('BB_MODS_DIR') or Path(data) / 'mods',
                                   env.get('BB_MODS_CONFIG') or Path(data) / 'mods.json')
        except Exception:
            pass
    return [scrub(n, 40) for n in names[:20]]


def exit_meaning(code):
    return EXIT_CODES.get(code, 'crash' if code else 'normal')


# ---- run.sh's way in (Linux): run.py feeds a Collector itself ------------------------------------
# The game's output goes through `perf_report.py --tee <state>` on its way to the launcher (every
# line passed on at once), then `perf_report.py --finish <state> --code <exit>` builds, keeps and
# (with consent) sends the report.

def _state_of(c):
    return {'level': c.level, 'loads': c.loads, 'gpu': c.gpu, 'started': c.started, 'fault': c.fault,
            'levels': {n: [lv.frames, lv.ms, lv.worst, lv.long, lv.hist] for n, lv in c.levels.items()}}


def _collector_of(state):
    c = Collector()
    c.level, c.loads, c.gpu = state.get('level', 'start'), state.get('loads', {}), state.get('gpu', {})
    c.started = state.get('started', c.started)
    c.fault = state.get('fault')
    for name, (frames, ms, worst, long_frames, hist) in state.get('levels', {}).items():
        c.levels.setdefault(name, Level()).add(frames, ms, worst, long_frames, hist)
    return c


def tee(state_path, source=None, sink=None):
    """Passes every line from `source` to `sink` as it comes, feeding a Collector; its state goes
    to `state_path` at the end of the stream. The frame time lines only feed it, unless BB_PERF_LOG=1
    (run.py's emit does the same)."""
    import sys
    source = source or sys.stdin.buffer
    sink = sink or sys.stdout.buffer
    c = Collector()
    frame_times = os.environ.get('BB_PERF_LOG') == '1'
    for raw in iter(source.readline, b''):
        try:
            if frame_times or not raw.startswith(b'Perf: frames '):
                sink.write(raw)
                sink.flush()
        except OSError:
            pass  # the launcher went away: keep reading so the game is never blocked
        try:
            c.feed(raw.decode('utf-8', errors='replace'))
        except Exception:
            pass
    Path(state_path).write_text(json.dumps(_state_of(c)), encoding='utf-8')


def finish(state_path, code, config, data, octr, edition, say=print):
    try:
        c = _collector_of(json.loads(Path(state_path).read_text(encoding='utf-8')))
    except (OSError, ValueError):
        return
    report = c.report({
        'octr': octr[:40], 'edition': edition,
        'renderer': 'native' if os.environ.get('BB_VK_NATIVE_ONLY') == '1' else 'shadps4',
        'online': os.environ.get('BB_ONLINE') == '1',
        'settings': settings_of(config),
        'exit': {'code': code, 'meaning': exit_meaning(code)},
        'mods': mods_in_use(data, os.environ),
    })
    if not report.get('overall') and not report.get('fault'):
        return
    path = keep(report, Path(data) / 'perf')
    if consent(config) != '1':
        return
    import sys
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
    try:
        import run  # its ryunet_json: HTTPS first, plain HTTP after it, as the game's own requests
        host = os.environ.get('BB_ONLINE_SERVER') or settings_value(config, 'online_server') or 'octr.ryu7w7.xyz'
        port = os.environ.get('BB_ONLINE_HTTP_PORT', '8080')
        if ':' in host and not host.startswith('['):
            host, _, p = host.partition(':')
            port = p if p.isdigit() else port
        run.ryunet_json(host, port, '/ryunet/perf', 4, method='POST',
                        body=json.dumps(report, separators=(',', ':')).encode())
        say(f'Performance report sent (anonymous; a copy: {path.name} in perf/)')
    except Exception as error:
        say(f'Performance report not sent ({type(error).__name__}); a copy stays in perf/')


if __name__ == '__main__':
    import argparse
    import sys
    parser = argparse.ArgumentParser()
    parser.add_argument('--tee', metavar='STATE')
    parser.add_argument('--finish', metavar='STATE')
    parser.add_argument('--code', type=int, default=0)
    parser.add_argument('--config', default='bbport.ini')
    parser.add_argument('--data', default='.')
    parser.add_argument('--octr', default='')
    parser.add_argument('--edition', default='')
    a = parser.parse_args()
    if a.tee:
        tee(a.tee)
    elif a.finish:
        finish(a.finish, a.code, a.config, a.data, a.octr, a.edition)
        try:
            os.unlink(a.finish)
        except OSError:
            pass
    sys.exit(0)
