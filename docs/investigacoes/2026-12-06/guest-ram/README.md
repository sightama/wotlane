# Guest RAM past 64 MB for the server's copy (a D8 prerequisite)

The past-16 spike (`docs/investigacoes/2026-12-06/past-16/README.md`, section 4) found the monster files fill the 64 MB runtime at
about 22 monsters (1.19 MB a monster; 28 MB between 0x2000000 and the map reserve). This note finds what fixes 64 MB, gives the server's
copy more without changing any player's build, and proves files load and fight above the old ceiling.

## 1. What fixes 64 MB

| Piece | Where | Ties to 64 MB? |
|---|---|---|
| The runtime's RAM | `PS2_RAM_SIZE` (`ps2_memory.h`, runtime patch); every guest load and store is `rdram[addr & PS2_RAM_MASK]`, inline | Yes: one constant, power of two |
| What the game sees | `PS2_GUEST_RAM_SIZE` 32 MB: the stack, `GetMemorySize`, the runtime heap | No: stays 32 |
| Special addresses | `Ps2IsSpecialAddress`: BIOS, scratchpad, I/O, GS, VU memory (0x10000000 and up) | No: 0x4000000 to 0x7FFFFFF is plain RAM |
| The game's pointer masks | `& 0x1FFFFFFF` (KSEG) | No: wider than 128 MB |
| Relocation of loaded files | `dbsRelocateViaPtrListFile` adds "address - 0xA00000" in 32 bits | No |
| Native masks | `wotm_zip.hpp` and `wotm_bigfight.hpp` had 0x3FFFFFF | Yes: now `wotm::guestmem::kRamMask` (`PS2_RAM_MASK`) |
| Top-of-RAM slots and the map reserve | 11 constants at `PS2_RAM_SIZE - n` (texts, view definitions, the stage list copy, vectors); the reserve at 0x4000000 - 0x401000 | Yes: anchored at `wotm::guestmem::kLayoutTop` (0x4000000) |
| Where monster files go | the 64 MB loader starts them at 0x2000000; in a big fight the 32-file table hands out each next address up to the big-fight tables at 0x3BFE000 | Yes: the ceiling |
| Rollback snapshot ranges | the reserve to `PS2_RAM_SIZE` | Yes: now the reserve to `kLayoutTop`, plus the files above it |
| The heap at 0xA00000 and the stage's NGP | below 32 MB | No |

The top-of-RAM slots matter most. Left at `PS2_RAM_SIZE - n`, a 128 MB build would put them at different addresses, and the pointers to
them inside the game's 32 MB would differ from a 64 MB player's: the server's copy could no longer referee an ordinary fight. Anchored
at 0x4000000, both builds have the same 64 MB layout, and 128 MB only adds room above it.

## 2. The change

- `WOTM_GUEST_RAM_MB` (CMake, default 64; 64 or 128): `PS2_RAM_SIZE`. Only `runtime/build_server` (`sh tools/setup_server_build.sh`)
  has 128; players' native and browser builds stay at 64.
- In a fight of more than 8 monsters, a file that would start less than 4 MB under the big-fight tables (`kSpillMargin`: the largest
  file loaded above 32 MB is FINAL0.NGP, 2.54 MB) loads at 0x4000000 instead, and every later file of any kind after the highest one
  already there (`wotm::bigfight::FileTable::loadAddr`, unit tested). A 64 MB build never moves a file.
- The rollback snapshot keeps the area above 0x4000000 that files use. A disc read that would run past the end of RAM stops the game,
  as one onto the tables already does.
- `WOTM_LOADSKIP_MB=<n>` (proof only): the monsters' files start n MB above 0x2000000, so a 16-monster fight needs the room of more
  monsters.

Room: 24 MB from 0x2000000 to the spill point and 64 MB above 0x4000000 hold about 74 monsters' files (1.19 MB each). The server's
copy uses 64 MB more host memory (it peaked at 140 MB resident at 16 monsters). The network hash's upper blocks cover 32 to 64 MB
only; a fight past 16 runs on the copy alone (thin players), so nothing compares it.

## 3. Proof (native headless, 16 monsters, synctest 2 frames back)

| Run | Result |
|---|---|
| 64 MB and 128 MB builds, the same fight, `WOTM_STATEHASH` | identical state on all 1,845 frames both hold; synctest 1,800 checks each, 0 mismatches |
| the same with the snapshot kept whole (`WOTM_ROLLBACK_PAGED=0`), 128 MB, files pushed 8 MB up | synctest 1,800 checks, 0 mismatches |
| 128 MB, `WOTM_LOADSKIP_MB=8` (the room of about 22.7 monsters) | 17 files, the last ones above the layout, ending at 0x43E8780 (3.9 MB there); synctest 2,400 checks, 0 mismatches |
| 64 MB, `WOTM_LOADSKIP_MB=8` | stops before the read lands: "a disc read of 70 sectors into 0x3bf1780 would overwrite the big-fight tables" |

Fights past 16 monsters still need `TheGame` rewritten (the past-16 spike); this removes the memory ceiling they would hit next.
