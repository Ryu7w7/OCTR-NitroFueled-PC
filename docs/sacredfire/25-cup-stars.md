# Cup stars for Very Hard, Extreme and Nightmare

The Arcade cup list shows a star for each difficulty a cup was won on. The port's extra AI
difficulties ([AI_DIFFICULTY.md](../AI_DIFFICULTY.md)) had none. This note covers the game's own
cup records, why they can't hold more difficulties, and how the port adds its own (USA 1.21 image
offsets; EU is 0x10 lower where noted).

## The game's records

- The writer is `CRaceUtilityNodes::confirmFinishRacePositions_VSC` (0x119dab0). It records a cup
  only when all of these hold:
  - the race mode is cup (`COctaneGameManager` `[0x2acde48]` +0xd4c == 6);
  - the client mode is offline (`[0x2ab3cd8]` +0x144 == 8);
  - this is the cup's last race;
  - no cheats are active (+0xda8);
  - there are 8 racers;
  - the first local player leads on cup points.
- The cup index is the cup's position among `CSystemData` (`[0x2ad9c38]`) +0x188's cups, Gem
  cups (+0x38) left out.
- At 0x119e05e the writer reads the difficulty (`call 0xc0a3b0`, return address 0x119e06a),
  clamps it to 2 (Hard), and sets bits `47 + cup * 3 + 0 .. difficulty` in the manager's 128-bit
  field at +0xcf0. The bits are cumulative: a Hard win also sets Medium and Easy.
- Bits 80..82 mean "all cups on Easy / Medium / Hard".
- The save copies the manager's 0xd18 bytes from +0xc whole (`OctanePatchSaveGameData`), and the
  loader clamps to that size. There is no fourth slot per cup, and the other bits belong to other
  records.
- The extra difficulties race as the game's Hard (`runtime_race_options.c` feeds menu index 2), so
  the game records them as Hard.

## The cup list

- `CGuiBehaviorOctaneCupSelectItem` has these fields:
  - +0x10 `_starsComposition`
  - +0x18 / +0x20 / +0x28 the Hard / Easy / Medium stars
  - +0xb0 `_cupData`, an object handle
- Its event handler is 0x127c6b0, in vtable slot 0x27744a8; `runtime_online_mode.c` already wraps
  it for private cups. On a list add, the handler:
  - shows the composition;
  - reads the three bits with 0xfde110 (same cup index as above);
  - hides the stars not won.
- `ui/octane_cupselect.igz` in update2.pak is the copy the game reads. The copies in update.pak
  and the start screen's archive have no stars.
- The item template's `Cup_Stars` composition holds the three stars and three empty placeholders,
  each 44x44 at scale 0.9. They sit on a slanted line at (67,20), (54,57) and (41,94).
- The star materials show bronze, silver and gold textures: the material names and their textures
  don't match, so take the textures from object order.

## What the port does

- **Recording.** `runtime_race_options.c`'s difficulty hook at 0xc0a3b0 checks its return
  address. When it is the writer's call (checked by its bytes, both regions) and the difficulty is
  Hard with an extra profile chosen, it calls `runtime_cup_stars_won()`. That runs after every one
  of the game's own checks, so a cup counts exactly when the game records its Hard star. The best
  extra difficulty per cup goes to `savedata0/ctr_cup_stars.bin`: `CTRCUPS1`, a count, then one
  byte per cup (0, or 1..3).
- **Stars.** `scripts/cup_stars.py` adds three hidden copies of the silver star to `Cup_Stars`:
  - in a second slanted column 42 units to the right of the game's stars;
  - tinted orange, deep red and dark violet;
  - drawn after the game's stars;
  - marked by pivot z 2001..2003.

  It patches the copy the launch already has for update2.pak (a 21:9/32:9 layout's), with
  `override`.
- **Showing.** `runtime_cup_stars.c` wraps vtable slot 0x27744a8, around online mode's wrapper
  when that is installed. After the handler, it shows the marked stars up to the cup's best extra
  difficulty, cumulative like the game's. Stars not won stay hidden; there are no placeholders for
  them.

The list's items are copies of the template, and the added stars come along with them. I checked
this in game (21:9, USA 1.21): all 11 cups showed the extra stars from a test file, and the log
found each item's three stars and the right cup index. Wins on these difficulties from before this
change were recorded as Hard only, so they have no extra star.
