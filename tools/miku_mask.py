#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Miku's invincibility mask, with its own look (tools/miku_look.py) and music (tools/builtin_pack.py --miku-mask).

The game picks the mask by the racer's faction, CRacerDriverData +0x94 (EDriverFaction: 1 AkuAku, 2 UkaUka,
3 Velo, 4 Mixed, 5 Sparx, 6 ApoApo, 7 FullyMixed; an outfit's own, COutfitData._overrideFaction +0x38, goes first:
the Wasteland outfits have Apo Apo). The code passes any other value on as it is (eboot.elf 0xfe5790); the scripts
choose by it with a switch: its look (common_RotatingAkuAku, common_RespawnAkuAku), its HUD icon (ChangePowerUp),
its music and sounds (common_InvincibilityMask), and some hints and subtitles.
Miku has a faction of her own, 8, which every one of those switches sends where Aku Aku's goes, except the mask's
look, icon and music: their branches are copies of Aku Aku's with her effects, her icon and her song. Every game works a racer's mask out from its racer, so in an
online race all the players with this content see her mask and hear her song when she has it. No other racer or mask changes
(until 1.5.0 she had Apo Apo's faction and Apo Apo's sounds were replaced: those outfits had her song).

Her song is eight new sounds (the player's own and the others', regular and "legacy" music, normal and final lap),
copies of Apo Apo's, all in VEH_common_powerups_bank: the player's own are the game's music_loaded_bank's, which the
port's CNK music edits too (scripts/tacho_cnk), and two packages cannot edit the same file. Their four samples are new
files sound_samples/wavs/Music/<name>,<bank>,NoLoc,48000,40,0,0.igz (the registration's archive has them).

A sample: igObjectList, CSoundSample (+0x10 u32 the FSB's size, +0x18 its reference), the FSB5 (version 1, one
sample, codec 11 MPEG: 48 kHz MP3 frames back to back; the sample header's samples count = frames * 1152).
Hers are Apo Apo's files with the song in the sound's place (never bigger), the rest of that place zeros.

A switch (igVscSwitchEnumNode): +0x10 the value's accessor, +0x18 its igEnumVscActionNodeHashTable: +0x10 the bytes of
its values (+0x18, a reference each), +0x20 of its keys (+0x28, i32; 0xfafafafa none), +0x30 the entries; a key's place
is its hash modulo the capacity, then the next free one.
"""
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'scripts'))

from graphics_tab import Archive, fnv1a  # noqa: E402
import miku_look  # noqa: E402
from gp_menu import add_type  # noqa: E402
from racer_registry import Copier, File  # noqa: E402

DRIVER = 'DriverMiku'
FACTION, SKINS = 0x94, 0x98
SKIN_OUTFIT, OUTFIT_FACTION = 0x68, 0x38
AKU_AKU, APO_APO, MIKU = 1, 6, 8
MASK_SCRIPT = 'vsc/common/PowerUp/common_InvincibilityMask.igz'
EFFECT_SCRIPTS = ('vsc/common/common_RotatingAkuAku.igz', 'vsc/common/common_RespawnAkuAku.igz')
ICON_SCRIPT = 'vsc/common/UI/Octane_PowerUp/ChangePowerUp.igz'
# the other scripts that choose by the faction: hers as Aku Aku's
SCRIPTS = ('vsc/common/UI/Octane_RacerHud_WrongWay/Octane_Racer_HUD_WrongWay.igz',
           'vsc/UI/Octane_Adventure_HUD/Octane_Adventure_HUD_Root.igz',
           'vsc/UI/Octane_Subtitles/Octane_Subtitles_Root.igz')
# ... and the Adventure hub's start, in an archive of its own (hub_entry)
HUB_ARCHIVE, HUB_SCRIPT = 'update_hub2.pak', 'vsc/octane/h100_hub/hub_start_event_chain.igz'
MUSIC_BANK, SOUND_BANK = 'music_loaded_bank', 'VEH_common_powerups_bank'
BANKS = {MUSIC_BANK: 'sounds/banks/music_loaded_bank.igz', SOUND_BANK: 'sounds/banks/Vehicle/VEH_common_powerups_bank.igz'}
SAMPLE = 'sound_samples/wavs/Music/{},{},NoLoc,48000,40,0,0.igz'
# the song's samples: (Apo Apo's name, bank), channels, tempo (the game's final lap loops are 6.4 % faster)
FAST = 1012608 / 951552
MUSIC = {
    ('mus_cmn_race_apoapo_invincibility_lp', MUSIC_BANK): (2, 1.0),
    ('mus_cmn_race_apoapo_invincibility_lp_fl', MUSIC_BANK): (2, FAST),
    ('mus_cmn_race_apoapo_invincibility_lp_mono', SOUND_BANK): (1, 1.0),
    ('mus_cmn_race_apoapo_invincibility_lp_fl_mono', SOUND_BANK): (1, FAST),
}
# Apo Apo's sounds with those samples
SOUNDS = {
    MUSIC_BANK: ('mus_cmn_race_apoapo_invincibility_lp', 'mus_cmn_race_apoapo_invincibility_lp_LEGACY',
                 'mus_cmn_race_apoapo_invincibility_lp_fl', 'mus_cmn_race_apoapo_invincibility_lp_fl_LEGACY'),
    SOUND_BANK: ('PU_ApoApo_Invincibility_Loop_NPC', 'PU_ApoApo_Invincibility_Loop_NPC_legacy',
                 'PU_ApoApo_Invincibility_Loop_fl_NPC', 'PU_ApoApo_Invincibility_Loop_fl_NPC_legacy'),
}
# the mask script's fields of Aku Aku's branch that hold his music -> her sound, the player's own mask...
OWN_MUSIC = {
    'Sound_id_enmceqye_metaField': 'mus_cmn_race_apoapo_invincibility_lp',
    'Sound_id_ikbk2a8f_metaField': 'mus_cmn_race_apoapo_invincibility_lp_LEGACY',
    'Sound_id_mgyssfa8_metaField': 'mus_cmn_race_apoapo_invincibility_lp_fl',
    'Sound_id_d1jcr2fp_metaField': 'mus_cmn_race_apoapo_invincibility_lp_fl_LEGACY',
}
# ... and the others', through a CAmbientAudioComponentData (+0x10 its sound)
OTHERS_MUSIC = {
    'Component_Data_id_uk23r3e6_metaField': ('aku_aku_Invincibility_loop_npc_component_data',
                                             'PU_ApoApo_Invincibility_Loop_NPC'),
    'Component_Data_id_98nce3cn_metaField': ('Ambient_Audio_npc_music_loop001',
                                             'PU_ApoApo_Invincibility_Loop_NPC_legacy'),
    'Component_Data_id_r2hklabn_metaField': ('aku_aku_Invincibility_loop_fl_npc_component_data',
                                             'PU_ApoApo_Invincibility_Loop_fl_NPC'),
    'Component_Data_id_6g1t4r0u_metaField': ('aku_aku_Invincibility_loop_fl_npc_legacy_component_data',
                                             'PU_ApoApo_Invincibility_Loop_fl_NPC_legacy'),
}
CONST, CONST_SIZE = 'igVscConstObjectAccessor', 0x18     # +0x10 the handle of its object
NODES = ('igVscCppActionNode', 'igVscActionNodeList', 'igVscAssignNode', 'igVscTestBoolNode')
EMPTY = 0xFAFAFAFA
LIMIT = 0.84   # the song's peaks held under -1.5 dBFS (MP3 overshoots): its level is the file's own (the player's choice)
BITRATES = (128, 112, 96, 80, 64, 56, 48, 40, 32)
MP3_KBPS = (0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320)
FRAME_SAMPLES = 1152


def mine(name):
    """her sound's name for one of Apo Apo's"""
    return name.replace('apoapo', 'miku').replace('ApoApo', 'Miku')


def faction(system, log=print):
    """systemData with Miku's own faction"""
    f = File(system)
    root, names, entries = f.roots()
    rstt = set(f.sites['RSTT'])
    found = [o for _n, o in entries if f.typed[o] == 'CRacerDriverData' and
             any(o + off in rstt and f.string_at(o + off) == DRIVER for off in range(8, f.size(o), 8))]
    if len(found) != 1:
        raise ValueError(f'{DRIVER}: {len(found)} racers')
    if f.u32(found[0] + FACTION) not in (AKU_AKU, APO_APO, MIKU):
        raise ValueError(f'{DRIVER}: faction {f.u32(found[0] + FACTION)}')
    for skin in f.items(f.ref(found[0] + SKINS)):
        if f.u32(f.ref(skin + SKIN_OUTFIT) + OUTFIT_FACTION):
            raise ValueError(f'{DRIVER}: a skin with a mask of its own')
    f.set_u32(found[0] + FACTION, MIKU)
    log(f'{DRIVER}: mask faction {MIKU} (Aku Aku with her music)')
    return f.build()


def int_hash(k):
    """the game's hash of a hash table's integer key"""
    m = 0xFFFFFFFF
    k = (~(k << 15) + k) & m
    k = ((k >> 10 ^ k) * 9) & m
    k ^= k >> 6
    k = (~(k << 11) + k) & m
    return k >> 16 ^ k


def unique(f, name):
    found = [o for n, o in f.roots()[2] if n == name]
    if len(found) != 1:
        raise ValueError(f'{name}: {len(found)} in the file')
    return found[0]


def add_named(f, objects):
    """[(name, object)] added to the file's object and name lists"""
    root, names, _ = f.roots()
    f.grow(root, [o for _n, o in objects])
    f.grow(names, [n for n, _o in objects], 16)


def switches(f):
    """[(switch, table)] of the script's switches by the faction"""
    names = {o: n for n, o in f.roots()[2]}
    return [(o, f.ref(o + 0x18)) for o, t in f.typed.items() if t == 'igVscSwitchEnumNode' and
            names.get(f.ref(o + 0x10), '').startswith('E_Driver_Faction_')]


def cases(f, table):
    """{key: (its place, the node's offset)}"""
    values, keys = f.ref(table + 0x18), f.ref(table + 0x28)
    found = {f.u32(keys + 4 * i): (i, f.ref(values + 8 * i)) for i in range(f.u32(table + 0x20) // 4)}
    found.pop(EMPTY, None)
    if len(found) != f.u32(table + 0x30) or f.u32(table + 0x10) != 2 * f.u32(table + 0x20):
        raise ValueError('not a switch table as in 1.21')
    return found


def add_case(f, table, key, node):
    """the switch's key goes to the node"""
    if key in cases(f, table):
        raise ValueError(f'the switch has {key} already')
    values, keys = f.ref(table + 0x18), f.ref(table + 0x28)
    capacity = f.u32(table + 0x20) // 4
    if f.u32(table + 0x30) >= capacity - 1:
        raise ValueError('the switch table is full')
    at = int_hash(key) % capacity
    while f.u32(keys + 4 * at) != EMPTY:
        at = (at + 1) % capacity
    f.set_u32(keys + 4 * at, key)
    f.set_u64(values + 8 * at, node)
    f.add_site('ROFS', values + 8 * at)
    f.set_u32(table + 0x30, f.u32(table + 0x30) + 1)
    f.set_u32(node + 8, f.u32(node + 8) + 1)     # one more reference to it


def as_aku_aku(script):
    """a script where Miku's faction does what Aku Aku's does"""
    f = File(script)
    tables = [table for _s, table in switches(f) if AKU_AKU in cases(f, table)]
    if not tables:
        raise ValueError('no switch by the faction in the script')
    for table in tables:
        add_case(f, table, MIKU, cases(f, table)[AKU_AKU][1])
    return f.build()


def linked(f):
    """[(a name's hash, its file's)] of the EXID table: what the handles that are not by name point to"""
    _tag, count, _header, raw, _length = f.fixup('EXID')[:5]
    return list(struct.iter_unpack('<II', raw[:8 * count]))


def handle(f, name, space):
    """a handle to the object of that name, as the game's files have them: by the hashes when its file is one this
    one depends on (every sound of the mask script), else by name"""
    if space not in f.depends[0::2]:
        return f.handle_of(name, space, True)
    table, entry = linked(f), (fnv1a(name), fnv1a(space))
    if entry not in table:
        table.append(entry)
        f._raw('EXID', len(table), b''.join(struct.pack('<II', *e) for e in table))
    return table.index(entry)


def constant(f, name, space):
    """an accessor that gives the object of that name"""
    if CONST not in f.types:
        add_type(f, CONST, CONST_SIZE)
    new = f.append(bytes(CONST_SIZE))
    f.set_u64(new, f.types.index(CONST))
    f.set_u32(new + 8, 1)
    f.add_site('RVTB', new)
    f.set_u32(new + 0x10, handle(f, name, space))
    f.add_site('RHND', new + 0x10)
    f.typed[new] = CONST
    return new


def copied(f, node, swap, made):
    """the node with the nodes it goes to, copied; an assignment's source or a function's parameter in swap {accessor: its
    new one} changed.
    What the branches share (their last, empty macro on) is not copied."""
    if node in made:
        return made[node]
    size = f.size(node)
    new = made[node] = f.append(bytes(f.data[node:node + size]))
    f.add_site('RVTB', new)
    f.set_u32(new + 8, 1)
    for tag, site in list(f.sites_in(node, size)):
        f.add_site(tag, new + site - node)
        if tag != 'ROFS':
            continue
        ref = f.ref(site)
        at = new + site - node
        if f.typed[node] == 'igVscActionNodeList' and site - node == 0x20:
            count = f.u32(node + 0xC)
            block = f.append(bytes(f.data[ref:ref + 8 * count]))
            f.set_u64(at, block)
            for i in range(count):
                f.set_u64(block + 8 * i, copied(f, f.ref(ref + 8 * i), swap, made))
                f.add_site('ROFS', block + 8 * i)
        elif f.typed.get(ref) in NODES:
            f.set_u64(at, copied(f, ref, swap, made))
        elif f.typed[node] == 'igVscAssignNode' and site - node == 0x10 and ref in swap:
            f.set_u64(at, swap.pop(ref))
        elif f.typed[node] == 'igVscCppActionNode' and site - node == 0x20:
            count = f.u32(node + 0x10)                         # its parameters
            if any(f.ref(ref + 8 * i) in swap for i in range(count)):
                block = f.append(bytes(f.data[ref:ref + 8 * count]))
                f.set_u64(at, block)
                for _tag, s in list(f.sites_in(ref, 8 * count)):
                    f.add_site('ROFS', block + s - ref)
                    if f.ref(s) in swap:
                        f.set_u64(block + s - ref, swap.pop(f.ref(s)))
        elif ref in f.typed:
            f.set_u32(ref + 8, f.u32(ref + 8) + 1)     # shared: one more reference
    return new


def look_script(script):
    """a script that shows the mask, with Miku's branch: Aku Aku's with her effects"""
    f = File(script)
    table, = [t for _s, t in switches(f)]
    swap = {}
    for accessor in [o for o, t in f.typed.items() if t == 'igVscIndirectObjectFieldAccessor']:
        field = f.ref(accessor + 0x10)
        handle = [s for tag, s in f.sites_in(f.ref(field + 0x38), 8) if tag == 'RHND' and f.u32(s) >> 31]
        name = f.handle(f.u32(handle[0]))[0] if handle else ''
        if name != miku_look.mine(name):
            swap[accessor] = constant(f, miku_look.mine(name), miku_look.mine(name))
    if not swap:
        raise ValueError('no effect of Aku Aku in the script')
    add_case(f, table, MIKU, copied(f, cases(f, table)[AKU_AKU][1], swap, {}))
    if swap:
        raise ValueError(f'{len(swap)} effects are not in Aku Aku\'s branch')
    return f.build()


def icon_script(script):
    """the HUD's power-up script with Miku's branch: Aku Aku's with her icon"""
    f = File(script)
    table, = [t for _s, t in switches(f)]
    node = cases(f, table)[AKU_AKU][1]
    block = f.ref(node + 0x20)
    if f.typed[node] != 'igVscCppActionNode' or f.u32(node + 0x10) != 2:
        raise ValueError('not the power-up script of 1.21')
    swap = {f.ref(block + 8): constant(f, miku_look.ICON_MATERIAL.format('mik'), 'juice_Octane_PowerUp_materials')}
    add_case(f, table, MIKU, copied(f, node, swap, {}))
    return f.build()


def mask_script(script):
    """common_InvincibilityMask with Miku's branch: Aku Aku's with her music when the mask starts, his own when another
    mask renews it (that plays only its first sound)"""
    f = File(script)
    tables = {table: cases(f, table) for _s, table in switches(f)}
    start = [t for t, c in tables.items() if APO_APO in c]
    renew = [t for t, c in tables.items() if APO_APO not in c]
    if len(start) != 1 or len(renew) != 1:
        raise ValueError('not the mask script of 1.21')
    fields = {unique(f, n): n for n in (*OWN_MUSIC, *OTHERS_MUSIC)}
    swap, sounds = {}, []
    for accessor in [o for o, t in f.typed.items() if t == 'igVscIndirectObjectFieldAccessor']:
        field = fields.pop(f.ref(accessor + 0x10), None)
        if field in OWN_MUSIC:
            swap[accessor] = constant(f, mine(OWN_MUSIC[field]), SOUND_BANK)
        elif field:
            source, sound = OTHERS_MUSIC[field]
            data = Copier(f, f)
            data.names = {}
            new = data.object(unique(f, source))
            f.set_u32(new + 0x10, handle(f, mine(sound), SOUND_BANK))
            name = mine(sound) + '_component_data'
            sounds.append((name, new))
            swap[accessor] = constant(f, name, 'common_InvincibilityMask')
    if fields:
        raise ValueError(f'{sorted(fields.values())}: not read in the script')
    add_named(f, sounds)
    add_case(f, start[0], MIKU, copied(f, tables[start[0]][AKU_AKU][1], swap, {}))
    if swap:
        raise ValueError(f'{len(swap)} of the sounds are not in Aku Aku\'s branch')
    add_case(f, renew[0], MIKU, tables[renew[0]][AKU_AKU][1])
    return f.build()


def bank(data, music):
    """VEH_common_powerups_bank (data) with Miku's sounds, copies of Apo Apo's here and in music_loaded_bank (music),
    after the game's"""
    f = File(data)
    sounds, added = f.find('CSoundList'), []
    for name in (MUSIC_BANK, SOUND_BANK):
        source = f if name == SOUND_BANK else File(music)
        all_names = {o: n for n, o in source.roots()[2]}
        originals = [unique(source, sound) for sound in SOUNDS[name]]
        c = Copier(source, f)       # one for all: the regular and the legacy sound share their sample
        c.names, c.existing = {}, {}
        new = []
        for sound, old in zip(SOUNDS[name], originals):
            copy = c.object(old)
            if f.string_at(copy + 0x30) != sound:
                raise ValueError(f'{sound}: not a sound as in 1.21')
            f.set_u64(copy + 0x30, f.string_index(mine(sound)))
            new.append((mine(sound), copy))
        f.grow(sounds, [o for _n, o in new])
        for old, copy in c.copies.items():
            if source.typed.get(old) == 'CSubSound':
                wav = f.string_at(copy + 0x10)
                if 'apoapo' not in wav:
                    raise ValueError(f'{wav}: not Apo Apo\'s music')
                f.set_u64(copy + 0x10, f.string_index(mine(wav)))
                new.append((mine(all_names[old]), copy))
        added += new
    add_named(f, added)
    for sample, _where in MUSIC:
        path = mine(SAMPLE.format(sample, SOUND_BANK))
        f.depends += [path.rsplit('/', 1)[1][:-4], f'<build>data:/{path}']
    if MUSIC_BANK not in f.depends[0::2]:      # the sounds' effect on the rest of the music is there
        f.depends += [MUSIC_BANK, 'sounds:/banks/music_loaded_bank.igz']
    return f.build()


def mp3_frames(data):
    """[(frame bytes, channels)] of an MP3 stream at 48 kHz, layer III"""
    if data[:3] == b'ID3':
        size = data[6] << 21 | data[7] << 14 | data[8] << 7 | data[9]
        data = data[10 + size:]
    out, at = [], 0
    while at + 4 <= len(data):
        h = struct.unpack_from('>I', data, at)[0]
        if h >> 21 != 0x7FF or (h >> 19) & 3 != 3 or (h >> 17) & 3 != 1 or (h >> 10) & 3 != 1:
            raise ValueError(f'not an MPEG-1 layer III 48 kHz frame at {at}')
        length = 144000 * MP3_KBPS[(h >> 12) & 15] // 48000 + ((h >> 9) & 1)
        out.append((data[at:at + length], 1 if (h >> 6) & 3 == 3 else 2))
        at += length
    if at != len(data) or not out:
        raise ValueError('a truncated MP3 stream')
    return out


def with_sound(sample, mp3):
    """a sample igz holding other MP3 frames (no bigger than the old sound)"""
    f = File(sample)
    owner = next(o for o, t in f.objects() if t == 'CSoundSample')
    at, size = f.ref(owner + 0x18), f.u32(owner + 0x10)
    magic, version, count, headers, names, data, codec = struct.unpack_from('<4s6I', f.data, at)
    if magic != b'FSB5' or version != 1 or count != 1 or headers != 8 or codec != 11:
        raise ValueError('not a one-sample MPEG FSB5')
    begin = at + 60
    old = struct.unpack_from('<Q', f.data, begin)[0]
    frames = mp3_frames(mp3)
    channels = {c for _b, c in frames}
    if channels != {((old >> 5) & 1) + 1}:
        raise ValueError(f'{channels} channels for a {((old >> 5) & 1) + 1}-channel sample')
    raw = b''.join(b for b, _c in frames)
    total = 60 + headers + names + len(raw)
    if total > size:
        raise ValueError(f'{len(raw)} bytes of sound for {data}')
    struct.pack_into('<I', f.data, at + 20, len(raw))
    struct.pack_into('<Q', f.data, begin, (old & ((1 << 34) - 1)) | len(frames) * FRAME_SAMPLES << 34)
    start = begin + headers + names
    f.data[start:at + size] = raw + bytes(at + size - start - len(raw))
    f.set_u32(owner + 0x10, total)
    return f.build()


def ffmpeg():
    found = os.environ.get('FFMPEG') or shutil.which('ffmpeg') or ('C:/ffmpeg.exe' if Path('C:/ffmpeg.exe').exists() else None)
    if not found:
        raise ValueError('ffmpeg (with libmp3lame) is needed: set FFMPEG')
    return found


def loudness(source, input_format=None):
    """integrated loudness (LUFS) of an audio file or bytes"""
    with tempfile.TemporaryDirectory() as tmp:
        if isinstance(source, bytes):
            path = Path(tmp) / f'in.{input_format}'
            path.write_bytes(source)
            source = path
        run = subprocess.run([ffmpeg(), '-hide_banner', '-nostats', '-i', str(source), '-af', 'ebur128=framelog=quiet',
                              '-f', 'null', '-'], capture_output=True, check=True)
        found = re.findall(r'I:\s+(-?[\d.]+) LUFS', run.stderr.decode(errors='ignore'))
        if not found:
            raise ValueError('no loudness measured')
        return float(found[-1])


def encode(source, channels, kbps, tempo=1.0, input_format=None, gain=0.0, limit=None):
    """MP3 frames (48 kHz, no tags) of an audio file or bytes"""
    with tempfile.TemporaryDirectory() as tmp:
        if isinstance(source, bytes):
            path = Path(tmp) / f'in.{input_format}'
            path.write_bytes(source)
            source = path
        out = Path(tmp) / 'out.mp3'
        chain = ([f'volume={gain:.2f}dB'] if gain else []) + ([f'atempo={tempo:.6f}'] if tempo != 1.0 else []) + \
                ([f'alimiter=limit={limit}:level=false'] if limit else [])
        filters = ['-af', ','.join(chain)] if chain else []
        subprocess.run([ffmpeg(), '-v', 'error', '-y', '-i', str(source), *filters, '-ar', '48000',
                        '-ac', str(channels), '-c:a', 'libmp3lame', '-b:a', f'{kbps}k', '-write_xing', '0',
                        '-id3v2_version', '0', '-map_metadata', '-1', str(out)], check=True)
        return out.read_bytes()


def fitted(sample, source, channels, tempo=1.0, input_format=None, gain=0.0, limit=None):
    """the sample with the sound at the best bitrate that fits"""
    for kbps in BITRATES:
        try:
            return with_sound(sample, encode(source, channels, kbps, tempo, input_format, gain, limit)), kbps
        except ValueError as error:
            if 'bytes of sound' not in str(error):
                raise
    raise ValueError('the sound does not fit even at 32 kbps')


def hub_entry(game):
    """{logical path: (archive name, index, bytes)} of the Adventure hub's script, as builtin_pack.game_entries"""
    a = Archive(Path(game) / 'archives' / HUB_ARCHIVE)
    try:
        found = {a.logical(i): (HUB_ARCHIVE, i, a.read(i)) for i in range(len(a.names))
                 if a.logical(i).lower() == HUB_SCRIPT}
    finally:
        a.f.close()
    if len(found) != 1:
        raise ValueError(f'{HUB_SCRIPT}: {len(found)} in {HUB_ARCHIVE}')
    return found


def entries(own, samples, game, add_materials, log=print):
    """({logical path: bytes} of the game's own entries changed, {..} of new files) for Miku's mask.
    own: builtin_pack.game_entries and hub_entry; samples: {(Apo Apo's name, bank): the sample igz with the song} (song_samples)"""
    hub = [path for path in own if path.lower() == HUB_SCRIPT]
    changed = {path: as_aku_aku(own[path][2]) for path in (*SCRIPTS, *hub)}
    changed |= {path: look_script(own[path][2]) for path in EFFECT_SCRIPTS}
    changed[ICON_SCRIPT] = icon_script(own[ICON_SCRIPT][2])
    changed[MASK_SCRIPT] = mask_script(own[MASK_SCRIPT][2])
    changed[miku_look.ICONS] = miku_look.icon_materials(own[miku_look.ICONS][2], add_materials, log)
    changed[BANKS[SOUND_BANK]] = bank(own[BANKS[SOUND_BANK]][2], own[BANKS[MUSIC_BANK]][2])
    new = {mine(SAMPLE.format(name, SOUND_BANK)): data for (name, _where), data in samples.items()}
    if len(new) != len(MUSIC):
        raise ValueError('the song needs four new samples')
    look = miku_look.mask_files(game, own[miku_look.ICON.format('aku')][2], log)
    new |= look
    changed[miku_look.PACKAGE] = miku_look.package(own[miku_look.PACKAGE][2],
                                                   [p for p in new if p != miku_look.ICON.format('mik')])
    if any(path in own for path in new):
        raise ValueError('one of the new files is the game\'s')
    log(f'Miku\'s mask: {len(changed)} entries, {len(new)} new files')
    return changed, new


def song_samples(own, song, log=print):
    """{(Apo Apo's name, bank): his sample igz with the song in it}"""
    out, level = {}, loudness(song)
    for (name, where), (channels, tempo) in MUSIC.items():
        out[name, where], kbps = fitted(own[SAMPLE.format(name, where)][2], song, channels, tempo, limit=LIMIT)
        log(f'{mine(name)}: the song, {level:.1f} LUFS, {kbps} kbps')
    return out
