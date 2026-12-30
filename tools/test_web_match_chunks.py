#!/usr/bin/env python3
# ABOUTME: Tests for tools/web_match_chunks.py: which disc files a fight's log read, split into the stage's and each monster's
# ABOUTME: (with every costume), as the 1 MiB chunk lists web/match_chunks.json holds. Run: python3 tools/test_web_match_chunks.py
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import web_match_chunks as wmc  # noqa: E402

MIB = 1 << 20
SECTORS_PER_MIB = MIB // 2048

# one file per MiB from chunk 10 on: (lsn, size, name)
NAMES = ['LVL/CENTRAL.NGP', 'LVL/METRO.NGP', 'SND/GENAM_LS.BNK', 'MON/MONKEY0.NGP', 'MON/MONKEY1.NGP', 'RST/MONKEY.CHR', 'SND/APE_LS.BNK',
         'MON/LIZARD0.NGP', 'MON/LIZARD1.NGP', 'MON/LIZARD2.NGP', 'RST/LIZARD.CHR', 'SND/LIZRD_LS.BNK', 'VAG/GEN1AMB.VPK']
FILES = [((10 + i) * SECTORS_PER_MIB, MIB, name) for i, name in enumerate(NAMES)]
CHUNK = {name: 10 + i for i, name in enumerate(NAMES)}
# the game's code (SCUS_971.97) names the banks it loads, as the retail ELF does (SoundManager::loadRTSoundBanks)
GAME = b'\x00GenAm_ls.bnk\x00\x00\x00Ape_ls.bnk\x00Lizrd_ls.bnk\x00Mants_ls.bnk\x00Lizard_s.bnk\x00'


def read(name, files=FILES):
    lsn = next(f[0] for f in files if f[2] == name)
    return f'5.00s [boot]   2.00 s  disc: LSN {lsn}, 3 sectors (ISO) in 1.0 ms'


def fight(stage, monsters, names, after=(), files=FILES):
    members = ' and '.join(f'{m}:0 (player {i + 1})' for i, m in enumerate(monsters))
    return ([read('LVL/METRO.NGP', files), f'3.88s [match] 1: monster {members} no AI, stage {stage}'] + [read(n, files) for n in names]
            + ['7.11s [boot]   4.59 s  ready: stage on screen'] + [read(n, files) for n in after])


class MatchChunksTest(unittest.TestCase):
    def test_the_fight_line_names_the_stage_and_the_monsters(self):
        self.assertEqual(wmc.fight_of(fight(4, [3, 1, 2], [])), (4, [3, 1, 2]))

    def test_only_reads_between_the_match_and_the_stage_on_screen_count(self):
        log = fight(1, [1, 1], ['LVL/CENTRAL.NGP'], after=['VAG/GEN1AMB.VPK'])
        self.assertEqual(wmc.fight_files(log, FILES), {'LVL/CENTRAL.NGP'})   # METRO before the match line, the music after the load

    def test_a_failed_read_is_left_out(self):
        log = fight(1, [1, 1], [])
        log.insert(2, read('LVL/CENTRAL.NGP') + ' FAILED')
        self.assertEqual(wmc.fight_files(log, FILES), set())

    def test_stages_and_monsters_split_by_what_differs_between_runs(self):
        monkey = fight(1, [1, 1], ['LVL/CENTRAL.NGP', 'SND/GENAM_LS.BNK', 'MON/MONKEY0.NGP', 'RST/MONKEY.CHR', 'SND/APE_LS.BNK'])
        lizard = fight(1, [3, 3], ['LVL/CENTRAL.NGP', 'SND/GENAM_LS.BNK', 'MON/LIZARD0.NGP', 'RST/LIZARD.CHR', 'SND/LIZRD_LS.BNK'])
        metro = fight(4, [1, 1], ['LVL/METRO.NGP', 'SND/GENAM_LS.BNK', 'MON/MONKEY0.NGP', 'RST/MONKEY.CHR', 'SND/APE_LS.BNK'])
        t = wmc.table([monkey, lizard], [monkey, metro], FILES, GAME)
        self.assertEqual(t['stages'], {'1': [CHUNK['LVL/CENTRAL.NGP'], CHUNK['SND/GENAM_LS.BNK']],
                                       '4': [CHUNK['LVL/METRO.NGP'], CHUNK['SND/GENAM_LS.BNK']]})
        # each monster: what every costume needs, then each costume on the disc (MONKEY0..1, LIZARD0..2)
        self.assertEqual(t['monsters']['1'], {'all': [CHUNK['RST/MONKEY.CHR'], CHUNK['SND/APE_LS.BNK']], 'few': [],
                                              'costumes': [[CHUNK['MON/MONKEY0.NGP']], [CHUNK['MON/MONKEY1.NGP']]]})
        self.assertEqual(t['monsters']['3']['costumes'], [[CHUNK[f'MON/LIZARD{c}.NGP']] for c in range(3)])

    def test_a_monster_run_needs_one_monster(self):
        with self.assertRaises(ValueError):
            wmc.table([fight(1, [1, 3], ['LVL/CENTRAL.NGP'])], [], FILES, GAME)

    def test_music_is_the_stage_chunks_only_big_streams_cover(self):
        big = 3 * MIB   # a stage's music: a VAG/*.VPK stream of 2 MB or more, read after the stage is on screen
        files = [(0, MIB + 4096, 'LVL/CENTRAL.NGP'), (SECTORS_PER_MIB + 2, big, 'VAG/GEN1AMB.VPK'),
                 (SECTORS_PER_MIB * 4 + 2, MIB, 'VAG/VOICE.VPK'), (SECTORS_PER_MIB * 6, MIB, 'SND/GENAM_LS.BNK')]
        # chunk 1 also holds the end of CENTRAL.NGP (the load reads it), 2 and 3 are the music alone, 4 holds its end and a small stream
        self.assertEqual(wmc.music_chunks([0, 1, 2, 3, 4, 6], files), [2, 3])

    def test_the_table_lists_each_stage_music_apart(self):
        files = FILES[:-1] + [(FILES[-1][0], 3 * MIB, 'VAG/GEN1AMB.VPK')]
        monkey = fight(1, [1, 1], ['LVL/CENTRAL.NGP', 'MON/MONKEY0.NGP', 'RST/MONKEY.CHR', 'SND/APE_LS.BNK', 'VAG/GEN1AMB.VPK'])
        lizard = fight(1, [3, 3], ['LVL/CENTRAL.NGP', 'MON/LIZARD0.NGP', 'RST/LIZARD.CHR', 'SND/LIZRD_LS.BNK', 'VAG/GEN1AMB.VPK'])
        t = wmc.table([monkey, lizard], [monkey], files, GAME)
        music = CHUNK['VAG/GEN1AMB.VPK']
        # the stream's first chunk is not music: the game reads its header (the file's first sector) before the stage is on screen
        self.assertEqual(t['music'], {'1': [music + 1, music + 2]})
        self.assertEqual(t['stages']['1'], [CHUNK['LVL/CENTRAL.NGP'], music, music + 1, music + 2])   # the stage keeps its music too

    def test_each_list_has_its_chunks_first_reads_from_its_own_log(self):
        def at(t, line):
            return line.replace('5.00s', f'{t:.2f}s', 1)
        monkey = fight(1, [1, 1], [])
        monkey[2:2] = [at(4.0, read('MON/MONKEY0.NGP')), at(4.5, read('LVL/CENTRAL.NGP')), at(6.0, read('MON/MONKEY0.NGP'))]
        lizard = fight(1, [3, 3], [])
        lizard[2:2] = [at(3.98, read('LVL/CENTRAL.NGP')), at(5.0, read('MON/LIZARD0.NGP'))]
        t = wmc.table([monkey, lizard], [monkey], FILES, GAME)
        # ms after the log's "[match] 1:" line (3.88 s): a stage's times come from its stage log only (CENTRAL at 620, not the lizard
        # run's 100), a monster's from its monster log; a costume no log wore takes the times of the costume its log wore
        self.assertEqual(t['at']['stages'], {'1': {str(CHUNK['LVL/CENTRAL.NGP']): 620}})
        self.assertEqual(t['at']['monsters']['1'], {str(CHUNK['MON/MONKEY0.NGP']): 120, str(CHUNK['MON/MONKEY1.NGP']): 120})
        self.assertEqual(t['at']['monsters']['3'], {str(CHUNK[f'MON/LIZARD{c}.NGP']): 1120 for c in range(3)})

    def test_a_chunk_s_kind_comes_from_its_files_and_the_earliest_kind_wins(self):
        # own files 0, sound banks 1, music headers 2, music 3 (VAG/*.VPK of 2 MiB or more); chunk 3 holds the end of a bank and the
        # start of the music: a bank chunk
        files = [(0, MIB, 'LVL/CENTRAL.NGP'), (SECTORS_PER_MIB, 5 * MIB // 2, 'SND/GENAM_LS.BNK'),
                 (7 * SECTORS_PER_MIB // 2, 3 * MIB, 'VAG/GEN1AMB.VPK'), (7 * SECTORS_PER_MIB, MIB, 'VAG/SHORT.VPK')]
        self.assertEqual(wmc.chunk_kinds([0, 1, 2, 3, 4, 5, 6, 7], files), {'1': 1, '2': 1, '3': 1, '4': 3, '5': 3, '6': 3})

    def test_a_chunk_with_a_music_stream_s_first_sector_is_a_header_chunk(self):
        # the load reads each stream's header after the banks and before the music proper
        files = [(0, MIB, 'LVL/CENTRAL.NGP'), (SECTORS_PER_MIB, 3 * MIB, 'VAG/GEN1AMB.VPK')]
        self.assertEqual(wmc.chunk_kinds([0, 1, 2, 3], files), {'1': 2, '2': 3, '3': 3})

    def test_a_music_stream_s_first_chunk_stays_with_the_load(self):
        big = 3 * MIB
        files = [(0, MIB, 'LVL/CENTRAL.NGP'), (SECTORS_PER_MIB, big, 'VAG/GEN1AMB.VPK')]
        self.assertEqual(wmc.music_chunks([0, 1, 2, 3], files), [2, 3])

    def test_another_stage_s_stream_starting_in_the_last_chunk_stays_music(self):
        # GEN1AMB fills chunks 1 to 3 and ends in chunk 3 halfway, where GEN2AMB (another stage's music) starts
        files = [(0, MIB, 'LVL/CENTRAL.NGP'), (SECTORS_PER_MIB, 5 * MIB // 2, 'VAG/GEN1AMB.VPK'),
                 (7 * SECTORS_PER_MIB // 2, 3 * MIB, 'VAG/GEN2AMB.VPK')]
        self.assertEqual(wmc.music_chunks([0, 1, 2, 3], files), [2, 3])

    def test_the_table_lists_the_low_resolution_banks_of_fights_of_three_and_more(self):
        files = FILES + [(31 * SECTORS_PER_MIB - 1, 8192, 'SND/MANTS_LS.BNK'), (40 * SECTORS_PER_MIB, 4096, 'SND/APE_S.BNK'),
                         (45 * SECTORS_PER_MIB, 4096, 'SND/3MILE_LS.BNK')]
        monkey = fight(1, [1, 1], ['LVL/CENTRAL.NGP', 'MON/MONKEY0.NGP', 'RST/MONKEY.CHR'])
        t = wmc.table([monkey], [monkey], files, GAME)
        # every SND/*_LS.BNK the game's code names, read or not (MANTS_LS crosses into chunk 31); an _S bank is the 2-fighter one, and
        # 3MILE_LS is on the disc but no code loads it
        self.assertEqual(t['many'], [CHUNK['SND/GENAM_LS.BNK'], CHUNK['SND/APE_LS.BNK'], CHUNK['SND/LIZRD_LS.BNK'], 30, 31])

    def test_code_that_names_no_low_resolution_bank_on_the_disc_is_refused(self):
        # an ELF of another layout (or another disc's) would otherwise write an empty 'many' and fights of 3 would prefetch no bank
        monkey = fight(1, [1, 1], ['LVL/CENTRAL.NGP', 'MON/MONKEY0.NGP', 'RST/MONKEY.CHR'])
        with self.assertRaisesRegex(ValueError, 'no SND/\\*_LS.BNK'):
            wmc.table([monkey], [monkey], FILES, b'\x00nothing here\x00')

    def test_a_file_missing_from_the_iso_is_said_by_name(self):
        with self.assertRaisesRegex(ValueError, 'SCUS_971.97 is not on game.iso'):
            wmc.read_file('game.iso', FILES, 'SCUS_971.97')

    def test_the_banks_the_game_loads_are_the_bank_names_in_its_code(self):
        self.assertEqual(wmc.banks_in_code(GAME), {'SND/GENAM_LS.BNK', 'SND/APE_LS.BNK', 'SND/LIZRD_LS.BNK', 'SND/MANTS_LS.BNK',
                                                   'SND/LIZARD_S.BNK'})

    def test_a_monster_lists_apart_the_chunks_only_its_bank_of_fights_of_two_covers(self):
        # a monster run (both seats one monster: 2 fighters) reads its _S bank; a fight of 3 or more reads the _LS one in its place.
        # APE_S.BNK alone in chunk 40; APE2_S.BNK in chunk 41 beside the start of MONKEY.AIC, which any fight reads: 41 stays
        files = FILES + [(40 * SECTORS_PER_MIB, 4096, 'SND/APE_S.BNK'), (42 * SECTORS_PER_MIB - 2, 8192, 'RST/MONKEY.AIC'),
                         (41 * SECTORS_PER_MIB + 8, 4096, 'SND/APE2_S.BNK')]
        monkey = fight(1, [1, 1], ['LVL/CENTRAL.NGP', 'MON/MONKEY0.NGP', 'RST/MONKEY.CHR', 'SND/APE_S.BNK', 'RST/MONKEY.AIC', 'SND/APE2_S.BNK'], files=files)
        lizard = fight(1, [3, 3], ['LVL/CENTRAL.NGP', 'MON/LIZARD0.NGP', 'RST/LIZARD.CHR'], files=files)
        t = wmc.table([monkey, lizard], [monkey], files, GAME)
        self.assertEqual(t['monsters']['1']['all'], [CHUNK['RST/MONKEY.CHR'], 40, 41, 42])   # every chunk a fight of 2 reads
        self.assertEqual(t['monsters']['1']['few'], [40])
        self.assertEqual(t['monsters']['3']['few'], [])

    def test_a_file_across_a_chunk_edge_takes_both_chunks(self):
        self.assertEqual(wmc.chunks_of(['A'], [(SECTORS_PER_MIB - 1, 4096, 'A')]), [0, 1])


if __name__ == '__main__':
    unittest.main()
