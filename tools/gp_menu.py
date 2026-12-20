#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The Grand Prix menus of a season (tools/gp_season.py), as they were while the game had Grand Prix.

After the last one, 1.21 renamed the menus "Wumpa Challenges" and hid two parts of them (a flag of each placeable):
the Nitro gauge with its tiers (Octane_GrandPrix) and the tabs with the two leaderboards (Octane_GrandPrix_
Persistent, whose script also sends "not visible" to them). Here both are shown, the challenges go back below the
gauge, the coin counter (added where the tabs are) is hidden, and each text that names the menu is the Grand Prix's:
the tab's own name, in each language.
1.21 also took out, and update.pak still has from the first season:
  - the gauge's behavior (GPNitroBar), which writes the tier, the player's points and the bar: without it the gauge
    shows its sample texts ("42 000/42 000");
  - the page's script with the season's video, played the first time the page is opened, and the rewards reached
    since the last visit. The page itself stays 1.21's (its buttons' type changed since): it gets that script's
    fields. The video is VIDEO, can be skipped, and is not played inside an online lobby. Outside one, a button of the
    page ("CTR TV": VIDEO_SIGNAL, in the legend below) plays it again;
  - that same button in the main menu;
  - two of the five groups of challenges (gp_season.py has their challenges): the page has room for five again;
  - the Nitro can by each challenge's reward, in the list of challenges and in the popup of a completed one: 1.21's
    pictures (NITRO_ICONS) show a Wumpa coin there. gp_season.py makes the rewards Nitro points;
  - the reward's text, "%d Nitro Points" (1.21: "%d Wumpa Coins"), in each language (SYSTEM_TEXTS, NITROS_TEXT).

The results screen (RESULTS, REPORT) is the first season's, "Grand Prix Report": the gauge with the points just won, the
challenges completed, and the coins and Grand Prix points (trophies) of the position. 1.21's, the "Wumpa Coins Report",
has the coins only; report() fits the first season's to 1.21's code. Its solo race goes on after the popup of the
rewards reached (1.21 cut that: nothing turned the controls on again).

1.21 also took the season's countdown out of the frame (frame(): Text_timer, whose script and texts are still there)
and blanked the page's message between two seasons (OFF_SEASON, shown once the season is over). The game's dates come
from the server: scripts/patches.py gp_end_patches.

The Championship Leaderboard's page shows its reward (GrandPrixSystemData): the season's champion item, its name and
picture (CHAMPION_PICTURE, 668x428) instead of the Champion Kart's. The event challenges' group shows EVENT_PICTURE.

entries(own, languages) -> {logical path: bytes}: they go in the package's update archive, update4.pak, which the game
loads after the port's menus (update3.pak, scripts/graphics_tab.py). So the main menu's texts, which both have, get the
port's change here too (the Quit Game button's).
"""
import struct
from collections import Counter
from pathlib import Path

import graphics_tab
import season_art
from igz_file import write_strings
from racer_registry import Copier, File, MASK, NAMED

HIDDEN = 0x400                 # in a placeable's flags (+0xc)
FLAGS = 0xc
PAGE, FRAME = 'ui/Octane_GrandPrix.igz', 'ui/Octane_GrandPrix_Persistent.igz'
# the list of challenges: 1.21's (three groups, in the middle) and the first season's (five, the gauge above)
CHALLENGES = ((0x60, -1.0, -11.0), (0x64, -17.0, 184.0), (0x90, 1555.0, 1984.0))    # placeable: x, y, width
CHALLENGE_GROUPS = ((0x50, 89.0, 16.0), (0x58, 1.0, -5.0))                          # list: the space between them
GROUPS_SHOWN = 0x90, 3, 5
SCRIPT = 'vsc/UI/Octane_GrandPrix/Octane_GrandPrix_Root.igz'
FRAME_SCRIPT = 'vsc/UI/Octane_GrandPrix_Presistent/Octane_GrandPrix_Presistent_Root.igz'
GAUGE = 'ui/GuiSharedAssets/GPNitroBar.igz'
SYSTEM_DATA = 'loosedata/GrandPrixSystemData.igz'
REWARD_PICTURE = ('textures/GuiStandard_diffuse,textures@!ui!Octane!GPrix!octane_grandprix_leaderboard_reward_kart`tga,001'
                  '.igz')
CHAMPION_PICTURE = Path(__file__).with_name('gp_champion.png')
# the event challenges' group picture (1.21: two food karts), only in juice_GPChallengeGroup_materials: the season's
# (tools/event_tile.py makes it, 328x328)
EVENT_PICTURE_FILE = ('textures/GuiStandard_diffuse,textures@!ui!Octane!GPrix!octane_grandprix_challenge_event_08`tga,001'
                      '.igz')
EVENT_PICTURE = Path(__file__).with_name('gp_event.png')
MAIN_MENU = 'vsc/UI/Octane_MainMenu/Octane_MainMenu_Root.igz'
# the challenges' reward picture: update.pak's materials (the Nitro can, NITRO_CAN) instead of 1.21's (a Wumpa coin)
NITRO_ICONS = ('ui/materialInstances/juice_Octane_GrandPrix_ChallengeList_materials.igz',
               'ui/materialInstances/juice_Octane_GrandPrix_Vignette_materials.igz')
NITRO_CAN = 'textures/GuiStandard_diffuse,textures@!ui!Octane!GPrix!octane_grandprix_boostcan_full_small`tga,101.igz'
COIN = b'octane_ui_ico_wumpa_coin`tga'
RESULTS = 'vsc/UI/Octane_AAR_GrandPrixReport/Octane_AAR_GrandPrixReport_Root.igz'
REPORT = 'ui/Octane_AAR_GrandPrixReport.igz'
REPORT_MATERIALS = 'ui/materialInstances/juice_Octane_AAR_GrandPrixReport_materials.igz'
REPORT_TEXTS = 'ui/Octane_AAR_GrandPrixReport_{}.lng'
# the behaviors of the report that grew since the first season: {type: (where the new fields are, size then, size now)}
GREW = {'CGuiBehaviorOctaneNavigationItem': (0x1B8, 0x208, 0x220),
        'CGuiBehaviorOctaneRaceRankingSelectItem': (0xA0, 0xE0, 0xE8)}
# ... and the one whose fields moved while its size stayed: 1.21 waits before the first completed challenge, so the time
# between two and how many are shown went on one place. With the first season's, 1.21 reads "0 shown" and the game stops
# as soon as a race completes a challenge.
CHALLENGES_SHOWN = 'CGuiListItemPopulatorGrandPrixChallengeReport'
SCRIPT_FIELDS = 'Scripts_Graph_Octane_GrandPrix_Root'
GAUGE_BEHAVIOR = 'GPNitroBar_asset_root_GuiBehaviorGrandPrixNitroBar'
OLD_VIDEO, VIDEO = 'V230_Chick_Stew_JulyGP', 'CTRTV_OCTR_GP'   # archives/<VIDEO>.bk2
VIDEO_SIGNAL, VIDEO_BUTTON = 12, 12            # the input and its picture in the legend: touchpad (View on Xbox, Tab)
VIDEO_TEXT = 0x23, '_grandPrixOffSeasonMessageFillUp'   # a blank global text, which gets VIDEO_LABEL
VIDEO_LABEL = 'CTR TV'                         # as the first season's main menu had it, in every language
PLATFORM_TEXTS = 'strings/ps4PlatformStrings_{}.lng'
FRAME_TEXTS = 'ui/Octane_GrandPrix_Persistent_{}.lng'
SYSTEM_TEXTS = 'loosedata/GrandPrixSystemData_{}.lng'      # update.pak's too (first_season_paths)
NITROS_TEXT = 'GrandPrixSystemData', 'CGrandPrixSystemData::_nitrosString'
TIMER, TIMER_TEXT, TIMER_SCRIPT = 'Text_timer', 'timer', 'Octane_GrandPrix_Time'
TIMER_BEFORE, TIMER_AFTER = 'Comp__Octane_Tab_Bar', 'Sprite_Separator'
# 1.21's countdown script has three more pairs of fields at the end, a text (" ") and a number: (size then, size now)
TIMER_GREW = 0x80, 0xB0
CHILDREN, NEXT, PREVIOUS = 0x48, 0x50, 0x58            # a placeable's
OFF_SEASON = 'ps4Strings', 'CGlobalPlatformStrings::_grandPrixOffSeasonMessage'
TAB = 'Comp__Octane_Tab_Bar_GuiBehaviorOctaneTabBar_pagesList_0'
FROM_FIRST_SEASON = (SCRIPT, GAUGE, PAGE, FRAME, MAIN_MENU, RESULTS, REPORT, REPORT_MATERIALS) + NITRO_ICONS + (
    NITRO_CAN,)   # also read from update.pak
FIRST_SEASON_TEXTS = SYSTEM_TEXTS, FRAME_TEXTS, PLATFORM_TEXTS, REPORT_TEXTS
TITLES = {                     # text table: (object, field) of the menu's name
    FRAME_TEXTS: ('Text_BundleGroupText001', 'igGuiPlaceable::_displayText'),
    'ui/Octane_MainMenu_{}.lng': ('Comp__Menu_ButtonWithIcon006_GuiBehaviorOctaneNavigationItem',
                                  'CGuiBehaviorNavigationItem::_itemText'),
    'ui/Octane_Lobby_Main_{}.lng': ('Comp__Menu_ButtonWithIcon005_behaviors_0', 'CGuiBehaviorNavigationItem::_itemText'),
    SYSTEM_TEXTS: ('GrandPrixSystemData', 'CGrandPrixSystemData::_grandPrixString'),
    PLATFORM_TEXTS: ('ps4Strings', 'CGlobalPlatformStrings::_grandPrixLoadingTitle'),
}


def placeable(f, name):
    found = [o for n, o in f.roots()[2] if n == name]
    if len(found) != 1 or f.typed[found[0]] != 'igGuiPlaceable':
        raise ValueError(f'{name}: not in the menu')
    return found[0]


def show(f, name, shown=True):
    at = placeable(f, name) + FLAGS
    if bool(f.u32(at) & HIDDEN) != shown:
        raise ValueError(f'{name}: not as in 1.21')
    f.set_u32(at, f.u32(at) ^ HIDDEN)


def add_type(f, name, size):
    f.types.append(name)
    f.sizes.append(size)
    write_types(f)


def write_types(f):
    for tag, raw in (('TMET', write_strings(f.types)), ('MTSZ', struct.pack(f'<{len(f.sizes)}I', *f.sizes))):
        block = f.fixup(tag)
        raw += bytes(-(block[2] + len(raw)) % 4)
        block[1], block[3], block[4] = len(f.types), raw, block[2] + len(raw)


def one(f, name):
    found = [o for n, o in f.roots()[2] if n == name]
    if len(found) != 1:
        raise ValueError(f'{name}: not in the file once')
    return found[0]


def gauge(data, first):
    """the gauge with the behavior that fills it, the first of its behaviors as it was"""
    f, old = File(data), File(first)
    source = one(old, GAUGE_BEHAVIOR)
    kind = old.typed[source]
    if kind not in f.types:
        add_type(f, kind, old.size(source))
    new = Copier(old, f).object(source)
    behaviors = one(f, 'GPNitroBar_asset_root_behaviors')
    others = f.items(behaviors)
    f.grow(behaviors, [new])
    at = f.ref(behaviors + 0x20)
    for i, o in enumerate([new, *others]):
        f.set_u64(at + 8 * i, o)
    root, names, _ = f.roots()
    f.grow(root, [new])
    f.grow(names, [GAUGE_BEHAVIOR], 16)
    return f.build()


def externals(f):
    """the EXID table: (object, namespace) name hashes; a handle without the NAMED bit is a place in it"""
    block = f.fixup('EXID')
    return [bytes(block[3][8 * i:8 * i + 8]) for i in range(block[1])]


def external(f, entry):
    """the place of entry in f's EXID table, added when missing"""
    table = externals(f)
    if entry not in table:
        table.append(entry)
        block = f.fixup('EXID')
        raw = b''.join(table)
        raw += bytes(-(block[2] + len(raw)) % 4)
        block[1], block[3], block[4] = len(table), raw, block[2] + len(raw)
    return table.index(entry)


def extent(f, off):
    """where the object at off ends (a script's fields go on after its type's size)"""
    return min([s for s in f.starts if s > off], default=len(f.data))


def script_object(old, f, source, more=0):
    """a copy in f of old's script behavior at source: its fields are in it, after its type's size (more: bytes added)"""
    size = extent(old, source) - source
    new = f.append(bytes(old.data[source:source + size]) + bytes(more))
    f.set_u64(new, (old.u64(source) & ~0xFFFFFFFF) | f.types.index(old.typed[source]))
    f.add_site('RVTB', new)
    for tag, site in list(old.sites_in(source, size)):
        at = new + site - source
        if tag == 'RSTT':
            f.set_u64(at, f.string_index(old.strings[old.u64(site)]))
        elif tag == 'ROFS':
            ref = old.ref(site)
            if not source <= ref < source + size:
                raise ValueError('the script object refers to another one')
            f.set_u64(at, (old.u64(site) & ~MASK) | new + ref - source)
        elif tag == 'RHND' and not old.u32(site) & NAMED:
            f.set_u32(at, external(f, externals(old)[old.u32(site)]))
        elif tag == 'RHND':
            f.set_u32(at, f.handle_of(*old.handle(old.u32(site)), True))
        elif tag == 'RNEX':
            wide = old.u64(site)
            f.set_u64(at, wide & 1 << 63 | f.handle_of(*old.handle(wide & 0x7FFFFFFF), False))
        else:
            raise ValueError(f'unexpected {tag} in the script object')
        f.add_site(tag, at)
    return new


def script_fields(f, first):
    """the page's script object with the first season's fields (another layout), in the old one's place"""
    old = File(first)
    target = one(f, SCRIPT_FIELDS)
    replace_object(f, target, script_object(old, f, one(old, SCRIPT_FIELDS)), extent(f, target))


def replace_object(f, target, new, end):
    """what refers to the object at target (up to end) refers to new"""
    for site in f.sites['ROFS']:
        if f.ref(site) == target:
            f.set_u64(site, (f.u64(site) & ~MASK) | new)
    # The old one is no longer an object: the game would make it with the page and never give it back, and its type
    # would stay registered in the menu's memory once a track takes it (the game stopped as the race started).
    for tag, site in list(f.sites_in(target, end - target)):
        f.sites[tag].remove(site)
    f.sites['RVTB'].remove(target)


def constant(f, name, kind):
    found = [o for n, o in f.roots()[2] if n.startswith(name) and f.typed[o] == kind]
    if len(found) != 1:
        raise ValueError(f'{name}: not in the script once')
    return found[0]


def script(first, video_id):
    """the first season's page script, with this season's video (video_id: its number in the save's list of videos
    seen, 1..31), skippable, and only outside an online lobby"""
    f = File(first)
    before = len(f.data), Counter(f.ref(at) for at in f.sites['ROFS'])
    if f.strings.count(OLD_VIDEO) != 1:
        raise ValueError('the script has no video')
    f.strings[f.strings.index(OLD_VIDEO)] = VIDEO
    f.data[constant(f, 'Movie_id_o6qepboe_canSkip', 'igVscConstBoolAccessor') + 0xE] = 1
    seen, store = one(f, 'Movies_id_3dslpsmm'), one(f, 'Movies_id_znbwuneu')
    for node in (seen, store):
        argument = f.ref(f.ref(node + 0x20))
        if f.typed[argument] != 'igVscConstEnumAccessor' or f.u32(argument + 0x10) not in (1, video_id):
            raise ValueError('the video\'s number is not where it was')
        f.set_u32(argument + 0x10, video_id)
    # in progress -> [in a lobby -> the page | not -> the video seen?]
    progress = one(f, 'Is_Grand_Prix_In_Progress_id_h6iqqmds')
    copier = Copier(f, f)
    copier.names = {o: n for o, n in copier.names.items() if o not in (progress, f.ref(progress + 0x30))}
    lobby = copier.object(progress)
    outs, branches = f.ref(f.ref(progress + 0x30) + 0x20), f.ref(f.ref(lobby + 0x30) + 0x20)
    if f.ref(outs) != seen:
        raise ValueError('the script is not the first season\'s')
    f.set_u64(lobby + 0x38, f.handle_of('CNetworkNodes::isInLobby_VSC', 'metafunction', False))
    f.set_u64(branches, one(f, 'GUI_Project_id_r5ye305f'))
    f.set_u64(branches + 8, seen)
    f.set_u64(outs, lobby)
    rewards_flow(f)
    video_button(f, lobby)
    references(f, *before)
    return f.build()


def references(f, first_new, before):
    """each object's count of references, after changes (first_new: where the new objects start; before: the references
    there were)"""
    now = Counter(f.ref(at) for at in f.sites['ROFS'])
    for o, _ in list(f.objects()):
        count = now[o] if o >= first_new else (f.u32(o + 8) & 0x7FFFF) + now[o] - before[o]
        f.set_u32(o + 8, f.u32(o + 8) & ~0x7FFFF | count)


def video_button(f, in_lobby):
    """the page's button that plays the video again, outside a lobby (in_lobby: the node that asks)"""
    def block(source, size):
        """a copy of some data, with what its values refer to"""
        new = f.append(bytes(f.data[source:source + size]))
        for tag, site in list(f.sites_in(source, size)):
            f.add_site(tag, new + site - source)
        return new

    def clone(source):
        new = block(source, f.size(source))
        f.add_site('RVTB', new)
        return new

    def point(at, target):
        f.set_u64(at, target)
        if target:
            f.add_site('ROFS', at)
        elif at in f.sites['ROFS']:
            f.sites['ROFS'].remove(at)

    def array(values):
        data = f.append(bytes(8 * len(values)))
        for i, value in enumerate(values):
            if value:
                point(data + 8 * i, value)
        return data

    def arguments(node, values, at=0x10):
        """node's arguments: their count, size and place (a list object has the count twice, from +0xc)"""
        f.set_u32(node + at, len(values))
        if at == 0xC:
            f.set_u32(node + 0x10, len(values))
        f.set_u64(node + 0x18, 0x0110000000000000 | 8 * len(values))
        point(node + 0x20, array(values))

    def ask(node, yes, no):
        """a copy of a node with two ways out"""
        new = clone(node)
        outs = clone(f.ref(node + 0x30))
        point(new + 0x30, outs)
        arguments(outs, [yes, no], 0xC)
        return new

    def number(source, value):
        new = clone(source)
        f.set_u32(new + 0x10, value)
        return new

    # the legend: [in a lobby -> on | not -> its text -> the button -> on]
    legend, text = one(f, 'GUI_Button_Legend_id_59vdnlzz'), one(f, 'Get_Global_String_id_ppnaq9bw')
    onward = f.ref(legend + 0x28)
    project, button = (f.ref(f.ref(legend + 0x20) + 8 * i) for i in range(2))
    which, string = (f.ref(f.ref(text + 0x20) + 8 * i) for i in range(2))
    if f.u32(button + 0x10) != 1 or f.u32(which + 0x10) != 0x1C or f.typed[string] != 'igVscStringFieldAccessor':
        raise ValueError('the legend is not the first season\'s')
    show_button = clone(legend)
    arguments(show_button, [project, number(button, VIDEO_BUTTON), string, 0])
    point(show_button + 0x28, onward)
    get_text = clone(text)
    arguments(get_text, [number(which, VIDEO_TEXT[0]), string])
    point(get_text + 0x28, show_button)
    point(legend + 0x28, ask(in_lobby, onward, get_text))
    # the input: outside a lobby, as when the video is played by itself
    listener = one(f, 'MessageListener_On_Gui_Event_Project_Input_Pressed_id_ix914ke6')
    filters = f.ref(listener + 0x18)
    signal = f.ref(f.ref(filters + 0x20))
    if f.u32(signal + 0x10) != 9:
        raise ValueError('the input is not the first season\'s')
    pressed, own_filters = clone(listener), clone(filters)
    arguments(own_filters, [number(signal, VIDEO_SIGNAL), 0, 0, 0], 0xC)
    point(pressed + 0x18, own_filters)
    point(pressed + 0x48, block(f.ref(listener + 0x48), f.u32(listener + 0x40)))
    point(pressed + 0x30, ask(in_lobby, 0, one(f, 'GUI_Controls_id_9n3xbffn')))
    listeners = one(f, 'igGuiVscEventDelegator__id_6l35vuuv__method__nodes')
    if f.items(listeners) != [listener]:
        raise ValueError('the page has other inputs')
    arguments(listeners, [listener, pressed], 0xC)
    # after it: a video seen before only goes back to the page (the legend is there)
    point(one(f, 'GUI_Controls_id_tie7qtc8') + 0x28,
          ask(one(f, 'Movies_id_3dslpsmm'), onward, one(f, 'Movies_id_znbwuneu')))


class ScriptCopier(Copier):
    """Copier for script nodes too: their arguments are data whose size is the value before its place"""

    def fix(self, off, new, size, kind):
        s, t = self.source, self.target
        data = {}
        for tag, site in list(s.sites_in(off, size)):
            if tag == 'ROFS' and s.ref(site) not in s.typed:
                length = s.u64(site - 8) & 0xFFFFFFFF
                data[site] = t.append(bytes(s.data[s.ref(site):s.ref(site) + length]))
                super().fix(s.ref(site), data[site], length, '')
        sites = s.sites['ROFS']
        s.sites['ROFS'] = [x for x in sites if x not in data]
        try:
            super().fix(off, new, size, kind)
        finally:
            s.sites['ROFS'] = sites
        for site, block in data.items():
            t.set_u64(new + site - off, (s.u64(site) & ~MASK) | block)
            t.add_site('ROFS', new + site - off)


def main_menu(data, first):
    """1.21's main menu script with the first season's CTR TV button, which plays VIDEO (skippable)"""
    f, old = File(data), File(first)
    before = len(f.data), Counter(f.ref(at) for at in f.sites['ROFS'])

    def follow(node, target, at=0x28):
        if target:
            old.set_u64(one(old, node) + at, one(old, target))
            old.add_site('ROFS', one(old, node) + at)
        elif one(old, node) + at in old.sites['ROFS']:
            old.set_u64(one(old, node) + at, 0)
            old.sites['ROFS'].remove(one(old, node) + at)

    def argument(node, i):
        return old.ref(one(old, node) + 0x20) + 8 * i

    # The button's way in the first season's script, without its statistics and its marks of videos seen:
    # pressed -> controls off, fade out -> sound off, the video -> sound on, fade in -> controls on
    listener = 'MessageListener_On_Gui_Event_Project_Input_Pressed_id_taztrq0f'
    movie, season_movie = 'Movie_id_ioe92ga6', 'Movie_id_t6o0itmr'
    if old.u32(old.items(old.ref(one(old, listener) + 0x18))[0] + 0x10) != VIDEO_SIGNAL:
        raise ValueError('the main menu script is not the first season\'s')
    follow(listener, 'GUI_Controls_id_2d37k8og', 0x30)
    follow('entryPoint__id_ih2ahb88', 'Volume_Group_id_8ivwqmxr', 0x30)
    follow('Volume_Group_id_nxnf5cgk', movie)
    follow('GUI_Controls_id_k8aq189j', None)
    name = old.ref(argument(movie, 0))
    old.set_u64(name + 0x10, old.string_index(VIDEO))
    old.data[old.ref(argument(movie, 1)) + 0xE] = 1
    old.set_u64(argument(movie, 2), old.u64(argument(season_movie, 1)))
    # its fades' settings are fields of the old script object: these have a duration instead
    seconds = old.ref(argument('Fade_In_id_7u9j5jtv', 0))
    for node, duration in (('Fade_Out_id_1jdotx1e', 0.5), ('Fade_Out_id_o4xgpccb', 0.01)):
        value = old.append(bytes(old.data[seconds:seconds + old.size(seconds)]))
        old.add_site('RVTB', value)
        old.typed[value] = old.typed[seconds]
        struct.pack_into('<f', old.data, value + 0x10, duration)
        done, at = old.ref(argument(node, 1)), old.append(bytes(32))     # duration, two unused, what comes after
        for place, target in ((at, value), (at + 24, done), (one(old, node) + 0x20, at)):
            old.set_u64(place, target)
            old.add_site('ROFS', place)
        old.set_u32(one(old, node) + 0x10, 4)
        old.set_u64(one(old, node) + 0x18, (old.u64(one(old, node) + 0x18) & ~0xFFFFFFFF) | 32)
        old.set_u64(one(old, node) + 0x38, old.handle_of('CFadeNodes::fadeOut2_VSC', 'metafunction', False))
    listeners = one(old, 'igGuiVscEventDelegator__id_gxnxjtbx__method__nodes')
    if old.items(listeners)[0] != one(old, listener):
        raise ValueError('the main menu script is not the first season\'s')
    old.set_u32(listeners + 0xC, 1)
    old.set_u32(listeners + 0x10, 1)
    old.set_u64(listeners + 0x18, (old.u64(listeners + 0x18) & ~0xFFFFFFFF) | 8)
    for kind in ('igVscConstStringAccessor', 'igVscConstFloatAccessor'):
        if kind not in f.types:
            add_type(f, kind, old.sizes[old.types.index(kind)])
    copier = ScriptCopier(old, f)
    delegator = copier.object(one(old, 'igGuiVscEventDelegator__id_gxnxjtbx'))
    methods = ('method__id_9vwq1d1q', 'method__id_gazwbejx', 'method__id_kn7pmjsr', 'method__id_f45d6xc2')
    new = [copier.object(one(old, m)) for m in methods]     # the nodes call them by name
    root, names, _ = f.roots()
    for lst, values, size in ((one(f, 'Octane_MainMenu_Root__delegators'), [delegator], 8), (root, new, 8),
                              (names, list(methods), 16)):
        was, length = f.ref(lst + 0x20), f.u32(lst + 0xC) * size
        f.grow(lst, values, size)
        for tag, site in list(f.sites_in(was, length)):     # its old data refers to nothing: no extra references
            f.sites[tag].remove(site)
    legend_button(f, one(f, 'GUI_Button_Legend_id_wt4eagx5'), one(f, 'Get_Global_String_id_el3u5eea'))
    references(f, *before)
    return f.build()


class MenuCopier(ScriptCopier):
    """Copier for a menu's objects: handles outside the file too, and script behaviors"""

    def object(self, off):
        if off not in self.copies and self.source.typed[off] == 'igGuiVscBehavior':
            self.copies[off] = self.script(off)
        return super().object(off)

    def script(self, off):
        s, t = self.source, self.target
        if not any(tag == 'RNEX' and s.handle(s.u32(at))[0] == TIMER_SCRIPT for tag, at in s.sites_in(off, 0x28)):
            return script_object(s, t, off)
        # as long as 1.21's script has it: short, the game read what came after it and stopped
        was, now = TIMER_GREW
        if extent(s, off) - off != was:
            raise ValueError('the countdown is not as in the first season')
        new = script_object(s, t, off, now - was)
        for at in range(new + was, new + now, 0x10):
            t.set_u64(at, t.string_index(' '))
            t.add_site('RSTT', at)
        return new

    def fix(self, off, new, size, kind):
        s, t = self.source, self.target
        sites = s.sites['RHND']
        outside = [x for x in sites if off <= x < off + size and not s.u32(x) & NAMED]
        s.sites['RHND'] = [x for x in sites if x not in outside]
        try:
            super().fix(off, new, size, kind)
        finally:
            s.sites['RHND'] = sites
        for site in outside:
            t.set_u32(new + site - off, external(t, externals(s)[s.u32(site)]))
            t.add_site('RHND', new + site - off)


def timer(f, first):
    """the season's countdown, in the first season's place: between the tabs and the line below them"""
    old = File(first)
    if f.ref(one(f, TIMER_AFTER) + PREVIOUS) != one(f, TIMER_BEFORE):
        raise ValueError('the frame is not as in 1.21')
    copier = MenuCopier(old, f)
    new = copier.object(one(old, TIMER))
    font = copier.object(one(old, TIMER_TEXT))
    f.set_u64(one(f, TIMER_BEFORE) + NEXT, new)
    f.set_u64(one(f, TIMER_AFTER) + PREVIOUS, new)
    f.grow(f.ref(one(f, 'Root_placeable') + CHILDREN), [new])
    f.grow(one(f, 'Octane_GrandPrix_Persistent_assets'), [font])
    have = {n for n, _ in f.roots()[2]}
    added = [(n, copier.copies[o]) for n, o in old.roots()[2] if o in copier.copies and n not in have]
    root, names, _ = f.roots()
    f.grow(root, [o for _, o in added])
    f.grow(names, [n for n, _ in added], 16)
    for name, address in zip(old.depends[0::2], old.depends[1::2]):
        if name == TIMER_SCRIPT and name not in f.depends[0::2]:
            f.depends += [name, address]


def report(data, first):
    """the first season's results screen, with its behaviors as large as 1.21's code has them (GREW)"""
    now, f = File(data), File(first)
    for kind, (at, was, size) in GREW.items():
        found = [o for o, t in f.typed.items() if t == kind]
        i = f.types.index(kind)
        if len(found) != 1 or f.sizes[i] != was or now.sizes[now.types.index(kind)] != size:
            raise ValueError(f'{kind}: not as in the first season and in 1.21')
        old, more = found[0], size - was
        new = f.append(bytes(f.data[old:old + at]) + bytes(more) + bytes(f.data[old + at:old + was]))
        f.add_site('RVTB', new)
        for tag, site in list(f.sites_in(old, was)):
            f.add_site(tag, new + site - old + (more if site - old >= at else 0))
        replace_object(f, old, new, old + was)
        f.sizes[i] = size
    write_types(f)
    challenges_shown(now, f)
    return f.build()


def challenges_shown(now, f):
    """the completed challenges' list with 1.21's fields: the wait before the first (its own), then the first season's
    time between two and number shown"""
    (its, ), (mine, ) = ([o for o, t in z.typed.items() if t == CHALLENGES_SHOWN] for z in (now, f))
    between, most, rest = (f.u32(mine + at) for at in (0xC, 0x10, 0x14))
    if f.size(mine) != now.size(its) or between != now.u32(its + 0x10) or not 0 < most < 100 or rest \
            or not 0 < now.u32(its + 0x14) < 100:
        raise ValueError(f'{CHALLENGES_SHOWN}: not as in the first season and in 1.21')
    for at, value in ((0xC, now.u32(its + 0xC)), (0x10, between), (0x14, most)):
        f.set_u32(mine + at, value)


def legend_button(f, legend, text):
    """after the node legend, the CTR TV button in the legend too (text: a node that gets a global text)"""
    def clone(source, size=None):
        new = f.append(bytes(f.data[source:source + (size or f.size(source))]))
        for tag, site in list(f.sites_in(source, size or f.size(source))):
            f.add_site(tag, new + site - source)
        if not size:
            f.add_site('RVTB', new)
        return new

    def node(source, values, then):
        """a copy of source with some other arguments ({place: value, or the enum's new number})"""
        new = clone(source)
        data = clone(f.ref(source + 0x20), f.u64(source + 0x18) & 0xFFFFFFFF)
        f.set_u64(new + 0x20, data)
        for i, (value, number) in values.items():
            if number is not None:
                value = clone(value)
                f.set_u32(value + 0x10, number)
            f.set_u64(data + 8 * i, value)
            f.add_site('ROFS', data + 8 * i)
        f.set_u64(new + 0x28, then)
        f.add_site('ROFS', new + 0x28)
        return new

    button = f.ref(f.ref(legend + 0x20) + 8)
    which, string = (f.ref(f.ref(text + 0x20) + 8 * i) for i in range(2))
    if f.u32(button + 0x10) != 1 or f.typed[string] != 'igVscStringFieldAccessor':
        raise ValueError('the main menu\'s legend is not as in 1.21')
    shown = node(legend, {1: (button, VIDEO_BUTTON), 2: (string, None)}, f.ref(legend + 0x28))
    f.set_u64(legend + 0x28, node(text, {0: (which, VIDEO_TEXT[0])}, shown))


def rewards_flow(f):
    """the rewards nodes as 1.21's functions want them: two ways out (shown, nothing to show), where the first
    season's had one and went on; and, as in 1.21, each kind's "shown" mark is cleared once seen (else closing the
    last one showed them again)"""
    def branches(node, shown, nothing):
        lst = f.ref(one(f, node) + 0x30)
        data = f.append(bytes(16))
        for i, target in enumerate((shown, nothing)):
            if target:
                f.set_u64(data + 8 * i, one(f, target))
                f.add_site('ROFS', data + 8 * i)
        f.set_u32(lst + 0xC, 2)
        f.set_u32(lst + 0x10, 2)
        f.set_u64(lst + 0x18, 0x0110000000000010)
        f.set_u64(lst + 0x20, data)
        follow(one(f, node), 0)

    def follow(node, target, at=0x28):
        if target:
            f.set_u64(node + at, target)
            f.add_site('ROFS', node + at)
        else:
            f.set_u64(node + at, 0)
            if node + at in f.sites['ROFS']:
                f.sites['ROFS'].remove(node + at)

    def cleared(mark, then):
        """a copy of the node that sets mark, setting it to false"""
        source = one(f, mark)
        copier = Copier(f, f)
        value = f.ref(source + 0x10)
        copier.names = {o: n for o, n in copier.names.items() if o not in (source, value)}
        node = copier.object(source)
        f.data[f.ref(node + 0x10) + 0xE] = 0
        follow(node, then, 0x20)
        return node

    again, controls = one(f, 'Show_Nitro_Points_Rewards_id_oojqa04c'), one(f, 'GUI_Controls_id_b2jd8t7c')
    follow(one(f, 'Set_Grand_Prix_Rewards_Viewed_id_miaqn6au'), cleared('Set_id_p6toz9cl', again))
    follow(one(f, 'Set_Nitro_Points_Rewards_Viewed_id_2nilwjqe'), cleared('Set_id_xr5jrdun', controls))
    branches('Show_Grand_Prix_Rewards_id_w0cpa5sd', 'Set_id_p6toz9cl', 'Show_Nitro_Points_Rewards_id_89ihwi9b')
    branches('Show_Nitro_Points_Rewards_id_89ihwi9b', 'Set_id_xr5jrdun', None)
    branches('Show_Nitro_Points_Rewards_id_oojqa04c', 'Set_id_xr5jrdun', 'GUI_Controls_id_b2jd8t7c')


def connect(f, node, target, at):
    """node goes on to target again (1.21 cut it)"""
    site = one(f, node) + at
    if site in f.sites['ROFS']:
        raise ValueError(f'{node}: goes on already')
    f.set_u64(site, one(f, target))
    f.add_site('ROFS', site)


def frame_script(data):
    """the frame's script tells its tabs they are visible, changes the page with them, and hides them when a page asks
    (a list of challenges)"""
    f = File(data)
    connect(f, 'MessageListener_On_Gui_Event_Octane_Change_Tab_Page_id_lzmsi2bo', 'Sound_id_spzdfgnz', 0x30)
    connect(f, 'GUI_Project_id_vzkpwrtg', 'Test_Bool_id_b42xxuw3', 0x28)
    at = constant(f, 'Send_Gui_Event_Octane_Tab_Bar_Visibility_id_xla5m9hh__isVisible', 'igVscConstBoolAccessor') + 0xE
    if f.data[at]:
        raise ValueError('the tabs are visible already')
    f.data[at] = 1
    return f.build()


def system_data(data, item):
    """GrandPrixSystemData with the champions' reward (champion_reward) and the five groups of challenges, in the order
    their pictures have"""
    f = File(data)
    champion_reward(f, item)
    order = one(f, 'GrandPrixSystemData_challengeGroupOrderList001')
    infos = f.items(one(f, 'GrandPrixSystemData_challengeGroupInfoList001'))
    if f.u32(order + 0xC) != 3 or len(infos) != 5:
        raise ValueError('the groups of challenges are not as in 1.21')
    at = f.append(b''.join(bytes(f.data[o + 0x10:o + 0x18]) for o in infos))
    for i in range(5):
        f.add_site('RNEX', at + 8 * i)
    f.set_u32(order + 0xC, 5)
    f.set_u32(order + 0x10, 5)
    f.set_u64(order + 0x18, (f.u64(order + 0x18) & ~0xFFFFFFFF) | 40)
    f.set_u64(order + 0x20, at)
    return f.build()


def champion_reward(f, item):
    """GrandPrixSystemData with item as the leaderboard's reward. The page names the first base reward (it reads it
    whatever the list's count, 0 here: the popup would list it twice), then, once owned, the last reward of the
    queue; the popup shows when that one is owned."""
    base = one(f, 'GrandPrixSystemData_grandPrixLeaderboardBaseRewards')
    queue = [f.ref(f.ref(one(f, 'GrandPrixSystemData_grandPrixLeaderboardRewardQueue') + 0x20) + 8 * i)
             for i in range(f.u32(one(f, 'GrandPrixSystemData_grandPrixLeaderboardRewardQueue') + 0xC))]
    for lst in (base, queue[-1]):
        f.set_u32(f.ref(lst + 0x20), f.handle_of(item, 'SystemData', True))
    for lst in (base, *queue[:-1]):
        f.set_u32(lst + 0xC, 0)


def with_picture(data, png):
    """an uncompressed (RGBA) texture file with png's pixels; the game keeps its pictures upside down, in 8x8 tiles"""
    from ctr_tv_logo import read_png
    width, height, start, size, _ = season_art.image(data)
    across, down = (width + 7) // 8, (height + 7) // 8
    if size != across * down * 256:
        raise ValueError('the reward picture is not uncompressed')
    w, h, rgba = read_png(Path(png))
    if (w, h) != (width, height):
        raise ValueError(f'{Path(png).name}: must be {width}x{height}')
    place = [sum((x >> i & 1) << 2 * i | (y >> i & 1) << 2 * i + 1 for i in range(3)) for y in range(8) for x in range(8)]
    out = bytearray(data)
    out[start:start + size] = bytes(size)
    for y in range(height):
        row = (height - 1 - y) * width * 4
        for x in range(width):
            at = start + (((y >> 3) * across + (x >> 3)) * 64 + place[(y & 7) * 8 + (x & 7)]) * 4
            out[at:at + 4] = rgba[row + 4 * x:row + 4 * x + 4]
    return bytes(out)


def page(data, first):
    f = File(data)
    show(f, 'Comp__GPNitroBar')
    script_fields(f, first)
    groups = one(f, 'ChallengeGroup')
    for o, fields in ((placeable(f, 'List_ChallengeGroup'), CHALLENGES), (groups, CHALLENGE_GROUPS)):
        for at, was, value in fields:
            if struct.unpack_from('<f', f.data, o + at)[0] != was:
                raise ValueError('the list of challenges is not as in 1.21')
            struct.pack_into('<f', f.data, o + at, value)
    at, was, value = GROUPS_SHOWN
    if f.u32(groups + at) != was:
        raise ValueError('the list of challenges is not as in 1.21')
    f.set_u32(groups + at, value)
    return f.build()


def frame(data, first):
    f = File(data)
    timer(f, first)
    show(f, 'Comp__Octane_Tab_Bar')
    show(f, 'Comp__WumpaCoinsCounter', False)
    return f.build()


def first_season_paths(languages):
    """the paths (lower case) read from update.pak"""
    return {p.lower() for p in FROM_FIRST_SEASON} | {
        table.format(lang).lower() for table in FIRST_SEASON_TEXTS for lang in languages}


def text_site(f, name, field=None):
    strings = set(f.sites['RSTT'])
    for o in f.items(f.find('igLocalizedStringDataList')):
        if f.handle(f.u32(o + 0x18))[0] == name and field in (None, f.handle(f.u32(o + 0x20))[0]):
            return next(o + k for k in range(8, f.size(o), 8) if o + k in strings)
    raise ValueError(f'{name}: no text')


def timer_text(f, old):
    """the countdown's sample text, in the frame's table of a language"""
    texts = f.find('igLocalizedStringDataList')
    source = next(o for o in old.items(old.find('igLocalizedStringDataList')) if old.handle(old.u32(o + 0x18))[0] == TIMER)
    f.grow(texts, [Copier(old, f).object(source)])


def entries(own, first, languages, season, log=print):
    """own: {logical path: (archive, index, bytes)} of the game (builtin_pack.game_entries); first: {path (lower case):
    bytes} of FROM_FIRST_SEASON in update.pak"""
    paths = {p.lower(): p for p in own}

    def original(path):
        return paths[path.lower()], own[paths[path.lower()]][2]

    out = {}
    for path, change in ((PAGE, lambda d: page(d, first[PAGE.lower()])), (FRAME_SCRIPT, frame_script),
                         (FRAME, lambda d: frame(d, first[FRAME.lower()])),
                         (REPORT, lambda d: report(d, first[REPORT.lower()])),
                         (GAUGE, lambda d: gauge(d, first[GAUGE.lower()])),
                         (SCRIPT, lambda d: script(first[SCRIPT.lower()], season['video_id'])),
                         (MAIN_MENU, lambda d: graphics_tab.OPTIONAL[MAIN_MENU.lower()](
                             main_menu(d, first[MAIN_MENU.lower()]))),
                         (SYSTEM_DATA, lambda d: system_data(d, season['champion'])),
                         (REWARD_PICTURE, lambda d: with_picture(d, CHAMPION_PICTURE)),
                         (EVENT_PICTURE_FILE, lambda d: with_picture(d, EVENT_PICTURE))):
        logical, data = original(path)
        out[logical] = change(data)
    for path in NITRO_ICONS:
        logical, data = original(path)
        can = first[path.lower()]
        if COIN not in data or COIN in can or NITRO_CAN.rsplit('/', 1)[1].encode() not in can:
            raise ValueError(f'{path}: not the pictures of 1.21 and of the first season')
        out[logical] = can
    out[paths.get(NITRO_CAN.lower(), NITRO_CAN)] = first[NITRO_CAN.lower()]
    for path in (RESULTS, REPORT_MATERIALS, *(REPORT_TEXTS.format(lang) for lang in languages)):
        out[original(path)[0]] = first[path.lower()]
    for lang in languages:
        f = File(original(FRAME_TEXTS.format(lang))[1])
        title = f.string_at(text_site(f, TAB))
        for table, (name, field) in TITLES.items():
            logical, data = original(table.format(lang))
            f = File(data)
            f.set_u64(text_site(f, name, field), f.string_index(title))
            if table == SYSTEM_TEXTS:
                old = File(first[table.format(lang).lower()])
                f.set_u64(text_site(f, *NITROS_TEXT), f.string_index(old.string_at(text_site(old, *NITROS_TEXT))))
            if table == FRAME_TEXTS:
                timer_text(f, File(first[table.format(lang).lower()]))
            if table == PLATFORM_TEXTS:
                old = File(first[table.format(lang).lower()])
                f.set_u64(text_site(f, *OFF_SEASON), f.string_index(old.string_at(text_site(old, *OFF_SEASON))))
                blank = text_site(f, name, f'CGlobalPlatformStrings::{VIDEO_TEXT[1]}')
                if f.string_at(blank).strip():
                    raise ValueError('the video button\'s text is in use')
                f.set_u64(blank, f.string_index(VIDEO_LABEL))
            data = f.build()
            port = graphics_tab.OPTIONAL.get(logical.lower())
            out[logical] = port(data) if port else data
        log(f'Grand Prix menus: {lang} "{title}"'.encode('ascii', 'replace').decode())
    return out
