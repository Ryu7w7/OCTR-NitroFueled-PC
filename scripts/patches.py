"""Compile selected shadPS4/GoldHEN XML patches into out/patches.bin for the loader.

Patch addresses are PS4 virtual addresses (eboot base 0x400000); the loader's image places eboot
vaddr 0 at image offset 0. Only literal writes are supported (bytes, bytes16/32/64, float32/64,
utf8, utf16); pattern ("mask") patches are rejected and the patch is skipped whole.

A line may carry Signature="41 8b ?? ..." (hex bytes, ?? for any byte) and SignatureOffset (where
the write goes, from the signature's start). The write goes to Address when the signature matches
there (the 1.21 build for firmware 5.05); otherwise to the one place in the executable where it
matches (the 6.72+ build, whose code sits at other addresses). A site that already holds the
patch's bytes counts as a match (an executable shipped with the patch applied). No match, or more
than one: the patch is skipped whole, with a log line.

ExpectedSHA256="..." verifies the original bytes across the entire write length in a
file-backed load segment. It does not search/relocate fixed-address injected code.
Declarative mod writes must carry Signature and/or ExpectedSHA256; legacy built-in
patches keep their existing behavior. Whole-file executable hashes are not gates.

Patch files: patches/*.xml in the checkout (patches/CrashTeamRacing.xml, from
illusionyy/PS-Game-Patch) and any folder named with --patches-dir. A patch is applied when the
in-game menu or the launcher turned its bbport.ini key on (GAME_PATCH_KEYS), when patches.json
lists it under "enabled", or when its file marks it isEnabled and patches.json does not disable it.
"""
import hashlib
import argparse
import json
import os
import re
import struct
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

EBOOT_BASE=0x400000
TITLE_ID='CUSA13795'
APP_VERSION='01.21'
# bbport.ini keys (the in-game menu, the launcher) -> "<file>/<patch name>". The patches are
# community work from illusionyy/PS-Game-Patch (https://github.com/illusionyy/PS-Game-Patch):
# 60 FPS Unlock and Disable Motion Blur by illusion, the 1080p Pro resolution patch by TroyWarez;
# Unlock Everything by Camiloop.
GAME_PATCH_KEYS={'patch_60fps':'CrashTeamRacing.xml/60 FPS Unlock',
                 'patch_no_motion_blur':'CrashTeamRacing.xml/Disable Motion Blur',
                 'patch_pro_1080p':'CrashTeamRacing.xml/Resolution Patch (1080p for PS4 Pro)',
                 'patch_unlock_all':'CrashTeamRacingUnlockAll.xml/Unlock Everything',
                 'patch_online_key':'CrashTeamRacingOnline.xml/Online: custom Demonware key'}
# Pack Tacho's executable patches (scripts/tacho_pack.py): part of the port, always applied (no
# launcher toggle), from their own folder, which the launchers' patch lists do not read.
TACHO_PACK_FILES=('RaceLeaders_hud.xml','HudOriginal.xml','ItemsMejorados.xml','NtropyPosicion.xml',
                  'SinItemsPortales.xml','BarraReservas.xml')
TACHO_PACK_DIR=Path(__file__).resolve().parent/'tacho_pack'/'patches'
# The same patches for the European game (CUSA14876 1.21), ported by tools/port_patch_eu.py.
TACHO_PACK_EU_DIR=Path(__file__).resolve().parent/'tacho_pack'/'patches_eu'
# The bundled files of other editions: their patches are selected under the USA files' keys.
BUNDLED_FILES={'CrashTeamRacingEU.xml':'CrashTeamRacing.xml',
               'CrashTeamRacingUnlockAllEU.xml':'CrashTeamRacingUnlockAll.xml',
               'CrashTeamRacingOnlineEU.xml':'CrashTeamRacingOnline.xml'}


def selection_key(key):
    """key as the menu and patches.json name it (an edition's bundled file as the USA one)."""
    name,sep,patch=key.partition('/')
    return BUNDLED_FILES[name]+'/'+patch if sep and name in BUNDLED_FILES else key


# bbport.ini render_res: the scene size the game renders in PS4 Pro mode (run.py turns the Pro
# mode on for these), via the game's own render scale (docs/sacredfire/13-resolution.md).
# 1080: the base PS4 path. 1440: the Pro's own scale. Others: the
# scale read at 0x17aa662 is replaced by a constant; 2160 also needs a larger GPU heap.
RENDER_RESOLUTIONS=('480','720','1080','1440','1620','2160')
RENDER_SCALE_SIGNATURE='41 8b 44 24 48 41 89 86 48 05 00 00'  # mov 0x48(%r12),%eax; mov %eax,0x548(%r14)
GPU_HEAP_SIGNATURE='c7 45 c8 00 00 00 3c e9'                  # movl $0x3c000000,-0x38(%rbp); jmp
RENDER_SCALES={'480':480/1080,'720':720/1080,'1620':1.5,'2160':2.0}
# Below 1080p the picture stays 1920x1080: the Pro path's doubling of the output size is removed.
# Ultrawide (bbport.ini ultrawide=1, ultrawide_size=WxH): the display setup's two loads of the
# output size from the game's settings (mov 0x10(%r12),%eax and mov 0x14(%r12),%eax, 5 bytes each)
# become `mov $W,%eax` and `mov $H,%eax`; the base PS4 path then draws the scene at that size and
# the camera follows its aspect. Found in the EU 1.00 executable (0x12e6bc1).
OUTPUT_SIZE_SIGNATURE=('41 8b 44 24 10 85 c0 7f 05 41 8b 44 24 08 41 89 86 40 05 00 00 '
                       '41 8b 44 24 14 85 c0 7f 05 41 8b 44 24 0c 41 89 86 44 05 00 00 '
                       '41 8b 44 24 18 41 89 86 88 04 00 00')
OUTPUT_DOUBLE_SIGNATURE='01 c9 41 89 8e 40 05 00 00 45 8b 86 44 05 00 00 45 01 c0'


def render_res(settings):
    """The render_res setting, or None without one (older settings: patch_pro_1080p decides)."""
    value=(settings or {}).get('render_res')
    return value if value in RENDER_RESOLUTIONS else None


# temporal=dlss with dlss_quality set: DLSS picks the render size from the output (dlss_output,
# 1080 or 2160) and NVIDIA's quality ratios, as PC games do.
DLSS_QUALITIES={'dlaa':1.0,'quality':2/3,'balanced':0.58,'performance':0.5,'ultra_performance':1/3}


def ultrawide_size(settings):
    """(width, height) when ultrawide is on (bbport.ini ultrawide=1 with ultrawide_size=WxH), else None."""
    s=settings or {}
    if s.get('ultrawide')!='1': return None
    w,sep,h=s.get('ultrawide_size','').partition('x')
    if not (sep and w.isdigit() and h.isdigit()): return None
    w,h=int(w),int(h)
    return (w,h) if 640<=w<=16384 and 360<=h<=8640 else None


def render_plan(settings):
    """How the game renders, from bbport.ini: a dict with `label`, `scale` (the render scale
    relative to 1920x1080 patched at 0x17aa662, None for the game's own), `pro` (the PS4 Pro path,
    BB_NEO=1), `single` (the Pro path's output doubling removed: a 1080p picture) and `heap` (the
    larger GPU heap, needed above a 1.5 scale), or None when nothing is set."""
    s=settings or {}
    if size:=ultrawide_size(s):
        return dict(label=f'ultrawide {size[0]}x{size[1]}',scale=None,pro=False,single=False,heap=False,
                    output=size)
    quality=s.get('dlss_quality')
    if s.get('temporal')=='dlss' and quality in DLSS_QUALITIES:
        out=2160 if s.get('dlss_output')=='2160' else 1080
        scale=out/1080*DLSS_QUALITIES[quality]
        label=f'DLSS {quality.replace("_"," ")}, {round(1080*scale)}p to {out}p'
        if out==1080 and abs(scale-1.0)<1e-6:
            return dict(label=label,scale=None,pro=False,single=False,heap=False)
        return dict(label=label,scale=scale,pro=True,single=out==1080,heap=scale>1.5+1e-6)
    res=render_res(s)
    if res is None:
        return None
    layout=s.get('layout_internal')
    if res=='1080' and layout in RENDER_RESOLUTIONS and layout!='1080':
        # An aspect ratio patch writes the display size itself (WxH at 0x17a9d61), but the 3D
        # targets are 1920x1080 times the scale getter at 0x13e2eb0, which returns 1.0 on the base
        # path. So the scene is made larger as at 16:9: the Pro path with the scale, and without
        # its doubling of the output, which would double the layout's size.
        return dict(label=f'{layout}p {s.get("aspect_ratio", "ultrawide").replace("x", ":")}',scale=RENDER_SCALES.get(layout),pro=True,single=True,
                    heap=layout=='2160')
    if res=='1080':
        return dict(label='1080p',scale=None,pro=False,single=False,heap=False)
    return dict(label=f'{res}p',scale=RENDER_SCALES.get(res),pro=True,single=res in ('480','720'),
                heap=res=='2160')


def render_patches(settings):
    """Built-in patch elements for the render plan (a list of (key, None, Metadata element))."""
    plan=render_plan(settings)
    if plan is None:
        return []
    lines=[]
    if plan.get('output'):
        w,h=plan['output']
        lines.append(dict(Type='bytes',Address='0x016e6bc1',Value='b8'+struct.pack('<I',w).hex(),
                          Signature=OUTPUT_SIZE_SIGNATURE,SignatureOffset='0x0'))
        lines.append(dict(Type='bytes',Address='0x016e6bd6',Value='b8'+struct.pack('<I',h).hex(),
                          Signature=OUTPUT_SIZE_SIGNATURE,SignatureOffset='0x15'))
    if plan['scale'] is not None:
        value='b8'+struct.pack('<f',plan['scale']).hex()
        lines.append(dict(Type='bytes',Address='0x017aa662',Value=value,
                          Signature=RENDER_SCALE_SIGNATURE,SignatureOffset='0x0'))
    if plan['single']:
        lines.append(dict(Type='bytes',Address='0x017aa648',Value='9090',
                          Signature=OUTPUT_DOUBLE_SIGNATURE,SignatureOffset='0x0'))
        lines.append(dict(Type='bytes',Address='0x017aa658',Value='909090',
                          Signature=OUTPUT_DOUBLE_SIGNATURE,SignatureOffset='0x10'))
    if plan['heap']:
        # 960 MiB -> 1792 MiB (0x70000000): native 4K with 2x MSAA does not fit the Pro's heap.
        lines.append(dict(Type='bytes',Address='0x01fbb93e',Value='70',
                          Signature=GPU_HEAP_SIGNATURE,SignatureOffset='0x6'))
    if not lines:
        return []
    meta=ET.Element('Metadata',Name=f'Render resolution {plan["label"]}',AppVer=APP_VERSION,
                    AppElf='eboot.bin')
    patch_list=ET.SubElement(meta,'PatchList')
    for line in lines:
        ET.SubElement(patch_list,'Line',**line)
    return [(f'render/{plan["label"]}',None,meta)]


# Season events: the Grand Prix "hidden object" events still in the game (LooseData/
# OctaneHiddenObjectGameplayData.igz in update2.pak): ghosts (the Spooky Grand Prix) or golden Wumpa
# fruit that escape from crates, to be caught during races. The online config the official server
# sent (NetConfig, CNetworkConfig._hiddenObjectMode) chose one; ours sends none, so the event is off.
# On each level load the hidden-object manager (0xfb5f50 in eboot.elf) reads that mode from the
# config ([[config+0x130]+0x18]) and calls its setMode (0xfb7710); the patch hands setMode a
# constant instead: mov rdi,r13; mov esi,<mode>; 5-byte nop, in place of the 13-byte read.
# EOctaneHiddenObjectGameplayModes: eOOGM_None 0, eOOGM_SpookyGhost 1, eOOGM_GoldenWumpa 2 (the
# game itself swaps golden Wumpa for ghosts on Twilight Tour). BB_THEME (run.py: the season the
# online server announces) or bbport.ini theme= picks it.
# christmas: golden Wumpa (v0.9.9) besides the title screen's (season_art.py)
THEME_VALUES={'default':0,'halloween':1,'golden':2,'christmas':2}
THEME_SIGNATURE='49 8b 87 30 01 00 00 4c 89 ef 8b 70 18 e8'


def season_event(settings, env=None):
    """(theme, hidden-object mode: 0 none, 1 Spooky ghosts, 2 golden Wumpa) for this launch."""
    env=os.environ if env is None else env
    theme=(env.get('BB_THEME') or (settings or {}).get('theme') or 'default').strip().lower()
    value=THEME_VALUES.get(theme,0)
    # The server may name the event apart from the theme (run.py, /ryunet/theme hidden_objects: 0, 1 or 2).
    chosen=env.get('BB_HIDDEN_OBJECTS','').strip()
    if chosen in ('0','1','2'):
        value=int(chosen)
    return theme,value


def theme_patches(settings):
    """The built-in patch element for the season event (none for the normal season)."""
    theme,value=season_event(settings)
    if not value:
        return []
    meta=ET.Element('Metadata',Name=f'Season event {theme}',AppVer=APP_VERSION,AppElf='eboot.bin')
    ET.SubElement(ET.SubElement(meta,'PatchList'),'Line',Type='bytes',Address='0x013b601b',
                  Value=f'4c89efbe{value:02x}0000000f1f440000',Signature=THEME_SIGNATURE,
                  SignatureOffset='0x0')
    return [(f'theme/{theme}',None,meta)]


# Online race end: once the first player finishes, the others have CNetworkConfig._endRaceTimeout
# seconds ("ends in" countdown). The official NetConfig set it; without one the game keeps the
# default its type registration gives: 20.0, in the field's setDefault (eboot.elf 0x196b610,
# loaded at 0x1d6b610: mov dword [rbp-34h],<float>). BB_END_RACE_TIMEOUT (run.py: what the
# RyuNET server announces) replaces that float.
END_RACE_SIGNATURE='4b 8b bc fe 60 02 00 00 c7 45 cc 00 00 a0 41'


def end_race_patches():
    """The built-in patch element for the online race-end countdown (none for the default 20 s)."""
    try:
        seconds=float(os.environ.get('BB_END_RACE_TIMEOUT') or 20)
    except ValueError:
        return []
    if seconds==20 or not 10<=seconds<=120:
        return []
    value=struct.pack('<f',seconds).hex()
    meta=ET.Element('Metadata',Name=f'Online race end {seconds:g} s',AppVer=APP_VERSION,AppElf='eboot.bin')
    ET.SubElement(ET.SubElement(meta,'PatchList'),'Line',Type='bytes',Address='0x01d6b610',
                  Value='4b8bbcfe60020000c745cc'+value,Signature=END_RACE_SIGNATURE,SignatureOffset='0x0')
    return [(f'end_race/{seconds:g}',None,meta)]


# The Grand Prix's end. 1.21 repeats its last one for ever: the end comes from the first gauge challenge's period (84
# days, again and again), in 0xfb1ff0 (eboot.elf; kind 7 is the gauge's), which the menus' countdown, "is it on?" and
# the "is over" screens ask. The RyuNET server has its own dates, so BB_GP_END (run.py: what it announces, unix time)
# answers for kind 7, past or not; other kinds go on as before. The answer takes the room of the function's stack
# check, which goes: mov r14,rdi; cmp esi,7; jne +10; mov eax,<end>; jmp <its return>.
GP_END_SIGNATURES=('4c 8b 2d ?? ?? ?? ?? 49 89 fe 49 8b 45 00 48 89 45 d0 89 f0 89 75 c4 c1 e0 0f 49 8b 7e 38',
                   '49 8b 45 00 48 3b 45 d0 75 17 4c 89 f0 48 83 c4 18 5b 41 5c 41 5d 41 5e 41 5f 5d c3 45 31 f6 eb df')


def gp_end_patches():
    """The built-in patch element for the Grand Prix's end (none when the server announces no date)."""
    try:
        end=int(os.environ.get('BB_GP_END') or 0)
    except ValueError:
        return []
    if not 1_500_000_000<=end<1<<31:
        return []
    meta=ET.Element('Metadata',Name=f'Grand Prix end {end}',AppVer=APP_VERSION,AppElf='eboot.bin')
    lines=ET.SubElement(meta,'PatchList')
    answer='4989fe83fe07750ab8'+struct.pack('<I',end).hex()+'e9aa000000'
    for address,value,signature in zip(('0x013b2001','0x013b20b0'),(answer,'0f1f4000'+'0f1f4000'+'6690'),
                                       GP_END_SIGNATURES):
        ET.SubElement(lines,'Line',Type='bytes',Address=address,Value=value,Signature=signature,SignatureOffset='0x0')
    return [(f'gp_end/{end}',None,meta)]


# Nitro Fill Up after the Grand Prix, a tab of the Pit Stop: the game offers it when its network config allows it
# (CNetworkConfig _nitroFillUpEnabled, +0x12) and no Grand Prix is on (0xfe6760). The RyuNET server sends no network
# config, and without one, or with the game's own (off), the tab never showed. Four places read the flag, each on its
# own: the menus' scripts (getFillUpEnabled_VSC -> 0xb39950), the tab (CGuiOctanePitstopTabFill's "is it shown?",
# 0x1105500), the list of tabs, which opens the Pit Stop on it until it was seen (0x9c0630), and the purchase, which
# otherwise does nothing (0xaa2b20: the event fillup_commit). With the server's date the first three go straight to
# their Grand Prix check, so during the season the page stays off, and the purchase is always sent.
FILL_UP_SITES=(    # address in the image, new bytes, signature, where in it
    ('0x00f39968','eb10','48 85 c0 74 24 48 8b 80 30 01 00 00 80 78 12 00 74 17 e8','0x0'),
    ('0x01505506','eb24','80 7f 18 00 74 20 48 8b 05 ?? ?? ?? ?? 48 8b 40 40 48 85 c0 74 13 48 8b 80 30 01 00 00 '
                         '80 78 12 00 75 09 31 c0 c3','0x6'),
    ('0x00dc07ee','e911010000','48 8b 05 ?? ?? ?? ?? 48 8b 40 40 48 85 c0 0f 84 42 ff ff ff 48 8b 80 30 01 00 00 '
                               '80 78 12 00 0f 84 31 ff ff ff e9 ec 00 00 00','0x0'),
    ('0x00ea2b34','eb19','48 8b 05 ?? ?? ?? ?? 41 89 f6 48 89 fb 48 8b 40 40 48 85 c0 74 12 48 8b 80 30 01 00 00 '
                         '80 78 12 00 75 05 5b 41 5e 5d c3','0xd'))


def fill_up_patches():
    """The built-in patch element for Nitro Fill Up once the season is over (none without the server's date)."""
    if not gp_end_patches():
        return []
    meta=ET.Element('Metadata',Name='Nitro Fill Up without a network config',AppVer=APP_VERSION,AppElf='eboot.bin')
    lines=ET.SubElement(meta,'PatchList')
    for address,value,signature,shift in FILL_UP_SITES:
        ET.SubElement(lines,'Line',Type='bytes',Address=address,Value=value,Signature=signature,SignatureOffset=shift)
    return [('gp_end/fill_up',None,meta)]


# The Grand Prix's nitro gauge with every reward won: the game takes 0 points for "the next reward's" (0x12729c0), so what
# the bar shows of the way there is less than nothing, and it went down with each point more. The most there is instead:
# the bar stays full.
NITRO_BAR_SIGNATURE='41 c7 84 24 94 00 00 00 00 00 00 00 41 c7 84 24 9c 00 00 00 00 00 00 00 eb b8'


def nitro_bar_patches():
    """The built-in patch element for the nitro gauge once every reward is won."""
    meta=ET.Element('Metadata',Name='Nitro gauge full with every reward won',AppVer=APP_VERSION,AppElf='eboot.bin')
    ET.SubElement(ET.SubElement(meta,'PatchList'),'Line',Type='bytes',Address='0x016729c8',Value='ffffff7f',
                  Signature=NITRO_BAR_SIGNATURE,SignatureOffset='0x14')
    return [('nitro_bar/full',None,meta)]


# A racer's lap reaches the others in one message the game sends once, with no delivery guarantee (0xa90530's fourth
# argument, 0 at 0xff1f0e): one packet lost on its way to the host, which passes it on, and nobody else counts that lap,
# so they all see that racer not finish while the racer's own game says they did. With the guarantee, which 40 of the
# game's 49 events ask for, it is sent again until it arrives; the host passes it on the same way.
LAP_EVENT_SIGNATURE='be 05 00 00 00 ba 03 00 00 00 31 c9 45 31 c0 45 31 c9 48 89 df 89 43 30'


def lap_event_patches():
    """The built-in patch element for the lap message, which gets the game's delivery guarantee."""
    meta=ET.Element('Metadata',Name='Laps reach every game',AppVer=APP_VERSION,AppElf='eboot.bin')
    # xor ecx,ecx -> mov cl,1: the callee takes the low byte only
    ET.SubElement(ET.SubElement(meta,'PatchList'),'Line',Type='bytes',Address='0x013f1f0e',Value='b101',
                  Signature=LAP_EVENT_SIGNATURE,SignatureOffset='0xa')
    return [('lap_event/guaranteed',None,meta)]


def read_settings(path):
    """bbport.ini as a dict (key=value lines; # comments)."""
    settings={}
    if path.exists():
        for line in path.read_text().splitlines():
            key,sep,value=line.partition('=')
            if sep and not line.startswith('#'): settings[key.strip()]=value.strip()
    return settings


# Mod code area: the executable segment is mapped up to the next segment (the USA/EU 1.21 code
# ends at 0x233c078 and the next segment starts at 0x2400000: about 780 KB of zeros), so patch mods
# can place their code there instead of squeezing it into the code segment's last padding.
MOD_CODE_AREA_MAX=1024*1024


def code_extension(loads):
    """End of the executable load segment once extended to the next load segment, from
    [(type, flags, vaddr, memsz)] (types 1 and 0x61000010); None when there is no such gap."""
    page=0x4000
    for kind,flags,vaddr,memsz in loads:
        if kind!=1 or not flags&1: continue
        end=vaddr+memsz
        following=[v for k,_,v,_ in loads if k in (1,0x61000010) and v>=end]
        if not following: return None
        limit=min(following)
        if limit-end>MOD_CODE_AREA_MAX or limit%page: return None
        return limit
    return None


def program_loads(elf):
    """[(type, flags, vaddr, memsz)] of eboot.elf's program headers."""
    phoff,=struct.unpack_from('<Q',elf,0x20)
    phentsize,phnum=struct.unpack_from('<HH',elf,0x36)
    out=[]
    for i in range(phnum):
        kind,flags,_,vaddr,_,_,memsz,_=struct.unpack_from('<IIQQQQQQ',elf,phoff+i*phentsize)
        out.append((kind,flags,vaddr,memsz))
    return out


def eboot_segments(elf):
    """(start, end) of eboot.elf's load segments: patches must land inside one. The executable one
    reaches up to the next segment (code_extension)."""
    loads=program_loads(elf)
    extended=code_extension(loads)
    segments=[]
    for kind,flags,vaddr,memsz in loads:
        if kind!=1: continue
        end=vaddr+memsz
        if flags&1 and extended: end=extended
        segments.append((vaddr,end))
    return segments


def load_segments(elf):
    """[(vaddr, file offset, file size)] of eboot.elf's load segments (signature search)."""
    phoff,=struct.unpack_from('<Q',elf,0x20)
    phentsize,phnum=struct.unpack_from('<HH',elf,0x36)
    found=[]
    for i in range(phnum):
        kind,_,offset,vaddr,_,filesz,_,_=struct.unpack_from('<IIQQQQQQ',elf,phoff+i*phentsize)
        if kind==1: found.append((vaddr,offset,filesz))
    return found


def reflected_fields(image,rel,field):
    """The fields of the Alchemy class that has `field` (bytes, a field name), as (name -> u16
    offset, metadata slots), or None. The class's field registration gets its field names (lea
    rsi), per-field metadata slots (lea rdx) and u16 offsets (lea rcx)."""
    def text(a):
        end=image.find(b'\0',a)
        return image[a:end] if 0<=a<len(image) and end>a else b''
    name=image.find(b'\0'+field+b'\0')
    if name<0: return None
    name+=1
    slots=[t for t,v in rel.items() if v==name]
    if not slots: return None
    start=slots[0]
    while text(rel.get(start-8,-1)).startswith(b'_'): start-=8
    fields=[]
    while text(rel.get(start+8*len(fields),-1)).startswith(b'_'): fields.append(text(rel[start+8*len(fields)]).decode())
    def lea_target(at,opcode):
        for back in range(at,at+0x30):
            if image[back:back+3]==opcode:
                return back+7+struct.unpack_from('<i',image,back+3)[0]
    i=image.find(b'\x48\x8d\x35')
    while i!=-1 and i<len(image)-7:
        if i+7+struct.unpack_from('<i',image,i+3)[0]==start:
            storage,offsets=lea_target(i,b'\x48\x8d\x15'),lea_target(i,b'\x48\x8d\x0d')
            if storage is None or offsets is None: return None
            offs=struct.unpack_from(f'<{len(fields)}H',image,offsets)
            return dict(zip(fields,offs)),[rel.get(storage+8*k,0) for k in range(len(fields))]
        i=image.find(b'\x48\x8d\x35',i+1)
    return None


def boot_image(out):
    """(image, relocations) of the prepared image out/boot.bin: the loaded image and its absolute
    relocations (target -> value)."""
    data=Path(out,'boot.bin').read_bytes()
    _magic,size,_entry,nl,nr,nn,_=struct.unpack_from('<8sQQQQQQ',data,0)
    pos=56+nl*24+nn*128
    rel={}
    for i in range(nr):
        target,kind,value,_=struct.unpack_from('<QQqq',data,pos+i*32)
        if kind==0: rel[target]=value
    return data[pos+nr*32:pos+nr*32+size],rel


def registered_vtable(image,rel,name):
    """Image offset of an Alchemy class's vtable from its registration in the prepared image, or
    None: the code that loads the class name (lea r8,[rip+name]) loads, a little before, tables of
    code pointers (lea reg,[rip+table]); the last one before the name is the class's vtable (an
    earlier one, when there are two, belongs to its meta object)."""
    text=image.find(b'\0'+name.encode()+b'\0')
    if text<0 or not rel: return None
    text+=1
    code_end=min(rel)  # the relocated pointers live in data, after the code
    i=image.find(b'\x4c\x8d\x05')
    while i!=-1 and i<len(image)-7:
        if i+7+struct.unpack_from('<i',image,i+3)[0]==text:
            found=None
            for back in range(max(i-0x120,0),i):
                if image[back]==0x48 and image[back+1]==0x8d and (image[back+2]&0xc7)==0x05:
                    t=back+7+struct.unpack_from('<i',image,back+3)[0]
                    if all(0<rel.get(t+8*k,-1)<code_end for k in range(3)): found=t
            if found is not None: return found
        i=image.find(b'\x4c\x8d\x05',i+1)
    return None


# The instruction that turns the render camera's field of view into degrees each frame: load the
# camera setup's radians (+0xd0), vmulss xmm0,[rip+57.29578], keep the aspect, store to the render
# camera's +0x3c. Found in the EU 1.21 executable (0xaf7278); src/runtime_frontend.c points it at a
# factor of its own.
FRONTEND_FOV_SIGNATURE=bytes.fromhex('c4c17a1085d0000000c5fa5905')
FRONTEND_FOV_AFTER=bytes.fromhex('c5fa1195f0feffffc5fa11433c')


FRONTEND_POSITION_LOAD=bytes.fromhex('c4c178109db0010000')  # vmovups xmm3,[r13+0x1b0]
FRONTEND_POSITION_STORE=bytes.fromhex('c5f8119ba0000000')   # vmovups [rbx+0xa0],xmm3


def frontend_state(out):
    """(instruction, CPreRenderUpdatePass vtable, slot) image offsets for the field of view of the
    title and customization screens in ultrawide (src/runtime_frontend.c), or None. The slot is a
    float in the unused tail of the image's last page."""
    image,rel=boot_image(out)
    sites=[]
    i=image.find(FRONTEND_FOV_SIGNATURE)
    while i!=-1:
        if image[i+len(FRONTEND_FOV_SIGNATURE)+4:i+len(FRONTEND_FOV_SIGNATURE)+4+len(FRONTEND_FOV_AFTER)]==FRONTEND_FOV_AFTER:
            sites.append(i+9)
        i=image.find(FRONTEND_FOV_SIGNATURE,i+1)
    if len(sites)!=1: return None
    fields=reflected_fields(image,rel,b'_cameraAspectRatioMultiplier')
    if not fields or fields[0].get('_cameraName')!=0x138 or fields[0].get('_renderCamera')!=0x168: return None
    vtable=registered_vtable(image,rel,'CPreRenderUpdatePass')
    slot=(len(image)+15)&~15
    if vtable is None or slot+4>(len(image)+0xfff)&~0xfff: return None
    # The same function stores the camera's world matrix; its last row (the position) is stored by
    # vmovups [rbx+0xa0],xmm3 after loading it from the camera setup (vmovups xmm3,[r13+0x1b0]).
    # The runtime lowers the camera there on the title screen (the logo then clears "Press X").
    near=image[sites[0]:sites[0]+0x100]
    load=near.find(FRONTEND_POSITION_LOAD)
    store=near.find(FRONTEND_POSITION_STORE,load) if load>=0 else -1
    position=sites[0]+store if store>=0 and store-load<0x30 else None
    return (sites[0],vtable,slot)+((position,) if position is not None else ())


def cutscene_state(out):
    """(instance slot, active field, designer field, flyby field or None) of CCutsceneManager in
    the prepared image (out/boot.bin: the loaded image and its relocations), or None. The static
    _Instance follows the last metadata slot. flyby: CCutsceneData's _isFlybyIntro (a bool), set
    for the camera fly-over before a race, which stays ultrawide. Used for 16:9 cutscenes in
    ultrawide."""
    data=Path(out,'boot.bin').read_bytes()
    _magic,size,_entry,nl,nr,nn,_=struct.unpack_from('<8sQQQQQQ',data,0)
    pos=56+nl*24+nn*128
    rel={}
    for i in range(nr):
        target,kind,value,_=struct.unpack_from('<QQqq',data,pos+i*32)
        if kind==0: rel[target]=value
    image=data[pos+nr*32:pos+nr*32+size]
    manager=reflected_fields(image,rel,b'_activeCutsceneData')
    if not manager: return None
    by_name,meta=manager
    if '_activeDesignerCutscene' not in by_name: return None
    cutscene=reflected_fields(image,rel,b'_isFlybyIntro')
    flyby=cutscene[0].get('_isFlybyIntro') if cutscene else None
    return max(meta)+8,by_name['_activeCutsceneData'],by_name['_activeDesignerCutscene'],flyby


def signature_regex(text, written=None):
    """written: (offset in the signature, bytes) that replace the signature's bytes there, for an
    executable that already carries the patch."""
    tokens=text.split()
    if not tokens: raise ValueError('empty signature')
    parts=[b'.' if t=='??' else re.escape(bytes([int(t,16)])) for t in tokens]
    if written:
        at,data=written
        parts+=[b'']*max(0,at+len(data)-len(parts))
        for i,byte in enumerate(data): parts[at+i]=re.escape(bytes([byte]))
    return re.compile(b''.join(parts),re.S)


def locate(line, offset, elf):
    """The image offset a signed line writes to (see the module docstring). An executable that
    already carries the patch (some 6.72+ builds of 1.21 ship with 60 FPS and no motion blur)
    matches too: the signature with the patch's own bytes in place of the ones it replaces."""
    text=line.get('Signature')
    shift=int(line.get('SignatureOffset','0'),0)
    rx=re.compile(b'(?:'+signature_regex(text).pattern+b')|(?:'+
                  signature_regex(text,(shift,encode(line))).pattern+b')',re.S)
    loads=load_segments(elf)
    def at(vaddr):
        for start,pos,size in loads:
            if start<=vaddr and vaddr-start<size: return pos+vaddr-start
    pos=at(offset-shift)
    if pos is not None and rx.match(elf,pos): return offset
    hits=[]
    for start,pos,size in loads:
        hits+=[start+m.start()-pos for m in rx.finditer(elf,pos,pos+size)]
        if len(hits)>1: break
    if len(hits)!=1:
        raise ValueError(f'patch site for {line.get("Address")} not found ({len(hits)} signature matches)')
    return hits[0]+shift


def encode(line):
    kind,value=line.get('Type'),line.get('Value')
    if kind=='bytes': return bytes.fromhex(value.replace(' ',''))
    if kind in ('bytes16','bytes32','bytes64'):
        return int(value,0).to_bytes(int(kind[5:])//8,'little')
    if kind=='float32': return struct.pack('<f',float(value))
    if kind=='float64': return struct.pack('<d',float(value))
    if kind=='utf8': return value.encode()+b'\0'
    if kind=='utf16': return value.encode('utf-16-le')+b'\0\0'
    raise ValueError(f'unsupported patch type {kind!r}')


def external_patches(directory, app_version=APP_VERSION, title_id=TITLE_ID):
    """[(key, file, metadata)] of eboot patches for this version in directory/*.xml.
    key is "<file name>/<patch name>" (the launcher's selection, patches.json). Files whose
    <TitleID> list does not name title_id are skipped (a file without one applies to any game)."""
    found=[]
    directory=Path(directory)
    for path in sorted(directory.glob('*.xml')) if directory.is_dir() else []:
        try:
            root=ET.parse(path).getroot()
        except ET.ParseError as error:
            print(f'Patches: {path.name}: {error}',file=sys.stderr)
            continue
        ids={e.text.strip() for e in root.iter('ID') if e.text}
        if ids and title_id not in ids: continue
        for meta in root.iter('Metadata'):
            if meta.get('AppVer')==app_version and meta.get('AppElf','eboot.bin')=='eboot.bin':
                found.append((f'{path.name}/{meta.get("Name")}',path,meta))
    return found


def all_external_patches(directories, app_version=APP_VERSION, title_id=TITLE_ID):
    """external_patches of several folders (the bundled patches/, then the player's own: the Linux
    package's is read-only). A later folder's file replaces the patches of a file of the same name."""
    by_file,seen={},set()
    for directory in directories:
        folder=Path(directory).resolve()
        if folder in seen: continue  # the same folder named twice (a checkout's data folder)
        seen.add(folder)
        for key,path,meta in external_patches(directory,app_version,title_id):
            if path.name in by_file and by_file[path.name][0]!=path.parent:
                by_file[path.name]=(path.parent,[])
            by_file.setdefault(path.name,(path.parent,[]))[1].append((key,path,meta))
    return [patch for name in sorted(by_file) for patch in by_file[name][1]]


def external_selection(found, config, ini=None):
    """Selected patches: patches.json {"enabled": [...], "disabled": [...]} overrides each file's
    isEnabled; bbport.ini patch_* keys (GAME_PATCH_KEYS, the in-game menu) add to it."""
    settings={}
    if config and Path(config).is_file():
        settings=json.loads(Path(config).read_text())
    enabled,disabled=set(settings.get('enabled',[])),set(settings.get('disabled',[]))
    for key,patch in GAME_PATCH_KEYS.items():
        if (ini or {}).get(key)=='1': enabled.add(patch); disabled.discard(patch)
    if os.environ.get('BB_ONLINE', (ini or {}).get('online', '0'))=='1':
        enabled.add('CrashTeamRacingOnline.xml/Online: custom Demonware key')
    # The 1080p Pro patch follows render_res (Settings > Internal resolution, the in-game menu).
    pro_1080p=GAME_PATCH_KEYS['patch_pro_1080p']
    # With render_res the Pro mode follows it (run.py): 1080p runs the base PS4 path, so the
    # 1080p Pro patch is never needed (on the base path its flipped branch would take the Pro one).
    if render_plan(ini): enabled.discard(pro_1080p); disabled.add(pro_1080p)
    # Both renderers switch blur shaders live; retain camera velocities for re-enabling it.
    blur = GAME_PATCH_KEYS['patch_no_motion_blur']
    if any(selection_key(key) == blur and meta.get('AppVer') == '01.21' for key, _, meta in found):
        enabled.discard(blur)
        disabled.add(blur)
    # Pack Tacho's patches come from tacho_pack_patches() only: a copy elsewhere (the old Pack Tacho
    # mod still installed) would apply them twice.
    found=[patch for patch in found if not tacho_pack_patch(patch[0])]
    return [(key,path,meta) for key,path,meta in found
            if selection_key(key) in enabled
            or (selection_key(key) not in disabled and meta.get('isEnabled','false').lower()=='true')]


def tacho_pack_patch(key):
    """One of Pack Tacho's executable patches (scripts/tacho_pack.py), by its file name."""
    return key.partition('/')[0] in TACHO_PACK_FILES


def tacho_pack_patches(ini=None, app_version=APP_VERSION, title_id=TITLE_ID):
    """Pack Tacho's patches, always selected: no setting turns them off, so every player has
    the same rules. Raises tacho_pack.Modified when a file of the pack was changed. ini is unused."""
    from tacho_pack import verify
    verify()
    folder={('CUSA13795','01.21'):TACHO_PACK_DIR,('CUSA14876','01.21'):TACHO_PACK_EU_DIR}.get((title_id,app_version))
    # Made for the USA and European games 1.21: another update has none of them.
    if folder is None: return []
    found=[patch for patch in external_patches(folder,app_version,title_id) if tacho_pack_patch(patch[0])]
    if len(found)!=len(TACHO_PACK_FILES):
        raise ValueError(f'Pack Tacho: patches missing from scripts/tacho_pack/{folder.name}; install the port again')
    return found


def optional_game_patch(key):
    """One of the bundled community game patches (GAME_PATCH_KEYS: 60 FPS, motion blur, ...),
    under any edition's file name, or of Pack Tacho (made for the USA 1.21 executable only).
    Nothing a mod ships depends on them, so one whose code is not found in this executable
    (another build of the update) is skipped even in a mod session."""
    return selection_key(key) in GAME_PATCH_KEYS.values() or tacho_pack_patch(key)


def compile_external(selected, segments, elf=None, strict=False, require_verification=False,
                     applied=None):
    """Writes of the selected patches; a patch with unsupported lines is skipped whole. elf (the
    eboot.elf bytes) is needed for lines with a Signature. strict: a skipped patch is an error,
    except an optional game patch (optional_game_patch), and so are overlapping writes. applied:
    a list that gets the key of every patch that was applied."""
    writes,claims=[],[]
    for key,_,meta in selected:
        try:
            ours=[]
            for line in meta.iter('Line'):
                offset=int(line.get('Address') or '',0)-EBOOT_BASE
                data=encode(line)
                if require_verification and not (line.get('Signature') or line.get('ExpectedSHA256')):
                    raise ValueError('unverified executable write; update this mod with code signatures: '+str(line.get('Address')))
                if line.get('Signature'):
                    if elf is None: raise ValueError('signature without the executable')
                    moved=locate(line,offset,elf)
                    if moved!=offset and line.get('ExpectedSHA256'):
                        raise ValueError('fixed-address code signature moved; this mod needs a port: '+str(line.get('Address')))
                    if moved!=offset: print(f'Patches: {key}: {line.get("Address")} found at {moved+EBOOT_BASE:#010x}')
                    offset=moved
                if not any(start<=offset and offset+len(data)<=end for start,end in segments):
                    raise ValueError(f'address {line.get("Address")} is outside the eboot')
                expected=line.get('ExpectedSHA256')
                if expected is not None:
                    if elf is None:raise ValueError('ExpectedSHA256 without the executable')
                    if not re.fullmatch('[0-9a-f]{64}',expected):raise ValueError('invalid ExpectedSHA256')
                    original=None
                    for start,pos,size in load_segments(elf):
                        if start<=offset and offset+len(data)<=start+size:
                            original=elf[pos+offset-start:pos+offset-start+len(data)];break
                    # The mod code area starts as zeros. Anything else without file bytes (a segment's
                    # zero fill) is not code a signature can vouch for: it stays a mismatch.
                    loads=program_loads(elf)
                    area_end=code_extension(loads)
                    area_start=next((vaddr+memsz for kind,flags,vaddr,memsz in loads if kind==1 and flags&1),None)
                    if original is None and area_end and area_start<=offset and offset+len(data)<=area_end:
                        original=bytes(len(data))
                    if original is None or hashlib.sha256(original).hexdigest()!=expected:
                        raise ValueError('executable code signature mismatch at '+str(line.get('Address')))
                ours.append((offset,data))
        except ValueError as error:
            if strict and not optional_game_patch(key):
                raise ValueError(f'Cannot apply enabled mod patch {key}: {error}') from error
            print(f'Patches: skipped {key}: {error}',file=sys.stderr)
            continue
        # Two patches writing the same bytes: the later one's bytes win, and neither works as
        # made (a widescreen layout and a patch of the same code, scripts/widescreen.py).
        for offset,data in ours:
            for start,end,other in claims:
                if other!=key and offset<end and start<offset+len(data):
                    if strict:raise ValueError(f'Conflicting executable patches: {key} / {other}')
                    print(f'Patches: {key} and {other} both write {offset+EBOOT_BASE:#010x}: the later one wins',file=sys.stderr)
                    break
        claims+=[(offset,offset+len(data),key) for offset,data in ours]
        writes+=ours
        if applied is not None:applied.append(key)
        print(f'Patches: external {key} ({len(ours)} writes)')
    return writes


APPLIED_FILE='patches-applied.json'


def applied_game_patches(out):
    """The bbport.ini keys (GAME_PATCH_KEYS) of the game patches the last compile applied, from
    out/patches-applied.json; None when there is no such file (an older compile)."""
    try:
        keys=json.loads((Path(out)/APPLIED_FILE).read_text(encoding='utf-8'))
    except (OSError,ValueError):
        return None
    if not isinstance(keys,list):return None
    applied={selection_key(k) for k in keys if isinstance(k,str)}
    return {ini for ini,key in GAME_PATCH_KEYS.items() if key in applied}


def write_blob(out, writes):
    """out/patches.bin (BBPATCH2: the patch base, so the loader can rebase pointers written into
    relocated slots)."""
    blob=struct.pack('<8sQQ',b'BBPATCH2',EBOOT_BASE,len(writes))
    for offset,data in writes: blob+=struct.pack('<QQ',offset,len(data))+data
    (out/'patches.bin').write_bytes(blob)


def main():
    root=Path(__file__).resolve().parent.parent
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--strict-overlap',action='store_true',help='reject skipped/overlapping writes in mod sessions')
    p.add_argument('--patches-dir',type=Path,action='append',
                   help='patch XML files (shadPS4 format); repeatable, a later folder\'s file replaces one of the same name '
                        '(default: patches/ in the checkout)')
    p.add_argument('--patches-config',type=Path,help='patches.json: enabled/disabled patches')
    p.add_argument('--app-version',default=APP_VERSION)
    p.add_argument('--title-id',default=TITLE_ID,help='the game (patch files naming other ids are skipped)')
    p.add_argument('--out',type=Path,default=root/'out')
    p.add_argument('--boot-dir',type=Path,help='verified boot inputs (default: --out for standalone tools)')
    p.add_argument('--settings',type=Path,default=root/'bbport.ini')
    p.add_argument('--external-only',action='store_true',help='accepted for older callers (the only mode)')
    p.add_argument('--print-cutscene',action='store_true',
                   help='print "INSTANCE ACTIVE DESIGNER [FLYBY]" of the cutscene manager (ultrawide 16:9 cutscenes), or nothing')
    p.add_argument('--print-frontend',action='store_true',
                   help='print "INSTRUCTION VTABLE SLOT" for the ultrawide title/customization field of view, or nothing')
    p.add_argument('--print-plan',action='store_true',
                   help='print "PRO HEAP LABEL" of the render plan (run.sh), or nothing, and exit')
    a=p.parse_args()
    boot = a.boot_dir if a.boot_dir is not None else a.out
    if a.print_cutscene:
        found=cutscene_state(boot)
        if found: print(f'{found[0]:#x} {found[1]:#x} {found[2]:#x}'+(f' {found[3]:#x}' if found[3] is not None else ''))
        return
    if a.print_frontend:
        found=frontend_state(boot)
        if found: print(' '.join(f'{v:#x}' for v in found))
        return
    if a.print_plan:
        plan=render_plan(read_settings(a.settings))
        if plan: print(int(plan['pro']),int(plan['heap']),plan['label'])
        return
    elf=(boot/'eboot.elf').read_bytes()
    segments=eboot_segments(elf)
    found=all_external_patches(a.patches_dir or [root/'patches'],a.app_version,a.title_id)
    settings=read_settings(a.settings)
    applied=[]
    try:
        pack=tacho_pack_patches(settings,a.app_version,a.title_id)
    except ValueError as error:  # tacho_pack.Modified among them: never start without the pack
        print(f'Pack Tacho: {error}',file=sys.stderr)
        sys.exit(3)
    writes=compile_external(external_selection(found,a.patches_config,settings)
                            +pack+render_patches(settings)
                            +theme_patches(settings)+end_race_patches()+gp_end_patches()+fill_up_patches()
                            +nitro_bar_patches()+lap_event_patches(),
                            segments,elf,strict=a.strict_overlap,applied=applied)
    write_blob(a.out,writes)
    # run.py reads it: the 60 FPS vblank only when the 60 FPS patch is really in.
    (a.out/APPLIED_FILE).write_text(json.dumps(applied),encoding='utf-8')
    print(f'Patches: {len(writes)} writes from {len(found)} available patches')


if __name__=='__main__':
    main()
