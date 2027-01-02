// ABOUTME: The game's scene objects (CsPool's 1024 _cs) that each stock fight stage leaves free and that a fight on it uses, measured.
// ABOUTME: The level patch's warning reads it (wotm_levelpatch.cpp), and tools/lvl.py parses its rows: keep one {"NAME", free, peak} per line.
#pragma once

namespace wotm::levelpatch
{
// free: the scene objects free at a stock fight's first recorded frame, with 16 monsters. peak: the most that fight took after that
// frame (debris, thrown cars, weapons, power-ups), over the runs listed. csFightReserve rounds peak up and caps it at free.
//
// Source: a 4-player thin fight with 16 monsters of the ten species (WOTM_MATCH 3,1,2,4,5,7,8,9,10,11,3,1,2,4,5,7), area of interest
// 1500, built from 15360d13 with the diagnostic commit de3e8b1f (branch sightama/diag-cs-pool: "[diag] cspool first recorded frame"
// gives free, "used past the first frame at most" gives peak), run as
//   sh tools/thin_cut_measure.sh --build build_server --seats 16 --players 4 --aoi 1500 --seconds <s> --stage <n> --match <WOTM_MATCH>
// The comment on each row gives its stage number, seconds and monsters.
struct StageScene
{
    const char *stage;
    int free, peak;
};

inline constexpr StageScene kStageScene[] = {
    {"CENTRAL", 689, 587},    // 1: 180 s; peak 587 with 8 monsters (16 monsters: 454 and 423)
    {"VEGAS", 767, 462},      // 2: 180 s
    {"CANYON2", 837, 3},      // 3: 180 s
    {"METRO", 581, 516},      // 4: 180 s
    {"AIRPORT", 731, 407},    // 5: 180 s
    {"3-MILE", 782, 191},     // 6: 180 s
    {"SANFRAN", 758, 698},    // 7: 180 s
    {"ISLAND", 686, 271},     // 8: 180 s
    {"TOKYO", 790, 403},      // 9: 180 s
    {"UFO", 848, 86},         // 10: 180 s
    {"CAPITOL", 744, 316},    // 11: 180 s
    {"CANYON1", 824, 27},     // 13: 180 s
    {"MINISF", 823, 429},     // 14: 180 s
    {"VOLCANO", 795, 47},     // 15: 180 s
    {"TOKYODM", 778, 256},    // 16: 180 s
};
}
