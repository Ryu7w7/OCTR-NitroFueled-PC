"""Straight "card" buttons for the online main menu only (ui/octane_lobby_main.igz), with lobby_layout.py.

The menu's buttons are instances of the shared ui/GuiSharedAssets/Menu_ButtonWithIcon.igz (slanted background art,
text turned -6 degrees, three slanted shadows), used by other menus too. This builds a copy of it from the game's own
files under another project name, Menu_ButtonCard (its materials and texts as well), with straight textures
(scripts/tacho_card/*.igz: background and shadow, BC3 600x184), the text not turned and the shadows square on the
background; then points this menu at the copy (its EXNM namespace and TDEP). The copy's files go in the online
menus' package rows (before ui/octane_lobby_main.igz, as the permanent package lists the original: language, textures,
materials, project) and as mapped loose files. The shared VSC behaviour (common_Menu_ButtonWithIcon_Root) stays.
"""
import struct
from pathlib import Path

import gcn_shaders as iga
from mod_file_paths import resolve
from racer_registry import File

HERE = Path(__file__).resolve().parent / 'tacho_card'
OLD, NEW = 'Menu_ButtonWithIcon', 'Menu_ButtonCard'
LANGS = ('en', 'fr', 'mx', 'pt')
PREFIX = 'temporary/octane/data/ps4/output/'
SOURCES = ('update2.pak', 'update.pak', 'juicedomain_permanent.pak')   # newest first
PROJECT = 'ui/GuiSharedAssets/%s.igz'
MATERIALS = 'ui/materialInstances/GuiSharedAssets/juice_%s_materials.igz'
LANGUAGE = 'ui/GuiSharedAssets/%s_%s.lng'
TEXTURE = 'textures/GuiStandard_diffuse,textures@!ui!Octane!Buttons!%s`tga,101.igz'
TEXTURES = {'octane_btn_bg_shadow': 'octane_btncard_bg_shadow', 'octane_btn_bg': 'octane_btncard_bg'}
MAIN_LOBBY = 'ui/octane_lobby_main.igz'


def fnv(text, lower=True):
    h = 0x811C9DC5
    for c in (text.lower() if lower else text).encode():
        h = ((h ^ c) * 0x01000193) & 0xFFFFFFFF
    return h


def read_game(game, logical):
    """The newest copy of a logical path (any case) in the game's archives."""
    want = PREFIX + logical.lower()
    for name in SOURCES:
        pak = resolve(Path(game) / 'archives' / name)
        entries = iga.pak_entries(pak)
        for entry in entries:
            if entry[0].lower() == want:
                with pak.open('rb') as f:
                    return iga.read_entry(f, *entry[1:])
    raise ValueError('lobby card: the game has no ' + logical)


def renamed(data, exact, partial=()):
    """Strings equal to a key of `exact` renamed, `partial` substrings in the dependency paths, and the FNV-1a
    hashes (lower case and as written) of every renamed string in the data and in the EXID table."""
    g = File(data)
    changed = {}

    def fix(text, paths):
        new = exact.get(text, text)
        if paths and new == text:
            for old, rep in partial:
                new = new.replace(old, rep)
        if new != text:
            changed[text] = new
        return new
    g.strings = [fix(s, True) for s in g.strings]
    g.depends = [fix(s, True) for s in g.depends]
    table = {}
    for old, new in changed.items():
        for lower in (True, False):
            if fnv(old, lower) != fnv(new, lower):
                table[fnv(old, lower)] = fnv(new, lower)
    n = len(g.data) // 4
    words = list(struct.unpack_from(f'<{n}I', g.data))
    for i, w in enumerate(words):
        if w in table:
            struct.pack_into('<I', g.data, 4 * i, table[w])
    for f in g.fixups:
        if f[0] == 'EXID':
            pairs = list(struct.iter_unpack('<II', f[3][:f[1] * 8]))
            f[3] = b''.join(struct.pack('<II', table.get(a, a), table.get(b, b)) for a, b in pairs) + f[3][f[1] * 8:]
    return g, g.build()


# The native button's blue states (each placeable's igGuiAnimationTable at +0xf0, a hash table: animations at
# +0x18, its byte size at +0x10; float keys value at +0x18, vec4 keys RGBA at +0x20). Native, unselected: the
# text at 0.85 and light blue, the light background hidden, one shadow at 0.6 (see-through); selected: background,
# two more shadows. The copy, whose shadow texture is the dark glass: unselected = the 0.6 shadow solid (1.0) and
# the text solid and lighter; selected = the light background only (the other two shadows stay hidden).
STATES = ('BTN_Initialize', 'BTN_Deselected_Blue', 'BTN_Selected_Blue',
          'BTN_LOCKED_Initialize', 'BTN_LOCKED_Deselected_Blue', 'BTN_LOCKED_Selected_Blue')
TEXT_BLUE, TEXT_LIGHT, TEXT_DARK = (0.38, 0.7, 0.89), (0.88, 0.96, 1.0), (0.0, 0.31, 0.52)
TEXT_ON_ORANGE = (1.0, 1.0, 1.0)   # v3 (style B): the selected button is orange: white text (outlined font), not dark blue
ICON_IDLE, ICON_FOCUS = (1.0, 0.78, 0.25), (1.0, 1.0, 1.0)   # v3 (style B): white on the orange;      # the icons by the text: gold, orange when selected
SHADOW_AT = (308.0, 67.0)    # the shadows (dark glass) over the background: its position + this (measured in game)


def _animations(g, objects, placeable):
    table = g.ref(placeable + 0xf0)
    if objects.get(table) != 'igGuiAnimationTable':
        return []
    values, size = g.u64(table + 0x18), g.u64(table + 0x10) & 0xffffffff
    found = [g.u64(values + 8 * i) for i in range(size // 8)] if values else []
    return [a for a in found if objects.get(a) == 'igGuiAnimation']


def solid_glass(g, asset):
    objects = dict(g.objects())
    text = shadow = colors = resized = 0

    def placeable_named(off):
        try:
            return g.strings[g.u64(off + 0x28)]
        except IndexError:
            return None
    for placeable, kind in objects.items():
        if kind != 'igGuiPlaceable':
            continue
        parent = g.ref(placeable + 0x40)
        icon = objects.get(parent) == 'igGuiPlaceable' and asset(parent) == 'LevelListName'
        tint = {TEXT_BLUE: ICON_IDLE, TEXT_DARK: ICON_FOCUS} if icon else {TEXT_BLUE: TEXT_LIGHT, TEXT_DARK: TEXT_ON_ORANGE}
        for anim in _animations(g, objects, placeable):
            tag = g.ref(anim + 0x10)
            if objects.get(tag) != 'igGuiAnimationTag' or g.string_at(tag + 0x10) not in STATES:
                continue
            for track in g.items(g.ref(anim + 0x18)):
                keys = g.items(g.ref(track + 0x10))
                if objects.get(track) == 'igGuiVec4Track':
                    for k in keys:
                        new = tint.get(tuple(round(v, 2) for v in struct.unpack_from('<3f', g.data, k + 0x20)))
                        if new:
                            struct.pack_into('<3f', g.data, k + 0x20, *new)
                            colors += 1
                    continue
                if objects.get(track) == 'igGuiVec3Track' and asset(placeable) == 'LevelListName' \
                        and placeable_named(placeable) == '[LevelListName]':
                    # unselected text: native 0.7 smaller and 8 to the right; the copy as big and placed as selected
                    for k in keys:
                        v = struct.unpack_from('<3f', g.data, k + 0x18)
                        if v[2] == 1.0 and v[0] < 1.0:                       # scale
                            struct.pack_into('<2f', g.data, k + 0x18, 1.0, 1.0)
                            resized += 1
                        elif (round(v[0]), round(v[1])) == (350, 28):         # position
                            struct.pack_into('<f', g.data, k + 0x18, 342.0)
                            resized += 1
                    continue
                if objects.get(track) != 'igGuiFloatTrack':
                    continue
                at = [k + 0x18 for k in keys]
                values = [round(struct.unpack_from('<f', g.data, a)[0], 2) for a in at]
                if asset(placeable) == 'LevelListName' and 0.85 in values:
                    new, text = [1.0 if v == 0.85 else v for v in values], text + 1
                elif asset(placeable) == 'octane_btn_bg_shadow_tga':
                    new, shadow = [1.0 if v == 0.6 else 0.0 for v in values], shadow + 1
                else:
                    continue
                for a, v in zip(at, new):
                    struct.pack_into('<f', g.data, a, v)
    if text != 3 or shadow != 18 or not colors or resized < 8:
        raise ValueError(f'lobby card: unexpected button states ({text}, {shadow}, {colors}, {resized})')


def straighten(project):
    """The copy's layout: text not turned, the shadows square on the background (its centre), solid glass."""
    g = File(project)
    named = [(g.strings[a], g.strings[b & 0x7fffffff]) for a, b in g.named if b & 0x80000000]

    def asset(off):
        value = g.u64(off + 0x38)
        return named[value & 0x7fffffff][0] if value & 0x80000000 and (value & 0x7fffffff) < len(named) else None
    solid_glass(g, asset)
    outline_font(g, dict(g.objects()), BUTTON_TEXTS)                 # v3: the buttons' text outlined too
    placeables = [off for off, kind in g.objects() if kind == 'igGuiPlaceable']
    texts = [off for off in placeables if asset(off) == 'LevelListName']
    backgrounds = [off for off in placeables if asset(off) == 'octane_btn_bg_tga']
    shadows = [off for off in placeables if asset(off) == 'octane_btn_bg_shadow_tga']
    if len(backgrounds) != 1 or not shadows or not texts:
        raise ValueError(f'lobby card: unexpected button layout ({len(backgrounds)}, {len(shadows)}, {len(texts)})')
    for off in texts:
        struct.pack_into('<f', g.data, off + 0x80, 0.0)               # rotation z (was -6)
    bg = backgrounds[0]
    x, y = struct.unpack_from('<ff', g.data, bg + 0x60)
    for off in shadows:
        struct.pack_into('<ff', g.data, off + 0x60, x + SHADOW_AT[0], y + SHADOW_AT[1])
        struct.pack_into('<fff', g.data, off + 0x78, 0.0, 0.0, 0.0)  # rotation
        struct.pack_into('<ff', g.data, off + 0x84, 1.0, 1.0)         # scale
    return g.build()


def card_assets(game):
    """({logical path as the game spells it: data}, [(package row kind, lower-case path)])."""
    files, rows = {}, []
    lang_exact = {OLD + '_' + lang: NEW + '_' + lang for lang in LANGS}
    for lang in LANGS:
        path = LANGUAGE % (OLD, lang)
        try:
            data = read_game(game, path)
        except ValueError:
            continue
        _g, data = renamed(data, {OLD: NEW, **lang_exact})
        files[LANGUAGE % (NEW, lang)] = data
        rows.append(('lang_file', (LANGUAGE % (NEW, lang)).lower()))
    for old, new in TEXTURES.items():
        files[TEXTURE % new] = (HERE / (new + '.igz')).read_bytes()
        rows.append(('texture', (TEXTURE % new).lower()))
    texture_names = [(old + '`', new + '`') for old, new in TEXTURES.items()]   # the shadow first (longer)
    _g, materials = renamed(read_game(game, MATERIALS % OLD), {'juice_%s_materials' % OLD: 'juice_%s_materials' % NEW},
                            texture_names)
    m = File(materials)
    m.strings = [_retexture(s, texture_names) for s in m.strings]
    materials = m.build()
    files[MATERIALS % NEW] = materials
    rows.append(('material_instances', (MATERIALS % NEW).lower()))
    project_exact = {OLD: NEW, 'juice_%s_materials' % OLD: 'juice_%s_materials' % NEW, **lang_exact}
    project_partial = [('juice_%s_materials.igz' % OLD, 'juice_%s_materials.igz' % NEW)] + \
                      [('/%s_%s.lng' % (OLD, lang), '/%s_%s.lng' % (NEW, lang)) for lang in LANGS]
    _g, project = renamed(read_game(game, PROJECT % OLD), project_exact, project_partial)
    files[PROJECT % NEW] = straighten(project)
    rows.append(('gui_project', (PROJECT % NEW).lower()))
    # The setting selector (Game Mode / Race Type in the mode select screen): same textures, no languages.
    _g, materials = renamed(read_game(game, MATERIALS % SEL_OLD),
                            {'juice_%s_materials' % SEL_OLD: 'juice_%s_materials' % SEL_NEW}, texture_names)
    m = File(materials)
    m.strings = [_retexture(s, texture_names) for s in m.strings]
    files[MATERIALS % SEL_NEW] = m.build()
    rows.append(('material_instances', (MATERIALS % SEL_NEW).lower()))
    _g, project = renamed(read_game(game, PROJECT % SEL_OLD),
                          {SEL_OLD: SEL_NEW, 'juice_%s_materials' % SEL_OLD: 'juice_%s_materials' % SEL_NEW},
                          [('juice_%s_materials.igz' % SEL_OLD, 'juice_%s_materials.igz' % SEL_NEW)])
    files[PROJECT % SEL_NEW] = straighten_selector(project)
    rows.append(('gui_project', (PROJECT % SEL_NEW).lower()))
    return files, rows


SEL_OLD, SEL_NEW = 'SettingSelector', 'SettingSelectorCard'


def straighten_selector(project):
    """The selector's copy: title, value, light background and shadows not turned; the light background (focused)
    the same size and place as the always-shown shadow (the dark glass); the other two shadows never shown; the
    value text solid and lighter when not focused."""
    g = File(project)
    objects = dict(g.objects())
    named = [(g.strings[a], g.strings[b & 0x7fffffff]) for a, b in g.named if b & 0x80000000]

    def asset(off):
        value = g.u64(off + 0x38)
        return named[value & 0x7fffffff][0] if value & 0x80000000 and (value & 0x7fffffff) < len(named) else None
    placeables = [off for off, kind in objects.items() if kind == 'igGuiPlaceable']
    bgs = [p for p in placeables if asset(p) == 'octane_btn_bg_tga']
    shadows = [p for p in placeables if asset(p) == 'octane_btn_bg_shadow_tga']
    texts = [p for p in placeables if asset(p) in ('ItemText', 'NameText')]
    animated = {p: _animations(g, objects, p) for p in placeables}
    glass = [p for p in shadows if not animated[p]]
    if len(bgs) != 1 or len(shadows) != 3 or len(glass) != 1 or len(texts) != 2:
        raise ValueError('lobby card: unexpected selector layout')
    bg, glass = bgs[0], glass[0]
    for p in texts + shadows + bgs:
        struct.pack_into('<f', g.data, p + 0x80, 0.0)                 # rotation z
    gx, gy = struct.unpack_from('<2f', g.data, glass + 0x60)
    gsx, gsy = struct.unpack_from('<2f', g.data, glass + 0x84)
    gw, gh = struct.unpack_from('<2f', g.data, glass + 0x90)
    item = next(p for p in texts if asset(p) == 'ItemText')
    arrows = [p for p in placeables if asset(p) in ('NextArrow', 'PreviousArrow')]
    for p in arrows:                                                  # both arrows level with the value
        struct.pack_into('<f', g.data, p + 0x64, struct.unpack_from('<f', g.data, item + 0x64)[0])
    for p in [glass] + texts + arrows:                                # static alpha (+0xe0): glass 0.6, texts 0.85
        struct.pack_into('<f', g.data, p + 0xe0, 1.0)
    for p in [item] + arrows:                                         # static colour (+0xc0) light blue -> lighter
        if tuple(round(v, 2) for v in struct.unpack_from('<3f', g.data, p + 0xc0)) == TEXT_BLUE:
            struct.pack_into('<3f', g.data, p + 0xc0, *TEXT_LIGHT)
    struct.pack_into('<2f', g.data, bg + 0x60, gx, gy)
    struct.pack_into('<2f', g.data, bg + 0x84, gsx, gsy)
    struct.pack_into('<2f', g.data, bg + 0x90, gw, gh)
    changed = 0
    for p in placeables:
        light = {TEXT_BLUE: TEXT_LIGHT, TEXT_DARK: TEXT_ON_ORANGE}
        for anim in animated[p]:
            for track in g.items(g.ref(anim + 0x18)):
                kind, keys = objects.get(track), g.items(g.ref(track + 0x10))
                if kind == 'igGuiVec4Track':
                    for k in keys:
                        new = light.get(tuple(round(v, 2) for v in struct.unpack_from('<3f', g.data, k + 0x20)))
                        if new:
                            struct.pack_into('<3f', g.data, k + 0x20, *new)
                elif kind == 'igGuiFloatTrack':
                    for k in keys:
                        v = round(struct.unpack_from('<f', g.data, k + 0x18)[0], 2)
                        if p in shadows:
                            struct.pack_into('<f', g.data, k + 0x18, 0.0)
                            changed += 1
                        elif asset(p) == 'ItemText' and v == 0.85:
                            struct.pack_into('<f', g.data, k + 0x18, 1.0)
                            changed += 1
                elif kind == 'igGuiVec3Track' and p == bg:
                    for k in keys:                                      # focus scale: 0.3 -> 0.8, as the glass
                        sx, sy, sz = struct.unpack_from('<3f', g.data, k + 0x18)
                        if sz == 1.0 and sx > 0.5:
                            struct.pack_into('<2f', g.data, k + 0x18, gsx, gsy)
    if not changed:
        raise ValueError('lobby card: selector states not found')
    outline_font(g, objects, ('NameText', 'ItemText'))               # titles (VUELTAS...) and values outlined
    return g.build()


def _retexture(text, pairs):
    for old, new in pairs:
        if old in text:
            return text.replace(old, new)
    return text


def use_card(main_lobby):
    """The online main menu pointed at the copy (namespace and dependency), nothing else."""
    _g, data = renamed(main_lobby, {OLD: NEW, 'ui:/GuiSharedAssets/%s.igz' % OLD: 'ui:/GuiSharedAssets/%s.igz' % NEW,
                                    SEL_OLD: SEL_NEW,
                                    'ui:/GuiSharedAssets/%s.igz' % SEL_OLD: 'ui:/GuiSharedAssets/%s.igz' % SEL_NEW})
    return data


def sub_card(blob):
    """Matchmaking / Ranked (ui/octane_lobby_matchmaking.igz) and Private Match (ui/octane_lobby_privategame.igz):
    the same card buttons, and the blue right panel (the Menu_RightBackground instance, 916x1080, no children)
    taken away (scale 0, off screen) as in the main menu."""
    g = File(use_card(blob))
    hidden = 0
    for off, kind in g.objects():
        if kind == 'igGuiPlaceable' and struct.unpack_from('<2f', g.data, off + 0x90) == (916.0, 1080.0) \
                and not g.ref(off + 0x48):
            struct.pack_into('<ff', g.data, off + 0x60, 5000.0, 5000.0)
            struct.pack_into('<ff', g.data, off + 0x84, 0.0, 0.0)
            hidden += 1
    if hidden != 1:
        raise ValueError(f'lobby card: {hidden} right panels')
    objects = dict(g.objects())
    # igGuiText (asset, name at +0x10): _shadow +0x74, _shadowOffset +0x78, _shadowColor +0x80, _shadowAlpha +0x8c
    # (as the race HUD's lap display uses them). The track / mode names get a dark shadow on the light track.
    # and the outlined font (each letter outlined, as the race HUD's): Zoinks_Outline instead of Zoinks. Fonts are
    # global (a handle with no file dependency): a new EXNM entry (name, name | external)
    outline_font(g, objects, OUTLINED)
    for off, kind in objects.items():
        if kind == 'igGuiText' and g.string_at(off + 0x10) in ('MapName', 'ModeName'):
            struct.pack_into('<I', g.data, off + 0x74, 1)
            struct.pack_into('<2f', g.data, off + 0x78, 4.0, 6.0)        # as the lobby members' names
            struct.pack_into('<3f', g.data, off + 0x80, 0.0, 0.0, 0.0)
            struct.pack_into('<f', g.data, off + 0x8c, 1.0)
    column = [off for off, kind in objects.items() if kind == 'igGuiPlaceable'
              and struct.unpack_from('<2f', g.data, off + 0x90) == (616.0, 128.0)
              and objects.get(g.ref(off + 0x40)) == 'igGuiPlaceable']
    if len(column) < 3:                       # only a list of buttons (the private lobby), not a single one
        column = []
    for off, kind in objects.items():
        if kind != 'igGuiPlaceable':
            continue
        try:
            name = g.strings[g.u64(off + 0x28)]
        except IndexError:
            name = None
        if name == 'SelectedTrack':          # Configurar partida: the CIRCUITO title, -8 deg and on the button's edge
            struct.pack_into('<f', g.data, off + 0x80, 0.0)
            x, y = struct.unpack_from('<2f', g.data, off + 0x60)
            struct.pack_into('<2f', g.data, off + 0x60, x - 20.0, y - 26.0)
        # The track and mode under the postcard: dark blue for the light panel -> light on the track behind
        if name in ON_TRACK and tuple(round(v, 2) for v in struct.unpack_from('<3f', g.data, off + 0xc0)) == TEXT_DARK:
            struct.pack_into('<3f', g.data, off + 0xc0, *(TRACK_ORANGE if 'Map' in name else TRACK_GOLD))
            for anim in _animations(g, objects, off):                 # the mode line shows at 0.8: solid
                for track in g.items(g.ref(anim + 0x18)):
                    if objects.get(track) == 'igGuiFloatTrack':
                        for k in g.items(g.ref(track + 0x10)):
                            if round(struct.unpack_from('<f', g.data, k + 0x18)[0], 2) == 0.8:
                                struct.pack_into('<f', g.data, k + 0x18, 1.0)
        # The lobby's buttons (616x128 in the Buttons group) go along the old slant: x = y * 0.114 in the menu
        # and in every position key of its setups; one straight column instead.
        if off in column:
            # smaller and apart (v2.15): 128 tall every 105 touched; 0.72 of the size every 105 * 1.10
            y = struct.unpack_from('<f', g.data, off + 0x64)[0]
            struct.pack_into('<2f', g.data, off + 0x60, 0.0, y * COLUMN_SPREAD)
            struct.pack_into('<2f', g.data, off + 0x84, COLUMN_SCALE, COLUMN_SCALE)
            for anim in _animations(g, objects, off):
                for track in g.items(g.ref(anim + 0x18)):
                    if objects.get(track) == 'igGuiVec3Track' and _property(g, track) == 'igGuiPlaceable::_position':
                        for k in g.items(g.ref(track + 0x10)):
                            ky = struct.unpack_from('<f', g.data, k + 0x1c)[0]
                            struct.pack_into('<2f', g.data, k + 0x18, 0.0, ky * COLUMN_SPREAD)
    return g.build()


COLUMN_SCALE, COLUMN_SPREAD = 0.72, 1.10


# Tacho (v4): the other screens with these buttons, online and offline (so the copy's files go in the permanent
# package too): the track select (ui/octane_levelselect_proto.igz) and the kart / character customization menus
# (GuiSharedAssets/Octane_Customization_{Main,Character,Kart}Options.igz, inside octane_customization*.igz).
SCREENS = ('ui/octane_levelselect_proto.igz',
           'ui/GuiSharedAssets/Octane_Customization_MainOptions.igz',
           'ui/GuiSharedAssets/Octane_Customization_CharacterOptions.igz',
           'ui/GuiSharedAssets/Octane_Customization_KartOptions.igz')
TRACK_ART = (1288.0, 1080.0)      # the track's picture on the left of the track select (pivot x 0)


def screen_card(blob):
    """The card buttons in another screen: its buttons (616x128) and setting selectors (450x150), turned 6 deg as a
    whole in these screens, straight; the track list (1020x940, -4 deg) straight; the pink / blue right panels
    (Menu_RightBackground, 916x1080) taken away and the track's picture as wide as the screen in their place."""
    g = File(use_card(blob))
    objects = dict(g.objects())
    straight = panels = 0
    for off, kind in objects.items():
        if kind != 'igGuiPlaceable':
            continue
        size = struct.unpack_from('<2f', g.data, off + 0x90)
        if size in ((616.0, 128.0), (450.0, 150.0), (1020.0, 940.0)):
            struct.pack_into('<f', g.data, off + 0x80, 0.0)
            straight += 1
        elif size == (916.0, 1080.0) and not g.ref(off + 0x48):
            struct.pack_into('<ff', g.data, off + 0x60, 5000.0, 5000.0)
            struct.pack_into('<ff', g.data, off + 0x84, 0.0, 0.0)
            panels += 1
        elif size == TRACK_ART:
            k = 1920.0 / TRACK_ART[0]
            struct.pack_into('<ff', g.data, off + 0x84, k, k)
    if not straight:
        raise ValueError('lobby card: no buttons in the screen')
    return g.build()


# The customization grids (bodies, wheels, paints, decals, special karts...): one shared asset. Style B: navy title
# bar and tile frames, the focused tile's frame orange; the rarity colours of the tiles stay (they mean something).
GRID = 'ui/GuiSharedAssets/Octane_Customization_GridList.igz'
NAVY, NAVY_SOFT, ORANGE, ORANGE_TEXT = (0.04, 0.09, 0.24), (0.10, 0.16, 0.36), (1.0, 0.45, 0.05), (1.0, 0.62, 0.12)
ONLINE_PAGES = SCREENS + (GRID,)


def grid_card(blob):
    g = File(blob)
    objects = dict(g.objects())
    named = [(g.strings[a], g.strings[b & 0x7fffffff]) for a, b in g.named if b & 0x80000000]

    def asset(off):
        value = g.u64(off + 0x38)
        return named[value & 0x7fffffff][0] if value & 0x80000000 and (value & 0x7fffffff) < len(named) else None
    static = {'gridlist_item_contour': NAVY, 'gridlist_title_bg': NAVY, 'GridHeaderQuantity': ORANGE_TEXT,
              'scrollbar_bg': NAVY_SOFT, 'scrollbar_bar': ORANGE}
    changed = 0
    for off, kind in objects.items():
        if kind != 'igGuiPlaceable':
            continue
        a = asset(off)
        if a in static:
            struct.pack_into('<3f', g.data, off + 0xc0, *static[a])
            changed += 1
        if a != 'gridlist_item_contour':
            continue
        for anim in _animations(g, objects, off):                     # the frame: navy, orange when focused
            tag = g.ref(anim + 0x10)
            state = g.string_at(tag + 0x10) if objects.get(tag) == 'igGuiAnimationTag' else None
            if state not in ('GainFocus', 'LoseFocus'):
                continue
            for track in g.items(g.ref(anim + 0x18)):
                if objects.get(track) != 'igGuiVec4Track':
                    continue
                keys = g.items(g.ref(track + 0x10))
                for i, k in enumerate(keys):
                    last = i == len(keys) - 1
                    focused = last if state == 'GainFocus' else not last
                    struct.pack_into('<3f', g.data, k + 0x20, *(ORANGE if focused else NAVY))
                    changed += 1
    if changed < 5:
        raise ValueError('lobby card: unexpected grid list')
    outline_font(g, objects, ('GridHeaderText', 'GridHeaderQuantity'))
    return g.build()


def online_page(screen, blob):
    return grid_card(blob) if screen == GRID else screen_card(blob)


FRIENDS = 'temporary/octane/data/ps4/output/ui/octane_online_friendlist.igz'
FRIENDS_MATERIALS = 'juice_octane_online_friendlist_materials.igz'
NAME_Y, NAME_DX, NAME_GAP = 0.0, 50.0, 40.0          # the friend's name in its row (52 put it under the box: its text hangs from the top)


BUTTON_TEXTS = ('LevelListName',)   # the button's label (igGuiText asset)
OUTLINED = ('MapName', 'ModeName', 'NameText')     # the texts in the outlined font (NameText: the setting titles)


def outline_font(g, objects, names):
    """The igGuiText assets named in 
ames in the outlined font (each letter outlined, as the race HUD's):
    Zoinks_Outline. Fonts are global (a handle with no file dependency): a new EXNM entry if the file lacks it."""
    outline = None
    for off, kind in objects.items():
        if kind != 'igGuiText' or g.string_at(off + 0x10) not in names:
            continue
        if outline is None:
            external = [e for e in g.named if e[1] & 0x80000000]
            have = [i for i, e in enumerate(external) if g.strings[e[0]] == OUTLINE_FONT]
            if have:
                outline = have[0]
            else:
                s = g.string_index(OUTLINE_FONT)
                g.named.append([s, s | 0x80000000])
                outline = len(external)
        struct.pack_into('<I', g.data, off + 0x20, 0x80000000 | outline)


def friend_list_card(domain_pak, entries):
    """The invite list (juicedomain_onlinemenus.pak, ui/Octane_Online_FriendList.igz and its own materials):
    {entry index: data}. No pink panel, nothing turned, each row the card: the always-shown shadow (dark glass)
    square on the light background (shown on focus), the other two shadows never shown; the row art in its
    materials file (only this menu uses it) pointed at the card textures."""
    import gcn_shaders as iga
    out = {}
    with Path(domain_pak).open('rb') as f:
        for i, e in enumerate(entries):
            name = e[0].lower()
            if name == FRIENDS:
                out[i] = friend_list(iga.read_entry(f, *e[1:]))
            elif name.endswith('/' + FRIENDS_MATERIALS):
                pairs = [(old + '`', new + '`') for old, new in TEXTURES.items()]
                _g, data = renamed(iga.read_entry(f, *e[1:]), {}, pairs)
                m = File(data)
                m.strings = [_retexture(s, pairs) for s in m.strings]
                out[i] = m.build()
    if len(out) != 2:
        raise ValueError(f'lobby card: friend list files {len(out)} of 2')
    return out


def friend_list(blob):
    g = File(blob)
    objects = dict(g.objects())
    named = [(g.strings[a], g.strings[b & 0x7fffffff]) for a, b in g.named if b & 0x80000000]

    def asset(off):
        value = g.u64(off + 0x38)
        return named[value & 0x7fffffff][0] if value & 0x80000000 and (value & 0x7fffffff) < len(named) else None
    places = [o for o, k in objects.items() if k == 'igGuiPlaceable']
    panel = [o for o in places if struct.unpack_from('<2f', g.data, o + 0x90) == (916.0, 1080.0) and not g.ref(o + 0x48)]
    bgs = [o for o in places if asset(o) == 'octane_btn_bg_tga']
    shadows = [o for o in places if asset(o) == 'octane_btn_bg_shadow_tga']
    if len(panel) != 1 or len(bgs) != 1 or len(shadows) != 3:
        raise ValueError('lobby card: unexpected friend list layout')
    struct.pack_into('<ff', g.data, panel[0] + 0x60, 5000.0, 5000.0)
    struct.pack_into('<ff', g.data, panel[0] + 0x84, 0.0, 0.0)
    struct.pack_into('<f', g.data, panel[0] + 0xcc, 0.0)                # colour alpha
    struct.pack_into('<f', g.data, panel[0] + 0xe0, 0.0)                # alpha
    for o in places:                                                  # nothing turned (the list -6, the rows +2..8)
        struct.pack_into('<f', g.data, o + 0x80, 0.0)
    bg = bgs[0]
    glass = [o for o in shadows if struct.unpack_from('<f', g.data, o + 0xe0)[0] > 0.5]
    if len(glass) != 1:
        raise ValueError('lobby card: friend list glass not found')
    struct.pack_into('<f', g.data, glass[0] + 0xe0, 1.0)              # solid (was 0.6)
    # the name and the status: on the box's line (they went along the slant, the name under the box), solid
    bg_y = struct.unpack_from('<f', g.data, bg + 0x64)[0]
    named_text = {g.strings[g.u64(o + 0x28)]: o for o in places if g.u64(o + 0x28) < len(g.strings)}
    for label in ('[FriendName]', '[status]'):
        o = named_text.get(label)
        if not o:
            continue
        y = NAME_Y if label == '[FriendName]' else bg_y   # the name's text is placed from its top: 0 = the box's middle
        struct.pack_into('<f', g.data, o + 0x64, y)
        dx = NAME_DX if label == '[FriendName]' else 0.0   # room for the friend's picture (the overlay draws it)
        struct.pack_into('<f', g.data, o + 0x60, struct.unpack_from('<f', g.data, o + 0x60)[0] + dx)
        if dx:   # its box as much narrower (the game shrinks a long name to fit it: it never reaches the status)
            struct.pack_into('<f', g.data, o + 0x90, struct.unpack_from('<f', g.data, o + 0x90)[0] - dx - NAME_GAP)
        struct.pack_into('<f', g.data, o + 0xe0, 1.0)
        for anim in _animations(g, objects, o):
            for track in g.items(g.ref(anim + 0x18)):
                prop = _property(g, track)
                for k in g.items(g.ref(track + 0x10)):
                    if prop == 'igGuiPlaceable::_position':
                        struct.pack_into('<f', g.data, k + 0x1c, y)
                        struct.pack_into('<f', g.data, k + 0x18, struct.unpack_from('<f', g.data, k + 0x18)[0] + dx)
                    elif prop == 'igGuiPlaceable::_alpha':
                        struct.pack_into('<f', g.data, k + 0x18, 1.0)
                    elif prop == 'igGuiPlaceable::_color':   # v3: on the orange row, white (was dark blue)
                        if struct.unpack_from('<f', g.data, k + 0x20)[0] < 0.1:
                            struct.pack_into('<3f', g.data, k + 0x20, *TEXT_ON_ORANGE)
    for o in shadows:
        struct.pack_into('<2f', g.data, o + 0x60, *struct.unpack_from('<2f', g.data, bg + 0x60))
        struct.pack_into('<2f', g.data, o + 0x90, *struct.unpack_from('<2f', g.data, bg + 0x90))
        struct.pack_into('<2f', g.data, o + 0x84, 1.0, 1.0)
        for anim in _animations(g, objects, o):
            for track in g.items(g.ref(anim + 0x18)):
                prop = _property(g, track)
                for k in g.items(g.ref(track + 0x10)):
                    if prop == 'igGuiPlaceable::_alpha' and o != glass[0]:
                        struct.pack_into('<f', g.data, k + 0x18, 0.0)     # the focus shadows: never
                    elif prop == 'igGuiPlaceable::_position':
                        struct.pack_into('<2f', g.data, k + 0x18, *struct.unpack_from('<2f', g.data, bg + 0x60))
    return g.build()


def private_card(blob):
    """The private lobby: sub_card and, if it can be made, the dark strip behind the track names."""
    return sub_card(blob)   # v2.15: the names in the outlined font instead of the strip (track_plate, kept)


def track_plate(blob):
    """Private lobby: a dark strip behind the track / mode names under the postcard (light text on the light track
    was hard to read). A copy of the postcard group's 'random track' sprite (as online_mode.driving_style_visible
    copies a placeable), tinted dark, without its animations, sized to the two lines and drawn just before them;
    it is in the postcard group, so it moves with it (host and guest setups)."""
    from igz_file import Igz, unpack_offsets, pack_offsets
    from graphics_tab import fnv1a
    g = Igz(blob)
    objects = dict(g.objects())
    handles = g.fixup('EXNM')
    entries = list(struct.iter_unpack('<II', handles[3][:handles[1] * 8]))
    external = [g.strings[a] for a, b in entries if b & 0x80000000]

    def named(off):
        try:
            return g.strings[g.u64(off + 0x28)]
        except IndexError:
            return None

    def asset(off):
        v = g.u64(off + 0x38)
        return external[v & 0x7fffffff] if v & 0x80000000 and (v & 0x7fffffff) < len(external) else None
    places = [off for off, kind in objects.items() if kind == 'igGuiPlaceable']
    text = next((p for p in places if named(p) == '[MapName]'), None)
    source = next((p for p in places if asset(p) == 'octane_ui_online_mapvote_random_tga'), None)
    if not text or not source or g.u64(source + 0x40) != g.u64(text + 0x40):
        raise ValueError('lobby card: no track names under the postcard')
    group = g.u64(text + 0x40)
    table = g.u64(group + 0x48)
    siblings = [g.u64(g.u64(table + 0x20) + 8 * i) for i in range(g.u32(table + 0x0c))]
    first = min((s for s in siblings if named(s) in ('[MapName]', '[ModeName]')), key=siblings.index)
    for tag in ('RHND', 'RNEX'):
        if tag not in g.sites:
            g.sites[tag] = g.read_list(tag, unpack_offsets)
    size = g.sizes[g.u64(source)]
    clone = g.append(g.data[source:source + size])
    g.add_site('RVTB', clone)
    for tag, sites in g.sites.items():
        for site in list(sites):
            if source < site < source + size:
                g.add_site(tag, clone + site - source)

    def pointer(at, value):
        g.set_u64(at, value)
        if value:
            g.add_site('ROFS', at)
        elif at in g.sites['ROFS']:
            g.sites['ROFS'].remove(at)
    pointer(clone + 0xf0, 0)                                          # no animations: always shown
    g.set_u64(clone + 0x28, g.string_index('OCTR_TRACK_PLATE'))
    g.add_site('RSTT', clone + 0x28)
    g.set_u32(clone + 0x0c, g.u32(clone + 0x0c) & ~0x400)
    struct.pack_into('<2f', g.data, clone + 0x60, *PLATE_AT)
    struct.pack_into('<2f', g.data, clone + 0x6c, 0.5, 0.5)
    struct.pack_into('<3f', g.data, clone + 0x78, 0.0, 0.0, 0.0)
    # a sprite is drawn at its image's size (388x324 here) times its scale: the strip's size by the scale
    w, h = struct.unpack_from('<2f', g.data, source + 0x90)
    struct.pack_into('<2f', g.data, clone + 0x84, PLATE_SIZE[0] / w, PLATE_SIZE[1] / h)
    struct.pack_into('<4f', g.data, clone + 0xc0, 0.02, 0.04, 0.09, 1.0)
    struct.pack_into('<f', g.data, clone + 0xe0, PLATE_ALPHA)
    # the named objects (as driving_style_visible): the header list and the igNameList
    name_list = next(off for off, kind in objects.items() if kind == 'igNameList')
    count = g.u32(name_list + 0x0c)
    if count == g.u32(0x0c):
        objs = [g.u64(g.u64(0x20) + i * 8) for i in range(count)] + [clone]
        names = bytearray(g.data[g.u64(name_list + 0x20):g.u64(name_list + 0x20) + count * 16])
        names += struct.pack('<QII', g.string_index('OCTR_TRACK_PLATE'), fnv1a('OCTR_TRACK_PLATE'), 0)
        data = g.append(struct.pack('<%dQ' % len(objs), *objs))
        for i in range(len(objs)):
            g.add_site('ROFS', data + 8 * i)
        g.set_u32(0x0c, len(objs))
        g.set_u32(0x10, len(objs))
        g.set_u64(0x18, (g.u64(0x18) & ~0xffffffff) | len(objs) * 8)
        pointer(0x20, data)
        name_data = g.append(bytes(names))
        for i in range(len(objs)):
            g.add_site('RSTT', name_data + 16 * i)
        g.set_u32(name_list + 0x0c, len(objs))
        g.set_u32(name_list + 0x10, len(objs))
        g.set_u64(name_list + 0x18, (g.u64(name_list + 0x18) & ~0xffffffff) | len(objs) * 16)
        pointer(name_list + 0x20, name_data)
    # drawn just before the first of the two lines
    at = siblings.index(first)
    rows = siblings[:at] + [clone] + siblings[at:]
    data = g.append(struct.pack('<%dQ' % len(rows), *rows))
    for i in range(len(rows)):
        g.add_site('ROFS', data + 8 * i)
    g.set_u32(table + 0x0c, len(rows))
    g.set_u32(table + 0x10, len(rows))
    g.set_u64(table + 0x18, (g.u64(table + 0x18) & ~0xffffffff) | len(rows) * 8)
    pointer(table + 0x20, data)
    prev = g.u64(first + 0x58)
    pointer(clone + 0x40, group)
    pointer(clone + 0x58, prev)
    pointer(clone + 0x50, first)
    if prev:
        pointer(prev + 0x50, clone)
    pointer(first + 0x58, clone)
    for tag in ('RHND', 'RNEX'):
        fixup = g.fixup(tag)
        sites = sorted(set(g.sites[tag]))
        fixup[1], fixup[3] = len(sites), pack_offsets(sites)
        fixup[4] = (fixup[2] + len(fixup[3]) + 3) & ~3
    return g.build()


# The strip, in the postcard group (the names: [MapName] x 47 y 218, [ModeName] x 51 y 250, left aligned)
PLATE_AT, PLATE_SIZE, PLATE_ALPHA = (225.0, 236.0), (400.0, 92.0), 0.78


ON_TRACK = ('[MapName]', '[ModeName]', 'MapVoteResultMapName', 'MapVoteResultModeName')
OUTLINE_FONT = 'Zoinks_Outline'
TRACK_ORANGE, TRACK_GOLD = (1.0, 0.36, 0.0), (1.0, 0.74, 0.0)   # track name orange (as the rank title), mode gold


def _property(g, track):
    from racer_registry import HANDLES
    for tag, site in g.sites_in(track, g.size(track)):
        if tag in HANDLES:
            try:
                return g.handle(g.u32(site))[0]
            except Exception:
                return None
    return None


SUB_MENUS = (MAIN_LOBBY, 'ui/octane_lobby_matchmaking.igz', 'ui/octane_lobby_privategame.igz',
             'ui/octane_lobby_modeselect.igz')


def with_card_rows(package_blob, rows):
    """The online menus' package with the copy's rows just before the first menu that uses it."""
    from igz_file import Igz
    from online_mode import package_rows
    g = Igz(package_blob)
    chunk, current = package_rows(g)
    have = {path for _kind, path in current}
    new = [row for row in rows if row[1] not in have]
    at = next((i for i, (_k, path) in enumerate(current) if path in SUB_MENUS), len(current))
    current[at:at] = new
    array = g.append(b''.join(struct.pack('<QQ', g.string_index(k), g.string_index(p)) for k, p in current))
    for offset in range(array, array + len(current) * 16, 8):
        g.add_site('RSTT', offset)
    g.set_u64(chunk + 0x28, len(current))
    g.set_u64(chunk + 0x30, (g.u64(chunk + 0x30) & ~0xffffffff) | len(current) * 16)
    g.set_u64(chunk + 0x38, array)
    return g.build()
