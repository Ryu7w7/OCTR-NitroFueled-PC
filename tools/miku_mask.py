#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Miku's invincibility mask: Aku Aku's look and sounds, with her own music (tools/builtin_pack.py --miku-mask).

The game picks the mask by the racer's faction, CRacerDriverData +0x94 (EDriverFaction: 1 AkuAku, 2 UkaUka,
3 Velo, 4 Mixed, 5 Sparx, 6 ApoApo, 7 FullyMixed), in every skin of the racer:
  - its look: the vfx of vsc/common/common_RotatingAkuAku.igz (and common_RespawnAkuAku.igz) for the faction,
    named handles (EXNM) ctr_pwrup_<mask>*;
  - its music and sounds: vsc/common/PowerUp/common_InvincibilityMask.igz plays the faction's sounds of
    music_loaded_bank (the player's own mask, regular and legacy music) and VEH_common_powerups_bank (the others'
    masks, mono), whose samples are sound_samples/wavs/.../<name>,<bank>,NoLoc,48000,40,0,0.igz;
  - its HUD icon: ico_powerups_mask_<mask>.
No racer of the game has the ApoApo faction (update2.pak has all of it), so Miku gets it, and ApoApo becomes
Aku Aku with her music: its vfx handles name Aku Aku's, its icon has Aku Aku's picture, its In/Out/Respawn
samples hold Aku Aku's sounds and its music samples the song (at the file's own level, peaks limited; the final lap's a little
faster, as the game's are). Every other racer keeps its own mask.

A sample: igObjectList, CSoundSample (+0x10 u32 the FSB's size, +0x18 its reference), the FSB5 (version 1, one
sample, codec 11 MPEG: 48 kHz MP3 frames back to back; the sample header's samples count = frames * 1152).
A new sound goes in the place of the old one (never bigger), the rest of that place zeros.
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

from graphics_tab import Archive  # noqa: E402
from racer_registry import File  # noqa: E402
import season_art  # noqa: E402

DRIVER = 'DriverMiku'
FACTION = 0x94
AKU_AKU, APO_APO = 1, 6
SCRIPTS = ('vsc/common/common_RotatingAkuAku.igz', 'vsc/common/common_RespawnAkuAku.igz')
SAMPLE = 'sound_samples/wavs/{}/{},{},NoLoc,48000,40,0,0.igz'
# Apo Apo's music: (folder, name, bank), channels, tempo of the song (the game's final lap loops are 6.4 % faster)
FAST = 1012608 / 951552
MUSIC = {
    ('Music', 'mus_cmn_race_apoapo_invincibility_lp', 'music_loaded_bank'): (2, 1.0),
    ('Music', 'mus_cmn_race_apoapo_invincibility_lp_fl', 'music_loaded_bank'): (2, FAST),
    ('Music', 'mus_cmn_race_apoapo_invincibility_lp_mono', 'VEH_common_powerups_bank'): (1, 1.0),
    ('Music', 'mus_cmn_race_apoapo_invincibility_lp_fl_mono', 'VEH_common_powerups_bank'): (1, FAST),
}
# Apo Apo's sounds -> Aku Aku's (permanent.pak)
SOUNDS = {
    'PU_ApoApo_Invincibility_In': 'PU_Aku_Aku_Invincibility_In',
    'PU_ApoApo_Invincibility_Out': 'PU_Aku_Aku_Invincibility_Out',
    'PU_ApoApo_Respawn': 'PU_Aku_Aku_Respawn_In_plr',
}
SOUND_BANK = 'VEH_common_powerups_bank'
LIMIT = 0.84   # the song's peaks held under -1.5 dBFS (MP3 overshoots): its level is the file's own (the player's choice)
ICON = 'textures/GuiStandard_diffuse,textures@!ui!Octane!PowerUps!ico_powerups_mask_{}`tga,101.igz'
BITRATES = (128, 112, 96, 80, 64, 56, 48, 40, 32)
MP3_KBPS = (0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320)
FRAME_SAMPLES = 1152


def faction(system, log=print):
    """systemData with Miku's faction ApoApo"""
    f = File(system)
    root, names, entries = f.roots()
    rstt = set(f.sites['RSTT'])
    found = [o for _n, o in entries if f.typed[o] == 'CRacerDriverData' and
             any(o + off in rstt and f.string_at(o + off) == DRIVER for off in range(8, f.size(o), 8))]
    if len(found) != 1:
        raise ValueError(f'{DRIVER}: {len(found)} racers')
    if f.u32(found[0] + FACTION) not in (AKU_AKU, APO_APO):
        raise ValueError(f'{DRIVER}: faction {f.u32(found[0] + FACTION)}')
    f.set_u32(found[0] + FACTION, APO_APO)
    log(f'{DRIVER}: mask faction ApoApo (Aku Aku with her music)')
    return f.build()


def look(script):
    """a mask script whose ApoApo vfx are Aku Aku's"""
    f = File(script)
    changed = 0
    for entry in f.named:
        name, space = f.strings[entry[0]], f.strings[entry[1] & 0x7FFFFFFF]
        if name.startswith('ctr_pwrup_apo_apo') and space == name:
            new = f.string_index(name.replace('apo_apo', 'aku_aku'))
            entry[0], entry[1] = new, (entry[1] & 0x80000000) | new
            changed += 1
    if not changed:
        raise ValueError('no ApoApo vfx in the script')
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


def sound_of(sample):
    """the MP3 frames of a sample igz"""
    f = File(sample)
    owner = next(o for o, t in f.objects() if t == 'CSoundSample')
    at = f.ref(owner + 0x18)
    _m, _v, _c, headers, names, data, _codec = struct.unpack_from('<4s6I', f.data, at)
    start = at + 60 + headers + names
    return bytes(f.data[start:start + data])


def channels_of(sample):
    f = File(sample)
    owner = next(o for o, t in f.objects() if t == 'CSoundSample')
    return ((struct.unpack_from('<Q', f.data, f.ref(owner + 0x18) + 60)[0] >> 5) & 1) + 1


def read_entries(game, archive, wanted):
    """{path: bytes} of an archive of the game"""
    a = Archive(Path(game) / 'archives' / archive)
    try:
        out = {a.logical(i): a.read(i) for i in range(len(a.names)) if a.logical(i) in wanted}
    finally:
        a.f.close()
    missing = set(wanted) - set(out)
    if missing:
        raise ValueError(f'{archive}: {sorted(missing)} missing')
    return out


def entries(own, game, song, log=print):
    """{logical path: bytes}: the game's ApoApo entries (own: builtin_pack.game_entries) made Miku's mask"""
    out = {}
    for path in SCRIPTS:
        out[path] = look(own[path][2])
    aku = read_entries(game, 'permanent.pak', [SAMPLE.format('Powerups', n, SOUND_BANK) for n in SOUNDS.values()])
    level = loudness(song)
    for (folder, name, bank), (channels, tempo) in MUSIC.items():
        path = SAMPLE.format(folder, name, bank)
        out[path], kbps = fitted(own[path][2], song, channels, tempo, limit=LIMIT)
        log(f'{name}: the song, {level:.1f} LUFS, {kbps} kbps')
    for apo, name in SOUNDS.items():
        path = SAMPLE.format('Powerups', apo, SOUND_BANK)
        out[path], kbps = fitted(own[path][2], sound_of(aku[SAMPLE.format('Powerups', name, SOUND_BANK)]),
                                 channels_of(own[path][2]), input_format='mp3')
        log(f'{apo}: {name}, {kbps} kbps')
    icon = ICON.format('apo')
    aku_icon = read_entries(game, 'juicedomain_race.pak', [ICON.format('aku')])[ICON.format('aku')]
    mine, theirs = season_art.image(own[icon][2]), season_art.image(aku_icon)
    if mine[:2] != theirs[:2] or mine[3:] != theirs[3:]:
        raise ValueError('the two mask icons differ in size or format')
    at, size = mine[2], mine[3]
    out[icon] = own[icon][2][:at] + aku_icon[theirs[2]:theirs[2] + size] + own[icon][2][at + size:]
    log(f'Miku\'s mask: {len(out)} entries')
    return out
