# Custom monster engine port (survey item 3, ranking 4): slices

Lane approved porting upstream's custom monster engine on 2026-12-15, in slices, each its own PR to `wip/browser`. The upstream
code is in `upstream/master` and `upstream/ste-bat` (`native/wotm_mods.hpp`, `native/runtime/wotm_custom.inc`, `wotm_snd.inc`,
`wotm_elimcostume.inc`); ours diverged both ways, so every slice is a manual port in English. The STE monsters themselves are not
ported (survey item 4): slices are tested with mod monsters built from stock assets.

Every upstream site that walks the fight's monsters with a fixed count goes through our D8 helpers instead
(`wotm::bigfight::slotAddr`, `monsterEntryAddr`, `kMaxSlots`, `bf::FileTable`), so customs in slots 16 to 29 of a past-16 fight
behave like the others. Upstream's sites: `kGameObj + kSlots + i * kSlotStride` (`m_slots[16]`) at three places in
`wotm_custom.inc`, `m_monsters[8]` in `wotm_snd.inc` and `wotm_elimcostume.inc`, and `fileStatus` read with `i < 13` (the retail
table's 13 NGPs) to find a monster's costume.

| Slice | Upstream | What | Notes |
|---|---|---|---|
| 1 | `d4a95d2e` (the `wotm_mods.hpp` part), `9d019807` | `"files"`: the custom's own folder becomes its default costume (an implicit skin, 4 and up); own `.CHR` and `.AIC` in it, served as `RST/C_<ID>.CHR` and `RST/C_<ID><difficulty>.AIC` | The costume lookup reads `bf::FileTable` in a big fight (32 files), not only `fileStatus`. #486 |
| 2 | `19a55879`, `3b0522e3`, `4755e993` | Own sound bank (`.BNK` in `"files"`, per instance) and own common bank (`GENAMB_S.BNK`); `"specialRoar"` | 81 sound hooks (`wotm_snd.inc`); the banks load as mod banks (`Engine::loadModBank`): kept by the port, their sounds game state. The special move's bank goes with slice 3. This PR |
| 3 | `c3be295b`, `78acc166`, `3755e6d4` | `"special"` (another type's special), `"rootTurn"`, `"fallBlend"`/`"landOnTouch"`; the 6-bank cap enforced at boot, mod bank handles by load order | The turn and fade state is one row per slot (30) in the rollback snapshot. This PR |
| 3b | `5dc40e60`, `dc5d7a04` | The Robo-47 homing missile on a custom's own model, and the special move's own bank | `tools/ngpgraft.py` ported (helpers in `tools/ngpparts.py`); tested on a Togera model from the ISO with the parts grafted in. This PR |
| 4 | `9a3d9baa`, `f7dcf609`, `977708b8` | `"fireColor"`/`"shotColor"`, own costume name, narrator and logo | Split: 4a (`977708b8`: costume name, skin narrator, logo; menus only) is #500; 4b (`9a3d9baa`, `f7dcf609`: fire and shot colors, particle drawing and the shot's light; with the mod path containment check) this PR |
| 5 | upstream PR #62, `d4a95d2e` and after | Playable Jelly and Cerebulon, the Mecha as a custom (`"kind": "mecha"`, tower laser) | Largest; the three slot-stride sites live here |
| 6 | `010a67ab` | Elimination with skins, customs and repeated monsters (`wotm_elimcostume.inc`) | `m_monsters[8]` site |

Not ported: the Windows mod kit changes (`tools/modkit*.py`) that extract and pack `.CHR`/`.AIC`/`.BNK`; our players make mods in
the game and the browser. Jake owns the character creator (#42): tell him before a slice touches skin or creator flows.
