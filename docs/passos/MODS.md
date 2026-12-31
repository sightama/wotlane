# Mods: how to make them

A mod is a folder inside `mods/` (next to the ELF, at the root of the extracted disc the game uses: `<runtime>\discroot\mods\`). It
mirrors the disc tree, and whatever is there takes the place of the disc file. Nothing of the game is changed and nothing goes into the repo.

```
discroot/mods/
  my_mod/
    MON/lizard0_t0004.png      Togera texture as PNG (any resolution)
    MON/lizard0_rtx_t0003.png  Togera portrait in the HUD
    VAG/CITYAMB.VPK            replaced music
    SND/LIZARD_S.BNK           replaced sound bank
  _work/                       the kit's work folders, one per mod (starts with '_': the game does not read it)
    my_mod/                    my_mod's PNGs and WAVs being edited, with its modkit.json
```

Loader rules (`native/wotm_mods.hpp`): a folder that starts with `_` or `.` is disabled; when two mods have the same file, the
last one in alphabetical order wins (you can use `10_base`, `20_extra`); `WOTM_MODS=<folder>` changes the folder and `WOTM_MODS=0` turns
everything off. The log (`logs\live.err.log`) names each file and each texture that came from a mod (`[mods] ...`).

**Project mods** live in `mods/<mod>/` at the repo root and are only original art and configuration (JSON, hand-drawn PNG): Goliath
Prime (`mods/Goliath Prime/`), Cerebulon (`mods/Cerebulon/`) and the "Recompiled" logo of the intro (`mods/recompiled_logo/`).
`mods/_bigmap_trial/` is disabled (its name starts with `_`): renamed without the `_`, it makes CENTRAL a big map (`"bigMap": true`,
no other edit), the city of a big-map world's trial (`docs/investigacoes/2026-12-16/bigmap-trial-stage/README.md`). A big-map patch applies only when
the match asks for it (`WOTM_BIGMAP=1`: a world fight on a city of the server's `--bigmap-stages`); everywhere else, offline and in a
lobby of its own, every game plays the stage's stock version. It stays off by default. `mods/_bigmap_dense/` (also disabled) is the dense CENTRAL of the same trial: 702 copies of
its own buildings and cars, past 1024 Interactives (`tools/bigmap_dense.py` makes it from the user's disc).
`tools/sync_mods.ps1` mirrors each folder of `mods/` to `<runtime>\discroot\mods\` (`run_live.ps1` calls it on every boot and
`setup_runtime.ps1` at install time; `WOTM_RECOMP_DIR` or `.wotm_recomp_dir` say where the runtime is). Only the folders that exist in
the repo are mirrored; the ones that exist only in `discroot\mods\` (yours, `_work`) are left as they are. Without a `mods` folder (with
that exact name: on Windows the path `mods` falls into the disc's `MOD\`, the IRX one) next to the ELF, the game and the launcher read
the repo's `mods/` (`WOTM_REPO`, which `run_live.bat` and the launcher pass). An edited disc texture (a PNG out of
`modkit.py`) is game art and does not go into the repo, except as new art on top (the case of the logo).

## Interface (`tools/modkit_gui.py`, the launcher's "Mod kit" button)

`pythonw tools/modkit_gui.py`, or the **Mod kit** button of `WotM_Launcher.exe`. Needs Python 3 with Pillow (`pip install pillow`). The window is in English.

A mod is a project: at the top, **Mod: [list] [New mod...]** picks the mod (New mod creates the mod's folder and its work folder,
`<mods>/_work/<mod>/`; the name takes only letters, digits, `_` and `-`, starting with a letter or digit). When you pick the mod, its
files that the work folder does not have (a mod made earlier or by hand) are copied into it and show up as edited; Build takes them back.
A file removed from the work folder on purpose does not come back. The picked mod governs Extract, the right-hand list and Build; changing the mod changes the whole
workspace. With no mod, the right-hand list is empty and the buttons tied to it are disabled, with the hint "Pick or create a mod first".

1. **Pick from the disc** (left): monsters by name and costume (Togera › Costume 1, and its sound banks), bosses, stages by the
   game's name, menu and screens, sound banks, music and voice lines. Search field; Ctrl/Shift pick several; double click or "Extract selected".
2. **Edit <mod>'s work folder** (right): one group per disc file ("MON/MONKEY0 (Congar, costume 1)"); after extracting, the
   new group opens and the others close. Thumbnails, size and state ("edited" = changed since extraction). A texture the export could
   not color comes out gray with `_sempaleta` (no palette) in the name; `pack` writes it without the suffix (the game accepts both). Preview
   of the image (with a checkerboard behind the alpha) or the sound's waveform. A sound plays in the window itself on click ("play sounds on click"
   turns that off) or on double click; "Stop" stops it. Double click on a texture opens it in the editor chosen in **Editors...** (one program per
   type, `.png` and `.wav`; empty = the Windows default program; with a `.wav` editor set, double click on a sound opens it there).
   Right click on the list: Play, Open in ..., **Open with...** (picks the program and asks whether it becomes the default), **Replace with...** (only with one file
   selected: replaces it with the file you pick and writes it under the right name; JPG, BMP, TGA etc. become PNG; warns if the aspect ratio
   changes; a sound only accepts WAV), Show in folder, **Revert to original** (only shows up if there are edited files in the selection; on a group,
   reverts its edited files; extracts from the disc again and asks for confirmation first),
   **Save to folder...** (copies the selected files, or the whole group, to a folder) and Remove (the Del key too). Clicking a
   section only selects it: open and play apply only to files picked one by one; on the section, right click saves or removes everything.
3. **Build** (bottom): **Build mod** (the `pack` of the picked mod), **Check mods**, **Open mods folder** and **Open work folder**. The log
   is at the bottom, with a divider you can drag up and down.

The folders (disc and mods), the last mod, the editors, the log height and the last "Save to folder" folder are kept in
`~/.wotm_modkit.json`. Underneath are the same functions as `modkit.py` below.

**Skins through the window.** **New skin...** (in the list header, next to Refresh) opens a dialog: *Monster* (a list with the ten
playable monsters and the known custom monsters; it also accepts a typed id, which counts as a custom monster id: no extracted textures
and a `skin.json` without `base`), *Base costume* (0 to 3, with the portrait of each costume; a costume that is not on the disc is disabled; for a
custom the default is the `costume` from `monster.json`), *Name*, *Id* (derived from the name, editable) and "CPUs may pick this skin". It creates the
`skin.json` in `mods/<mod>/skins/<id>/` and extracts the base costume's textures to the work folder. In the list, the skin is its own
group at the top ("Skin: NAME (monster/id, base N)"); when it is selected, the preview turns into the properties panel (Name, Base, CPUs may pick,
**Save** rewrites the `skin.json`). Right click on the group: **Duplicate skin...** (copies the skin in the mod and in the work folder under the new
id) and **Delete skin**. With a playable monster's costume group selected (e.g. "MON/SHOGUN3"), the header's **Turn into skin...** button (also
on right click) creates the skin with that monster and costume and moves the group's PNGs to its folder, so the original costume stays untouched on Build; if the mod already has
those PNGs packed in `MON/`, the window warns and offers to delete them.

## The kit on the command line (`tools/modkit.py`)

```
python tools/modkit.py export my_mod MON/LIZARD0          # Togera's .TEX and .RTX as PNG, in my_mod's work folder
python tools/modkit.py export my_mod SND/LIZARD_S.BNK VAG/CITYAMB.VPK
  (edit the files in mods/_work/my_mod/)
python tools/modkit.py pack my_mod [--inject]             # takes what changed to mods/my_mod/
python tools/modkit.py check [my_mod]                     # checks the mods' names, sizes and texIds and the conflicts between them
python tools/modkit.py revert my_mod MON/lizard0_t0004.png   # returns a work folder file to the disc original
```

- A mod is a project: the work folder is `<mods>/_work/<mod>/`, with its `modkit.json`, and the `pack` of one mod never takes what
  was edited for another. `--work <folder>` changes the work folder.
- Reads the repo's extracted disc (`disc/`, or `--disc`/`WOTM_DISC`) and writes to the runtime's mods (`.wotm_recomp_dir` + `discroot\mods`,
  or `--mods`). Wildcards work (`MON/LIZARD*`); without an extension it takes `.TEX` and `.RTX`.
- `pack` only takes what changed since the export (sha1 in `_work/<mod>/modkit.json`). Exporting again does not overwrite what was already edited.
- `check` ignores `_work`. Each file, PNG, skin or monster line is marked "(overrides X)" or "(overridden by Y)" when another
  enabled mod has the same key, and the output ends with the section "conflicts between enabled mods": one line per repeated key (PNG
  by stem/rtx/texId, file by path, skin by `monster/id`, custom monster by id) with the mods and which one wins (the last in
  alphabetical order). `check <mod>` shows only the conflicts that involve that mod. It also warns about a skin whose `monster` is neither
  playable nor a known custom.

| On the disc | In the work folder | `pack` writes |
|---|---|---|
| `.TEX` | `<file>_tNNNN.png` (one per texture) | the PNG as is |
| `.RTX` | `<file>_rtx_tNNNN.png` (portraits, screens, fonts) | the PNG as is |
| `.VPK` / `.VAG` | `<file>.wav` | `.VPK`/`.VAG` (same rate and volumes as the original) |
| `.BNK` | `<bank>_sNNN.wav` (one per sound with a sample) | the bank with all the edited sounds replaced (a sample that another sound also uses: the edited one gets its own copy and the other keeps the original) |
| others | copy | copy |

## Textures as PNG

- The game still loads the `.TEX`/`.RTX` from the disc; the native drawing swaps the image at draw time
  (`native/wotm_texmods.hpp`). That is why the PNG can have **any resolution** (HD textures): object UVs are normalized, and the
  screen quads (bar portraits, font) scale the region by the ratio between the PNG and the original texture. Keep the
  original's aspect ratio (`check` warns).
- It works in any folder of the mod (the file name is enough) and for every palette that uses the texture.
- Such a PNG (outside `skins/`, `monsters/`, `stages/`, `levels/` and `props/`, which the game reads another way) never reaches the
  simulation: it is left out of the mods digest and takes no fake disc sectors, so players with different texture mods can play online
  together (`docs/ONLINE.md`).
- Alpha: the PNG uses the same scale as the original texture, the way the export writes it. Most of the game's textures go from 0 to 0xFF
  (double the GS's opaque 0x80); in those the PNG's alpha is taken raw, 255 = 0xFF, and the log says "raw alpha, 255 = 0xFF". In the ones that
  stop at 0x80, 255 = 0x80 (the rest / 2). In practice: 255 is the opaque the game uses, and the export and `pack --inject` round-trip without losing anything.
  This matters for textures like the title logo (SHELL t140/t141), which the game draws with the vertex at half opacity, counting
  on the 0xFF. A semi-transparent PNG from an old version of the kit may come out more opaque: export again. Textures without alpha in the game
  (TEX0.TCC = 0) ignore the PNG's alpha.
- An image split across several textures (the title logo is two 256 × 256 side by side, upside down): scale the whole image
  once and cut exactly in the middle, with no overlap; cuts made by hand with a margin repeat a piece at the seam.
- Particles (fire, sparks, explosions, debris, pedestrians, lens flare): their textures live in the stage's `.TEX` (in Midtown
  Park, `central_t0004` to `t0059` and `t0289`), so the PNG goes under the stage's name and applies only there; to replace one in all of them,
  one PNG per stage. Particle UVs are also normalized: any resolution works. Photo of the fire in green at double resolution:
  `docs/screenshots/2026-10-25/2026-10-25_mods_png_particulas.png`.
  - In Midtown Park: explosion = `t0008` to `t0039` (32 frames of 64 × 64); electric arc (Kineticlops' beam, Robo-47's dome)
    = `t0057` (128 × 64); pedestrians = `t0289` (128 × 128 sheet, figures of ~8 × 16, upside down).
  - The size on screen comes from the game's effect, not from the PNG: a bigger PNG only has more pixels in the same quad. Upscaling (Real-ESRGAN
    and the like) only shows when the particle is larger on screen than the original texture. On the beam and the explosion seen in a fight
    it is not noticeable (`docs/screenshots/2026-10-25/2026-10-25_mods_png_raio_sem_e_com_upscale.png`); on pedestrians up close it is,
    but the models invent shape where the original has few pixels
    (`docs/screenshots/2026-10-25/2026-10-25_mods_png_pedestres_upscale.png`,
    `docs/screenshots/2026-10-25/2026-10-25_pedestres_folha_original_e_animesharp.png`). For smaller or sharper particles,
    redraw: a smaller drawing in the center, with more transparent border, shows up smaller.
- It does not apply to the composited dust/smoke (the game builds it in VRAM every frame) nor to the emulated GS's image
  in `ps2EntryRunner` (the reference of the VU1 check; its window uses the PNG). For that one, `pack --inject` also rewrites the mod's `.TEX`/`.RTX` when the PNG has the
  original size (the colors go into the current palette).
- How the native layer finds the file: the upload packet of `texInfo[texId]` is inside the `.TEX` (or `.RTX`) loaded at
  `fileStatus.texAddr[i]` (`resAddr[i]`); the offset inside it gives the disc texId, and the name is `fileStatus.names[i]`. The
  resident ones (T8H/T4HL/T4HH) come through the DBP, as in `decodeResident`.

## Skins (extra costumes, without replacing any)

A skin is a folder in `mods/<mod>/skins/<folder>/` with a `skin.json`:

```json
{ "monster": "ultra-v", "id": "roxo", "name": "PURPLE ULTRA V", "base": 3, "ai": true }
```

- `monster`: the playable monster's name (`congar`, `robo-47`, `togera`, `ultra-v`, `preytor`, `kineticlops`, `magmo`, `raptros`,
  `agamo`, `zorgulon`), the file prefix (`SHOGUN`) or the `id` of a custom monster (`moddedtogera`; see "Custom monsters"). A
  custom's skin only shows up in that custom's list, never in the base monster's column nor in the AI draw; without `base`, the `costume`
  from `monster.json` applies.
- `id`: lowercase letters, digits and `_` (without it, the folder name). The save stores `"ultra-v/roxo"`. An id that starts with a
  digit can't be picked through `WOTM_MATCH` or the online lobby (`<monster>:<skin id>`: a leading digit reads as a disc costume).
- `name`: what the select screen shows. `base`: the disc costume (0 to 3) that supplies whatever the folder does not bring, and the costume's sounds.
  `ai`: whether randomly drawn AIs can use it (default no).
- `narrator`: `narrator/<name>.mp3` spoken when the skin is confirmed (solo and 3-4 player select screens); without it, the custom's
  `narrator` (for a custom's skin), then the monster's.
- `fireColor` and `shotColor`: `"#RRGGBB"`, as in `monster.json` (below); a skin's own wins over its custom's.
- A mod skin is always unlocked: it does not go through the unlock screen.
- What goes in the folder, from simplest to most complete:
  - **PNGs only**: model and textures of the base costume; the PNGs replace the textures. Named like the base costume's export
    (`shogun3_t0010.png`, `shogun3_rtx_t0011.png`) or just `t0010.png`/`rtx_t0011.png`. They apply **only to the skin**: the real costume 3
    keeps its own texture, even in the same fight.
  - **`.TEX` and/or `.RTX`** (any name, going by the extension): its own textures, with the same texIds as the base (`modkit pack --inject`
    writes them this way).
  - **`.NGP` + `.PTR`** (always both): its own model, with the same skeleton and animations as costume 0.
- The game sees each skin as one more costume of the monster (`MON/SHOGUN4.*`, `SHOGUN5.*`...; numbers assigned on each boot, in
  mod/id order). Same monster and id in two mods: the last in alphabetical order wins. The log says what got in:
  `[mods] skin ultra-v/roxo ("PURPLE ULTRA V", my_mod) = costume 4 (SHOGUN4); base 3, 2 png`.
- In the menu (the native select screen of screens 3, 6, 7 (2-player minigames), 18 and 19 and of the 3- and 4-player one): up/down goes through the
  disc costumes and then through the monster's skins, always unlocked, and more than one player can pick the same one. Through `WOTM_MATCH` too
  (`WOTM_MATCH=4:roxo,...`) and through the launcher (each monster's skin box lists its mod skins). The 3D model on the select screen and in the save list shows the skin's PNGs.
- In the fight the skin uses the sounds of the `base` costume (Preytor base 1 and Agamo base 3 have their own sounds). Log:
  `[mods] skin ultra-v/roxo (costume 4) in the fight with the sounds of costume 3`.
- **Save:** the adventure stores the skin by name (`"costume": "ultra-v/roxo"`; the disc costumes stay as 0 to 3). Without the mod, the slot
  loads with costume 0 (log `[wotm] save: costume ... not found (missing mod?); using costume 0`, and "skin missing" in the save list);
  saving the same adventure keeps the name, and the skin comes back when the mod comes back.
- **Randomly drawn AIs** (endurance): with `"ai": true`, the skin enters the draw for that monster's AI costume, along with the costume the
  game would pick (log `[mods] AI N drew skin ...`). The adventure's AIs keep the game's costumes.
- **Kit:** `python tools/modkit.py skin new <mod> <monster> <id> [--base N] [--name "GREEN TOGERA"] [--ai]` creates the `skin.json` and exports the
  base costume's textures to `mods/_work/<mod>/skins/<id>/`; edit the PNGs and run `modkit.py pack <mod>`: only the edited ones go to the
  skin's folder. `<monster>` can also be a custom monster's id: if the kit finds its `monster.json` (in the repo's `mods/` or in the
  mods folder), it exports the base type's textures in the custom's `costume` (or in `--base`), and the `skin.json` comes out without `base` when
  `--base` is not given. An unknown id creates only the `skin.json`, with a warning.
  In the window, the same through **New skin...**, the skin's properties panel and **Turn into skin...** (section "Interface").
- **In game:** CREATE on the 1 player modes screen makes a recolor skin of any disc costume and writes it to
  `mods/Creator/skins/<id>/` (NATIVO.md, "Runtime: character creator"); it is the same folder format, so the kit opens it and
  the folder can be shared by copying it. The kit's PNG name pattern (`PNG_RE` in `tools/modkit.py`) expects a costume prefix
  before `_t`, so it handles the creator's bare `t0004.png`/`rtx_t0011.png` only partly: they come into the work folder without
  their size, they pack unchanged, and **Revert to original** cannot find their disc source.
- Not yet: elimination. In it the game loads costume 0 of every monster only once and the
  players switch monsters between rounds without reloading: picking a costume there requires changing the load, not just the screen.

Example (`WOTM_MATCH=4:roxo,4:3,1`, AI): the skin with the recolored PNG comes out green and costume 3 next to it stays purple;
a skin with only a `skin.json` (`togera/demonio`, base 3) loads costume 3's model. Photo:
`docs/screenshots/2026-10-23/2026-10-23_skin_mod_png_so_na_skin.png`.

## Custom monsters (one more monster on the select screen)

Custom monsters are experimental: the owner's mods for their own game, with no guarantee that everything works (Goliath has no
climbing animations nor AI outside its own stage). A custom monster is a folder in `mods/<mod>/monsters/<folder>/` with a `monster.json`. It uses the code of a game type (`base`) and
that type's model and files, or its own (`files`, below). The first one is Goliath Prime (`mods/Goliath Prime/monsters/goliath/monster.json`, in the repo):

```json
{ "id": "goliath", "name": "GOLIATH PRIME", "base": "assboss", "costume": 1,
  "camera": { "from": "togera", "scale": 200 }, "narrator": "goliathprime",
  "portrait": "goliathprime.png" }
```

- `id`: lowercase letters, digits and `_` (without it, the folder name). It is what `WOTM_MATCH` accepts (`WOTM_MATCH=goliath,3,1`).
- `name`: what the select screen and the HUD show. The HUD has 11 letters: it uses the last word that fits, in lowercase ("goliath").
- `base`: the game type, by name or prefix: the ten playable ones (`togera`, `LIZARD`...) or a boss that is a `Monster` (`kCustomBases`,
  `native/wotm_mods.hpp`): `assboss` (13, Goliath), `jelly` (14, Cerebulon's second phase) and `final` (15, Cerebulon, the last
  phase). A custom with a playable base runs that monster's code and AI; only Goliath has been tested (to change only the look, use
  a skin).
- `costume`: the disc costume (`ASSBOSS1`; `ASSBOSS0` is a prototype with half the animations and the small portrait; `JELLY0` and
  `FINAL0` only have costume 0).
- `files`: `true` (the `files` subfolder) or a subfolder's name with the custom's own files. It becomes a mod costume of the custom's own
  (4 and up, like an implicit skin: `[mods] skin <id>/<id> ... = costume 4`), the default one; `costume` stays the disc costume that
  supplies what the folder lacks and the base of the custom's skins. What the folder can bring:
  - `.NGP`+`.PTR` (together), `.TEX`, `.RTX`, PNGs: the model and textures, as in a skin.
  - a `.CHR` (the fight numbers: speed, damage, camera...): served as `RST/C_<ID>.CHR` and read instead of the type's when a monster
    in one of the custom's costumes is set up (`charreset::setCharacter`).
  - `.AIC` files (the AI's numbers): one whose name ends in `0`, `1` or `2` is that difficulty's, one without a digit serves the
    others; a difficulty with neither takes another's. Served as `RST/C_<ID><difficulty>.AIC`, also in the adventure (the custom has
    no per-stage `.AIC`).
  - a `.BNK`: its own sound bank, with the sound numbers of its type's bank (`LIZARD_S.BNK` for a Togera base). Everything that
    monster plays from its type's bank (moves, cries, footsteps, its projectiles and Preytor's bugs) comes from it, while a game monster
    of the same type in the same fight keeps the game's; the narrator's MONSTER CRY plays its cry from it too. A `.BNK` whose name starts
    with `GENAM` (`GENAMB_S.BNK`) is its own common bank instead: the sounds it plays from the shared bank (sprint, ram, drag). The
    banks are loaded once at boot and kept, at most 6 in all mods: in order of custom id, its sound bank then its common bank, the
    7th and on are refused at boot (`[mods] monster <id>: sound bank <file> refused: room for 6 custom sound banks (...)`) and that
    monster uses the game's. That order also gives each bank its handle, so it is the same on every PC. Their sounds are game state (rollback, online), so every player needs the same mod, which the
    mods digest already requires. A thin spectator does not hear them.
  Logs: `[mods] monster <id>: .CHR <file>, .AIC 0 <file>, ... , sound bank <file>, common bank <file> (RST/C_<ID>)` and
  `[snd] <id>: own sound bank <file> as handle 0x5000000N` at boot, then in the fight
  `[custom] <id>: own .CHR (C_<ID> instead of <type>)` and `[custom] <id>: own .AIC (rst/C_<ID>1.aic instead of rst/<type>1.aic)`.
  The costume is read from the name of the model file the monster loaded, so it works with any number of monsters (in a fight of more
  than 8, from `wotm_bigfight.hpp`'s 32-file table). A missing folder is logged and the disc costume is used.
- `camera`: another monster's camera (`from`, by the game's name) with the distances scaled (`scale` in %, 10 to 1000; the port's JSON
  only reads integers). The game never used `ASSBOSS.CHR` (in the adventure the camera is the stage's), and it leaves the camera on top of the
  monster, and the one from `JELLY.CHR` ends up between Jelly's legs; Togera's at 2x (Goliath) and 3x (Jelly) behaves like a regular
  monster's. The one from `FINAL.CHR` already works. The port reads the camera from the `from` monster's `.CHR` (from `mods/` or from the disc) and puts it on the monster on every
  POV change (log `[custom] jelly: camera from RST/LIZARD.CHR, distances x3.00 (POV 0: ...)`).
- `narrator`: `narrator/<name>.mp3`, spoken on confirmation (empty = the type's).
- `fireColor`: `"#RRGGBB"`. Togera's fire effects this monster makes (breath, its hit and sparks, the fireball's flash and hit, the
  special's hit, crowd control) take that color with the same brightness; the white core stays white. Only the drawing changes: the
  effects themselves are the game's. Log: `[custom] fire: preset <n> in color #RRGGBB`. Skins of the custom without their own take it.
- `shotColor`: `"#RRGGBB"`. The type's standard shot (the Weapon of `Monster::m_shotType`, Ultra-V's energy shot) in that color: the
  point light it carries and its body (through the shot's `colorQuad`, which is game state: every player needs the same mod, as the
  mods digest requires), and every effect its explosion makes. Logs: `[custom] shot: light and body in color #RRGGBB`,
  `[custom] shot: preset <n> in color #RRGGBB`. Thin spectators get the particles' colors with the scene (`FxSystem::tint` in the stream).
- `costumeName`: its own costume's name in the select screen's costume list (with `files`; without it, "FROM MOD <mod>").
- `logo`: a 2:1 PNG with the monster's name drawn in (like the game's 256x128 logos; larger is fine, it gets mipmaps), in the monster's
  folder or the mod root. It is drawn where the game draws a monster's logo: under the model on the select screen and left of the save
  list. Without it a custom shows its name in text, never its base type's logo, and a save row reads "<Name> at <stage>" with the
  custom's name.
- `specialRoar`: `true` makes its special start with its cry (`MonsterSound::playSignatureSound`, the entry cinema's sound; from its own
  bank when it has one). Log: `[custom] <id>: cry on the special`.
- `special`: another type's special move (`"special": "congar"`: Congar's roar on a Togera body), by the game's name like `base`. It
  plays the custom's own animations 160 to 162, and type checks inside the move follow the base type (the fire only sets things alight
  on a Raptros). Specials that need a model only their owner's file has are refused at boot with the reason: Ultra-V (hook ball),
  Preytor (bugs), Magmo (lava rocks), Agamo (head), Zorgulon (disc) and Goliath (cannon shells), and Robo-47 unless its parts are in
  the custom's own files (below). A custom with Jelly's or Cerebulon's shock fires it with the buttons and aims it like a playable
  Jelly. Needs `files` (the costume tells the custom from the game's monster of the same type). Log: `[custom] <id>: <type>'s special`.
  - **Robo-47's special** (the homing missile) works on a custom whose own model (`<PREFIX>0.NGP` with its `.PTR`, `.TEX` and `.RTX` in
    `files`) carries Robo-47's missile, shock dome and locked reticle: `python3 tools/ngpgraft.py <files folder> robo-47` copies them
    from your ISO (`--iso`, default the one `sh tools/setup_runtime.sh` recorded; `--disc` for an extracted folder) under ids the game
    ignores (missile 4005 as 0x4105, dome SpecFxAnim 0x11FF as 0x127F), so a Robo-47 in the same fight keeps its own. Running it again
    changes nothing. The port registers the copies for that custom only. Logs: `[mods] monster <...>: robo-47's special with the parts
    in its own files`, `[custom] copied SpecFxAnim 0x127f (of 0x11ff) registered for dup <n>` and
    `[custom] <id>: the special's projectile 13 with its own model (node 0x4105)`.
  - A `.BNK` in `files` named after the special's owner (`ROBOT_S.BNK`) is the special's own bank: the sounds the special plays from
    that type's bank come from it, since the game's is only loaded with that monster in the fight. It counts as one of the 6 banks.
- `rootTurn`: `{"<animation>": [degrees...]}`: how far the monster turns during one of its animations, one entry per frame, cumulative
  from the first (positive toward +x, like the game's heading). For animations made without the body's turn (a tail swipe that spins
  the whole character): the game turns the monster by the curve as the animation plays, and it ends facing that way. Animation ids 1
  to 299, at least 2 entries; up to 8 turning animations at once. Log: `[custom] <id>: rootTurn turns the monster`.
- `fallBlend`: frames (0 to 120) over which the jump's rise pose (animation 33) fades after the peak, so the fall (34) shows whole; 0
  cuts it. Without it the game keeps the rise pose over the fall, weighted by the vertical speed, which looks wrong when the two poses
  differ.
- `landOnTouch`: `true` hides the landing pose (35) while still in the air and shows it whole on touchdown, instead of a pose bracing
  for the landing near the ground. `rootTurn`, `fallBlend` and `landOnTouch` keep a row of state per monster
  (`native/wotm_custommoves.hpp`) in every rollback snapshot.
- `kind`: the port's own rules for the monster. Only `"mecha"` (section "Mecha" below), which needs `"base": "jelly"` and its own
  `files`; any other value, or a mecha without them, is refused with a `[mods]` line.
- `ai`: whether a CPU can use it (default no); without it the select screen shows "PLAYERS ONLY" in the CPU's frame. With `"ai": true` the CPU can
  pick it in the select screen's CUSTOM slot; the launcher only offers customs to the player. A custom with a playable base fights as a CPU
  (`WOTM_MATCH=1,moddedtogera,1`, with `"base": "togera"`: it walks, attacks, breathes fire and loses the round like a Togera), and so do Jelly and
  Cerebulon (`WOTM_MATCH=1,cerebulon,1`: the game's regular AI, the same one that moves Cerebulon in the final stage). Goliath does not: its AI
  (`Ai::updateAssBoss`) needs the points of its own stage, and as a CPU (`WOTM_MATCH=3,goliath,1`) it loads but does not show up in the fight.
- **On the select screen** (screens 3, 6, 7, 18 and 19 and the 3- and 4-player one, outside elimination): the CUSTOM slot of the monster bar. X opens the list of customs inside the
  player's frame (name, mod, how many skins; in a CPU frame, "PLAYERS ONLY" on those without `"ai"`): up and down scroll, X picks, triangle
  closes. Once one is picked, the frame shows the monster like the game's own: up and down change costume (the `costume` from `monster.json` and the
  custom's skins, in gold), X confirms, triangle goes back to the closed slot. With the list open, left and right do not leave the
  slot. On the game's screens, on confirmation the game's cursor stays on the column the frame came from, which stands in for it (that column's spot
  is not taken). On the 3- and 4-player one (`customStep` in `wotm_padsel.inc`) the choice is entirely ours: the custom's type goes to the frame's
  `m_monsterSel` and the costume to the frame's costume (players 3 and 4 through `wotmMultiSetCostume`, CPUs in `m_costume[2 + c]`).
- **Launcher:** the customs show up in "Your monster", after Random (only for the player).
- **What the port does for Goliath** (`native/runtime/wotm_custom.inc`): it is visible and controllable with AIs in the fight
  (`SetAIMonster` turned it off), takes damage from them (`takeHit` only accepted hits from player 1), loads the boss's sound bank outside
  the adventure and puts the name in the HUD. Also: X+Square does the boss's spin (`StateTopSpin`, in place of the regular monsters'
  `StateCrowdControl`; the full hit applies against the nearest AI), the turret no longer follows the enemy all the time (the boss's "look" turns the
  whole torso; with lock-on it aims) and the dart (impale) becomes a regular hit on anyone without the impaled animations (otherwise
  it froze). Investigations (closed): `git show 18bb1d2:docs/investigacoes/2026-10-23/goliath_topspin.md`, `goliath_lockon.md`, `goliath_impale.md`.
- **HUD portrait:** the one in `ASSBOSS1.RTX` (texId 6) is a placeholder, with Congar's face. `"portrait": "goliathprime.png"` (in the
  monster's folder or at the mod root; 128 × 64 or larger with the same aspect ratio, e.g. 512 × 256) replaces the portrait image of the custom's costume
  (`"portraitTex"`: the texId in the `.RTX`; default 6 for `ASSBOSS1`). It also applies to the adventure's boss, which uses the same file.
  Log: `[mods] ASSBOSS1.RTX t6 <- Goliath Prime/goliathprime.png`.
- Not yet: animations that ASSBOSS does not have (climbing, some blocks and counters; `18bb1d2:docs/investigacoes/2026-10-23/goliath_codigo.md`,
  section 3) make the game hold the previous pose; elimination and minigames have not been tested with it; the adventure save does not store
  customs (the adventure does not offer the slot).

### Cerebulon (the `mods/Cerebulon/` mod, in the repo)
The two phases of the final boss that are `Monster`s: `jelly` ("JELLY", base `jelly`, Togera's camera at 3x) and `cerebulon` ("CEREBULON",
base `final`), both with `"ai": true` and the `cerebulon` narrator. The first phase, the Mecha, is a piece of the final stage
(`FinalBoss::updateMecha`), not a `Monster`; `tools/mechamon.py` builds it as a monster from your disc (section "Mecha" below).
- **What the port does for them** (`wotm_custom.inc`): visible and controllable with AIs (`SetAIMonster` turned off types 0x1C0 and
  0x1E0 and counted them as AI), also visible as CPUs outside the adventure, the `Final_s.bnk` sound bank outside the final stage and the name in the
  HUD ("JELLY WINS", "CEREBULON CRUSHED").
- **How the game treats them** (from the retail code, they apply to the player): Jelly has no rage (`Monster.cpp`, rage), does not grab nor get grabbed
  (`Grapple.cpp`) and Cerebulon does not pick up the special item (`PowerUps.cpp`). The hits, jump and throws come from the animations of
  `JELLY0`/`FINAL0`.
- **Jelly's shock** (`StateUltraTazer`, its special): **Triangle + Circle** (the regular monsters' special combination
  in control type A), with the special available. The game's `transitionOK`
  asks for no button (in the final stage the `FinalBoss::updateJelly` script decides), and with Jelly as a player the shock went off
  by itself; the port only lets it start with both buttons held on the player's pad. The shock spends the special, and a player Jelly
  picks up the special item like a regular monster (retail refuses it to types 0x1C0/0x1E0). CPU Jelly: as in retail.
  **Target:** `StateUltraTazer::update` aims at `game->m_monsters[0]` (in the final stage, the player), with no distance limit; with
  Jelly as a player, during the shock that target is the nearest living enemy (any active monster, player or CPU). The shock only
  starts with an enemy within 1200 (Jelly is huge: in a fight the enemy stays at ~700–1100) and ends if none stays within 1500.
  Log: `[custom] Jelly: shock target type 1 at 787`, `[custom] Jelly: shock (Triangle+Circle)`, or
  `[custom] Jelly: shock with no enemy within 1200 (nearest at 1250)`.
- The HUD portrait stays gray (no `"portrait"`).

Example: the select screen of screen 6 (1 player against CPU), CUSTOM → GOLIATH PRIME, the CPU refused in the slot,
a fight in Midtown Park with camera, sound and name. Photo: `docs/screenshots/2026-10-23/2026-10-23_selecao_casa_custom_goliath.png`.

### Mecha (a mod `tools/mechamon.py` writes from your disc)
The robot of the final boss's first phase as a Jelly-based monster (`"base": "jelly"`, `"files": true`, `"kind": "mecha"`, Togera's
camera at 3.5x, `"ai": true`, the `cerebulon` narrator). Its files are modified game files, so the repo has none of it:
`python3 tools/mechamon.py <runtime>/discroot/mods` (or `--iso <iso>`, `--disc <dir>`) writes the mod `Mecha/monsters/mecha/`
(`monster.json` and `files/MECHA.NGP`, `.PTR`, `.TEX`, `.RTX`) there, where `tools/sync_mods.sh` leaves it alone. It refuses the repo's
`mods/`: every file of a repo mod ships with the browser build. Ported from Yan Moura's upstream Mecha.
- **What `mechamon.py` does:** `MON/JELLY0` is the template (shadow, reticle, `COLL_GRID`), and root 0 points to the Mecha instance
  copied from `LVL/CAPITOL.NGP`. The main instance becomes type 0x1C0, the shield 0x1D8 and the beam 0x1D9. The laser emitter (0x27AA)
  becomes locator 0x80B, and claw tips become 0x802/0x803/0x808. The animations are renumbered to the ones `Monster` asks for
  (`ANIM_MAP`: walk, recoil, the special 160/161/162, death 120; the turret's turn and tilt, the boss's 11 and 12, become 290 and 291).
  The textures of `CAPITOL.TEX` go to the end of `JELLY0.TEX`.
- **Shield** (like `FinalBoss::updateMecha`): it starts raising, and while it is up the Mecha takes 1/4 of the damage. After each shot
  it drops for 240 frames (full damage, no laser) and comes back up.
- **Laser** (its only special; always available with the shield up): a player fires it with **Triangle + Circle**; a CPU fires it
  whenever the game's `transitionOK` lets it. It uses Jelly's `StateUltraTazer` as the animation and timing script (charge, 180 frames
  of burst, shut down). During the burst the beam is the boss's: from the mouth (0x80B) up to 4000 toward the aim (`hdLosCSTest`). A
  monster hit takes 0.4 per frame (`takeDamage` credited to the Mecha) and is pushed; buildings and objects add up in its own
  `HurtHistory` and take a 5.01 hit every 5 (`dispatchHit`); sparks at the point (from the game's own random numbers). The turret turns
  and tilts toward the aim (blends of animations 290 and 291) and the beam stretches to the point. In a fight of more than 16 monsters
  the beam hits every slot.
- **Aim** (`native/runtime/wotm_mechacam.inc`): a player aims through the **turret camera**. From the charge to the shut down their view
  sits 220 above the mouth on the aim's side of the body, looking along the aim, with a reticle in the center (one view only: not in
  split screen; it stays under HIDE HUD). Both analog sticks and the mouse turn the aim (the CAMERA tab's sensitivity and inverted axis);
  the sticks reach the game zeroed, so the Mecha stands still, and the orbit camera leaves the mouse alone. The beam goes from the
  camera's eye along the aim to the first obstacle past the mouth, so the screen's center is where it lands. The camera eases in and out
  in 12 frames. The aim comes only from the player's input (the GamePad, and with the fixed step the mouse and the settings that travel
  in it), so every PC aims a player's laser alike. A CPU aims at the nearest enemy's chest (straight ahead with nobody).
- **Sounds:** the boss's (`FinalBossSound`, `Final_s.bnk`): charge, the laser loop, the impact loop on the monster hit (`Monster+0x1A84`,
  like the boss) and the shield going down and up. The loops are turned off by hand at the end of the burst.
- **Memory and rollback** (`native/wotm_mecha.hpp`): the game structures the game's functions hold (6 `_animHandle`, 2 `AnimBlend`,
  the `HurtHistory` and the `FinalBossSound`, 0x1C0 per Mecha, and 0x80 of scratch) sit at `kLayoutTop - 0xD00` (`NATIVO.md`, the
  top-of-RAM slots); the shield's, turret's, aim's and turret camera's state is the `custom: mechas` rollback piece. Two Mechas per
  fight get the shield and laser; a third fights as Jelly.
- It does not jump. Test without a controller: `WOTM_MATCH=mecha,1,1 WOTM_MECHATEST=1` (the player's Mecha fires whenever its shield
  allows and the aim sweeps by itself; `WOTM_ORBITMOUSE` adds mouse motion); `WOTM_AIVSAI=1` for CPU against CPU. Log:
  `[custom] Mecha (dup 0): shield, laser and turret found`, `[custom] Mecha: turret camera (player 1, aim -126 degrees, 30 down)`,
  `[custom] Mecha: shield down (240 frames of full damage); burst: 180 frames on a monster (-72.0 health), 0 on objects`.

## Level patches (move, turn, delete and copy stage objects)

`mods/<mod>/levels/<STAGE>.json` (the stage's file name: `CENTRAL`, `VEGAS`, `TOKYO`...) changes the stage when it loads. This is the
stage format the fork uses (upstream's, #10); `stages/<id>/stage.json` below gets no new features. Each entry names an object by its
handle, the `TRANSLATE`/`ROTATE` that `python tools/lvl.py objects <STAGE>` prints in the `handle` column, and repeats its position
(`from`, the `pos` column), so a patch made for another `.NGP` does nothing:
```json
{
  "objects": [
    {"handle": "0xB18310", "from": [697.7, 972.2, 0.5], "pos": [1098.2, 664.1, 0.5],
     "copies": [{"pos": [845.9, 1003.2, 0.5], "heading": 90.0}]},
    {"handle": "0xB31DC0", "from": [663.0, 742.6, 0.5], "heading": 45.0},
    {"handle": "0xB8A410", "from": [1044.6, 448.2, -0.8], "delete": true}
  ]
}
```
- `pos`: the new world position of the handle (not of the building's center: the handle is often off to a side). `heading`: the world
  heading in degrees, about the handle. `delete`: the object leaves the stage (drawing, collision, registration). `copies`: new copies,
  each with `pos` and an optional `heading`; each copy has its own copy of every part that changes when the object breaks
  (destructibles, switches, smoke emitters, animated parts) and shares the meshes with the original, so it breaks and smokes on its own
  and gets its own collision.
- `hp` (a whole number, 1 to 32767; on an entry and on each copy): the hit points of a building. Every destructible of the object goes to
  hit point class 0 with that many and keeps the minimum damage it had. The disc's classes are 10, 50, 100, 150, 250 and 3000.
- `scale` (0.1 to 8; on an entry and on each copy): the object grows or shrinks about its handle; the drawing and the collision both
  follow. Refused for a pickup, for an object with a part that moves on its own below the handle, and for one with a camera trigger.
- `traffic` (`true` or `false`; on an entry and on each copy): for a car pickup (types 2, 3, 15 and 26), a car that drives the stage's
  streets or one parked until a monster picks it up.
- `names` (`{"<handle>": "Hotel"}`, beside `objects`) and `name` in a copy: labels for the level editor; the game ignores them.
- A copy takes its entry's `hp`, `scale` and `traffic` unless it names its own. Copies cost arena bytes (4 MB for the whole patch) and
  slots in the game's table of breakable objects (1024); an entry whose copies do not fit is skipped before anything is written. A
  deleted object gives its slots back, so copies after it can take them. The log prints the table's use after the entries
  (`interactives: 348 of 1024 before the patch, 358 after (...)`) and, with props, the total that counts the destructible props too
  (`interactives: 926 of 1024 with the props (568 destructible props, one slot each)`).
- Every pickup (car, tank, crate...) also takes one of the game's 1024 scene objects when the stage loads, the pool the monsters
  (7.6 each), the HUD and what a fight makes (debris, thrown cars, weapons) share. The log counts them (`pickups: 115 before the
  patch, 797 after (...)`). What each stock stage leaves free at a fight's first frame with 16 monsters, and the most a fight on it
  takes after that, is measured in `native/wotm_scene_objects.hpp`; a stage's reserve is that peak rounded up to 50, never more than
  the stock stage leaves free, so a stock stage never warns. At the fight's first frame the game checks what is left, and when a
  fight would run short (less than the stage's reserve, or a monster with none: it is not drawn and nothing hits it, named first)
  it logs one `[levels]` line naming the map, its monsters, what is left, what a fight on that stage takes and about how many
  pickups to remove. It only warns: the fight goes on. `python tools/lvl.py patch` prints the same check as an `error:` line from
  an estimate (the stock stage's room less each pickup added and 7.6 per monster past 16, for 30 monsters with `bigMap`, 16
  without), which says how many monsters it counted for.
- Objects that sit on a building (roof tanks, items on its sidewalk) are pickups of their own: move or delete them in the same patch.
- Traffic and pedestrians follow their own paths, never the collision, so the patch cuts those paths around each collision box in its
  new place: a vehicle link whose lane crosses a box is removed both ways, and a pedestrian segment keeps its free parts. A box
  whose leaf is a triangle mesh (`POLY_COLL`: a prop's `coll_*` mesh, and every stock building's collision) cuts by its triangles
  instead: a lane point is blocked where the mesh's floor passes 40 to 100 units above it (a hill, a deck low overhead) or where
  the point is inside its walls (triangles steeper than about 76 degrees reaching into that band, closed around the point). Flat
  ground, a gentle slope and a bridge deck over the lane cut nothing; a building cuts. A mesh past 65536 triangles, with a
  coordinate past 1e6 or a triangle over 256 cells of 128 units, keeps the box rule. `lvl.py` and the game use the same rule.
- `peds` (beside `objects`): the stage's pedestrians.
  ```json
  "peds": {
    "segments": [{"a": [-300, 0, 0], "b": [300, 0, 0], "width": 5}],
    "groups": [{"handle": "0xA00640", "from": [487.0, -50.0, 0.0], "pos": [480, 100, 0], "count": 30},
               {"handle": "0xA00670", "from": [-29.6, -350.0, 0.0], "delete": true},
               {"pos": [470, -200, 0], "count": 40}]
  }
  ```
  `segments` replaces the stage's pedestrian net (`.PED`) with these sidewalks, at most 127 (`a` and `b` are the ends, `width` 1..255,
  the lane is `width * 10` to each side). A group with `handle` and `from` (`python tools/lvl.py peds <STAGE>`) edits one of the disc's
  (`pos` moves it, `count` 1..255 changes its size, `delete` removes it); one with no `handle` adds a new group; `"off": true` removes
  every group of the disc. A stage holds at most 20 groups, and a stage with no pedestrian net refuses groups. Each group walks the
  segment of the nearest node, logged as `pedestrians: group ... walks a-b (N long)` plus any unused segments (also without `peds` at
  `WOTM_LEVELPATCH=2`).
- `props` (beside `objects`): new static, terrain, destructible or sky models built from Blender `.glb` files.
  ```json
  "props": [
    {"id": "tower1", "model": "TOWER", "pos": [845.9, 1003.2, 0.5], "heading": 90},
    {"model": "SKYDOME", "sky": true},
    {"model": "CLOUDS", "sky": "clouds"}
  ]
  ```
  Each `model` lives in `mods/<mod>/props/<MODEL>/` of the same mod as the JSON (any case), built by
  `python tools/lvlprop.py build <in.glb> mods/<mod>/props/<MODEL> --stage <STAGE>`: `prop.json`, `<MODEL>.NGP` and `<MODEL>.PTR`
  (plus `<MODEL>_T<slot>.png` for own textures). Entries take `pos` and optional `heading`, `pitch` and `roll` (degrees,
  `Rx(pitch) * Ry(roll) * Rz(heading)`). Each model is placed once in the 4 MB arena (0x80-aligned), with `hull_*` convex hulls or
  `coll_*` triangle meshes (up to 16384 triangles per mesh; at most 1024 collision leaves per model) filed in the collision grid and
  cutting traffic and pedestrian paths around them.
  - **Own textures:** non-`tex<N>` image materials ship as a CT32 packet (up to 128 a side) in the prop's `.NGP` plus the full PNG next
    to `prop.json`. The loader assigns a free `texId` past the loaded stage/monster textures (below 999) and the smallest VRAM bin that
    fits, and the native renderer draws the full PNG in place of the game's CT32 copy (`wotmPropTexture`).
  - **Destructible props and smoke:** `state1_*`..`state3_*` meshes make a multi-state destructible prop (`--strength 1..5`: 10, 50,
    100, 150 or 250 hit points; one Interactives slot per placed instance), `state<N>_debris_*` throws debris chunks (`ActDebris`), and
    `state<N>_smoke*` empties add per-instance `PART_EMITTER` smoke nodes (up to 8 per state).
  - **The stage's own buildings as props:** in the level editor's palette, Shift+click (or Shift+Enter) on a breakable building of
    the open stage builds it as a prop of the mod instead of a copy (`tools/lvlorig.py` with `keep_tex`): its materials keep
    `tex<N>`, so it draws with the stage's own textures (`origin.stageTextures` in its `prop.json`) and takes a few tens of KB of the
    arena and one Interactives slot per instance, where a copy takes its load and its debris pickups (3 to 5 for a building).
  - **Sky:** `"sky": true` replaces the stage's sky dome `OBJECT`s (id 2, outside the cloud `CHAR_INSTANCE`), and `"sky": "clouds"`
    replaces the cloud layer under the sky's `CHAR_INSTANCE` (no `pos`, non-destructible models only).
  - Refused cleanly with a `[levels]` line and no arena bytes kept: a missing model or one built for another stage, a `texId` absent
    from the stage's `.TEX` or unused by any stage `OBJECT`, an image larger than every texture bin, an entry whose box leaves the
    collision grid, or a model that exceeds the arena, the Interactives cap or the 1024 collision-leaf cap.
- `grid` (beside `objects`): a bigger collision grid, `{"min": [x, y], "max": [x, y]}`, holding the disc's one, at most 65536 cells of
  200 units. The game collides, shoots and sees only inside the grid. It runs before the entries.
- `walls` (beside `objects`): `"walls": "off"` turns the stage's invisible boundary walls off (CENTRAL and VEGAS have four, CAPITOL two).
- `clear` (beside `objects`): `"clear": "scenery"` takes the stage's bare scenery out (what has no handle: the ground, streets, scenery
  blocks), the base of a stage built from scratch. It runs first. What hangs under a node the game finds by its id stays whole: the
  particle textures (GROUPs 0x1B58..0x1C1F, whose first OBJECT gives the pedestrians' and the dust's texture), HUD elements,
  weapons, power-ups and end points.
- `bigMap` and `view` (beside `objects`; this fork's keys, which `lvl.py` and the level editor ignore): `"bigMap": true` asks for the big
  map's moved tables (`native/wotm_bigmap.hpp`, `WOTM_BIGMAP`), and `"view": {"farClip": 12000, "fog": [3000, 9000], "fogMaxVal": 96}`
  sets the draw distance and the fog in world units (the fog's start and end, and its top value, 1 to 255); a field left out keeps the
  stage's own. They are read when the fight is set up, before the stage loads (`wotm::levelpatch::infoFor`), and a value out of
  range is left out with a `[levels]` line.
- **Custom stages (`mods/<mod>/stages/<id>/stage.json`):** adds a new stage on the select screen (up to 6 slots, 18..23) built on a
  stock base stage (`native/wotm_mods.hpp`, `native/runtime/wotm_stages.h`, `native/runtime/wotm_levelsel.inc`):
  ```json
  { "id": "MYCITY", "name": "MY CITY", "base": "CENTRAL", "narrator": "mycity", "random": true }
  ```
  - `id`: 1 to 8 ASCII letters and digits starting with a letter (defaults to the folder name; must not collide with stock stage or
    monster file names).
  - `name`: select-screen name (up to 17 printable ASCII chars; defaults to `id` in uppercase).
  - `base` (required): one of the 9 non-scripted stock bases: `CENTRAL`, `VEGAS`, `CANYON2`, `METRO`, `UFO`, `CAPITOL`, `CANYON1`,
    `MINISF` or `TOKYODM` (scripted stages cannot be custom-stage bases; patch them directly with `levels/<STAGE>.json`).
  - `narrator`: optional `narrator/<name>.mp3` stem (letters, digits, `_` and `-`, up to 32 chars; omitted or `""` means silence).
  - `random`: optional boolean (`true` by default; set `false` to exclude the custom stage from Random stage picks).
  - **Files and patching:** files under `LVL/<ID>.*`, `PTS/<ID>.*` and `RST/<ID>.MRS` alias to `base` on the disc unless the stage
    folder supplies `.SPT`, `.PUP`, `.FOP`, `.PED`, `.AIP` or `.MRS` overrides (at most one file per extension; duplicate candidates
    refuse the stage so online matches stay deterministic), plus `photo.png` (at most one) and any other `.png` textures in the
    stage folder. `mods/<mod>/levels/<ID>.json` patches the custom stage (with props resolved against `base` as well). `WOTM_MATCH`
    accepts `@<id>` or `<id>` (e.g. `WOTM_MATCH=3,1,@mycity`).
  - **Strict schema dispatch:** `mods/<mod>/stages/<id>/stage.json` is shared with legacy map-creator maps below and dispatched
    strictly by schema: legacy maps carry `baseHash` and `edits`, upstream custom stages carry `base` and only upstream keys (`id`,
    `name`, `base`, `narrator`, `random`), and any mixed or unknown keys are refused with a `[stages]` log line naming the folder.
- **Offline reload (F10 and `WOTM_LEVELRELOAD`):** while editing a patch offline (`native/runtime/wotm_levelreload.inc`), pressing
  `F10` (when `WOTM_MAPEDIT` is off and either the current stage has an applied level patch or `WOTM_LEVELRELOAD` is set) or updating
  the file named by `WOTM_LEVELRELOAD` (`"<STAGE> <counter> [x y z heading [ring]]"`) restarts the current fight, rereads
  `levels/<STAGE>.json` and invalidates the cached GPU meshes. `WOTM_SPAWN=x,y,z,heading[,ring]` places player 1 (and optionally rings
  the other monsters around) at those coordinates on each load. Reload and spawn overrides are strictly offline only: disabled in
  online matches, thin spectators/players and headless runs.

Check before playing: `python tools/lvl.py patch CENTRAL mods/<mod>/levels/CENTRAL.json` applies the patch to the disc's image, prints
what changed and checks the collision of the result. The game applies the same patch with the same bytes (`native/wotm_levelpatch.cpp`;
`tools/levelpatch_golden.py` compares the two on every stage).

In the game (`native/runtime/wotm_levelpatch.inc`): the patch is read at every load of the stage, at its `dbInitDb`, and logged as
`[levels] CENTRAL <- <mod> (LEVELS/CENTRAL.JSON): <counts>`, a line per skipped entry, and the collision check before and after.
- New nodes go to a 4 MB arena at 0x37FE000, the same address in every build, so every PC of a network match and the server's copy
  write the same bytes; the mods digest covers the file. A load whose files reach the arena (a fight with many monsters on a big stage)
  gets no patch, with a line.
- A stage with a level patch does not apply a `stage.json` map on the same load (a line says so).
- `WOTM_LEVELPATCH=0` turns patches off, `=2` logs more; `WOTM_LEVELPATCH_DUMP` writes the image and the arena (`NATIVO.md`).

## Stages (maps)

> **Deprecated:** legacy `baseHash`/`edits` `stage.json` maps remain supported for existing mods (dispatched strictly by schema in
> `mods/<mod>/stages/<id>/stage.json`), but receive no new features. New stages should use `levels/<STAGE>.json` and upstream custom
> stages above. Convert an existing legacy map with:
> `python3 tools/stagemap_to_levelpatch.py <stage.json or stages/<id>> --out-mod <mod dir>` (pass `--stock` to patch the base stage
> directly instead of emitting a custom stage).

A map is a stock stage with some of its pieces moved, turned, removed or copied. It is a folder in `mods/<mod>/stages/<id>/`
and holds no disc data: only the list of edits, applied to the disc's stage when it loads (`native/wotm_stagemap.hpp`,
`native/runtime/wotm_stagemap.inc`; design: `docs/superpowers/specs/2026-11-09-map-creator-design.md` and, for copies,
`docs/superpowers/specs/2026-11-09-map-copy-design.md`; issue #10).

```
mods/my_mod/
  stages/
    downtown/            the map's id: the folder name (lowercase; a letter, then a-z, 0-9 and _, up to 16)
      stage.json         the edits
      photo.png          optional: the stage select picture (2:1); without it, the base stage's picture
```

`stage.json`:

```json
{
  "name": "DOWNTOWN MESS",
  "base": "CENTRAL",
  "baseHash": "c71c34ca37a35711",
  "edits": [
    { "node": "0x165a70", "move": [-185.7, 475.8, 0.0], "turn": 90 },
    { "node": "0x18a410", "remove": true },
    { "copy": "0x2d85a0", "at": [768.1, 499.6, 74.1], "turn": 90 }
  ]
}
```

- `name`: what the stage select shows, 1 to 17 of `A-Z`, `0-9`, space and `-`.
- `base`: the stock stage, by its file name in `LVL/` (`CENTRAL`, `TOKYO`, `UFO`...).
- `baseHash`: 16 hex digits, FNV-1a 64 of the inflated base `.NGP`. A disc (or a mod that replaces `LVL/<STAGE>.NGP`) whose stage
  does not match refuses the map instead of patching the wrong bytes: `[stages] <id>: base CENTRAL does not match this disc`.
- `edits` (at most 4096, all kinds together), one per piece (`node`: the piece's offset in the inflated image, a multiple of
  4; the first edit of a node counts):
  - `move`: the piece's new world position `[x, y, z]` (absolute, world units; z is up). Its collision goes with it: the loader
    relinks the stage's collision grid to the new place, so the building is solid where it now stands and not where it stood.
  - `turn`: degrees about the vertical axis, added to the piece's own rotation, about its own position. With or without `move`
    (`stage_map.py make`: `--turn 0x..=degrees`, or a fourth number in `--move`).
  - `remove: true` (alone): the piece is gone, drawing and collision.
- A power-up edit in the same list, `{ "powerup": 4, "from": [776.9985, 600.7072, 630.1727], "at": [-88.081, 634.123, 630.173] }`:
  `powerup` is the index into the stage's power-up places (`PTS/<STAGE>.PUP`, 0 to 255), `from` its place on the disc and `at`
  its new place (absolute; z is the height it hovers at). The runtime moves the place before the game creates the power-ups
  (`PowerUpTool::exportPoints`) and logs `[stages] <id>: moved N power-ups`. An index past the stage's count or a place that
  is not at `from` (within 0.01) is refused with a log line, and the rest of the map applies; two edits of the same index make
  the file invalid. A power-up edit applies even when the loader refuses its piece's edit, as a rider's does.
- A copy edit, `{ "copy": "0x2d85a0", "at": [768.1, 499.6, 74.1], "turn": 90 }`: a new piece built from the disc's piece
  `copy` (its offset, as `node`). `at` is the copy's world position (absolute, as `move`); `turn` (optional) is degrees about
  the vertical axis, added to the piece's own rotation, about `at`. The copy is built from the piece as the disc has it, so a
  copy of a piece the same map moves, turns or removes looks like the stock piece. A copy is a real piece: drawn, solid,
  destructible on its own (breaking it leaves the original standing), with its own effects and its own rooftop drops. The
  same piece can be copied any number of times; copies apply after the move, turn and remove edits, in file order, and a
  copy whose collision would pass the grid's edge is shifted back inside, as a move is. The log says, per piece, `[stages]
  <id>: copied 0x2d85a0 x12 (96 KB, 60 grid nodes)`, per refused piece and reason `copy 0x18a410 x3 refused: <reason>`, and
  then `copies: 12 applied, 3 refused; reserve 1234 of 4096 KB; interactives 412 of 1000, destructibles 330 of 1400, pickup
  room 300 of 412 KB`. A refused copy changes nothing; the rest of the map applies.
- A power-up addition, `{ "addpowerup": 4, "from": [776.9985, 600.7072, 630.1727], "at": [-88.081, 634.123, 630.173] }`: a
  new power-up place, a copy of the stage's place `addpowerup` (its kind: health, stamina or special) at `at`, with `from`
  guarding it as in a power-up edit. The same index can be added any number of times and also moved by a power-up edit.
  New places go after the stock ones, in file order, and the log says `[stages] <id>: added N power-ups (M places)`. The
  stage holds 256 places at most (the rest are refused and logged), and the game creates 100 power-ups at most: places past
  the 100th get none (the log says so).
- Every coordinate (`move`, `from`, `at`) is from -1000000 to 1000000 (stock stages span a few thousand units). Unknown keys in an
  edit are refused; the scan logs why a folder was skipped (`[stages] my_mod/stages/x ignored: ...`).

**What a piece is.** A building, prop, destructible or level pickup with its own position in the stage: the nearest `TRANSLATE` or
`ROTATE` above it, with no other transform above that. Ground and terrain, pedestrians and animated parts (vehicles, moving
props) are not pieces. `CENTRAL` (Midtown Park) has 317: 202 in the world (55 of them with collision, all destructible) and
115 level pickups. The full rule is in `tools/stage_map.py`'s docstring.

**What can be copied.** Any piece, except:
- a piece that holds something the game keeps one of per id: a monster, pedestrian, weapon, effect, power-up, script or
  level end point, and the stages' fixed tables (CAPITOL's and CANYON2's pillars, SanFran's saves, 3-MILE's vent and
  stacks);
- an animated piece: vehicles and moving props, a piece with a moving part, one under a character node that drives its
  parts, and a building whose break plays an animation or a scripted event (a cinema, a player move, a script);
- a piece that is part of a building's broken or standing state (a copy would outlive the building) and a piece the stage
  shows only in some game modes (a copy would show in all of them).

`pieces` says why (`no copy (<reason>)`). On the stock stages 2969 of 3476 pieces can be copied: 3-MILE 267, AIRPORT 109,
BIGSHOT 0, CANYON1 92, CANYON2 25, CAPITOL 109, CENTRAL 290, CRUSH 21, DBALL 8, ISLAND 417, METRO 627, MINISF 68, SANFRAN 112,
TOKYO 193, TOKYODM 246, TRAINING 0, UFO 89, VEGAS 185, VOLCANO 111. A copy takes only what each piece keeps for itself
(its state, its effects, its collision paths); the drawing is shared with the original. A typical CENTRAL or METRO building
takes 6 to 8 KB, the largest piece (on VEGAS) 72 KB, out of the map reserve's 4 MB.

**Making one in the game (map editor).** Start a direct match on the stock stage with `WOTM_MAPEDIT=<new map id>`, for example
`WOTM_MATCH=3,1` (Togera alone on Midtown Park) and `WOTM_MAPEDIT=downtown`. The editor opens on the free camera once the stage is
on screen (F10 closes and opens it; offline only):

| Key | Does |
|---|---|
| WASD, Q/E, arrows, right mouse button | fly and look (the free camera's keys) |
| Enter or left click | picks the piece under the crosshair (yellow) |
| I/K/J/L | slides it on the ground, relative to the camera (10 units; Shift: 100) |
| U/O | up and down; Z/X turns it 15 degrees |
| C | copies it in place (the copy is picked: slide it out) |
| Delete, Backspace, R | removes it; undoes the last step; puts it back where the disc has it |
| F4 | saves `mods/Creator/stages/<id>/stage.json` (the name is the id in capitals) |

A move shows at once (the piece is drawn at its new place); turns, copies, removals and collision take effect when the map is
played (`WOTM_MATCH=3,<id>`, or the stage selection after a restart). Removed pieces and copies show as red and cyan spheres.
The editor starts from the stock stage: to change a saved map, edit its `stage.json` or remake it.

Picking works on one sphere per piece: the nearest sphere the crosshair's ray enters wins, unless that sphere wholly contains a
smaller one the ray also enters (a piece standing inside a bigger piece's sphere is the one picked); a sphere around the camera
(the ground's) is never picked. A session undoes its last 100 steps (`kUndoSteps`). The window queues at most 64 commands for the
game thread (`WotmMapEdit::kMaxQueued`), so a key held while the game is paused doesn't pile up. In the browser version the Settings card's
Mods tab (Your creations) has a Map editor row (map id, stage, Open) that reloads the page with `?WOTM_MATCH=3,<stage>&WOTM_MAPEDIT=<id>`
(`web/creations.js` `mapEditorQuery`); F4 saves into the browser's `mods/` like any creation, and a file system without `rename` saves
by copy.

**Making one with `tools/stage_map.py`** (reads the extracted disc in `disc/`, or `--disc`):

```
python tools/stage_map.py pieces disc/LVL/CENTRAL.NGP          # one line per piece: node, kind, position, collision paths, riders, power-ups, destructible, copy
  0x18a410  TRANSLATE  pos 1044.6 448.2 -0.8  paths 5  riders 4  power-ups 5,15  destructible  copy 9568 B i1 d1 p0 debris 4 (1536 B)
python tools/stage_map.py make --base CENTRAL --id downtown --name "DOWNTOWN MESS" --out mods/my_mod/stages --move "0x165a70=-185.7,475.8,0,90" --remove 0x18a410 --copy "0x2d85a0=768.1,499.6,74.1,90"
                                                               # writes mods/my_mod/stages/downtown/stage.json with the baseHash
python tools/stage_map.py check disc/LVL/*.NGP                 # the collision grid rule on stock stages or on a WOTM_STAGE_DUMP
python tools/stage_map.py ram ram_2400.bin --monster 0:140:156 # monsters, pickups, power-ups and the Interactives count in a fight's RAM (PS2X_DUMP_RAM)
```

`--move` is `node=x,y,z[,turn]`, `--turn` is `node=degrees` (a `--turn` and a `--move` of the same node make one edit),
`--copy` is `node=x,y,z[,turn]`; all four can repeat. `python tools/stage_map.py inflate disc/LVL/CENTRAL.NGP central.bin`
writes the inflated image (the native test's `WOTM_TEST_STAGE`). `make` refuses a node that is not a piece of the base stage,
and a `--copy` of a piece the loader would refuse (with the reason). It writes the edits in the loader's order: moves, turns
and removes with their riders', then the copies, then the power-up edits, then the power-up additions.

**The copy column of `pieces`.** `copy 9568 B i1 d1 p0` is what one copy takes: 9568 bytes of the map reserve, 1 entry in the
game's Interactives table, 1 destructible, 0 level pickups (with pickups, their memory follows: `p1 (384 B)`). When the
piece's breaks drop pickup debris (the chunks that become pickups when they land), ` debris 4 (1536 B)` counts those
chunks and their pickup memory: each also takes an Interactives entry, so this piece costs 5 entries per copy. A piece that
cannot be copied shows `no copy (<reason>)`. The last line (on stderr) says `N pieces, ..., K copyable`.

**`make --copy`.** Each `--copy` writes the copy and, unless `--no-riders`, a copy of each of the piece's riders (below),
placed as they stand on the original and turned with it (`  rider 0x5cd120 (pickup type <n>) copied with 0x2d85a0`), and a
power-up addition for each power-up place on the piece (`  power-up 5 copied with 0x18a410, to <x> <y> <z>`). A rider the loader
would refuse to copy is left out with a note. Then `make` prints the loader's count for the map:
`copies: 7 (interactives estimate 412 of 1000, destructibles 330 of 1400, pickup memory 12 KB)`, with a warning when an
estimate passes its cap (the loader refuses the copies past it). The pickup memory the stage has left is only known when
the stage loads (it depends on the stage: see "Known limits"), so `make` gives the total and the loader decides.

**`check` with copies.** On a `WOTM_STAGE_DUMP` (`<path>` and `<path>.reserve` next to it, the 4 MB map reserve at
0x3BFF000) `check` also checks the copies: no copy points at the original's own nodes, and no node of the stage holds a
copy's. It prints `N paths, M list nodes, K copies, OK`.

**The demo map.** `powershell -File tools\map_demo.ps1 -Out mods\<mod>\stages [-Disc disc] [-Id demo] [-Name "TOWER PARK"]`
writes a CENTRAL map: the park's props removed and three tall towers in it, a wall of five slim towers along the street
south of the park, and three low blocks replaced by tower copies (29 copies with riders). The map folder is not in the repo
(it would show in everyone's stage select). Photos: `docs/screenshots/2026-11-10/2026-11-10_map_copy_park.png` (the map),
`docs/screenshots/2026-11-10/2026-11-10_map_copy_park_stock.png` (the stock park, for comparison) and
`docs/screenshots/2026-11-10/2026-11-10_map_copy_park_street.png` (the park from street level).

**Riders.** A car or a crate on a roof is its own piece (a level pickup), not part of the building, so `make` adds what stands
on an edited piece's roof as edits of its own and prints each one (`  rider 0x5cbce0 (pickup type 1) follows 0x18a410`): a
removed building removes its riders, a moved one moves them by the same amount, and a turned one turns them about its own
position (each rider is moved around it and turned by the same degrees). A rider is a piece whose origin (a pickup: its
position; a world piece: the bottom of its lowest object) lies inside, seen from above, one of the edited piece's solid
collision boxes at most 700 units wide, at a height from 20 under that box's top to 25 above it. That includes things on a
building's plaza or base pad when its box is low. One rider on two pieces goes to the one whose box top is nearest (then the
lower node). A rider you remove or move yourself keeps your edit (`make` says so); a rider you only turn still goes with its
piece and turns by your turn plus the piece's. A move that would take the piece's collision past the grid's edge is shifted
back inside as the loader does, and `make` writes that place and carries the riders there (with a note). A turn the loader
will refuse (a `TRANSLATE` that carries action data) carries nothing. `--no-riders` turns the rule off. `pieces` shows
`riders N` per piece. On the 19 stock stages, 164 pieces carry 408 riders (CENTRAL: 31 carry 66, all pickups).

**Power-ups on a piece.** Power-ups (health, stamina, special) are not pieces: they come from `PTS/<STAGE>.PUP`. `make` reads
the base's `.PUP` from the disc folder and adds a power-up edit (above) for each power-up place on an edited piece, printed as
`  power-up 4 follows 0x165a70, to -88.1 634.1 630.2`. A power-up hovers for good at its place's height, up to about 95 above
what is under it, so the rule is the riders' with a height from 20 under the box top to 100 above it. A moved or turned piece
carries them like its riders (the same place, turn and grid-edge shift); a removed one drops them to the ground under it at
the same X and Y, keeping their hover height (at least 0). The ground is the highest top of the collision boxes the map
leaves under them, at most 10 above the bottom of the box that carried them (or of the piece's lower tier that box stands
on), and no lower than where the piece stood on a hillside; with none, the piece's own lowest box there, no lower than a
flat ground slab. Not the roof's own box, which is often a thin slab, nor the piece's foundation. `--no-riders` turns this
off too; a stage with no `.PUP` gets none. `pieces` lists the power-up indices per piece (`power-ups 5,15`). On the stock
stages 160 of 472 power-up places are on 110 pieces (CENTRAL: 29 of 35, on 24 pieces; the other 6 are on open ground). To
find a piece, take the position from `pieces` and look at it with the free camera
(`WOTM_FREECAM=<s>@<x>,<y>,<z>,<heading>,<pitch>`, `NATIVO.md`, "Diagnostics").

**How it loads.**
- **Stage select:** after RANDOM, the first 6 maps (by id, across all enabled mods) take the slots 18 to 23 with their name and
  photo, when their base stage is in that screen's list and unlocked (`NATIVO.md`, "Stage selection"). RANDOM never draws a map.
  Confirming a map loads its base stage (its music, stage code, spawn points) and applies the edits; the log says
  `[stages] <id>: applied N edits, M grid nodes relinked (K from reserve)` (N counts the move, turn and remove edits; the
  copies have their own lines, above). The edits take their memory from the 4 MB map reserve at the top of RAM; a load that
  reaches it applies nothing.
- **Direct match:** `WOTM_MATCH=3,1,downtown` (the map id in the stage field).
- **Same id in two mods:** the first one in mod order wins (`[stages] map <id>: <mod> beats <mod>`).
- **Online:** every PC needs the same mods folder. The map's files are part of the mod digest in the config hash, so a PC without
  the map (or with another version of it) is refused (`game configuration differs`). The lobby owner picks a map as the stage by
  its id (`SET stage=<id>`, `net_lobby.py --stage <id>`, the browser lobby's stage list); the Windows launcher lists stock stages only.

**Known limits.**
- Move, turn, remove and copy within the stage: no pieces from other stages, no ground or terrain edits.
- CPU routes (`PTS/<STAGE>.AIP`) are not updated: CPUs that hit a moved building or a copy climb it or steer around it.
- Spawn points (`PTS/<STAGE>.SPT`) stay where the disc puts them. Power-up places follow their piece only through `make`'s
  power-up edits (above); one not on an edited piece's box stays.
- A removed piece's power-ups drop to the ground its collision boxes describe, not to the drawn surface: CANYON1's 16 drops
  to the valley floor (no box bounds the cliff its piece stands on). The ground only knows the map's removes: a box the map
  moves away or a copy it adds is not seen.
- Trigger zones stay where the disc puts them, except 3-MILE's 13 that hang under pieces, which follow them.
- Only riders (above) go with an edited or copied piece, and only one level (a rider's own riders stay). Anything else on
  it, or a stage made by hand without `make`, floats or stays where the disc puts it. A turn also turns the drop offsets of
  the piece's destructible "hat" actions (what makes rooftop pickups fall when the building breaks), so they still fall.
- A `CONTROL` above a moved piece (the see-through "ghost" building switch: UFO, SANFRAN, ISLAND and others) keeps its volumes
  where the disc puts them, so the switch to the ghost version happens around the old place; the loader logs it.
- A `LOD` above a moved piece keeps its sphere (the loader only widens the culling spheres of the groups above), so the
  piece's level of detail switches by the distance to the old place; the loader logs it (`LOD <node> above it no longer
  covers it`).
- Water and kill zones were only researched (water is a height per stage plus the surface of collision polygons, which move
  with their hull); no live check covers them.
- Six maps listed at once in the stage select.

**Copy limits.**
- **How many.** The game has one table for everything you can hit or pick up (Interactives: 1024 entries and no check). The
  loader counts the stage's entries plus each copy's (its states, its level pickups and the pickup debris its breaks drop)
  and refuses copies past 1000 (`refused: the Interactives table would pass its cap`); destructibles stop at 1400. Pickups
  and pickup debris also take the game's pickup memory, measured when the stage loads: what is left for a map's copies is
  about 171 KB on CENTRAL, 76 KB on METRO, 98 KB on VEGAS and 209 KB on ISLAND (`refused: not enough pickup memory`). A
  typical CENTRAL building (0x2d85a0: 1 state and 4 debris pickups, 5 entries) fits about 114 times on CENTRAL by pickup
  memory and 135 by the table; a piece with one state and no pickups fits 200 or more times (676 entries left on CENTRAL,
  353 on METRO, 447 on VEGAS, 670 on ISLAND). The copies' nodes take the 4 MB map reserve.
- **Power-ups.** 256 power-up places per stage, and the game creates 100 power-ups at most.
- **Debris.** The game has 1024 CSs (the slots that draw monsters, debris and shots), and the loader does not count them: a map
  with many pickup copies can run them out, and later debris then gets no CS. Safe (the game checks for it), but visible:
  those breaks drop fewer chunks or none.
- **Lost context.** A copy hangs under the stage's root, not where its original hangs, so what a node above the original does
  to it does not reach the copy: a see-through switch (`CONTROL`, the copy stays solid and opaque), a `LOD` (the copy is
  always at its piece's detail), a stage-wide `SWITCH` (3-MILE: the copy is not switched with the stage), and a group with
  collision options (3-MILE 10 pieces, ISLAND 1: a collision query with that option passes through the original and hits
  the copy). The loader logs each (`copy 0x...: LOD 0x... above it does not hang over its copies`).
- **Hit ids.** On 3-MILE (pieces under the stage-wide switch) and SANFRAN (pieces under a save), a hit on a copy reports a
  plain building, not the id the original's hit carries. A few hulls on AIRPORT, ISLAND, VEGAS and VOLCANO carry a fixed hit
  id on the disc; their copies keep it, as the original does.
- **Dominoes.** A building whose break knocks down a part of itself knocks down the copy's own part. One whose break knocks
  down a neighbour (TOKYO, TOKYODM, AIRPORT, VEGAS, 3-MILE) knocks down the original's neighbour from every copy; the loader
  logs it (`copy 0x...: N domino actions point outside it`).
- **Online.** Both PCs build the same copies from the same map. The network's per-frame check covers the game's 32 MB, not
  the map reserve where copies live, so a difference there would not be caught as it happens.

## Stage select photos
`mods/<mod>/levelpics/<name>.png` replaces the photo of the stages that `SHELL.TEX` does not have (`training`, `lakepowell`, `tokyodeathmatch`) and
that of the RANDOM entry (`random`; without it, a mosaic of the game's photos). 2:1 aspect ratio, any resolution. It takes precedence over the repo's
`levelpics/` folder (`NATIVO.md`, "Stage selection").

## Under the hood (for those who touch the code)

- **Files** (`native/wotm_mods.hpp`, `native/runtime/wotm_mods.inc`): every file the game reads goes through `fileCdSearchFile`
  (stages, monsters, `SHELL`, banks, music, movies) and then through `sceCdRead` (`fileReadf/a/s`, `zipInflateAll`,
  `snd_StreamSafeCdRead`). The search hook runs the original and, if the file is in `mods/`, returns a fake LSN (a range starting
  at 0x800000, beyond any DVD) and the mod's size; the `sceCdRead` hook serves that range by reading from the PC file. The native sound
  (`readLsnRaw`) reads banks and music through the same range. The native layer that reads the disc by name also looks in `mods/` first:
  `.RTX` palettes (`Scene::loadResources`, which reads the file directly, not from RAM), movies (`wotm_fmv.hpp`), the save list's icon,
  photos and monster (`wotm::disc::readFile`). With mods on, the hooks are installed even when `mods/` is empty or missing (a skin
  saved by the character creator registers after boot); with nothing registered they only call the original. `WOTM_MODS=0` installs none. A file that does not exist on the disc
  is also served ("new file").
- **Log:** `[mods] N file(s) from <mods> in <folder>` at boot and, on the first search for each file, `[mods] MON/LIZARD0.TEX <-
  teste_togera (110080 bytes; disc 110080)`, with a WARNING when the mod's file is larger (outside `MON/*`, whose load is contiguous above
  32 MB).
- **PNG** (`native/wotm_texmods.hpp`, `Scene::modTexture`): the game keeps loading the `.TEX`/`.RTX` from the disc; the native drawing swaps the
  image in `textureId` (objects) and in `residentTexture` (screen quads: enemy bars, font). The disc texId comes from the
  offset of the `texInfo[id]` packet inside the loaded file (`fileStatus.texAddr`/`resAddr`, name in `names`); the
  resident ones, through the DBP. A PNG larger than the original gets mipmaps. Particles: `Scene::modParticle` in `particleTexture` and in `fxTexture`. The 3D monster on the select screen and in the save list: `model::Model::decodeTex` (`wotm_model.hpp`). Not covered: composited dust and the emulated GS (for
  that one, `modkit.py pack --inject`).

## Caveats

- A mod file larger than the disc's (`.TEX`, `.RTX`, `.NGP`, `.BNK`): the game loads into fixed-size regions and may overwrite
  what comes after (the log and `check` warn). With a PNG this does not happen: the game's texture does not change size.
- Custom monsters use a game type; monsters with their own files do not exist yet (`TODO.md`, item 8).

Example (`WOTM_MATCH=3,1`, `3,1,2,5,1` and `1,3,1` with AI): Togera's skin as a 4x PNG (1024 × 1024 instead of 256)
and the portrait at 2x in the player's HUD and in the enemy bar; the kit does export, editing, pack (PNG, `.VAG`, a sound from `SHELL_S.BNK`),
re-export without losing edits, and check. Photos: `docs/screenshots/2026-10-22/2026-10-22_mods_png_*`.
