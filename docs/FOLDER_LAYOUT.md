# The portable folder (Windows, since v0.9.10)

```
CTR-NitroFueled-PC-portable\
  Crash™ Team Racing Nitro-Fueled.exe   the launcher
  LEEME.txt
  app\                                  the program: replaced whole by an update
  data\                                 the player's: never touched by an update
```

Linux already keeps the two apart: the AppImage is the program and `~/.local/share/sacredfire` the data folder.

## app\ (the program)

`run.py`, `bin\` (sacredfire.exe and its DLLs), `python\`, `scripts\`, `tools\`, `lang\`, `art\`, `gpu\`, `third_party\`,
`shaders\`, `eos\`, `licenses\`, `patches\` (the patches the port ships), `bbport.default.ini` and `files.txt` (the list of
these files: the ones a new version no longer has are deleted at its first start).

Nothing is written here while playing, apart from Python's bytecode cache. A player who adds FSR 4's model files puts
them in `app\fsr4_shaders\`.

## data\ (the player's)

| | |
|---|---|
| `bbport.ini`, `launcher.ini`, `patches.json` | settings |
| `user\` | saves, trophies, shader cache |
| `mods\` | mod packages (the Mods tab installs here) |
| `patches\` | every patch file in use: the port's copies (kept up to date with the package) and the player's own |
| `content\` | the port's content package and the new tracks, downloaded |
| `mod-state\`, `out\`, `native-shaders\` | prepared files and caches, made again when missing |
| `dlc\`, `backups\`, `logs\`, `last_run*.log` | DLC, save backups, logs |

## For modders

- Mods go in `data\mods\`, which an update never touches.
- Patch files (shadPS4 XML) go in `data\patches\`. A file with the name of one the port ships replaces it, and an
  update leaves it as it is.
- The port's own content (Grand Prix, Miku, Pack Tacho's racer) is a package in `data\content\packs\`. Where a mod
  changes the same file, the port's is used and the mod keeps the rest. A track mod's track lists (in an update archive
  the mod adds) are merged with the port's tracks.
- Two mods that change the same file: the one higher in the Mods page has it (arrows on each card) and the other loses
  only that file. A whole `.pak` is compared with the game's, so only the entries it really changes count. The archives
  of one outfit go together, a mod with executable patches is used whole or not at all, and an add-on (`requires`) goes
  over the mod it needs. The Mods page and the launch log say what each mod lost.

## How a folder from 0.9.9 or earlier becomes this (scripts/data_folder.py)

When a new version is unzipped over an older one, or installed by the older launcher's updater, the new launcher moves
the player's files from the top of the folder into `data\` the first time it starts. It sends the old version's program
folders to the Recycle Bin. A game dump kept beside the port, and any file the launcher does not know, stay where they
are. The new package also carries `bin\VERSION` and an empty `bin\sacredfire.exe` at the top, only so that 0.9.9's
updater accepts it; the new launcher removes them.
