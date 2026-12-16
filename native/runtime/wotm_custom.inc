// Custom monsters (MODS.md, "Custom monsters"): monsters the game doesn't offer at selection, played in a regular fight. The bosses
// that are Monsters: Goliath Prime (type 13, "assboss", MON/ASSBOSS1.*), the adventure boss in canyon2, and Cerebulon's last two
// forms in the final stage (14 "jelly", MON/JELLY0.*, and 15 "final", MON/FINAL0.*; the first form, the Mecha, is a piece of the
// stage, not a Monster). Included by wotm_overrides.cpp, after wotm_skins.inc. Investigation: git show
// 18bb1d2:docs/investigacoes/2026-10-23/goliath_codigo.md (and goliath_selecao.md).
//
// - TheGame::SetAIMonster: every time an AI joins, retail disables every slot of types 0x1A0, 0x1C0 and 0x1E0 (disableMonster:
//   m_playerNum 0 and drawMe 0 on m_cs, on the shadow and on the _cs at +0x71F8/+0x71FC; in the adventure this is what hides the
//   boss until its cutscene). With a boss as a player it ended up invisible and frozen. Here whatever disableMonster clears on the
//   players (m_monsters[0..3]) is restored after the call; the adventure boss is an AI (m_monsters[4..]) and stays as in retail.
//   Retail also counts every 0x1C0/0x1E0 slot in m_numAIs (both wait hidden in the final stage): a player of those types is taken
//   out of the count, otherwise the loops over m_monsters[4 + i] would read one AI too many (null).
// - Monster::takeHit: on 0x1A0, damage only goes through when the boss's attackState is 4 or 10 or it comes from player 1
//   (attackerId == m_monsters[0]->m_id). With Goliath as a player, the AIs couldn't hurt it. During the call, player 1's m_id is set
//   to the attacker's (the only read of m_monsters[0] in takeHit is that test); the rest of takeHit follows the normal path
//   (blocking, knockback). Only when the Goliath being hit is a player.

#include "wotm_disc.hpp"   // .CHR of the base monster for the camera (camTable)
#include "wotm_custommoves.hpp"   // "rootTurn", "fallBlend", "landOnTouch"
#include "wotm_firecolor.hpp"    // "fireColor", "shotColor"
#include "wotm_mecha.hpp"         // "kind": "mecha"

extern std::atomic<uint32_t> g_wotmFxTint[100];                     // wotm_overrides.cpp: each fx[i]'s color tag (wotm_fx.hpp reads it)
uint32_t wotmObjectMainColor(const uint8_t *rdram, uint32_t node);   // wotm_live.inc (another TU): a model's main vertex color

#include <set>

namespace wotm_custom
{
    constexpr uint32_t kSetAI = wotm::fn::SetAIMonster__7TheGameiiii, kTakeHit = wotm::fn::takeHit__7MonsterP8_fvectorfi;
    constexpr uint32_t kGameObj = wotm::sym::shellGame;
    constexpr uint32_t kMonsters = 0x120380;          // TheGame::m_monsters[8]
    constexpr uint32_t kTypeBits = 0x14, kPlayerNum = 0x18, kId = 0x20, kCs = 0xC, kShadow = 0x1A3C, kCsA = 0x71F8, kCsB = 0x71FC;
    constexpr uint32_t kDrawMe = 0xC, kHeading = 0x68;   // _cs::drawMe (byte), _cs::rot.z
    constexpr uint32_t kDupId = 0x1C;                 // Monster::m_dupId
    constexpr uint32_t kNumAIs = 0x1203E0, kGameMode = 0x1203C8;   // TheGame::m_numAIs, m_gameMode
    constexpr uint32_t kSlots = 0xB80, kSlotStride = 0x11190, kNumSlots = 0x1203D4;   // TheGame::m_slots[16], m_numSlots
    constexpr uint32_t kGoliath = 13u << 5, kJelly = 14u << 5, kFinal = 15u << 5;
    // A boss that is a Monster (selection doesn't offer it; SetAIMonster hides it)
    bool bossType(uint32_t bits) { return bits == kGoliath || bits == kJelly || bits == kFinal; }
    PS2Runtime::RecompiledFunction g_origSetAI = nullptr, g_origTakeHit = nullptr;

    bool isPlayerSlot(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t m)
    {
        for (uint32_t i = 0; i < 4; ++i)
            if (READ32(kGameObj + kMonsters + 4 * i) == m)
                return true;
        return false;
    }

    struct Saved
    {
        uint32_t m = 0, playerNum = 0;
        uint32_t cs[4] = {};
        uint8_t draw[4] = {};
    };

    void setAI(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc != kSetAI)
        {
            g_origSetAI(rdram, ctx, runtime);
            return;
        }
        // outside the adventure, every boss slot (a CPU boss stays visible too); in the adventure, only the players' slots
        const bool adventure = READ32(kGameObj + kGameMode) == 1u;
        const uint32_t cap = wotm_bigfight::past16Active() ? wotm::bigfight::kMaxSlots : wotm::bigfight::kRetailSlots;
        const uint32_t slots = std::min(cap, READ32(kGameObj + kNumSlots));
        Saved saved[wotm::bigfight::kMaxSlots];
        int n = 0;
        for (uint32_t i = 0; i < slots; ++i)
        {
            const uint32_t m = wotm::bigfight::slotAddr(kGameObj, i);
            if (!bossType(READ32(m + kTypeBits)) || (adventure && !isPlayerSlot(rdram, ctx, runtime, m)))
                continue;
            Saved &s = saved[n++];
            s.m = m;
            s.playerNum = READ32(m + kPlayerNum);
            const uint32_t at[4] = {kCs, kShadow, kCsA, kCsB};
            for (int k = 0; k < 4; ++k)
                if ((s.cs[k] = READ32(m + at[k])))
                    s.draw[k] = READ8(s.cs[k] + kDrawMe);
        }
        g_origSetAI(rdram, ctx, runtime);
        int32_t ais = static_cast<int32_t>(READ32(kGameObj + kNumAIs));
        bool players = false;
        for (int j = 0; j < n; ++j)
        {
            const Saved &s = saved[j];
            // An AI in this fight (m_monsters[4..]): aiInit gave it m_playerNum 2, which disableMonster cleared. Only Jelly and
            // Cerebulon: Goliath's AI (Ai::updateAssBoss) needs the points of its own stage
            bool cpu = false;
            const uint32_t bits = READ32(s.m + kTypeBits);
            for (uint32_t i = 0; i < cap - 4u && !cpu && (bits == kJelly || bits == kFinal); ++i)
                cpu = READ32(wotm::bigfight::monsterEntryAddr(kGameObj, 4u + i)) == s.m;
            const bool player = isPlayerSlot(rdram, ctx, runtime, s.m);
            if (!player && !cpu)
                continue;   // loaded but with no AI yet: retail hides it until its own SetAIMonster
            WRITE32(s.m + kPlayerNum, player ? s.playerNum : 2u);
            // the player goes back to how it was; the CPU gets body and shadow on, like a regular AI after SetAIMonster
            // (before it all four are off), and the two extra _cs off, like the player's
            for (int k = 0; k < 4; ++k)
                if (s.cs[k])
                    WRITE8(s.cs[k] + kDrawMe, player ? s.draw[k] : uint8_t(k < 2));
            if (!player)
                continue;
            // counted by retail (m_playerNum 2 before disableMonster, or type 0x1C0/0x1E0); WOTM_AIVSAI's setAIMonsterCounted
            // doesn't subtract it, because it already reads it as zero
            const uint32_t type = READ32(s.m + kTypeBits);
            if (s.playerNum == 2u || type == kJelly || type == kFinal)
                --ais;
            players = true;
        }
        if (players)
            WRITE32(kGameObj + kNumAIs, static_cast<uint32_t>(ais < 0 ? 0 : ais));
    }

    void takeHit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t self = GPR_U32(ctx, 4), attacker = GPR_U32(ctx, 6);
        const uint32_t p1 = ctx->pc == kTakeHit && READ32(self + kTypeBits) == kGoliath && isPlayerSlot(rdram, ctx, runtime, self)
                                ? READ32(kGameObj + kMonsters) : 0;
        const uint32_t oldId = p1 ? READ32(p1 + kId) : 0;
        if (p1)
            WRITE32(p1 + kId, attacker);
        g_origTakeHit(rdram, ctx, runtime);
        if (p1)
            WRITE32(p1 + kId, oldId);
    }

    // Sound: SoundManager::loadMonsterBank (and the low-res one) has no case for the bosses. Goliath's sounds are in the boss bank
    // (gSoundBanks[BANK_MECH], Assemb_s.bnk), which retail only loads in the boss cutscene in canyon2 (canyon2BossIntro); Jelly's
    // and the final form's are in Final_s.bnk (gSoundBanks[BANK_FINAL]), which loadRTSoundBanks only loads in the adventure's final
    // stage. Outside the adventure, the bank request for 0x1A0 becomes SoundManager::loadMechBossSoundBank (same this), as a
    // jump, and the one for 0x1C0/0x1E0 becomes m_banks.loadSoundBank(&gSoundBanks[BANK_FINAL], "Final_s.bnk", autoUnload) (which
    // does nothing when the bank is already loaded: both types in the same fight share one).
    constexpr uint32_t kLoadBank = wotm::fn::loadMonsterBank__12SoundManagerii, kLoadLoBank = wotm::fn::loadLoResMonsterBank__12SoundManagerii,
                       kLoadMech = wotm::fn::loadMechBossSoundBank__12SoundManager,
                       kLoadSoundBank = wotm::fn::loadSoundBank__16SoundBankManagerPPvPci;
    constexpr uint32_t kSndBanks = 0x210, kBankFinal = 24;   // SoundManager::m_banks, BANK_FINAL
    PS2Runtime::RecompiledFunction g_origLoadBank = nullptr, g_origLoadLoBank = nullptr, g_loadMech = nullptr;

    // On-screen name ("%s CRUSHED", "%s WINS"): the type's entry in the 5 copies of MonsterNewNames[17][12] ("assboss", "jelly",
    // "final"); gets monster.json's "name" (up to 11 letters, lowercase like the game's) or `fallback`
    void setShownName(uint8_t *rdram, uint32_t type, const char *fallback)
    {
        std::string shown = fallback;
        if (const wotm::mods::Custom *cu = wotm::mods::Registry::get().customByType(int(type)))
        {
            std::string n = cu->name;
            if (n.size() > 11)   // "GOLIATH PRIME" -> "goliath": cut at the last word that fits
            {
                const size_t sp = n.rfind(' ', 11);
                n = n.substr(0, sp != std::string::npos && sp > 0 ? sp : 11);
            }
            shown.clear();
            for (char ch : n)
                shown += char(std::tolower(static_cast<unsigned char>(ch)));
        }
        for (const uint32_t names : {wotm::sym::MonsterNewNames_006E8958, wotm::sym::MonsterNewNames_006E8D90, wotm::sym::MonsterNewNames_006EAA78,
                                     wotm::sym::MonsterNewNames_006ED318, wotm::sym::MonsterNewNames_006EFEC8})
        {
            const uint32_t e = (names + type * 12) & 0x01FFFFFFu;
            wotm::guestmem::fill(rdram, e, 0, 12);
            wotm::guestmem::copy(rdram, e, shown.data(), shown.size());
        }
    }

    void loadBankCommon(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t entry, PS2Runtime::RecompiledFunction orig)
    {
        const uint32_t bits = ctx->pc == entry ? GPR_U32(ctx, 5) : 0;
        if ((bits == kJelly || bits == kFinal) && READ32(kGameObj + kGameMode) != 1u)
        {
            const uint32_t self = GPR_U32(ctx, 4), autoUnload = GPR_U32(ctx, 6);
            std::fprintf(stderr, "[custom] sound bank for %s (Final_s.bnk)\n", bits == kJelly ? "Jelly" : "Cerebulon");
            setShownName(rdram, bits >> 5, bits == kJelly ? "jelly" : "cerebulon");
            wotm_modes4::call(rdram, ctx, runtime, kLoadSoundBank,
                              {self + kSndBanks, wotm::sym::gSoundBanks + 4 * kBankFinal, wotm_modes4::scratchText(rdram, "Final_s.bnk"), autoUnload});
            ctx->pc = GPR_U32(ctx, 31);
            return;
        }
        if (bits == kGoliath && READ32(kGameObj + kGameMode) != 1u && g_loadMech)
        {
            std::fprintf(stderr, "[custom] sound bank for Goliath (Assemb_s.bnk, loadMechBossSoundBank)\n");
            setShownName(rdram, 13, "goliath");
            ctx->pc = kLoadMech;
            g_loadMech(rdram, ctx, runtime);
            return;
        }
        orig(rdram, ctx, runtime);
    }
    void loadBank(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime) { loadBankCommon(rdram, ctx, runtime, kLoadBank, g_origLoadBank); }
    void loadLoBank(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime) { loadBankCommon(rdram, ctx, runtime, kLoadLoBank, g_origLoadLoBank); }

    // Own .CHR and .AIC ("files", Registry::scanResetFiles). charreset::setCharacter (MonsterTweaks::setActiveMonster, in
    // initAfterDbLoad) and AiReset::setAi (AiTweaks::setActiveAi, in Ai::init) build the file name from the type's MonsterLongNames in
    // resetcom::m_fileName ("lizard"; "rst/lizard1.aic", or "<stage>/lizard1.aic" in the adventure), and the forceRead that follows
    // reads the file into the Monster/Ai the call stored. For a Monster in a custom's costume (its own files' costume or one of its
    // skins) the name becomes the custom's: by costume only, since a custom without "files" can't be told from the game's monster of
    // the same type. Each instance reads its own, so two customs of one type in a fight keep their own numbers.
    constexpr uint32_t kSetCharacter = wotm::fn::setCharacter__9charresetP7Monster, kSetAiReset = wotm::fn::setAi__7AiResetP2Ai;
    constexpr uint32_t kResetFileName = 0xC040, kResetFileNameSize = 0x40;   // resetcom::m_fileName[0x40]
    PS2Runtime::RecompiledFunction g_origSetCharacter = nullptr, g_origSetAiReset = nullptr;
    // The custom whose costume Monster m wears (its model's NGP name gives the costume; bigfight::ngpHolding reads the 32-file table
    // in a fight past 8 monsters), when that custom has its own reset files, sound banks or "specialRoar"
    const wotm::mods::Custom *ownFilesCustom(uint8_t *rdram, uint32_t m)
    {
        const wotm::mods::Registry &r = wotm::mods::Registry::get();
        if (!m || std::none_of(r.customs().begin(), r.customs().end(), wotm::mods::usesOwnFiles))
            return nullptr;
        const uint32_t cs = FAST_READ32(m + kCs) & 0x1FFFFFFFu;
        const int costume = cs ? wotm::mods::costumeOfFile(wotm::bigfight::ngpHolding(rdram, FAST_READ32(cs))) : -1;
        if (costume < 4)
            return nullptr;
        const wotm::mods::Skin *k = r.skinByIndex(int(FAST_READ32(m + kTypeBits) >> 5), costume);
        return k && !k->custom.empty() ? r.custom(k->custom) : nullptr;
    }
    std::string resetName(uint8_t *rdram, uint32_t self)
    {
        const char *s = reinterpret_cast<const char *>(rdram + ((self + kResetFileName) & 0x01FFFFFFu));
        return std::string(s, strnlen(s, kResetFileNameSize));
    }
    void setResetName(uint8_t *rdram, uint32_t self, const std::string &name, const wotm::mods::Custom &cu, const char *what)
    {
        const std::string old = resetName(rdram, self);
        const uint32_t dst = (self + kResetFileName) & 0x01FFFFFFu;
        wotm::guestmem::fill(rdram, dst, 0, kResetFileNameSize);
        wotm::guestmem::copy(rdram, dst, name.data(), std::min<size_t>(name.size(), kResetFileNameSize - 1));
        static std::set<std::string> logged;   // one line per custom and file (the game reads them again every fight)
        if (logged.insert(cu.id + "/" + name).second)
            std::fprintf(stderr, "[custom] %s: own %s (%s instead of %s)\n", cu.id.c_str(), what, name.c_str(), old.c_str());
    }
    void setCharacter(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc != kSetCharacter)
        {
            g_origSetCharacter(rdram, ctx, runtime);
            return;
        }
        const uint32_t self = GPR_U32(ctx, 4), m = GPR_U32(ctx, 5);
        g_origSetCharacter(rdram, ctx, runtime);
        if (const wotm::mods::Custom *cu = ownFilesCustom(rdram, m); cu && cu->ownChr)
            setResetName(rdram, self, cu->resetStem, *cu, ".CHR");
    }
    void setAiReset(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc != kSetAiReset)
        {
            g_origSetAiReset(rdram, ctx, runtime);
            return;
        }
        const uint32_t self = GPR_U32(ctx, 4), ai = GPR_U32(ctx, 5);
        g_origSetAiReset(rdram, ctx, runtime);
        const wotm::mods::Custom *cu = ai ? ownFilesCustom(rdram, READ32(ai)) : nullptr;   // Ai +0: the Monster
        if (!cu || !cu->ownAic)
            return;
        const std::string old = resetName(rdram, self), name = wotm::mods::ownAicName(old, cu->resetStem);
        if (name.empty())
        {
            std::fprintf(stderr, "[custom] %s: unexpected .AIC name (%s); the type's stays\n", cu->id.c_str(), old.c_str());
            return;
        }
        setResetName(rdram, self, name, *cu, ".AIC");
    }

    // Camera: RST/ASSBOSS.CHR carries camera parameters retail never used (at POV 0 the camera sits in front and low:
    // m_00 = (-70, 336, 90) versus Togera's (0, -255, 150)), and RST/JELLY.CHR's sits at Jelly's legs. The monster's camera table
    // (+0x6CF0: 10 POVs of 0xA0, plus 10 for split screen) comes from its .CHR (MonsterTweaks::setActiveMonster) and
    // Cameras::SetCameraPOV copies the requested POV into the camera. A custom with "camera" gets the table from the base monster's
    // .CHR, with the three distances of each POV (m_00, m_10, m_20) scaled: on entry to SetCameraPOV for a camera following the
    // custom, the computed table is written into the monster before the copy.
    // The base's table comes from the .CHR read on the host (mods/ or disc), from the camera key as charreset::readKey reads it
    // (type 0xFC6: after 0x10 bytes, 2 screens of 9 POVs of 0xA0, which go to POVs 0..8 of each screen; the rest of the table stays
    // the monster's). Never read the .CHR through the game inside a hook: calling setActiveMonster twice sometimes left the
    // .CHR's own table on top of the borrowed one.
    constexpr uint32_t kSetPov = wotm::fn::SetCameraPOV__7CamerasiQ26Camera9CameraPOV;
    constexpr uint32_t kCamTable = 0x6CF0, kCamPovs = 20, kCamPov = 0xA0, kCamSplit = 0x640;
    constexpr uint32_t kCameras = wotm::sym::x_7Cameras_m_cameras, kCamStride = 0xEB0, kCamMonster = 0xCF4;
    constexpr uint32_t kChrCameraKey = 0xFC6, kChrKeyData = 0x10, kChrPovs = 9, kChrSplit = kChrPovs * kCamPov, kChrHeader = 12;
    // Without monster.json (WOTM_MATCH=13): Togera's, doubled. With it, the mod's "camera" ({"from", "scale"}).
    constexpr const char *kCamBaseDefault = "lizard";
    constexpr float kCamScaleDefault = 2.0f;
    PS2Runtime::RecompiledFunction g_origSetPov = nullptr;
    std::map<std::string, std::vector<uint8_t>> g_camTables;   // "<base>*<scale>" -> finished table (empty = failed)

    // .CHR camera key -> table (on top of `cam`, the monster's own); false without the key
    bool chrCamera(const std::vector<uint8_t> &file, std::vector<uint8_t> &cam)
    {
        auto rd = [&](size_t o) { uint32_t v = 0; if (o + 4 <= file.size()) std::memcpy(&v, &file[o], 4); return v; };
        for (size_t o = kChrHeader; o + 8 <= file.size();)
        {
            const uint32_t type = rd(o), size = rd(o + 4);
            if (type == 1 || size < 8)
                break;
            if (type == kChrCameraKey && o + kChrKeyData + 2 * kChrSplit <= file.size())
            {
                for (uint32_t s = 0; s < 2; ++s)
                    for (uint32_t p = 0; p < kChrPovs; ++p)
                    {
                        const uint8_t *src = &file[o + kChrKeyData + s * kChrSplit + p * kCamPov];
                        uint8_t *dst = &cam[s * kCamSplit + p * kCamPov];
                        for (uint32_t v = 0; v < 3; ++v)   // m_00, m_10, m_20 (without w)
                            std::memcpy(dst + v * 16, src + v * 16, 12);
                        std::memcpy(dst + 0x30, src + 0x30, 0x94 - 0x30);   // 3 PitchChange and the scalars
                        std::memcpy(dst + 0x94, src + 0x98, 4);             // 0x94 and 0x98 are swapped in readKey
                        std::memcpy(dst + 0x98, src + 0x94, 4);
                        std::memcpy(dst + 0x9C, src + 0x9C, 4);
                    }
                return true;
            }
            o += size;
        }
        return false;
    }

    const std::vector<uint8_t> &camTable(uint8_t *rdram, uint32_t m, const std::string &base, float scale, const char *who)
    {
        const std::string key = base + "*" + std::to_string(scale);
        if (const auto it = g_camTables.find(key); it != g_camTables.end())
            return it->second;
        std::vector<uint8_t> &cam = g_camTables[key];
        std::string up = base;
        for (char &ch : up)
            ch = char(std::toupper(static_cast<unsigned char>(ch)));
        const std::string rel = "RST/" + up + ".CHR";
        std::vector<uint8_t> file;
        const std::string host = wotm::mods::Registry::get().hostPath(rel);
        if (!host.empty())
        {
            std::ifstream in(std::filesystem::u8path(host), std::ios::binary);
            file.assign(std::istreambuf_iterator<char>(in), {});
        }
        else
        {
            const PS2Runtime::IoPaths &io = PS2Runtime::getIoPaths();
            wotm::disc::readFile(io.cdRoot, io.cdImage.string(), rel, file);
        }
        const uint8_t *const mon = rdram + ((m + kCamTable) & 0x01FFFFFFu);
        std::vector<uint8_t> table(mon, mon + kCamPovs * kCamPov);
        if (!chrCamera(file, table))
        {
            std::fprintf(stderr, "[custom] %s: camera from %s did not load (%s); keeping its own .CHR's\n", who, rel.c_str(),
                         file.empty() ? "file not found" : "no camera key");
            return cam;
        }
        cam = std::move(table);
        for (uint32_t p = 0; p < kCamPovs; ++p)
            for (uint32_t v = 0; v < 3; ++v)
                for (uint32_t c = 0; c < 3; ++c)
                {
                    float f;
                    std::memcpy(&f, &cam[p * kCamPov + v * 16 + c * 4], 4);
                    f *= scale;
                    std::memcpy(&cam[p * kCamPov + v * 16 + c * 4], &f, 4);
                }
        float d10[3];
        std::memcpy(d10, cam.data(), 12);
        std::fprintf(stderr, "[custom] %s: camera from %s, distances x%.2f (POV 0: %.0f, %.0f, %.0f)\n", who, rel.c_str(), scale, d10[0], d10[1], d10[2]);
        return cam;
    }

    void setPov(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t view = GPR_U32(ctx, 4);
        const uint32_t m = ctx->pc == kSetPov && view < 4 ? READ32(kCameras + view * kCamStride + kCamMonster) : 0;
        const uint32_t type = m ? READ32(m + kTypeBits) >> 5 : 0;
        const wotm::mods::Custom *cu = type ? wotm::mods::Registry::get().customByType(int(type)) : nullptr;
        const char *base = cu && !cu->cameraFrom.empty() ? cu->cameraFrom.c_str() : type == 13 && !cu ? kCamBaseDefault : nullptr;
        if (base)
        {
            const float scale = cu && !cu->cameraFrom.empty() ? cu->cameraScale : kCamScaleDefault;
            const std::vector<uint8_t> &cam = camTable(rdram, m, base, scale, cu ? cu->id.c_str() : "assboss");
            if (!cam.empty())
                wotm::guestmem::copy(rdram, ((m + kCamTable) & 0x01FFFFFFu), cam.data(), cam.size());
        }
        g_origSetPov(rdram, ctx, runtime);
    }
    // Javelin (StateJavelin): Weapon::DetonateWeapon calls Monster::attachPickupImpaler on the victim, which enters StateImpaled via
    // enterNewState without transitionOK (which would have blocked anyone lacking anims 0x8E..0x90). StateImpaled::update only exits
    // when anim 0x90 ends; without it (ASSBOSS0/1) the victim was stuck forever. Without those anims, the hook does what retail does
    // with an invalid pickup: killPickup(it, 1) and return. The object's hit (dispatchHit) lands as a regular one. Investigation: 18bb1d2:docs/investigacoes/2026-10-23/goliath_impale.md.
    constexpr uint32_t kImpale = wotm::fn::attachPickupImpaler__7MonsterGQ2t10LinkedList1ZP6Pickup8IteratorP8_fvector,
                       kKillPickup = wotm::fn::killPickup__12LevelPickupsGQ2t10LinkedList1ZP6Pickup8Iteratori;
    constexpr uint32_t kAnims = 0x1CF0, kAnimStride = 0x10;   // Monster::m_anims[id].ci
    PS2Runtime::RecompiledFunction g_origImpale = nullptr, g_killPickup = nullptr;

    void impale(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t m = GPR_U32(ctx, 4);
        bool has = true;
        if (ctx->pc == kImpale && g_killPickup)
            for (uint32_t id = 0x8E; id <= 0x90; ++id)
                has = has && READ32(m + kAnims + id * kAnimStride) != 0;
        if (has)
        {
            g_origImpale(rdram, ctx, runtime);
            return;
        }
        std::fprintf(stderr, "[custom] javelin: monster type %u has no impaled anims; becomes a regular hit\n", READ32(m + kTypeBits) >> 5);
        ctx->r[4] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(GPR_U32(ctx, 5))));
        ctx->r[5] = _mm_set_epi64x(0, 1);
        ctx->pc = kKillPickup;
        g_killPickup(rdram, ctx, runtime);
    }
    // Spin (StateTopSpin, Monster+0x10EBC; investigation 18bb1d2:docs/investigacoes/2026-10-23/goliath_topspin.md). On regular monsters X+Square (PadFlags +0x38) is
    // StateCrowdControl (+0xF3F0), which never starts on Goliath (it asks for the type's effect anim, which Goliath lacks). Only the
    // boss AI entered TopSpin, via setAssBossState(12). With Goliath as a player:
    //  - StateCrowdControl::transitionOK: X+Square on the ground (Idle or Run), with attacks enabled, not holding a large object and
    //    TopSpin's transitionOK accepted;
    //  - Monster::enterNewState: CrowdControl becomes TopSpin;
    //  - StateTopSpin::update: the full hit (damage, push, sound) only lands on m_monsters[0], which is Goliath itself; during the call
    //    it is set to the nearest living AI;
    //  - Ai::setAssBossState (called by update on every hit): only acts for the adventure boss (whose owner is assBoss).
    constexpr uint32_t kCrowdOK = wotm::fn::transitionOK__17StateCrowdControl, kEnterState = wotm::fn::enterNewState__7MonsterP12MonsterState,
                       kSpinUpdate = wotm::fn::update__12StateTopSpin, kSpinOK = wotm::fn::transitionOK__12StateTopSpin,
                       kSetBossState = wotm::fn::setAssBossState__2Aii, kHoldingLarge = wotm::fn::isHoldingLarge__7Monster,
                       kPadFrame = wotm::fn::x__vc__8PadFlagsi;
    constexpr uint32_t kSpecialState = 0x7980, kMonsterSound = 0x1A7C;   // Monster::m_specialState, Monster::m_sound
    constexpr uint32_t kStateOwner = 0xC, kCurState = 0x34, kIdle = 0x7984, kRun = 0x79AC, kCrowd = 0xF3F0, kSpin = 0x10EBC, kTazer = 0x11130;
    constexpr uint32_t kAttacksOn = 0x4A, kPad = 0x5040, kPadSpin = 0x38, kDead = 0xE8, kNumMonsters = 0x1203D8, kTrans = 0x10;
    PS2Runtime::RecompiledFunction g_origCrowdOK = nullptr, g_origEnterState = nullptr, g_origSpinUpdate = nullptr, g_origSetBossState = nullptr;

    bool goliathPlayer(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t m)
    {
        return m && READ32(m + kTypeBits) == kGoliath && isPlayerSlot(rdram, ctx, runtime, m);
    }
    void ret(R5900Context *ctx, uint32_t v0)
    {
        ctx->r[2] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(v0)));
        ctx->pc = GPR_U32(ctx, 31);
    }

    void crowdOK(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t m = ctx->pc == kCrowdOK ? READ32(GPR_U32(ctx, 4) + kStateOwner) : 0;
        if (!goliathPlayer(rdram, ctx, runtime, m))
        {
            g_origCrowdOK(rdram, ctx, runtime);
            return;
        }
        using wotm_modes4::call;
        const uint32_t st = READ32(m + kCurState);
        bool ok = READ8(m + kAttacksOn) != 0 && (st == m + kIdle || st == m + kRun);
        ok = ok && READ16(call(rdram, ctx, runtime, kPadFrame, {m + kPad, 0u}) + kPadSpin) != 0;
        ok = ok && call(rdram, ctx, runtime, kHoldingLarge, {m}) == 0 && call(rdram, ctx, runtime, kSpinOK, {m + kSpin}) != 0;
        ret(ctx, ok ? 1u : 0u);
    }

    bool isMecha(uint8_t *rdram, uint32_t m);   // the Mecha's section, below
    void enterState(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t m = GPR_U32(ctx, 4);
        if (ctx->pc == kEnterState && GPR_U32(ctx, 5) == m + kCrowd && goliathPlayer(rdram, ctx, runtime, m))
        {
            ctx->r[5] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(m + kSpin)));
            std::fprintf(stderr, "[custom] Goliath: spin (X+Square)\n");
        }
        if (ctx->pc == kEnterState && GPR_U32(ctx, 5) == m + kTazer && READ32(m + kTypeBits) == kJelly && isPlayerSlot(rdram, ctx, runtime, m))
            std::fprintf(stderr, "[custom] %s (%s)\n", isMecha(rdram, m) ? "Mecha: laser" : "Jelly: shock", READ32(m + kPlayerNum) == 2u ? "AI" : "Triangle+Circle");
        // "specialRoar": on entering the special's state (Monster::m_specialState, +0x7980), MonsterSound::playSignatureSound, which
        // the own bank hook (wotm_snd.inc) plays from the custom's .BNK
        const uint32_t next = GPR_U32(ctx, 5);
        const bool roar = ctx->pc == kEnterState && m && next && next == READ32(m + kSpecialState) && next != READ32(m + kCurState);
        if (const wotm::mods::Custom *cu = roar ? ownFilesCustom(rdram, m) : nullptr; cu && cu->specialRoar)
        {
            wotm_modes4::call(rdram, ctx, runtime, wotm::fn::playSignatureSound__12MonsterSound, {m + kMonsterSound});
            std::fprintf(stderr, "[custom] %s: cry on the special\n", cu->id.c_str());
        }
        g_origEnterState(rdram, ctx, runtime);
    }

    void spinUpdate(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t m = ctx->pc == kSpinUpdate ? READ32(GPR_U32(ctx, 4) + kStateOwner) : 0;
        uint32_t near = 0;
        if (goliathPlayer(rdram, ctx, runtime, m))
        {
            const uint32_t cs = READ32(m + kCs), n = std::min(8u, READ32(kGameObj + kNumMonsters));
            float best = 1e30f, p[3], q[3];
            std::memcpy(p, rdram + ((cs + kTrans) & 0x01FFFFFFu), 12);
            for (uint32_t i = 0; i < n && cs; ++i)
            {
                const uint32_t o = READ32(kGameObj + kMonsters + 4 * i), ocs = o ? READ32(o + kCs) : 0;
                if (!ocs || o == m || READ32(o + kPlayerNum) != 2u || READ8(o + kDead))
                    continue;
                std::memcpy(q, rdram + ((ocs + kTrans) & 0x01FFFFFFu), 12);
                const float d = (q[0] - p[0]) * (q[0] - p[0]) + (q[1] - p[1]) * (q[1] - p[1]) + (q[2] - p[2]) * (q[2] - p[2]);
                if (d < best)
                    best = d, near = o;
            }
        }
        const uint32_t p1 = near ? READ32(kGameObj + kMonsters) : 0;
        if (near)
            WRITE32(kGameObj + kMonsters, near);
        g_origSpinUpdate(rdram, ctx, runtime);
        if (near)
            WRITE32(kGameObj + kMonsters, p1);
    }

    void setBossState(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kSetBossState)
        {
            const uint32_t boss = READ32(wotm::sym::assBoss);
            if (!boss || READ32(GPR_U32(ctx, 4)) != boss)
            {
                ctx->pc = GPR_U32(ctx, 31);   // void: only the adventure boss (or WOTM_AIVSAI, which runs initAssBoss)
                return;
            }
        }
        g_origSetBossState(rdram, ctx, runtime);
    }
    // Look-at (18bb1d2:docs/investigacoes/2026-10-23/goliath_lockon.md): Monster::updateLookAt turns the head toward the nearest enemy
    // (getLookAtTarget) through anims 154/155. On ASSBOSS they rotate the whole turret (28 of the 30 pieces) by up to 90 degrees,
    // which looks like a permanent lock-on. For Goliath as a player, no look-at target: the turret stays centered; with lock-on
    // (both triggers) it aims via getTarget, like a regular monster. The adventure boss and Goliath under AI follow retail.
    constexpr uint32_t kLookAt = wotm::fn::getLookAtTarget__7Monster;
    PS2Runtime::RecompiledFunction g_origLookAt = nullptr;

    void lookAt(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t m = GPR_U32(ctx, 4);
        if (ctx->pc == kLookAt && goliathPlayer(rdram, ctx, runtime, m) && READ32(m + kPlayerNum) != 2u)
        {
            ret(ctx, 0);
            return;
        }
        g_origLookAt(rdram, ctx, runtime);
    }
    // Jelly's shock (StateUltraTazer, Monster+0x11130): retail's transitionOK only checks the anims and isSpecialAvailable
    // (m_specialWeapon), with no button; in the final stage FinalBoss::updateJelly's script decides. With Jelly as a player the shock
    // fired on its own: here it only starts with Triangle+Circle held on the player's pad (inputGetPadButtons for the pad at the
    // position in m_monsters[0..3]; it is the special-move combo of regular monsters in layout A, PadEntry +0x36, so Jelly
    // stays still and transitionOK
    // keeps being polled). Jelly under AI (m_playerNum 2) and the adventure one follow retail.
    constexpr uint32_t kTazerOK = wotm::fn::transitionOK__15StateUltraTazer, kPadButtons = wotm::fn::inputGetPadButtons__Fi;
    constexpr uint32_t kBtnTriangle = 0x1000, kBtnCircle = 0x2000;   // libpad (inputGetPadButtons already inverts the active-low bits)
    constexpr uint32_t kTazerUpdate = wotm::fn::update__15StateUltraTazer;
    constexpr float kTazerReach = 1200.f, kTazerKeep = 1500.f;   // nearest enemy distance to start and to keep the shock going
    PS2Runtime::RecompiledFunction g_origTazerOK = nullptr, g_origTazerUpdate = nullptr;
    bool g_tazerHeld[4] = {};   // Triangle+Circle already held on the previous targetless transitionOK call (per player)

    // Nearest living, active monster (m_playerNum 1 or 2) in another slot to `m`, at most `maxDist` away; 0 if none
    uint32_t nearestEnemy(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t m, float maxDist, float *dist)
    {
        const uint32_t cap = wotm_bigfight::past16Active() ? wotm::bigfight::kMaxSlots : wotm::bigfight::kRetailSlots;
        const uint32_t cs = READ32(m + kCs), slots = std::min(cap, READ32(kGameObj + kNumSlots));
        if (!cs)
            return 0;
        float p[3], q[3], best = maxDist * maxDist;
        uint32_t near = 0;
        std::memcpy(p, rdram + ((cs + kTrans) & 0x01FFFFFFu), 12);
        for (uint32_t i = 0; i < slots; ++i)
        {
            const uint32_t o = wotm::bigfight::slotAddr(kGameObj, i), ocs = READ32(o + kCs), pn = READ32(o + kPlayerNum);
            if (o == m || !ocs || (pn != 1u && pn != 2u) || READ8(o + kDead))
                continue;
            std::memcpy(q, rdram + ((ocs + kTrans) & 0x01FFFFFFu), 12);
            const float d = (q[0] - p[0]) * (q[0] - p[0]) + (q[1] - p[1]) * (q[1] - p[1]) + (q[2] - p[2]) * (q[2] - p[2]);
            if (d < best)
                best = d, near = o;
        }
        if (dist)
            *dist = std::sqrt(best);
        return near;
    }

    // The Mecha ("kind": "mecha": tools/mechamon.py's files on Jelly's base; MODS.md, "Mecha"), ported from Yan Moura's (upstream
    // yanm1103). Its rules are wotm::mecha's (wotm_mecha.hpp) and the game structures sit in its guest block. The shot uses Jelly's
    // StateUltraTazer only as the animation script (charge, burst, shut down: the robot's 160/161/162) and timer (+0x2C, 180 frames):
    // during the burst the original update stays out (no shock beams) and the beam is the boss's (mechaLaser). A CPU aims at the nearest
    // enemy's chest, a player through the turret camera (wotm_mechacam.inc).
    namespace mc = wotm::mecha;
    constexpr uint32_t kGetHandle = wotm::fn::animationGetHandle__FP11_animHandleUiUiUi, kAnimStart = wotm::fn::animationStart__FG11_animHandleb,
                       kAnimTrans = wotm::fn::animationTransitionInto__FR11_animHandlefii, kAnimPercent = wotm::fn::animationSetToPercent__FG11_animHandlefi;
    constexpr uint32_t kBlendInit = wotm::fn::init__9AnimBlendR11_animHandle, kBlendRampIn = wotm::fn::rampIn__9AnimBlendf,
                       kBlendSpeed = wotm::fn::setSpeed__9AnimBlendf, kBlendPercent = wotm::fn::setPercent__9AnimBlendf;
    constexpr uint32_t kLos = wotm::fn::hdLosCSTest__FP8_fvectorT0P9_hdResulti, kHitCreate = wotm::fn::create__8HitEvent,
                       kDispatchHit = wotm::fn::dispatchHit__12InteractivesP8_fvectorfii, kCreditHit = wotm::fn::creditHit__11HurtHistoryif,
                       kFx = wotm::fn::particleCreateFx__FP8_fvectorifPA3_ff, kRand = wotm::fn::mathfRandf__Fff;
    constexpr uint32_t kTakeDamage = wotm::fn::takeDamage__7MonsterfbP7Monster;
    // the boss's sounds (FinalBossSound, Final_s.bnk, which a Jelly-based monster loads); the laser loop (sound 5) follows the mouth.
    // The monster hit plays the impact loop by itself with MonsterSound +0x8 (Monster +0x1A84) = 1 on the frame, as with the boss;
    // both loops are stopped by hand at the end of the burst (the game's timeout counts fields, stopped in the port)
    constexpr uint32_t kSndReady = wotm::fn::playGetReadyToFireSound__14FinalBossSoundP8_fvector,
                       kSndShieldUp = wotm::fn::playShieldPowerUpSound__14FinalBossSoundP8_fvector,
                       kSndShieldDown = wotm::fn::playShieldPowerDownSound__14FinalBossSoundP8_fvector,
                       kSndLaser = wotm::fn::updateMechLaser__14FinalBossSoundP8_fvector, kLoopStop = wotm::fn::terminateLoop__11LoopManagerPUi,
                       kImpactStop = wotm::fn::stopMechaLaserImpactSound__12MonsterSound, kLoopManager = wotm::sym::gLoopManager;
    constexpr uint32_t kSpecialWeapon = 0xF3, kHealth = 0x44C, kLaserHitFlag = 0x1A84;   // Monster::m_specialWeapon, m_health
    constexpr uint32_t kLocMuzzle = 0x3E50, kLocChest = 0x3E30;   // the locators' world positions: the laser's tip (0x80B), the chest (0x809)
    constexpr uint32_t kTazerPhase = 0x40, kTazerFiring = 0xA1, kTazerTimer = 0x2C;   // StateUltraTazer: phase, the burst's, frames left
    constexpr uint32_t kShieldCi = kJelly + 0x18, kLaserCi = kJelly + 0x19;   // the instances' ids in MECHA.NGP
    constexpr uint32_t kTurretYaw = 290, kTurretPitch = 291;   // the turret's animations in the main instance (the boss's 11 and 12)
    mc::Mecha g_mechas[mc::kMaxMechas];   // a rollback piece (wotm_rollback.inc)
    PS2Runtime::RecompiledFunction g_origTakeDamage = nullptr;

    // WOTM_MECHATEST=1: a test with no controller: a player's Mecha fires whenever its shield allows
    bool mechaTest()
    {
        static const bool on = [] { const char *e = std::getenv("WOTM_MECHATEST"); return e && *e && *e != '0'; }();
        return on && !wotm_netstatus::g_active;   // it changes the fight: never in a network match, where the other PCs lack it
    }
    bool isMecha(uint8_t *rdram, uint32_t m)
    {
        if (!m || FAST_READ32(m + kTypeBits) != kJelly)
            return false;
        const wotm::mods::Custom *cu = ownFilesCustom(rdram, m);
        return cu && cu->kind == "mecha";
    }
    // The slot Mecha `m` already holds (mechaSlot set it up), or -1
    int findMecha(uint8_t *rdram, uint32_t m)
    {
        for (int i = 0; i < mc::kMaxMechas; ++i)
            if (m && g_mechas[i].m == m && isMecha(rdram, m))
                return i;
        return -1;
    }
    void readVec(uint8_t *rdram, uint32_t a, float *v) { std::memcpy(v, rdram + a, 12); }
    void writeVec(uint8_t *rdram, uint32_t a, const float *v)
    {
        const float w[4] = {v[0], v[1], v[2], 0.f};
        wotm::guestmem::copy(rdram, a, w, 16);
    }
    float gameRand(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, float lo, float hi)
    {
        return wotm_coop::callF(rdram, ctx, runtime, kRand, {}, {lo, hi});
    }

    // Mecha `m`'s slot (taking the handles and setting up the turret's blends on this load); -1 if `m` is not a Mecha or both are taken
    int mechaSlot(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t m)
    {
        if (!isMecha(rdram, m))
            return -1;
        const uint32_t cs = READ32(m + kCs) & 0x1FFFFFFFu, ep = cs ? READ32(cs) & 0x1FFFFFFFu : 0;
        if (const int i = findMecha(rdram, m); i >= 0 && g_mechas[i].ep == ep)
            return i;
        int slot = -1;
        for (int i = 0; i < mc::kMaxMechas && slot < 0; ++i)
            if (g_mechas[i].m == m || !isMecha(rdram, g_mechas[i].m))
                slot = i;
        if (slot < 0)
        {
            static bool logged = false;
            if (!logged)
                std::fprintf(stderr, "[custom] Mecha: only %d Mechas get the shield and laser; the others fight as Jelly\n", mc::kMaxMechas);
            logged = true;
            return -1;
        }
        mc::start(g_mechas[slot], m, ep);
        wotm::guestmem::fill(rdram, mc::handle(slot, 0), 0, mc::kStride);
        const uint32_t dup = READ32(m + kDupId);
        using wotm_modes4::call;
        for (int k = 0; k < 3; ++k)
            call(rdram, ctx, runtime, kGetHandle, {mc::handle(slot, k), kShieldCi, dup, uint32_t(k)});
        call(rdram, ctx, runtime, kGetHandle, {mc::handle(slot, 3), kLaserCi, dup, 0u});
        call(rdram, ctx, runtime, kGetHandle, {mc::handle(slot, 4), kJelly, dup, kTurretYaw});
        call(rdram, ctx, runtime, kGetHandle, {mc::handle(slot, 5), kJelly, dup, kTurretPitch});
        const bool ok = READ32(mc::handle(slot, 1)) && READ32(mc::handle(slot, 3)) && READ32(mc::handle(slot, 4));
        std::fprintf(stderr, "[custom] Mecha (dup %u): shield, laser and turret %s\n", dup, ok ? "found" : "MISSING (rebuild with tools/mechamon.py)");
        call(rdram, ctx, runtime, kAnimStart, {mc::handle(slot, 1), 1u});   // the shield raises on entry, as in initAfter
        wotm_coop::callF(rdram, ctx, runtime, kAnimPercent, {mc::handle(slot, 3), 1u}, {0.f});
        // the turret: FinalBoss::initAfter's two blends (modifier, priority 999, stopped in the middle)
        for (int j = 0; j < 2; ++j)
        {
            const uint32_t b = mc::blend(slot, j);
            wotm::guestmem::put<uint8_t>(rdram, b + 0xD, 4);
            wotm::guestmem::put<int16_t>(rdram, b + 0xE, 999);
            wotm::guestmem::put<float>(rdram, b + 0x64, 1.f);
            call(rdram, ctx, runtime, kBlendInit, {b, mc::handle(slot, 4 + j)});
            wotm_coop::callF(rdram, ctx, runtime, kBlendRampIn, {b}, {200.f});
            wotm_coop::callF(rdram, ctx, runtime, kBlendSpeed, {b}, {0.f});
            wotm_coop::callF(rdram, ctx, runtime, kBlendPercent, {b}, {0.5f});
        }
        return slot;
    }
    // A player's Mecha aiming its laser through the turret camera (wotm_mechacam.inc): its sticks and mouse turn the aim, not the orbit
    bool mechaAiming(uint8_t *rdram, uint32_t m)
    {
        const int i = findMecha(rdram, m);
        return i >= 0 && g_mechas[i].aiming;
    }
    void setTurret(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, int slot)
    {
        wotm_coop::callF(rdram, ctx, runtime, kBlendPercent, {mc::blend(slot, 0)}, {g_mechas[slot].yaw});
        wotm_coop::callF(rdram, ctx, runtime, kBlendPercent, {mc::blend(slot, 1)}, {g_mechas[slot].pitch});
    }
    // One of FinalBossSound's positional sounds (fn) at p
    void mechaSound(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, int slot, uint32_t fn, const float *p)
    {
        writeVec(rdram, mc::kFxAt, p);
        wotm_modes4::call(rdram, ctx, runtime, fn, {mc::sound(slot), mc::kFxAt});
    }
    void mechaSoundAtBody(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, int slot, uint32_t fn)
    {
        float p[3];
        readVec(rdram, (READ32(g_mechas[slot].m + kCs) & 0x1FFFFFFFu) + kTrans, p);
        mechaSound(rdram, ctx, runtime, slot, fn, p);
    }
    // The end of a burst: the laser's loop and the impact's on the last monster hit
    void stopLaserSound(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, int slot)
    {
        mc::Mecha &s = g_mechas[slot];
        if (READ32(mc::sound(slot) + 4))
            wotm_modes4::call(rdram, ctx, runtime, kLoopStop, {kLoopManager, mc::sound(slot) + 4});
        if (s.lastTarget)
            wotm_modes4::call(rdram, ctx, runtime, kImpactStop, {s.lastTarget + kMonsterSound});
        s.lastTarget = 0;
    }
    // After Monster::update of a Mecha: the turret back to the front outside the shot, the shield's cycle (wotm::mecha::step)
    void mechaFrame(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t m)
    {
        const int slot = mechaSlot(rdram, ctx, runtime, m);
        if (slot < 0)
            return;
        mc::Mecha &s = g_mechas[slot];
        const bool inTazer = READ32(m + kCurState) == m + kTazer;
        if (!inTazer && mc::turretRelax(s))
            setTurret(rdram, ctx, runtime, slot);
        const mc::Step st = mc::step(s, inTazer);
        if (st.ready)
            mechaSoundAtBody(rdram, ctx, runtime, slot, kSndReady);
        if (st.stopLaser)
            stopLaserSound(rdram, ctx, runtime, slot);
        if (st.shieldDown)
        {
            mechaSoundAtBody(rdram, ctx, runtime, slot, kSndShieldDown);
            wotm_coop::callF(rdram, ctx, runtime, kAnimTrans, {mc::handle(slot, 0), 1u, 1u}, {50.f});
            wotm_coop::callF(rdram, ctx, runtime, kAnimPercent, {mc::handle(slot, 3), 1u}, {0.f});
            std::fprintf(stderr, "[custom] Mecha: shield down (%u frames of full damage); burst: %u frames on a monster (-%.1f health), %u on objects\n",
                         mc::kShieldDownFrames, s.hitMon, s.dealt, s.hitObj);
            s.hitMon = s.hitObj = 0;
            s.dealt = 0.f;
        }
        if (st.shieldUp)
        {
            wotm_modes4::call(rdram, ctx, runtime, kAnimStart, {mc::handle(slot, 1), 1u});
            mechaSoundAtBody(rdram, ctx, runtime, slot, kSndShieldUp);
            std::fprintf(stderr, "[custom] Mecha: shield back up\n");
        }
        if (st.glow)
            wotm_coop::callF(rdram, ctx, runtime, kAnimTrans, {mc::handle(slot, 2), 1u, 1u}, {50.f});
    }
    // Monster::takeDamage(float dmg, bool, Monster *src): with the shield up a Mecha takes kShieldDamage of the damage
    void takeDamage(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t m = ctx->pc == kTakeDamage ? GPR_U32(ctx, 4) : 0;
        const int slot = m && ctx->f[12] > 0.f ? mechaSlot(rdram, ctx, runtime, m) : -1;
        if (slot >= 0)
            ctx->f[12] *= mc::damageScale(g_mechas[slot]);
        g_origTakeDamage(rdram, ctx, runtime);
    }
    // One frame of the burst: the turret turns toward the aim (blends 290/291, the boss's m_blend1/m_blend2) and a line of sight from
    // the mouth (0x80B) up to kLaserLen toward it. A monster hit takes kLaserDamage (takeDamage credited to the Mecha, no recoil, as
    // the boss does) and is pushed; buildings and objects add up in the HurtHistory and take a 5.01 hit every 5 (as the boss); sparks
    // at the point (fx 0x58/0x21/0x1F, 1 in 8 each, from the game's own random numbers); the laser instance stretches to the point.
    void mechaLaser(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, int slot, uint32_t m, bool first)
    {
        mc::Mecha &s = g_mechas[slot];
        s.fired = 1;
        const uint32_t id = READ32(m + kId), mcs = READ32(m + kCs) & 0x1FFFFFFFu;
        if (first)
            wotm::guestmem::fill(rdram, mc::hurt(slot), 0, 0x84);
        float mouth[3], aim[3], body;
        readVec(rdram, m + kLocMuzzle, mouth);
        std::memcpy(&body, rdram + mcs + kHeading, 4);
        if (s.aiming)   // a player: along the turret camera's aim from its eye (wotm_mechacam.inc), to the first obstacle past the mouth
        {
            float bodyAt[3], eye[3], ray[3];
            readVec(rdram, mcs + kTrans, bodyAt);
            mc::laserEye(s, bodyAt, mouth, eye);
            mc::aimDir(s, ray);
            const float skip = std::fmax(0.f, (mouth[0] - eye[0]) * ray[0] + (mouth[1] - eye[1]) * ray[1] + (mouth[2] - eye[2]) * ray[2]);
            const float from[3] = {eye[0] + ray[0] * skip, eye[1] + ray[1] * skip, eye[2] + ray[2] * skip};
            const float far = skip + 2.f * mc::kLaserLen;
            const float to[3] = {eye[0] + ray[0] * far, eye[1] + ray[1] * far, eye[2] + ray[2] * far};
            writeVec(rdram, mc::kFrom, from);
            writeVec(rdram, mc::kTo, to);
            wotm::guestmem::fill(rdram, mc::kResult, 0, 0x30);
            wotm_coop::callF(rdram, ctx, runtime, kLos, {mc::kFrom, mc::kTo, mc::kResult, id}, {});
            if (READ8(mc::kResult))
                readVec(rdram, mc::kResult + 0x10, aim);
            else
                std::memcpy(aim, to, 12);
        }
        else if (const uint32_t t = nearestEnemy(rdram, ctx, runtime, m, 1e9f, nullptr))
            readVec(rdram, t + kLocChest, aim);
        else
            mc::aimAhead(mouth, body, aim);
        float dir[3] = {aim[0] - mouth[0], aim[1] - mouth[1], aim[2] - mouth[2]};
        const float d = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
        if (d < 1.f)
            return;
        for (float &c : dir)
            c /= d;
        const float horiz = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1]);
        float yaw, pitch;
        mc::turretTarget(dir, body, yaw, pitch);
        mc::turretToward(s, yaw, pitch);
        setTurret(rdram, ctx, runtime, slot);

        const float to[3] = {mouth[0] + dir[0] * mc::kLaserLen, mouth[1] + dir[1] * mc::kLaserLen, mouth[2] + dir[2] * mc::kLaserLen};
        writeVec(rdram, mc::kFrom, mouth);
        writeVec(rdram, mc::kTo, to);
        wotm::guestmem::fill(rdram, mc::kResult, 0, 0x30);
        wotm_coop::callF(rdram, ctx, runtime, kLos, {mc::kFrom, mc::kTo, mc::kResult, id}, {});
        float len = 1.f;
        if (READ8(mc::kResult))
        {
            float pt[3];
            readVec(rdram, mc::kResult + 0x10, pt);
            len = std::sqrt((pt[0] - mouth[0]) * (pt[0] - mouth[0]) + (pt[1] - mouth[1]) * (pt[1] - mouth[1]) + (pt[2] - mouth[2]) * (pt[2] - mouth[2])) /
                  mc::kLaserLen;
            writeVec(rdram, mc::kPoint, pt);
            const uint32_t ids = READ32(mc::kResult + 4), id2 = ids & 0x7FFu;
            // the monster hit: the slot whose m_id matches id2 (the boss compares id2 with the player's m_id); every slot of a
            // past-16 fight
            const uint32_t cap = wotm_bigfight::past16Active() ? wotm::bigfight::kMaxSlots : wotm::bigfight::kRetailSlots;
            const uint32_t slots = std::min(cap, READ32(kGameObj + kNumSlots));
            uint32_t hit = 0;
            for (uint32_t i = 0; id2 && i < slots && !hit; ++i)
            {
                const uint32_t o = wotm::bigfight::slotAddr(kGameObj, i);
                if (o != m && READ32(o + kCs) && (READ32(o + kId) & 0x7FFu) == id2)
                    hit = o;
            }
            if (hit)
            {
                if (!READ8(hit + kDead))
                {
                    float hp0, hp1;
                    std::memcpy(&hp0, rdram + hit + kHealth, 4);
                    wotm_coop::callF(rdram, ctx, runtime, kTakeDamage, {hit, 0u, m}, {mc::kLaserDamage});
                    std::memcpy(&hp1, rdram + hit + kHealth, 4);
                    s.dealt += hp0 - hp1;
                }
                ++s.hitMon;
                WRITE32(hit + kLaserHitFlag, 1u);   // the impact loop (MonsterSound::updateGeneralMonsterSounds)
                if (s.lastTarget && s.lastTarget != hit)
                    wotm_modes4::call(rdram, ctx, runtime, kImpactStop, {s.lastTarget + kMonsterSound});
                s.lastTarget = hit;
                const uint32_t tcs = READ32(hit + kCs) & 0x1FFFFFFFu;
                if (tcs && horiz > 0.01f)   // the boss's push: on the ground, along the beam
                {
                    float tp[3];
                    readVec(rdram, tcs + kTrans, tp);
                    tp[0] += dir[0] / horiz * mc::kLaserPush;
                    tp[1] += dir[1] / horiz * mc::kLaserPush;
                    wotm::guestmem::copy(rdram, tcs + kTrans, tp, 8);
                }
            }
            else if (id2)
            {
                ++s.hitObj;
                const float total = wotm_coop::callF(rdram, ctx, runtime, kCreditHit, {mc::hurt(slot), id2}, {mc::kBuildingCredit});
                if (total > 5.f)
                {
                    wotm_coop::callF(rdram, ctx, runtime, kCreditHit, {mc::hurt(slot), id2}, {-5.f});
                    if (const uint32_t ev = wotm_modes4::call(rdram, ctx, runtime, kHitCreate, {}))
                        WRITE32(ev, mc::kPoint);
                    float mp[3];
                    readVec(rdram, mcs + kTrans, mp);
                    const float v[3] = {pt[0] - mp[0], pt[1] - mp[1], pt[2] - mp[2]};
                    writeVec(rdram, mc::kDir, v);
                    wotm_coop::callF(rdram, ctx, runtime, kDispatchHit, {mc::kDir, id, id2}, {5.01f});
                }
            }
            for (const uint32_t fx : {0x58u, 0x21u, 0x1Fu})
                if (gameRand(rdram, ctx, runtime, 0.f, 8.f) < 1.f)
                {
                    // a braced list runs its calls left to right
                    const float p[3] = {pt[0] + gameRand(rdram, ctx, runtime, -35.f, 35.f), pt[1] + gameRand(rdram, ctx, runtime, -35.f, 35.f),
                                        pt[2] + gameRand(rdram, ctx, runtime, -35.f, 35.f)};
                    const float scale = gameRand(rdram, ctx, runtime, 1.f, 5.f);
                    writeVec(rdram, mc::kFxAt, p);
                    wotm_coop::callF(rdram, ctx, runtime, kFx, {mc::kFxAt, fx, 0u}, {scale, 0.f});
                }
        }
        wotm_coop::callF(rdram, ctx, runtime, kAnimPercent, {mc::handle(slot, 3), 1u}, {std::clamp(len, 0.01f, 1.f)});
        mechaSound(rdram, ctx, runtime, slot, kSndLaser, mouth);   // the laser's loop (starts on the first frame, then only volume and pan)
        if (first)
            std::fprintf(stderr, "[custom] Mecha laser: mouth (%.0f %.0f %.0f) aim (%.0f %.0f %.0f) hit %u ids %08X len %.2f yaw %.2f pitch %.2f\n",
                         mouth[0], mouth[1], mouth[2], aim[0], aim[1], aim[2], READ8(mc::kResult), READ32(mc::kResult + 4), len, s.yaw, s.pitch);
    }

    // Who has the shock as a player's move: Jelly, and a custom with "special": "jelly" or "final" (Cerebulon keeps the retail rules)
    bool tazerOwner(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t m)
    {
        const uint32_t type = READ32(m + kTypeBits);
        return type == kJelly || (type != kFinal && READ32(m + kSpecialState) == m + kTazer);
    }
    void tazerOK(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t m = ctx->pc == kTazerOK ? READ32(GPR_U32(ctx, 4) + kStateOwner) : 0;
        int player = -1;
        for (uint32_t i = 0; m && i < 4 && player < 0; ++i)
            if (READ32(kGameObj + kMonsters + 4 * i) == m)
                player = int(i);
        // the Mecha: no laser with the shield down; with it up the laser (its only special) is always available
        const int mecha = m ? mechaSlot(rdram, ctx, runtime, m) : -1;
        if (mecha >= 0)
        {
            if (!mc::canFire(g_mechas[mecha]))
            {
                ret(ctx, 0);
                return;
            }
            WRITE8(m + kSpecialWeapon, 1);
            // a player: Triangle+Circle with no enemy needed (they aim through the turret camera, wotm_mechacam.inc)
            if (player >= 0 && READ32(m + kPlayerNum) != 2u)
            {
                const uint32_t b = wotm_modes4::call(rdram, ctx, runtime, kPadButtons, {uint32_t(player)});
                if ((b & (kBtnTriangle | kBtnCircle)) == (kBtnTriangle | kBtnCircle) || mechaTest())
                    g_origTazerOK(rdram, ctx, runtime);
                else
                    ret(ctx, 0);
                return;
            }
        }
        if (player >= 0 && tazerOwner(rdram, ctx, runtime, m) && READ32(m + kPlayerNum) != 2u)
        {
            const uint32_t b = wotm_modes4::call(rdram, ctx, runtime, kPadButtons, {uint32_t(player)});
            float d = 0.f;
            const uint32_t target = (b & (kBtnTriangle | kBtnCircle)) == (kBtnTriangle | kBtnCircle) ? nearestEnemy(rdram, ctx, runtime, m, kTazerReach, &d) : 0;
            if (!target)
            {
                const bool pressed = (b & (kBtnTriangle | kBtnCircle)) == (kBtnTriangle | kBtnCircle);
                if (pressed && !g_tazerHeld[player])   // one notice per press (transitionOK runs every frame)
                {
                    float far = 0.f;
                    nearestEnemy(rdram, ctx, runtime, m, 1e6f, &far);
                    std::fprintf(stderr, "[custom] Jelly: shock with no enemy within %.0f (nearest at %.0f)\n", kTazerReach, far);
                }
                g_tazerHeld[player] = pressed;
                ret(ctx, 0);
                return;
            }
            g_origTazerOK(rdram, ctx, runtime);
            if (GPR_U32(ctx, 2))
                std::fprintf(stderr, "[custom] Jelly: shock target type %u at %.0f\n", READ32(target + kTypeBits) >> 5, d);
            return;
        }
        g_origTazerOK(rdram, ctx, runtime);
    }

    // Shock target: StateUltraTazer::update aims at game->m_monsters[0] (in the final stage, the player), with no distance limit:
    // beams from Jelly's locators to the target's, push and hit (dispatchHit). With Jelly as a player the target was itself. During
    // the call, m_monsters[0] is set to the nearest living enemy (any active slot, player or AI); with nobody within kTazerKeep, it is
    // Jelly itself with m_dead set, and update exits to Idle as it does when the target is dead.
    // A Mecha's burst phase is its laser (mechaLaser): the original update only runs on the last frame, to move on to shutting down
    // (+0x2C drops by 1 a frame and at 0 or below goes to phase 0xA2). A Mecha, player or CPU, aims at the nearest enemy at any distance.
    void tazerUpdate(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t state = GPR_U32(ctx, 4);
        const uint32_t m = ctx->pc == kTazerUpdate ? READ32(state + kStateOwner) : 0;
        const int mecha = m ? mechaSlot(rdram, ctx, runtime, m) : -1;
        if (mecha >= 0 && READ32(state + kTazerPhase) == kTazerFiring)
        {
            mc::Mecha &s = g_mechas[mecha];
            float left;
            std::memcpy(&left, rdram + state + kTazerTimer, 4);
            mechaLaser(rdram, ctx, runtime, mecha, m, !s.wasTazer || !s.fired);
            if (left > 1.5f)
            {
                wotm::guestmem::put<float>(rdram, state + kTazerTimer, left - 1.f);
                return;
            }
            wotm_coop::callF(rdram, ctx, runtime, kAnimPercent, {mc::handle(mecha, 3), 1u}, {0.f});
            stopLaserSound(rdram, ctx, runtime, mecha);   // the burst is over (on to shutting down)
        }
        if (!m || !tazerOwner(rdram, ctx, runtime, m) || ((!isPlayerSlot(rdram, ctx, runtime, m) || READ32(m + kPlayerNum) == 2u) && mecha < 0))
        {
            g_origTazerUpdate(rdram, ctx, runtime);
            return;
        }
        const float keep = mecha >= 0 ? 1e9f : kTazerKeep;
        const uint32_t target = nearestEnemy(rdram, ctx, runtime, m, keep, nullptr), p1 = READ32(kGameObj + kMonsters);
        const uint8_t dead = READ8(m + kDead);
        WRITE32(kGameObj + kMonsters, target ? target : m);
        if (!target)
            WRITE8(m + kDead, 1);
        g_origTazerUpdate(rdram, ctx, runtime);
        WRITE32(kGameObj + kMonsters, p1);
        if (!target)
            WRITE8(m + kDead, dead);
    }
    // The shock uses up the special (StateUltraTazer::update clears m_specialWeapon), and PowerUps::TakeHit doesn't let types
    // 0x1C0/0x1E0 pick up the special item (in the final stage the script turns it on). With Jelly as a player, during the call its
    // type is set to Togera's (0x60): it picks up the item like a regular monster. The function only reads the type in those tests
    // (health, stamina, special).
    constexpr uint32_t kPowerUpHit = wotm::fn::TakeHit__8PowerUpsP7MonsterP3_cs, kTypeStandIn = 3u << 5;
    PS2Runtime::RecompiledFunction g_origPowerUpHit = nullptr;

    void powerUpHit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t m = ctx->pc == kPowerUpHit ? GPR_U32(ctx, 4) : 0;
        const bool jelly = m && READ32(m + kTypeBits) == kJelly && isPlayerSlot(rdram, ctx, runtime, m) && READ32(m + kPlayerNum) != 2u;
        if (jelly)
            WRITE32(m + kTypeBits, kTypeStandIn);
        g_origPowerUpHit(rdram, ctx, runtime);
        if (jelly)
            WRITE32(m + kTypeBits, kJelly);
    }

    // Per-slot state of the custom move rules (wotm_custommoves.hpp): a rollback piece (wotm_rollback.inc), so a rollback replays the
    // turns and the jump's layers as the first run did
    wotm::custommoves::Moves g_moves{};
    int slotOfMonster(uint8_t *rdram, uint32_t m)
    {
        return wotm::bigfight::slotOfAddr(kGameObj, m, FAST_READ32(kGameObj + kNumSlots), wotm_bigfight::past16Active());
    }

    // "special" (monster.json): another type's special. Every Monster carries the states of every special, at fixed offsets;
    // Monster::initDynamics (initAfterDbLoad, before the .CHR) picks one by type, stores the pointer at +0x7980 and calls its virtual
    // init. After it, the pointer becomes the asked type's and that state's init runs; whatever starts the special (buttons, AI,
    // training mode) reads +0x7980. The special plays the monster's own animations 160..162, and type tests inside the states follow the
    // base type (the fire only sets things alight on a Raptros). Only for a custom in its own files' costume or one of its skins, the
    // only ones told apart from the game's monster of the same type.
    constexpr uint32_t kInitDynamics = wotm::fn::initDynamics__7Monster;
    constexpr uint32_t kVptr = 0x10, kVInit = 0x8;   // MonsterState: vtable at +0x10, init(Monster *) in entry 1
    // each type's special state (Monster +offset, as initDynamics picks it); 0 = no special
    constexpr uint32_t kSpecialOf[16] = {0,       0xF6F4 /* SonicRoar */,   0xFE5C /* RobotSpecial */, 0xF974 /* FireBreath */,
                                         0x10600 /* GrappleHook */,        0xF9D8 /* BugAttack */,    0,
                                         0x1059C /* ZapAttack */,          0x10930 /* LavaBlast */,   0xF974 /* FireBreath */,
                                         0x102A8 /* RockSpecial */,        0x10790 /* AirStrike */,   0,
                                         0x10F60 /* CannonHands */,        0x11130 /* UltraTazer */,  0x11130 /* UltraTazer */};
    PS2Runtime::RecompiledFunction g_origInitDynamics = nullptr;
    void initDynamics(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc != kInitDynamics)
        {
            g_origInitDynamics(rdram, ctx, runtime);
            return;
        }
        const uint32_t m = GPR_U32(ctx, 4), ra = GPR_U32(ctx, 31);
        g_origInitDynamics(rdram, ctx, runtime);
        if (const int slot = slotOfMonster(rdram, m); slot >= 0)   // a new fight's monster: nothing of a previous fight's moves
            g_moves.turn[slot] = {}, g_moves.fall[slot] = {};
        const wotm::mods::Custom *cu = ownFilesCustom(rdram, m);
        const uint32_t off = cu && cu->special > 0 && cu->special < 16 ? kSpecialOf[cu->special] : 0;
        if (!off)
            return;
        const uint32_t st = m + off, vt = READ32(st + kVptr);
        WRITE32(m + kSpecialState, st);
        const int16_t delta = static_cast<int16_t>(READ16(vt + kVInit));
        wotm_modes4::call(rdram, ctx, runtime, READ32(vt + kVInit + 4), {st + static_cast<uint32_t>(static_cast<int32_t>(delta)), m});
        ctx->pc = ra;
        static std::set<std::string> logged;
        if (logged.insert(cu->id).second)
        {
            const wotm::mods::MonsterInfo *mi = wotm::mods::monsterInfo(cu->special);
            for (const wotm::mods::MonsterInfo &b : wotm::mods::kCustomBases)
                if (b.type == cu->special)
                    mi = &b;
            std::fprintf(stderr, "[custom] %s: %s's special\n", cu->id.c_str(), mi ? mi->name : "?");
        }
    }

    // "fallBlend" and "landOnTouch" (wotm::custommoves::jumpStep) after StateJump::update
    constexpr uint32_t kJumpUpdate = wotm::fn::update__9StateJump;
    // JumpFlyBase::subState; the weights of blend9C (rise, animation 33) and blend104 (landing, 35): AnimBlend +0x48, what update writes
    constexpr uint32_t kJumpSub = 0x18, kJumpRiseWeight = 0x9C + 0x48, kJumpLandWeight = 0x104 + 0x48;
    PS2Runtime::RecompiledFunction g_origJumpUpdate = nullptr;
    void jumpUpdate(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t st = ctx->pc == kJumpUpdate ? GPR_U32(ctx, 4) : 0;
        g_origJumpUpdate(rdram, ctx, runtime);
        const uint32_t m = st ? READ32(st + kStateOwner) : 0;
        const wotm::mods::Custom *cu = m ? ownFilesCustom(rdram, m) : nullptr;
        const int slot = cu && (cu->fallBlend >= 0 || cu->landOnTouch) ? slotOfMonster(rdram, m) : -1;
        if (slot < 0)
            return;
        float rise;
        const uint32_t riseAt = (st + kJumpRiseWeight) & 0x01FFFFFFu;
        std::memcpy(&rise, rdram + riseAt, 4);
        const wotm::custommoves::JumpOut o = wotm::custommoves::jumpStep(g_moves.fall[slot], st, READ32(st + kJumpSub), rise, cu->fallBlend,
                                                                         cu->landOnTouch, READ32(m + kCurState) == st);
        if (o.setRise)
            wotm::guestmem::put<float>(rdram, riseAt, o.rise);
        if (o.setLand)
            wotm::guestmem::put<float>(rdram, (st + kJumpLandWeight) & 0x01FFFFFFu, o.land);
        static const bool log = std::getenv("WOTM_ANIMLOG") != nullptr;
        if (log && o.fallStarted)
            std::fprintf(stderr, "[custom] %s: jump fall, rise layer %.2f fades over %d frames\n", cu->id.c_str(), rise, cu->fallBlend);
        if (log && o.landed)
            std::fprintf(stderr, "[custom] %s: landing on touch\n", cu->id.c_str());
    }

    // "rootTurn" (wotm::custommoves::turnStep) before Monster::update: the heading (m_cs->rot.z, positive toward +x) takes the curve's
    // change since the previous frame; the update after it rebuilds the matrix (MonsterDynamics::updatePosition). What is left turned at
    // the end of the move stays (the monster ends facing that way), and an animation cut short keeps what it turned so far.
    constexpr uint32_t kMonsterUpdate = wotm::fn::update__7Monster;
    constexpr uint32_t kAnimRunning = wotm::fn::animationIsRunning__FG11_animHandle, kAnimPct = wotm::fn::animationGetCurrentPercent__FG11_animHandle;
    PS2Runtime::RecompiledFunction g_origMonsterUpdate = nullptr;
    void monsterUpdate(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t m = ctx->pc == kMonsterUpdate ? GPR_U32(ctx, 4) : 0;
        const wotm::mods::Custom *cu = m ? ownFilesCustom(rdram, m) : nullptr;
        const int slot = cu && !cu->rootTurn.empty() ? slotOfMonster(rdram, m) : -1;
        const uint32_t cs = slot >= 0 ? READ32(m + kCs) & 0x1FFFFFFFu : 0;
        if (cs)
        {
            float deg = 0.f;
            for (const auto &[id, curve] : cu->rootTurn)
            {
                const uint32_t h = m + kAnims + uint32_t(id) * kAnimStride;
                if (!(READ32(h) & 0x1FFFFFFFu))   // the monster has no such animation
                    continue;
                const bool running = (wotm_modes4::call(rdram, ctx, runtime, kAnimRunning, {h}) & 0xFFu) != 0;
                const float pct = running ? wotm_coop::callF(rdram, ctx, runtime, kAnimPct, {h}, {}) : 0.f;
                if (std::isfinite(pct))
                    deg += wotm::custommoves::turnStep(g_moves.turn[slot], id, running, pct, curve);
            }
            if (deg != 0.f)
            {
                float z;
                std::memcpy(&z, rdram + ((cs + kHeading) & 0x01FFFFFFu), 4);
                wotm::guestmem::put<float>(rdram, (cs + kHeading) & 0x01FFFFFFu, z + deg * 0.017453292f);
                static std::set<std::string> logged;
                if (logged.insert(cu->id).second)
                    std::fprintf(stderr, "[custom] %s: rootTurn turns the monster (%+.1f degrees this frame)\n", cu->id.c_str(), deg);
            }
        }
        g_origMonsterUpdate(rdram, ctx, runtime);
        if (m)
            mechaFrame(rdram, ctx, runtime, m);   // the Mecha's shield and turret (after the frame, like FinalBoss::updateMecha)
    }

    // The borrowed special's parts in the custom's own files (tools/ngpgraft.py; Registry: specialParts). Some specials use models the
    // database registers from their owner's .NGP (dbProcInteractive): Robo-47's missile is weapon model 4005 (Weapons::m_epNodes[13], one
    // for everybody) and its shock dome is SpecFxAnim instance 0x11FF (one per monster, by the file's m_curDupId, with its 3 animations).
    // The copies in the custom's .NGP have ids the game ignores (weapon + 0x100, SpecFxAnim + 0x80), so they never clash with a Robo-47
    // in the same fight:
    // - dbProcInteractive registers the copied SpecFxAnim as the game does its own (addInstance with the m_curDupId);
    // - isInstanceAvailable/getInstance of a custom with a borrowed special ask for the copy's id when it exists for it
    //   (RobotSpecial::transitionOK only lets the special start with a free dome; Weapon::DetonateWeapon opens it);
    // - Weapon::InitWeapon of the special's projectile puts the copy from the owner's file in the type's m_epNodes, during the call only.
    constexpr uint32_t kProcInteractive = wotm::fn::dbProcInteractive__FP9_hierheadP8_fvectorPA3_f,
                       kFxAvail = wotm::fn::isInstanceAvailable__10SpecFxAnimP7Monsteri,
                       kFxGet = wotm::fn::getInstance__10SpecFxAnimP7Monsteri, kFxAdd = wotm::fn::addInstance__10SpecFxAnimP9_hierheadi,
                       kFxReset = wotm::fn::initBeforeDbLoad__10SpecFxAnim, kInitWeapon = wotm::fn::InitWeapon__6Weapon;
    constexpr uint32_t kCurDupId = 0x120448, kWeapons = 0x112490;   // TheGame::m_curDupId, the Weapons' m_epNodes
    constexpr uint32_t kWeaponType = 0x4C, kWeaponOwnerId = 0x120;   // Weapon: type, owner's id
    constexpr uint32_t kFxShift = 0x80, kWeaponShift = 0x100;
    constexpr uint32_t kWeaponNode[][2] = {{13, 4005}};   // Weapon type -> its model id (Weapons::AddWeaponEpNode)
    PS2Runtime::RecompiledFunction g_origProcInteractive = nullptr, g_origFxAvail = nullptr, g_origFxGet = nullptr, g_origFxReset = nullptr,
                                   g_origInitWeapon = nullptr;
    std::set<uint64_t> g_ownFx;   // copied SpecFxAnims registered by this load: id << 32 | dup (a load's, not a fight frame's state)
    bool specFxId(uint32_t id) { return id - 0x11F9u < 2u || id == 0x11FD || id == 0x11FE || id == 0x11FF || id == 0x1201; }
    void procInteractive(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t h = ctx->pc == kProcInteractive ? GPR_U32(ctx, 4) : 0;
        const uint32_t id = h ? READ32(h) >> 18 : 0;
        if (!h || id < kFxShift || !specFxId(id - kFxShift))
        {
            g_origProcInteractive(rdram, ctx, runtime);
            return;
        }
        const uint32_t ra = GPR_U32(ctx, 31), dup = READ32(kGameObj + kCurDupId);
        wotm_modes4::call(rdram, ctx, runtime, kFxAdd, {h, dup});
        if (g_ownFx.insert(uint64_t(id) << 32 | dup).second)
            std::fprintf(stderr, "[custom] copied SpecFxAnim %#x (of %#x) registered for dup %u\n", id, id - kFxShift, dup);
        ctx->pc = ra;
    }
    void fxReset(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_ownFx.clear();
        g_origFxReset(rdram, ctx, runtime);
    }
    // isInstanceAvailable(Monster *, int id) and getInstance(Monster *, int id): the custom's copy in place of the game's id
    template <uint32_t A, PS2Runtime::RecompiledFunction *Orig>
    void fxFind(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == A && !g_ownFx.empty())
        {
            const uint32_t m = GPR_U32(ctx, 4), id = GPR_U32(ctx, 5);
            if (m && specFxId(id) && g_ownFx.count(uint64_t(id + kFxShift) << 32 | READ32(m + kDupId)))
                if (const wotm::mods::Custom *cu = ownFilesCustom(rdram, m); cu && cu->special)
                    ctx->r[5] = _mm_set_epi64x(0, static_cast<int64_t>(id + kFxShift));
        }
        (*Orig)(rdram, ctx, runtime);
    }
    // Node `id` among the roots (and the GROUPs down to 4 levels under them) of the loaded .NGP image that holds monster m's root node.
    // The image is found in the file table in use (bigfight::ngpStartHolding: 32 files in a fight past 8 monsters).
    uint32_t ownNode(uint8_t *rdram, uint32_t m, uint32_t id)
    {
        const uint32_t cs = m ? FAST_READ32(m + kCs) & 0x1FFFFFFFu : 0, ep = cs ? FAST_READ32(cs) & 0x1FFFFFFFu : 0;   // _cs +0: the node
        const uint32_t img = ep ? wotm::bigfight::ngpStartHolding(rdram, ep) : 0;
        if (!img)
            return 0;
        uint32_t found = 0;
        std::set<uint32_t> seen;   // each node once, at most 4096: a mod's file
        auto walk = [&](auto &&self, uint32_t node, int depth) -> void {
            node &= 0x1FFFFFFFu;
            if (found || depth > 4 || node < 0x1000u || node + 0x24u > PS2_RAM_SIZE || seen.size() >= 4096 || !seen.insert(node).second)
                return;
            const uint32_t w = FAST_READ32(node);
            if (w >> 18 == id)
            {
                found = node;
                return;
            }
            if ((w & 63) == 1)
                for (uint32_t k = 0, c = (FAST_READ32(node + 8) & 0xFFFFu); k < c && k < 512; ++k)
                    self(self, FAST_READ32(node + 0x20 + 4 * k), depth + 1);
        };
        for (uint32_t i = 0, roots = FAST_READ32(img); i < roots && i < 16; ++i)
            walk(walk, FAST_READ32(img + 4 + 4 * i), 0);
        return found;
    }
    // The fight Monster that owns Weapon w (by the id at +0x120): every m_monsters entry (30 in a past-16 fight)
    uint32_t weaponOwner(uint8_t *rdram, uint32_t w)
    {
        const uint32_t id = FAST_READ32(w + kWeaponOwnerId) & 0x7FFu;
        const uint32_t n = wotm_bigfight::past16Active() ? wotm::bigfight::kMaxSlots : wotm::bigfight::kRetailSlots;
        for (uint32_t i = 0; id && i < n; ++i)
            if (const uint32_t o = FAST_READ32(wotm::bigfight::monsterEntryAddr(kGameObj, i)); o && (FAST_READ32(o + kId) & 0x7FFu) == id)
                return o;
        return 0;
    }
    // The own model of projectile `type` for the custom owner m (with a borrowed special); 0 = the game's
    uint32_t ownWeaponNode(uint8_t *rdram, uint32_t m, uint32_t type)
    {
        const wotm::mods::Custom *cu = m ? ownFilesCustom(rdram, m) : nullptr;
        if (!cu || !cu->special)
            return 0;
        for (const auto &e : kWeaponNode)
            if (e[0] == type)
                if (const uint32_t node = ownNode(rdram, m, e[1] + kWeaponShift))
                {
                    static std::set<std::string> logged;
                    if (logged.insert(cu->id).second)
                        std::fprintf(stderr, "[custom] %s: the special's projectile %u with its own model (node %#x)\n", cu->id.c_str(), type,
                                     e[1] + kWeaponShift);
                    return node;
                }
        return 0;
    }
    void tintShot(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t w);
    void initWeapon(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t w = ctx->pc == kInitWeapon ? GPR_U32(ctx, 4) : 0;
        const uint32_t type = w ? READ32(w + kWeaponType) : 0, own = w && type < 45 ? ownWeaponNode(rdram, weaponOwner(rdram, w), type) : 0;
        if (!own)
            g_origInitWeapon(rdram, ctx, runtime);
        else
        {
            const uint32_t slot = kGameObj + kWeapons + 4 * type, prev = READ32(slot), ra = GPR_U32(ctx, 31);
            WRITE32(slot, own);
            g_origInitWeapon(rdram, ctx, runtime);
            wotmFinishGuestCall(rdram, ctx, runtime, ra);
            WRITE32(slot, prev);
        }
        if (w)
            tintShot(rdram, ctx, runtime, w);
    }

    // "fireColor" and "shotColor" (skin or custom; MODS.md, wotm_firecolor.hpp). The hooks of what creates the effects keep their monster
    // (g_fxOwner): FireBreath::Activate and TestCollis (the breath and its hit), Weapon::DetonateWeapon (a shot's explosion; its owner by
    // m_ownerId) and StateCrowdControl::transitionInto. The two particleCreateFx hooks tag the fx[] index they return with the preset
    // and the color (g_wotmFxTint, presentation only: the drawing, wotm_fx.hpp, tints while fx[i] still holds that preset). Fire takes
    // Togera's presets only; a standard shot's explosion takes every effect it makes. The shot's own light and body are game state
    // (tintShot: Weapon::InitWeapon).
    constexpr uint32_t kFxPos = wotm::fn::particleCreateFx__FP8_fvectorifPA3_ff, kFxMat = wotm::fn::particleCreateFx__FP8_fvectorPA3_fifT0T1bf;
    constexpr uint32_t kBreathActivate = wotm::fn::Activate__10FireBreathfffffff, kBreathCollis = wotm::fn::TestCollis__10FireBreath,
                       kDetonate = wotm::fn::DetonateWeapon__6WeaponR9_hdResult, kCrowdInto = wotm::fn::transitionInto__17StateCrowdControl;
    constexpr uint32_t kBreathOwner = 0x4, kCrowdOwner = 0xC;
    constexpr uint32_t kWeaponCs = 0x150, kWeaponLight = 0x160, kShotType = 0x6878, kPointLights = wotm::sym::pointLights,
                       kLightColor = 0x20, kCsEpNode = 0x0, kCsColorQuad = 0x70;   // Weapon, Monster::m_shotType, the lights, _cs
    PS2Runtime::RecompiledFunction g_origFxPos = nullptr, g_origFxMat = nullptr, g_origBreathActivate = nullptr, g_origBreathCollis = nullptr,
                                   g_origDetonate = nullptr, g_origCrowdInto = nullptr;
    uint32_t g_fxOwner = 0;   // the monster whose effects are being created now (0 = none)
    bool g_fxShot = false;    // the effects being created now are its standard shot's explosion
    // Some skin or custom has a color (skins can be added after boot: rechecked when their count changes)
    bool anyColors()
    {
        static size_t s_skins = size_t(-1);
        static bool s_any = false;
        const wotm::mods::Registry &r = wotm::mods::Registry::get();
        if (r.skins().size() != s_skins)
        {
            s_skins = r.skins().size();
            s_any = std::any_of(r.customs().begin(), r.customs().end(), [](const wotm::mods::Custom &c) { return c.fireColor || c.shotColor; }) ||
                    std::any_of(r.skins().begin(), r.skins().end(), [](const wotm::mods::Skin &k) { return k.fireColor || k.shotColor; });
        }
        return s_any;
    }
    // A color of fight Monster m in its costume (its model's NGP gives the costume, as in ownFilesCustom); 0 = the game's
    uint32_t colorOf(uint8_t *rdram, uint32_t m, uint32_t wotm::mods::Skin::*skinKey, uint32_t wotm::mods::Custom::*customKey)
    {
        const uint32_t cs = m ? FAST_READ32(m + kCs) & 0x1FFFFFFFu : 0;
        const int costume = cs ? wotm::mods::costumeOfFile(wotm::bigfight::ngpHolding(rdram, FAST_READ32(cs))) : -1;
        return costume >= 4 ? wotm::mods::Registry::get().colorOf(int(FAST_READ32(m + kTypeBits) >> 5), costume, skinKey, customKey) : 0;
    }
    uint32_t fireColorOf(uint8_t *rdram, uint32_t m) { return colorOf(rdram, m, &wotm::mods::Skin::fireColor, &wotm::mods::Custom::fireColor); }
    uint32_t shotColorOf(uint8_t *rdram, uint32_t m) { return colorOf(rdram, m, &wotm::mods::Skin::shotColor, &wotm::mods::Custom::shotColor); }
    // A Weapon's shot color: its owner's "shotColor" when the Weapon is that owner's standard shot; 0 = the game's
    uint32_t weaponShotColor(uint8_t *rdram, uint32_t w, uint32_t owner)
    {
        return owner && FAST_READ32(w + kWeaponType) == FAST_READ32(owner + kShotType) ? shotColorOf(rdram, owner) : 0;
    }
    void fxCreate(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t entry, PS2Runtime::RecompiledFunction orig)
    {
        const int presetReg = entry == kFxPos ? 5 : 6;   // (pos, id, ...) / (pos, mat, id, ...); outside GPR_U32, which adds no parentheses
        const uint32_t preset = ctx->pc == entry ? GPR_U32(ctx, presetReg) : ~0u;
        const uint32_t owner = g_fxOwner;
        const bool shot = g_fxShot;
        orig(rdram, ctx, runtime);
        const uint32_t idx = GPR_U32(ctx, 2);
        if (preset == ~0u || idx >= 100)
            return;
        const uint32_t shotColor = owner && shot ? shotColorOf(rdram, owner) : 0;
        const uint32_t color = shotColor ? shotColor : owner && wotm::firecolor::togeraFire(preset) ? fireColorOf(rdram, owner) : 0;
        g_wotmFxTint[idx].store(wotm::firecolor::tag(preset, color), std::memory_order_relaxed);
        if (color)
        {
            static std::set<uint64_t> logged;   // one line per preset and color
            if (logged.insert(uint64_t(preset) << 32 | color).second)
                std::fprintf(stderr, "[custom] %s: preset %u in color #%06X\n", shotColor ? "shot" : "fire", preset, color & 0xFFFFFFu);
        }
    }
    void fxPos(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (!anyColors())
            return g_origFxPos(rdram, ctx, runtime);
        fxCreate(rdram, ctx, runtime, kFxPos, g_origFxPos);
    }
    void fxMat(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (!anyColors())
            return g_origFxMat(rdram, ctx, runtime);
        fxCreate(rdram, ctx, runtime, kFxMat, g_origFxMat);
    }
    // Runs `orig` with g_fxOwner = m (the previous one comes back at the end: the calls nest)
    void withFxOwner(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t m, bool shot, PS2Runtime::RecompiledFunction orig)
    {
        const uint32_t prev = g_fxOwner;
        const bool prevShot = g_fxShot;
        g_fxOwner = m, g_fxShot = shot;
        orig(rdram, ctx, runtime);
        g_fxOwner = prev, g_fxShot = prevShot;
    }
    void breathActivate(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t m = ctx->pc == kBreathActivate && anyColors() ? READ32(GPR_U32(ctx, 4) + kBreathOwner) : 0;
        withFxOwner(rdram, ctx, runtime, m, false, g_origBreathActivate);
    }
    void breathCollis(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t m = ctx->pc == kBreathCollis && anyColors() ? READ32(GPR_U32(ctx, 4) + kBreathOwner) : 0;
        withFxOwner(rdram, ctx, runtime, m, false, g_origBreathCollis);
    }
    void crowdInto(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t m = ctx->pc == kCrowdInto && anyColors() ? READ32(GPR_U32(ctx, 4) + kCrowdOwner) : 0;
        withFxOwner(rdram, ctx, runtime, m, false, g_origCrowdInto);
    }
    void detonate(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t w = ctx->pc == kDetonate && anyColors() ? GPR_U32(ctx, 4) : 0;
        const uint32_t m = w ? weaponOwner(rdram, w) : 0;   // a fight monster only (the owner can be a vehicle, a turret)
        withFxOwner(rdram, ctx, runtime, m, m && weaponShotColor(rdram, w, m) != 0, g_origDetonate);
    }
    // A color `in` (rgb) in the hue of `color` (0x01RRGGBB), as the particles' recolor (wotm::firecolor::recolor): same brightness, the
    // white part stays white
    void tintRgb(const float in[3], uint32_t color, float out[3])
    {
        const float v = std::max({in[0], in[1], in[2]}), mn = std::min({in[0], in[1], in[2]});
        const float s = v > 0.f ? (v - mn) / v : 0.f;
        const float T[3] = {float((color >> 16) & 255), float((color >> 8) & 255), float(color & 255)};
        const float tm = std::max({T[0], T[1], T[2], 1.f});
        for (int k = 0; k < 3; ++k)
            out[k] = v * (1.f - s + s * T[k] / tm);
    }
    // The standard shot of a monster with "shotColor" (after Weapon::InitWeapon): the point light it carries (red on Ultra-V) and its body
    // (the type's Weapons::m_epNodes model: on Ultra-V id 4012, vertex color 255,64,64) take the hue. The body through its _cs colorQuad
    // (the multiplier the hier applies to the vertex color; the next csActivate's hierInitCs sets it back to 1): per channel, the
    // recolored vertex color over the original.
    void tintShot(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t w)
    {
        const uint32_t color = anyColors() ? weaponShotColor(rdram, w, weaponOwner(rdram, w)) : 0;
        if (!color)
            return;
        auto rdF = [&](uint32_t a) { const uint32_t u = READ32(a); float f; std::memcpy(&f, &u, 4); return f; };
        auto wrF = [&](uint32_t a, float f) { uint32_t u; std::memcpy(&u, &f, 4); WRITE32(a, u); };
        if (const int32_t light = int32_t(READ32(w + kWeaponLight)); light >= 0 && light < 32)
        {
            const uint32_t c = kPointLights + 0x40 * uint32_t(light) + kLightColor;
            const float in[3] = {rdF(c), rdF(c + 4), rdF(c + 8)};
            float out[3];
            tintRgb(in, color, out);
            for (int k = 0; k < 3; ++k)
            {
                wrF(c + 4 * k, out[k]);
                wrF(w + 4 * k, out[k]);   // m_dyn.r/g/b, where the light came from
            }
        }
        const uint32_t cs = READ32(w + kWeaponCs), ep = cs ? READ32(cs + kCsEpNode) : 0;
        const uint32_t body = ep ? wotmObjectMainColor(rdram, ep) : 0;   // 0x01BBGGRR
        if (!body)
            return;
        const float in[3] = {float(body & 255), float((body >> 8) & 255), float((body >> 16) & 255)};
        float out[3];
        tintRgb(in, color, out);
        for (int k = 0; k < 3; ++k)
            wrF(cs + kCsColorQuad + 4 * k, out[k] / std::max(in[k], 1.f));
        static std::set<uint32_t> logged;   // one line per color
        if (logged.insert(color).second)
            std::fprintf(stderr, "[custom] shot: light and body in color #%06X\n", color & 0xFFFFFFu);
    }
} // namespace wotm_custom

// The custom whose costume a fight Monster wears, when it has its own files to use; nullptr = a game monster. The own sound banks
// (wotm_snd.inc, another translation unit) ask here.
const wotm::mods::Custom *wotmCustomOwnFiles(uint8_t *rdram, uint32_t monster) { return wotm_custom::ownFilesCustom(rdram, monster); }

// After wotmSkinsInstall: wraps whatever SetAIMonster hooks are already registered (WOTM_AIVSAI, skins).
void wotmCustomInstall(PS2Runtime &runtime)
{
    using namespace wotm_custom;
    if ((g_origSetAI = runtime.lookupFunction(kSetAI)))
        runtime.registerFunction(kSetAI, &setAI);
    if ((g_origTakeHit = runtime.lookupFunction(kTakeHit)))
        runtime.registerFunction(kTakeHit, &takeHit);
    if ((g_origSetPov = runtime.lookupFunction(kSetPov)))
        runtime.registerFunction(kSetPov, &setPov);
    g_loadMech = runtime.lookupFunction(kLoadMech);
    g_killPickup = runtime.lookupFunction(kKillPickup);
    if ((g_origImpale = runtime.lookupFunction(kImpale)))
        runtime.registerFunction(kImpale, &impale);
    if ((g_origTazerOK = runtime.lookupFunction(kTazerOK)))
        runtime.registerFunction(kTazerOK, &tazerOK);
    if ((g_origTazerUpdate = runtime.lookupFunction(kTazerUpdate)))
        runtime.registerFunction(kTazerUpdate, &tazerUpdate);
    if ((g_origPowerUpHit = runtime.lookupFunction(kPowerUpHit)))
        runtime.registerFunction(kPowerUpHit, &powerUpHit);
    if ((g_origLookAt = runtime.lookupFunction(kLookAt)))
        runtime.registerFunction(kLookAt, &lookAt);
    if ((g_origCrowdOK = runtime.lookupFunction(kCrowdOK)))
        runtime.registerFunction(kCrowdOK, &crowdOK);
    if ((g_origEnterState = runtime.lookupFunction(kEnterState)))
        runtime.registerFunction(kEnterState, &enterState);
    if ((g_origSpinUpdate = runtime.lookupFunction(kSpinUpdate)))
        runtime.registerFunction(kSpinUpdate, &spinUpdate);
    if ((g_origSetBossState = runtime.lookupFunction(kSetBossState)))
        runtime.registerFunction(kSetBossState, &setBossState);
    if ((g_origLoadBank = runtime.lookupFunction(kLoadBank)))
        runtime.registerFunction(kLoadBank, &loadBank);
    if ((g_origProcInteractive = runtime.lookupFunction(kProcInteractive)))
        runtime.registerFunction(kProcInteractive, &procInteractive);
    if ((g_origFxReset = runtime.lookupFunction(kFxReset)))
        runtime.registerFunction(kFxReset, &fxReset);
    if ((g_origFxAvail = runtime.lookupFunction(kFxAvail)))
        runtime.registerFunction(kFxAvail, &fxFind<kFxAvail, &g_origFxAvail>);
    if ((g_origFxGet = runtime.lookupFunction(kFxGet)))
        runtime.registerFunction(kFxGet, &fxFind<kFxGet, &g_origFxGet>);
    if ((g_origInitWeapon = runtime.lookupFunction(kInitWeapon)))
        runtime.registerFunction(kInitWeapon, &initWeapon);
    if ((g_origFxPos = runtime.lookupFunction(kFxPos)))
        runtime.registerFunction(kFxPos, &fxPos);
    if ((g_origFxMat = runtime.lookupFunction(kFxMat)))
        runtime.registerFunction(kFxMat, &fxMat);
    if ((g_origBreathActivate = runtime.lookupFunction(kBreathActivate)))
        runtime.registerFunction(kBreathActivate, &breathActivate);
    if ((g_origBreathCollis = runtime.lookupFunction(kBreathCollis)))
        runtime.registerFunction(kBreathCollis, &breathCollis);
    if ((g_origDetonate = runtime.lookupFunction(kDetonate)))
        runtime.registerFunction(kDetonate, &detonate);
    if ((g_origCrowdInto = runtime.lookupFunction(kCrowdInto)))
        runtime.registerFunction(kCrowdInto, &crowdInto);
    if ((g_origInitDynamics = runtime.lookupFunction(kInitDynamics)))
        runtime.registerFunction(kInitDynamics, &initDynamics);
    if ((g_origJumpUpdate = runtime.lookupFunction(kJumpUpdate)))
        runtime.registerFunction(kJumpUpdate, &jumpUpdate);
    if ((g_origTakeDamage = runtime.lookupFunction(kTakeDamage)))
        runtime.registerFunction(kTakeDamage, &takeDamage);
    if ((g_origMonsterUpdate = runtime.lookupFunction(kMonsterUpdate)))
        runtime.registerFunction(kMonsterUpdate, &monsterUpdate);
    if ((g_origSetCharacter = runtime.lookupFunction(kSetCharacter)))
        runtime.registerFunction(kSetCharacter, &setCharacter);
    if ((g_origSetAiReset = runtime.lookupFunction(kSetAiReset)))
        runtime.registerFunction(kSetAiReset, &setAiReset);
    if ((g_origLoadLoBank = runtime.lookupFunction(kLoadLoBank)))
        runtime.registerFunction(kLoadLoBank, &loadLoBank);
    std::fprintf(stderr, "[custom] playable bosses (Goliath, Jelly, Cerebulon): %s, %s\n", g_origSetAI ? "visible with AIs" : "NO SetAIMonster hook",
                 g_origTakeHit ? "takes damage from AIs" : "NO takeHit hook");
}
