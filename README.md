# B4B Crosshair Quality Colors

Source code for the Back 4 Blood "Crosshair Quality Colors" mod and its
standalone color editor.

- `src/` - color editor (C / Win32, no runtime dependencies) and build scripts
- `src/mod/` - builder for `z_CrosshairQualityColors_P.pak` (reads colors from the game's settings file)

## What the mod does

The crosshair takes the color of the quality of the item you are holding
(Broken / Improvised / Uncommon / Standard / Superior / Perfect). Colors are
not baked into the pak: they are read from
`PlayerSettingsGame.sav` -> `colorBlindCustomColorPalette.groupMap` ->
`Quality0..Quality5`, so they can be changed any time without repacking.

The editor (`palette_editor.exe`) writes those six keys. It converts picker
sRGB to linear by default, remembers its window position, and keeps
`.original` / `.bak` backups in the save folder.

## Build the editor

Requirements: MinGW-w64 (gcc + windres).

```
cd src
windres palette_editor.rc -O coff -o palette_editor_res.o
gcc -Os -s -mwindows -municode -static -o palette_editor.exe \
    palette_editor.c palette_editor_res.o -lcomdlg32 -lm -lshell32
```

Self-test (does not touch the real save file):

```
palette_editor.exe --selftest
```

Details: `src/BUILD.txt`.

## Build the crosshair pak

Requirements: Python 3, kismet-analyzer (UAssetAPI-based), repak, B4B usmap
mappings, and `base.json` produced from the master crosshair blueprint with:

```
kismet-analyzer to-json SurvivorCrosshairs_WBP.uasset -m <usmap> > base.json
```

Then:

```
set B4B_USMAP=...\4.25.0-1108676+Staging-GobiBuild-Gobi.usmap
set B4B_BASE_JSON=...\base.json
set KISMET_ANALYZER=...\kismet-analyzer.exe
set REPAK=...\repak_b4b.exe
python src/mod/build_quality_json.py
```

The script serializes the modified widget, reads it back, asserts the Tick
bytecode size (1319 bytes) and every `EX_Context.Offset`, then packs a V9 pak.

Details and gotchas: `src/mod/BUILD.txt` (Map_Find must use
`EX_FinalFunction` + `EX_LocalVariable`; `EX_NameConst` is 13 bytes).

## License

MIT - see `LICENSE`.

Back 4 Blood is a trademark of Turtle Rock Studios / Warner Bros. Games.
This project contains no game assets.
