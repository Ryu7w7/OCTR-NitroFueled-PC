#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The Grand Prix season of the port's own content (tools/builtin_pack.py): which new items are won in the
Grand Prix screen's Nitro gauge, and at what Nitro points.

The season is tools/gp_season.json:
    slots      18 lists of systemData object names: the gauge's 3 tiers x 6 rewards, in order
    costs      18 Nitro point totals, one per slot (a slot is reached when the player's points get there)
    extras     18 lists of systemData object names (kart paints and wheels): what each slot also gives. The gauge shows
               the slot's own reward; the server (data/ctr-gp-season.json) gives these with it
    champion   the systemData object name of the Championship Leaderboard's reward (the best 5% by online wins get it when
               the season ends), with the picture tools/gp_champion.png on that page
    video_id   1..31: the season's video in the save's list of videos seen; another number plays it again for all
    late       {slot (1..18): [names]}: more of what a slot also gives, added once the season's ids were given out (so
               theirs come last)
    open       systemData object names that lose their unlock rule: everyone has them
    pit_stop   [{item, kind, price, icon}]: items sold in the Pit Stop for Wumpa coins (tools/pit_stop.py), locked
               until bought (not as Grand Prix rewards)
    challenges the season's own challenges (kind 6, "themed": up all season; kind 2, "quick": some each day):
                   themed  [{name, coins, target, and the track or character it is about}]
                   quick   one list of names per day, in turn; quick_coins: what each gives
    challenge_points  Nitro points for each coin of a challenge's reward (the server's data/ctr-gp-season.json has the
               same): every challenge's reward, the game's too, is shown as these Nitro points

How the game reads it (USA/EU 1.21):
  - the gauge's slot i is the achievement progression_<i+1> (kind 7) of looseData/AchievementEngineData.igz;
    its _product (+0x38) is a handle to a CMarketplaceProduct of looseData/MarketplaceData.igz, whose first
    product item (+0x20 list, item +0x10) is the handle of the reward;
  - its cost is the _nitroPoints (+0x30) of the CAEAchievementParamList named like the achievement in
    looseData/AchievementGrandPrixConfig.igz, which the game applies at start-up (no download needed);
  - which of a challenge's parameters are up is worked out from its dates in an 84-day cycle that starts at the first
    progression parameter's dates: those must stay as they are, or no challenge is ever up;
  - an item is a marketplace item by being in CMarketplaceData's item list (+0x58): its id is 100 + its place
    there, the id the server's inventory uses; it is locked until owned when its _unlockableData (+0x30) is a
    COctanePitStopUnlockable (_isGrandPrixReward +0x1a: the Grand Prix lock text).
  - "Unlock Everything" (patches/CrashTeamRacingUnlockAll*.xml) leaves an item locked when its unlockable has SEASON_ITEM
    (+0x1b) set. That byte is the game's _isLeaderboardReward ("reach the top 5% of a Grand Prix leaderboard" as the
    lock's text, unless _isGrandPrixReward is set too): so only the Grand Prix's items have it, not the Pit Stop's
    (12/10: they showed the 5% text). The Pit Stop's items open with Unlock Everything, as the game's own do.
New items, products and names are added at the end of their lists: no id of the game's own items changes.
"""
import datetime
import json
import struct
from pathlib import Path

import pit_stop
from racer_registry import Copier, File, MASK

SEASON = Path(__file__).with_name('gp_season.json')
SYSTEM = 'looseData/systemData.igz'
MARKETPLACE = 'looseData/MarketplaceData.igz'
ACHIEVEMENTS = 'looseData/AchievementEngineData.igz'
GP_CONFIG = 'loosedata/AchievementGrandPrixConfig.igz'
FIRST_ITEM_ID = 100
UNLOCKABLE, GP_REWARD, SEASON_ITEM = 0x30, 0x1a, 0x1b
ITEMS, PRODUCTS = 0x58, 0x68
PRODUCT_NAME = 'MarketplaceProducts_{}'
NITRO_POINTS = 0x30
PERIOD_START, PERIOD_END = 0x0c, 0x28
PARAM_TRACKS, PARAM_CHARACTERS, PARAM_TARGET = 0x48, 0x50, 0x80
CYCLE_START, CYCLE_DAYS = datetime.datetime(2020, 3, 26, 15), 84
QUICK, THEMED = 2, 6


def load(path=SEASON):
    season = json.loads(Path(path).read_text(encoding='utf-8'))
    slots, costs = season['slots'], season['costs']
    if len(slots) != 18 or len(costs) != 18 or any(not s for s in slots):
        raise ValueError('a season has 18 slots and 18 costs')
    if costs != sorted(costs) or len(set(costs)) != 18:
        raise ValueError('the costs go up slot by slot')
    if len(season['extras']) != 18 or not 1 <= season['video_id'] <= 31:
        raise ValueError('a season has 18 lists of extras and a video number 1..31')
    if not all(1 <= int(slot) <= 18 for slot in season['late']):
        raise ValueError('a late item is in no slot')
    for e in season.get('pit_stop', []):
        if e.get('kind') not in ('paint', 'wheels') or not 0 < int(e.get('price', 0)) <= 100000 or not e.get('icon'):
            raise ValueError(f'a Pit Stop item needs kind (paint/wheels), price and icon: {e}')
    names = items(season)
    if len(names) != len(set(names)):
        raise ValueError('an item is in two places')
    return season


def items(season):
    """every item of the season, in the order they get their ids: the slots' own, what they also give, the champions',
    the late ones"""
    return ([n for s in (*season['slots'], *season['extras']) for n in s] + [season['champion']]
            + [n for s in season['late'].values() for n in s] + pit_items(season))


def pit_items(season):
    return [e['item'] for e in season.get('pit_stop', [])]


def copier(f):
    """a Copier that copies a named object too (one inside the same file would only be referenced)"""
    c = Copier(f, f)
    c.names = {}
    return c


def named(f, name):
    found = [o for n, o in f.roots()[2] if n == name]
    if not found:
        raise ValueError(f'{name}: not in the file')
    return found


def lock(system, season, log=print):
    """systemData with each item of the season locked until owned"""
    f = File(system)
    template = next(o for o, t in f.typed.items() if t == 'COctanePitStopUnlockable')
    sold = set(pit_items(season))
    for name in items(season):
        for obj in named(f, name):
            if f.u64(obj + UNLOCKABLE) & MASK:
                raise ValueError(f'{name}: already has an unlock rule')
            unlockable = copier(f).object(template)
            f.data[unlockable + 0x18:unlockable + 0x20] = bytes(8)     # shown, locked, no other flags
            # the lock's text: the Grand Prix's (and kept locked by Unlock Everything), or the shop's
            f.data[unlockable + SEASON_ITEM] = f.data[unlockable + GP_REWARD] = 0 if name in sold else 1
            f.set_u64(obj + UNLOCKABLE, unlockable)
            f.add_site('ROFS', obj + UNLOCKABLE)
    for name in season['open']:
        for obj in named(f, name):
            if obj + UNLOCKABLE not in f.sites['ROFS']:
                raise ValueError(f'{name}: has no unlock rule')
            f.sites['ROFS'].remove(obj + UNLOCKABLE)
            f.set_u64(obj + UNLOCKABLE, 0)
    log(f'{SYSTEM}: {len(items(season))} items locked until owned, {len(season["open"])} open to all')
    return f.build()


def grow_handles(f, lst, handles):
    """handles (u32, 8 bytes each) added to a handle list: its data moves to a new block at the end"""
    count, data = f.u32(lst + 0xC), f.ref(lst + 0x20)
    at = f.append(bytes(f.data[data:data + count * 8]))
    for tag, off in list(f.sites_in(data, count * 8)):
        f.add_site(tag, at + off - data)
    for h in handles:
        off = f.append(struct.pack('<II', h, 0), 1)
        f.add_site('RHND', off)
    n = count + len(handles)
    f.set_u32(lst + 0xC, n)
    f.set_u32(lst + 0x10, n)
    f.set_u64(lst + 0x18, (f.u64(lst + 0x18) & ~0xFFFFFFFF) | n * 8)
    f.set_u64(lst + 0x20, at)


def marketplace(data, season, log=print):
    """(MarketplaceData with the season's items, one product per slot and the Pit Stop's SKUs, {item: id},
    [the slots' product names], {Pit Stop SKU id: (item, price, item id)})"""
    f = File(data)
    root, names, entries = f.roots()
    taken = {n for n, _ in entries}
    md = f.find('CMarketplaceData')
    item_list = f.ref(md + ITEMS)
    first = FIRST_ITEM_ID + f.u32(item_list + 0xC)
    data = f.ref(item_list + 0x20)
    own = {f.handle(f.u32(data + 8 * i))[0]: FIRST_ITEM_ID + i for i in range(f.u32(item_list + 0xC))}
    all_items = [n for n in items(season) if n not in own]      # an item of the game's keeps its id
    grow_handles(f, item_list, [f.handle_of(n, 'SystemData', True) for n in all_items])
    ids = {n: own[n] for n in items(season) if n in own} | {n: first + i for i, n in enumerate(all_items)}
    template = next(o for n, o in entries if n.startswith('MarketplaceProducts_') and f.typed[o] == 'CMarketplaceProduct')
    product_list = f.ref(md + PRODUCTS)
    number = f.u32(product_list + 0xC)
    products, product_names = [], []
    for slot in season['slots']:
        product = copier(f).object(template)
        item_list_of = f.ref(product + 0x20)
        first_item = f.items(item_list_of)[0]
        f.set_u32(first_item + 0x10, f.handle_of(slot[0], 'SystemData', True))
        rest = []
        for extra in slot[1:]:
            copy = copier(f).object(first_item)
            f.set_u32(copy + 0x10, f.handle_of(extra, 'SystemData', True))
            rest.append(copy)
        if rest:
            f.grow(item_list_of, rest)
        while PRODUCT_NAME.format(number) in taken:
            number += 1
        name = PRODUCT_NAME.format(number)
        taken.add(name)
        products.append(product)
        product_names.append(name)
    f.grow(product_list, products)
    f.grow(root, products)
    f.grow(names, product_names, size=16)
    log(f'{MARKETPLACE}: items {first}..{first + len(all_items) - 1}, products {", ".join(product_names)}')

    def next_product():
        nonlocal number
        while PRODUCT_NAME.format(number) in taken:
            number += 1
        taken.add(PRODUCT_NAME.format(number))
        return PRODUCT_NAME.format(number)
    skus = pit_stop.add_skus(f, season, ids, copier, next_product, log)
    return f.build(), ids, product_names, skus


def achievements(data, product_names, log=print):
    """AchievementEngineData with progression_<i> rewarding the season's product i"""
    f = File(data)
    by_name = {}
    for o, t in f.typed.items():
        if t == 'CAEAchievement' and o + 0x10 in set(f.sites.get('RSTT', [])):
            by_name[f.string_at(o + 0x10)] = o
    for i, product in enumerate(product_names, 1):
        a = by_name[f'progression_{i}']
        f.set_u32(a + 0x38, f.handle_of(product, 'MarketplaceData', True))
    log(f'{ACHIEVEMENTS}: progression_1..{len(product_names)} reward the season\'s products')
    return f.build()


def server_slots(season, ids):
    """the item ids of each slot, for the server's data/ctr-gp-season.json"""
    return [[ids[n] for n in (*slot, *extra, *season['late'].get(str(i), []))]
            for i, (slot, extra) in enumerate(zip(season['slots'], season['extras']), 1)]


def challenges(season):
    """[{name, kind, coins, periods: [(first day, last day + 1) of the cycle], target, track, character}]"""
    own = season['challenges']
    out = [{'name': c['name'], 'kind': THEMED, 'coins': c['coins'], 'periods': [(0, CYCLE_DAYS)], 'target': c['target'],
            'track': c.get('track'), 'character': c.get('character')} for c in own['themed']]
    for turn, names in enumerate(own['quick']):
        days = [(d, d + 1) for d in range(turn, CYCLE_DAYS, len(own['quick']))]
        out += [{'name': n, 'kind': QUICK, 'coins': own['quick_coins'], 'periods': days, 'target': 1, 'track': None,
                 'character': None} for n in names]
    if len({c['name'] for c in out}) != len(out):
        raise ValueError('a challenge is there twice')
    return out


def gp_config(data, season, log=print):
    """AchievementGrandPrixConfig with the slots' costs on progression_<i> and the season's challenges"""
    f = File(data)
    strings = set(f.sites.get('RSTT', []))
    lists = {f.string_at(o + 0x28): o for o, t in f.typed.items() if t == 'CAEAchievementParamList' and o + 0x28 in strings}
    progression = [lists.get(f'progression_{i}') for i in range(1, 19)]
    if None in progression:
        raise ValueError(f'{GP_CONFIG}: not 18 progression parameter lists')
    for o, cost in zip(progression, season['costs']):
        f.set_u32(o + NITRO_POINTS, cost)
    # 1.21 shows a challenge's _nitroPoints as coins; the season pays them in Nitro points, challenge_points a coin
    points = season['challenge_points']
    for o in set(lists.values()) - set(progression):
        f.set_u32(o + NITRO_POINTS, f.u32(o + NITRO_POINTS) * points)
    plain = f.items(progression[0])[0]
    when = [f.u32(plain + at + 4 * k) for at in (PERIOD_START, PERIOD_END) for k in range(4)]
    end = CYCLE_START + datetime.timedelta(days=CYCLE_DAYS)
    if when != [v for d in (CYCLE_START, end) for v in (d.year, d.month, d.day, d.hour)]:
        raise ValueError(f'{GP_CONFIG}: the cycle is not the game\'s')
    about = {PARAM_TRACKS: f.items(lists['complete_CTR_challenge_TRACKNAME'])[0],
             PARAM_CHARACTERS: f.items(lists['complete_matchmaking_race_CHARACTER_daily'])[0]}
    added = []
    for c in challenges(season):
        if c['name'] in lists:
            raise ValueError(f'{c["name"]}: the game has it already')
        field, value = ((PARAM_TRACKS, c['track']) if c['track'] else
                        (PARAM_CHARACTERS, c['character']) if c['character'] else (None, None))
        params = []
        for first, last in c['periods']:
            param = copier(f).object(about.get(field, plain))
            for at, day in ((PERIOD_START, first), (PERIOD_END, last)):
                d = CYCLE_START + datetime.timedelta(days=day)
                for k, v in enumerate((d.year, d.month, d.day, d.hour)):
                    f.set_u32(param + at + 4 * k, v)
            if field:
                f.set_u64(f.ref(f.ref(param + field) + 0x20), f.string_index(value))
            f.set_u32(param + PARAM_TARGET, c['target'])
            params.append(param)
        lst = copier(f).object(progression[0])
        f.set_u32(lst + 0xC, 0)
        f.grow(lst, params)
        f.set_u64(lst + 0x28, f.string_index(c['name']))
        f.set_u32(lst + NITRO_POINTS, c['coins'] * points)
        added.append((c['name'], lst))
    f.grow(f.find('CAEAchievementParamListList'), [o for _, o in added])
    root, names, _ = f.roots()
    f.grow(root, [o for _, o in added])
    f.grow(names, [n for n, _ in added], 16)
    log(f'{GP_CONFIG}: costs {season["costs"][5]}/{season["costs"][11]}/{season["costs"][17]} by tier, '
        f'{len(added)} challenges of its own')
    return f.build()


def achievement_events(data):
    """{achievement: (its id, the event that advances it)} of AchievementEngineData: the game reports the event's name,
    not the achievement's"""
    f = File(data)
    strings = set(f.sites['RSTT'])
    events = {n: f.string_at(o + 0x10) for n, o in f.roots()[2] if f.typed[o] == 'CAEEvent' and o + 0x10 in strings}
    out = {}
    for i, o in enumerate(f.items(f.find('CAEAchievementList'))):
        lst = f.ref(o + 0x40)
        handles = f.ref(lst + 0x20)
        own = [events.get(f.handle(f.u32(handles + 8 * k))[0]) for k in range(f.u32(lst + 0xC))]
        out[f.string_at(o + 0x10)] = i, own[0] if own else None
    return out


def server_rules(season, events):
    """the season's challenges as rules of the server's data/ctr-challenge-rules.json"""
    out = []
    for c in challenges(season):
        number, event = events[c['name']]
        filters = {k: [v] for k, v in (('Track', c['track']), ('Character', c['character'])) if v}
        out.append({'name': c['name'], 'id': number, 'kind': c['kind'], 'event': event, 'season': True,
                    'reward': c['coins'], 'periods': [
                        {'start': a * 86400, 'end': b * 86400, 'target': c['target'], 'x': 0.0, 'y': 0.0,
                         'filters': filters} for a, b in c['periods']]})
    return out
