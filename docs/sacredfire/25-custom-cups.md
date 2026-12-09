# Private Cup: custom Cups

A player saves Cups of their own (a name and four race tracks) in the in-game menu's Custom Cups
page; the host of a private room plays one with RACE TYPE: CUSTOM CUP. Code: `runtime_custom_cups.c`
(file, wire format), `runtime_online_mode.c` (room, Cup screen, races), `bbport_overlay.cpp` (the
page), `scripts/custom_cup_art.py` (the pictures). Tests: `test_custom_cups.c`, the custom Cup
block of `test_online_mode.c`, `test_custom_cup_art.py`.

## The Cup a custom Cup borrows
The race manager plays a Cup from two fields: its Cup handle (+0xd88, the game Cup) and its zone
list (+0xd80, the four tracks, +0xd68 the race index). The next race (0x1046200) reads only the
zone list. A custom Cup keeps a game Cup at +0xd88 (the carrier, never changed) and puts its own
four tracks in the zone list, so no game object is made or resized. Names and track lists shown
for the Cup come from the custom Cup while it is active (`custom_cup_active`: the zone list holds
its four tracks).

Guests: the host's private settings event carries the map at +0x28. For a custom Cup the sender
replaces it with `OCTRCUP1|name|id|id|id|id` (short ids for `octane/<id>/<id>`); a guest decodes
it, adopts the same tracks and gives the native receiver the first track, as for a game Cup. A
guest without one of the tracks refuses it and says so.

## The first race
First two-player test (9/12): the room showed the custom Cup, the race started on Crash Cove as
a single race and the Cup ended after it. The race start (0xec0e50, the `**push load` with
reason 4) loads the online race settings' zone, `*race_settings + 0x18`, a handle the game sets
only for its own track and Cup choices: it was still Wumpa's first track. That map is in none of
the custom Cup's tracks, so `load_private_map` did not start Cup scoring. `keep_race_zone` sets
it to the custom Cup's first track when the Cup is chosen and on each lobby update. Tested
in game with two players afterwards: the four races played in order.

## RACE TYPE and the Cup screen
RACE TYPE is SINGLE / CUP / CUSTOM CUP (`scripts/online_mode.py`). CUSTOM CUP opens the game's
own Cup screen in a custom mode: while it is open the game Cups (`CSystemData` +0x188) show the
saved Cups. Entry i takes saved Cup i's name (+0x30), four track objects (the same objects other
game Cups hold), Wumpa's icon (+0x40), no Gem flag (+0x38: the screen skips Gem Cups) and its
picture (+0x58); the list's count becomes the number of saved Cups (at most 16). Everything is
put back when the screen closes, the room is left or a map loads.

A Cup chosen before the room exists (on the screen that creates it) found no Cup to carry it: the
room showed Crash Cove. `keep_custom_cup` adopts the chosen Cup, else the first saved one, from
the lobby's updates, and tries again each second until it can.

The Cup's fields, from its class registration (0x199619a, offsets at 0x1da76b0): +0x28
`_refName`, +0x30 `_cupName`, +0x38 `_isHubCup`, +0x40 `_cupIcon`, +0x48 `_cupColor`, +0x50
`_cupScrollingBackgroundImage`, +0x58 `_cupBackground1` (the 4-track picture), +0x60..+0x70
`_cupBackground2..4`, +0x78 `_cupDescription`, +0x80 `_specificDrivers`.

## The 4-track pictures
A game Cup's picture is one 1288x1080 BC3 texture with its four tracks in tilted cells. At launch
`custom_cup_art.py` composes one for each saved Cup (up to 16) from the tracks' own pictures (zone
info +0x1b8 -> level select material -> its texture), in Wumpa's layout, and adds:
- the texture, as a port file (`BB_CONTENT_FILES`);
- a material `LevelImage_OCTRCustom<i>` in `cupselect_materials.igz` (a copy of Wumpa's);
- in `systemData.igz`, the Cup list's capacity grown by 16, entry capacity - 16 + i a copy of
  Wumpa's Cup with `_refName` OCTRCustom<i> and that material at +0x58. The count stays 16, so
  the game never lists them.

Both files go in as archive patches after the item rules (the server's raw writes are made for
the game's own systemData.igz). `BB_CUSTOM_CUP_ART` lists which Cup each slot was made for; the
runtime (`custom_cup_picture`) uses a slot's picture only for that exact Cup, else the first
track's preview. A Cup made during play gets its picture at the next launch; a guest sees the
grid only for a Cup it has saved too.

These pictures are named by nothing else in the game, so their handles carried one reference.
The room card let go of one when the Cup changed (from the overlay's "play this in my lobby") and
`assign_handle` destroyed it; the Cup screen then showed the first track stretched over the grid.
The runtime keeps one reference of its own for each picture it uses.

## Not done
- More than 16 saved Cups (the screen shows the first 16), and Cups of other than four tracks.
- Custom Cups outside private rooms (Arcade).
- `run.sh` runs the same picture step as `run.py`; only the Windows build was run.
