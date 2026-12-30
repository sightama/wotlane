// wotm_world.inc: the global world's rules inside the runtime (docs/ONLINE.md "The global world"). Included by wotm_overrides.cpp after
// wotm_multi.inc and before the orbit camera, which reads cameraScale. The three modifier bits (net/wotm_modifiers.hpp) turn them on per fight:
//  - Kills: the fight counts kills and deaths per monster slot in wotm_lms::g_book (the fight book, a rollback snapshot piece) and
//    publishes them to the page (wotm_matchresult.hpp, cells 21 to 37). A death is counted at StateDeath::transitionInto, with the
//    killer the state holds (Monster::m_killer); a monster that falls to nobody or to itself gets a death and no kill. Off while Last
//    Monster Standing runs (wotm_lms.inc counts deaths there). The kill streak (kills since this monster's last death) is the Grow
//    input; it is in g_state, also a snapshot piece. A monster's death is counted once: `counted` stays set until it stands again.
//  - Glass: every damage a monster takes (Monster::takeDamage, positive amounts only) is x kGlassTakenMilli/1000.
//  - Grow: the damage a monster deals is x growPowerMilli(streak); it is drawn at growSizeMilli(streak) of its size (its _cs scale,
//    written on entry to Monster::update from the streak alone, so the size is a pure function of the fight's state); the orbit camera's
//    distance follows the size (cameraScale). Hit volumes and world collision keep the normal size.
// Everything is computed from guest memory and the book only, and the same on every PC: integer thousandths, one float multiply per use.
namespace wotm_world
{
    namespace md = wotm::modifiers;
    constexpr uint32_t kGameUpdate = wotm::fn::Update__7TheGame, kGameUpdate2 = wotm::fn::Update2__7TheGame;   // one frame's game logic, and its collisions
    constexpr uint32_t kDeathInto = wotm::fn::transitionInto__10StateDeath, kUpdate = wotm::fn::update__7Monster,
                       kTakeDamage = wotm::fn::takeDamage__7MonsterfbP7Monster;
    constexpr uint32_t kStateOwner = 0xCu, kDeathKiller = 0x1Cu;     // MonsterState: owner; StateDeath: killer
    constexpr uint32_t kMonCs = 0xCu, kMonDead = 0xE8u, kMonOut = 0xF6u, kMonHealth = 0x44Cu;   // Monster: m_dead (byte), m_out (byte), m_health
    constexpr int kSlots = wotm::fightbook::kMaxSlots;
    static_assert(kSlots == int(wotm::bigfight::kMaxSlots) && md::BodyScope::kMaxMonsters == int(wotm::bigfight::kMaxSlots),
                  "the fight book and BodyScope hold every past-16 slot");

    struct State
    {
        int32_t streak[kSlots];    // kills since the slot's last death
        uint8_t counted[kSlots];   // 1 from the slot's death being counted until it stands again
        uint8_t scaled[kSlots];    // 1 once Grow has written the slot's _cs scale: the size is left alone until it first differs from the game's
    };
    static_assert(std::is_trivially_copyable_v<State>, "the rollback snapshot copies the state as plain bytes");
    State g_state{};
    struct Logged   // the log only (not part of the fight's state): what was last printed
    {
        int size[kSlots];
        int body[kSlots];
        uint32_t pos[kSlots];
        int hits;
    } g_logged{};
    PS2Runtime::RecompiledFunction g_origDeathInto = nullptr, g_origUpdate = nullptr, g_origTakeDamage = nullptr;
    PS2Runtime::RecompiledFunction g_origGameUpdate = nullptr, g_origGameUpdate2 = nullptr;
    int g_testMilli = 0;   // WOTM_GROW_MILLI=<n> (offline only): every monster is drawn and sized at n/1000, past Grow's cap (measuring bigger sizes)
    int g_posEvery = 0;    // WOTM_POSLOG=<frames> (offline only): every monster's position and health are logged every that many frames ([pos] lines, tools/grow_stuck.py)
    int g_testStreak = -1;   // WOTM_GROW_STREAK=<k> (offline only): every monster plays as if on a streak of k kills, to try the size without a fight

    bool on(int bit) { return (wotm_sync::g_mods & bit) != 0; }
    int streakOf(int slot) { return g_testStreak >= 0 ? g_testStreak : g_state.streak[slot]; }
    int sizeMilliOf(int slot) { return g_testMilli > 0 ? g_testMilli : md::growSizeMilli(streakOf(slot)); }
    // the fight is one the book counts: Kills is on, Last Monster Standing is not (it counts there), and every monster fights for itself
    bool wanted() { return on(md::Kills) && !wotm_lms::on(); }
    bool counting(uint8_t *rdram) { return wanted() && wotm_lms::fightMode(rdram); }
    float rdFloat(uint8_t *rdram, uint32_t a) { float v; std::memcpy(&v, rdram + a, 4); return v; }
    // monster `m` (a game address in RAM) is on its feet: not dead, not out of the fight, health left
    bool standing(uint8_t *rdram, uint32_t m)
    {
        return !FAST_READ8(m + kMonDead) && !FAST_READ8(m + kMonOut) && rdFloat(rdram, m + kMonHealth) > 0.f;
    }
    float thousandths(int milli) { return static_cast<float>(milli) / 1000.f; }

    // the monster slot (TheGame's monster array, players first) of the monster at game address `m`, -1 when it is none
    int slotOf(uint8_t *rdram, uint32_t m)
    {
        const int s = wotm_lms::slotOfMonster(rdram, m);
        return s >= 0 && s < kSlots ? s : -1;
    }

    // the book's numbers for the page, for the `slots` monsters of the fight (default: TheGame's slot count): on a counted death, at the
    // fight's start and end, and from every monster's update in a frame that is shown (a rollback that takes a predicted death back must
    // not leave it on the page)
    void publish(uint8_t *rdram, int slots = -1)
    {
        int kills[kSlots], deaths[kSlots];
        for (int s = 0; s < kSlots; ++s)
            kills[s] = wotm_lms::g_book.kills(s), deaths[s] = wotm_lms::g_book.deaths(s);
        wotm::matchresult::publishKillsAndDeaths(counting(rdram), kills, deaths, slots >= 0 ? slots : wotm_lms::slotCount(rdram));
    }

    // a fight's counting starts from nothing (the load, and PLAY AGAIN); the page learns of it at once. `monstersLive`: the monsters of the
    // fight that just ended are still there (PLAY AGAIN keeps them), so those Grow made bigger get their size back
    // ---- Parked seats (WOTM_NETPARK=<the game's players>, docs/investigacoes/2026-12-07/world-bots-off/README.md sections 4 and 5) ----
    // A bots-off world fight seats every place. A seat whose input on a frame carries the bot mark (nobody holds it) is parked from that
    // frame: hidden, out of target selection (m_playerNum 0: Monster::getClosestMonster* skip it, so do the HUD's counts and BodyScope),
    // moved far below and away from the stage, and its Monster::update and Monster::takeDamage skipped. A player's takeover clears the mark:
    // Monster::aiInit respawns it at a start point at full health, shown, and its pad drives it (wotm_multi). Every PC reads the same
    // inputs, so every PC parks and unparks a seat on the same frame; the flags are a rollback snapshot piece (wotm_rollback.inc).
    constexpr int kParkSeats = 16;   // a parked fight never seats past 16 (the server seats past 16 only a fight not parked: startMatch)
    constexpr float kParkXZ = 50000.f, kParkY = -50000.f;
    bool g_parkFight = false;               // WOTM_NETPARK set (install)
    uint8_t g_parked[kParkSeats] = {};      // 1 while the seat is parked
    uint32_t g_parkSaid[kParkSeats] = {};   // the log only: the last transition logged per seat (frame << 1 | parked, plus 1)
    bool g_slotsSaid = false;               // the log only: each seat's monster slot, once a fight
    uint32_t seatMonster(uint8_t *rdram, int seat)
    {
        const int slot = wotm::seats::slotOfSeat(seat, g_matchPlayers);
        return FAST_READ32(wotm_multi::kMonsters + 4u * static_cast<uint32_t>(slot)) & 0x1FFFFFFFu;
    }
    bool parkedMonster(uint8_t *rdram, uint32_t m)
    {
        if (!g_parkFight || !m)
            return false;
        for (int s = 0; s < std::min(g_matchPlayers + g_padAIs, kParkSeats); ++s)
            if (g_parked[s] && seatMonster(rdram, s) == m)
                return true;
        return false;
    }
    void moveAway(uint8_t *rdram, uint32_t m)
    {
        const uint32_t cs = FAST_READ32(m + kMonCs) & 0x1FFFFFFFu;
        if (cs < 0x1000u || cs + 0x1Cu > PS2_RAM_SIZE)
            return;
        const float pos[3] = {kParkXZ, kParkY, kParkXZ};
        for (int i = 0; i < 3; ++i)
        {
            uint32_t bits;
            std::memcpy(&bits, &pos[i], 4);
            FAST_WRITE32(cs + 0x10u + 4u * static_cast<uint32_t>(i), bits);
        }
    }
    void showMonster(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t m, bool on)
    {
        wotm_save::guestCall(rdram, ctx, runtime, wotm::fn::hierSetCsDrawMe__FP3_csUc, {FAST_READ32(m + kMonCs), on ? 1u : 0u});
        wotm_save::guestCall(rdram, ctx, runtime, wotm::fn::setShadowOnOff__7Monsterb, {m, on ? 1u : 0u});
    }
    // Grabs (Monster: m_pickup the carried pickup, m_grappler the monster holding this one, m_target the monster this one holds; StateGrapple
    // is at 0xDCE0 in the monster)
    constexpr uint32_t kMonPickup = 0x68A4u, kMonImpaler = 0x68A8u, kMonImpaler2 = 0x68ACu, kMonGrappler = 0x68B0u, kMonTarget = 0x68B4u,
                       kStGrapple = 0xDCE0u, kStGrappleLift = 0xDD54u, kStGrappled = 0xDDCCu;

    // Test hooks, offline only (tools/synctest.sh). WOTM_GRABTEST=<holder>:<victim>:<frame> (seats from 1): on that frame the victim is put in
    // front of the holder and grabbed as the game's grab does, so a grab is on at a known frame. WOTM_GRABLOG=1: a line each time a
    // seat starts or stops holding a monster, being held or carrying a pickup ([grab] lines; the log only, never the fight's state)
    struct GrabTest
    {
        int holder = -1, victim = -1;
        uint32_t frame = 0;
        bool log = false;
    };
    const GrabTest &grabTest()
    {
        static const GrabTest t = [] {
            GrabTest g;
            if (wotm::settings::g_netProfile.load(std::memory_order_relaxed))
                return g;
            int h = 0, v = 0;
            unsigned f = 0;
            if (const char *e = std::getenv("WOTM_GRABTEST"); e && std::sscanf(e, "%d:%d:%u", &h, &v, &f) == 3 && h >= 1 && v >= 1 && h != v)
                g.holder = h - 1, g.victim = v - 1, g.frame = f;
            const char *l = std::getenv("WOTM_GRABLOG");
            g.log = l && std::strcmp(l, "1") == 0;
            return g;
        }();
        return t;
    }
    uint8_t g_grabLogged[kParkSeats] = {};
    void grabTestFrame(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const GrabTest &t = grabTest();
        if (t.holder < 0 || wotm_sync::g_index != t.frame)
            return;
        const uint32_t h = seatMonster(rdram, t.holder), v = seatMonster(rdram, t.victim);
        const uint32_t hcs = FAST_READ32(h + kMonCs) & 0x1FFFFFFFu, vcs = FAST_READ32(v + kMonCs) & 0x1FFFFFFFu;
        if (h < 0x1000u || v < 0x1000u || hcs < 0x1000u || vcs < 0x1000u || FAST_READ32(h + kMonTarget) || FAST_READ32(v + kMonGrappler))
            return;
        // the victim 150 units along the holder's facing (its _cs matrix's second row), then the grab as StateGrapple::update makes it once its
        // reach finds a monster: m_target and m_grappler, the victim into StateGrappled (sub-state 0), the holder into StateGrappleLift
        for (uint32_t i = 0; i < 3; ++i)
        {
            const float p = rdFloat(rdram, hcs + 0x10u + 4u * i) + 150.f * rdFloat(rdram, hcs + 0x30u + 4u * i);
            uint32_t bits;
            std::memcpy(&bits, &p, 4);
            FAST_WRITE32(vcs + 0x10u + 4u * i, bits);
        }
        const R5900Context saved = *ctx;
        FAST_WRITE32(h + kMonTarget, v);
        wotm_save::guestCall(rdram, ctx, runtime, wotm::fn::setSecondaryShadowBlocker__7MonsterP3_cs, {h, FAST_READ32(v + kMonCs)});
        FAST_WRITE32(v + kMonGrappler, h);
        wotm_save::guestCall(rdram, ctx, runtime, wotm::fn::enterNewState__7MonsterP12MonsterState, {v, v + kStGrappled});
        wotm_save::guestCall(rdram, ctx, runtime, wotm::fn::enterSubState__13StateGrappledQ213StateGrappled8SubState, {v + kStGrappled, 0u});
        wotm_save::guestCall(rdram, ctx, runtime, wotm::fn::enterNewState__7MonsterP12MonsterState, {h, h + kStGrappleLift});
        *ctx = saved;
        if (!wotm_rollback::resimulating())
            std::fprintf(stderr, "[grab] WOTM_GRABTEST: seat %d grabs seat %d at frame %u\n", t.holder + 1, t.victim + 1, t.frame);
    }
    void grabLog(uint8_t *rdram, int s, uint32_t m)
    {
        if (!grabTest().log || wotm_rollback::resimulating())
            return;
        const uint8_t now = (FAST_READ32(m + kMonTarget) ? 1u : 0u) | (FAST_READ32(m + kMonGrappler) ? 2u : 0u) | (FAST_READ32(m + kMonPickup) ? 4u : 0u);
        if (now == g_grabLogged[s])
            return;
        g_grabLogged[s] = now;
        std::fprintf(stderr, "[grab] seat %d from frame %u:%s%s%s%s\n", s + 1, wotm_sync::g_index, now & 1u ? " holding" : "", now & 2u ? " held" : "",
                     now & 4u ? " carrying" : "", now ? "" : " free");
    }

    // A seat that parks ends its grabs through the game's own paths before it leaves: the monster it holds and the monster holding it are
    // let go (StateGrapple::release(false): both detached, the victim pushed into StateGrappleBreak, so its own update moves it again; a
    // holder that stays in the fight goes back to idle, as a grab that misses does), and it drops what it carries, as a respawn does
    // (Monster::dropPickup, dropPickupImpaler). Without this a holder that left froze its victim in StateGrappled (only the holder's
    // update moves a held monster), and a victim that left was carried on the stage by its holder, invisible. Returns what it did, for the log
    constexpr uint32_t kStIdle = 0x7984u;
    const char *releaseGrabs(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t m)
    {
        const char *what = "";
        if (const uint32_t v = FAST_READ32(m + kMonTarget) & 0x1FFFFFFFu; v >= 0x1000u && (FAST_READ32(v + kMonGrappler) & 0x1FFFFFFFu) == m)
        {
            wotm_save::guestCall(rdram, ctx, runtime, wotm::fn::release__12StateGrappleb, {m + kStGrapple, 0u});
            what = ", let go of the monster it held";
        }
        if (const uint32_t g = FAST_READ32(m + kMonGrappler) & 0x1FFFFFFFu; g >= 0x1000u && (FAST_READ32(g + kMonTarget) & 0x1FFFFFFFu) == m)
        {
            wotm_save::guestCall(rdram, ctx, runtime, wotm::fn::release__12StateGrappleb, {g + kStGrapple, 0u});
            wotm_save::guestCall(rdram, ctx, runtime, wotm::fn::enterNewState__7MonsterP12MonsterState, {g, g + kStIdle});
            what = ", let go by the monster holding it";
        }
        if (FAST_READ32(m + kMonPickup))
            wotm_save::guestCall(rdram, ctx, runtime, wotm::fn::dropPickup__7Monster, {m});
        if (FAST_READ32(m + kMonImpaler) || FAST_READ32(m + kMonImpaler2))
            wotm_save::guestCall(rdram, ctx, runtime, wotm::fn::dropPickupImpaler__7Monster, {m});
        return what;
    }

    // at the entry of TheGame::Update, in a fight: each seat parked or not as its input of this frame says; a parked one is kept away
    void parkSeats(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (!g_parkFight || !wotm_sync::g_levelLoaded || !wotm_lms::fightMode(rdram))
            return;
        grabTestFrame(rdram, ctx, runtime);
        if (!g_slotsSaid)   // the fight book counts by monster slot and the score goes out by seat: they must be the same
        {
            g_slotsSaid = true;
            std::string line;
            for (int s = 0; s < std::min(g_matchPlayers + g_padAIs, kParkSeats); ++s)
                line += " " + std::to_string(s + 1) + ":" + std::to_string(wotm_lms::slotOfMonster(rdram, seatMonster(rdram, s)));
            std::fprintf(stderr, "[world] each seat's monster slot (seat:slot):%s\n", line.c_str());
        }
        for (int s = 0; s < std::min(g_matchPlayers + g_padAIs, kParkSeats); ++s)
        {
            const uint32_t m = seatMonster(rdram, s);
            if (m < 0x1000u || m + kMonHealth + 4u > PS2_RAM_SIZE)
                continue;
            grabLog(rdram, s, m);
            const bool want = wotm_sync::inputFor(s, wotm_sync::g_index).bot();
            if (want && g_parked[s])
            {
                moveAway(rdram, m);
                continue;
            }
            if (want == static_cast<bool>(g_parked[s]))
                continue;
            const R5900Context saved = *ctx;   // the guest calls run on the hook's context: TheGame::Update still needs its own
            const char *released = "";
            if (want)
            {
                released = releaseGrabs(rdram, ctx, runtime, m);
                showMonster(rdram, ctx, runtime, m, false);
                FAST_WRITE32(m + wotm_lms::kPlayerNum, 0u);
                moveAway(rdram, m);
            }
            else   // a player takes it: respawned at a start point, shown (Monster::init), on its seat's pad from this frame
            {
                FAST_WRITE32(m + wotm_lms::kPlayerNum, s < g_matchPlayers ? 1u : 2u);
                if (s < g_matchPlayers)
                    wotm_save::guestCall(rdram, ctx, runtime, wotm::fn::playerInit__7Monster, {m});
                else
                {
                    // the seat is still the AI's in wotm::seats until its update this frame, so aiInit would clear the special weapon
                    // as for an AI: keep the one Monster::init gives, as a pad seat's respawn does (wotm_multi aiInitKeepsPadPlayers)
                    wotm_multi::g_padInitMonster = m;
                    wotm_multi::g_padInitSpecial = FAST_READ8(m + wotm_multi::kMonSpecial);
                    wotm_save::guestCall(rdram, ctx, runtime, wotm::fn::aiInit__7Monster, {m});
                    wotm_multi::g_padInitMonster = 0;
                    FAST_WRITE8(m + wotm_multi::kMonSpecial, wotm_multi::g_padInitSpecial);
                }
            }
            *ctx = saved;
            g_parked[s] = want ? 1u : 0u;
            // said once per seat, frame and way, in a redo too: a member with rollback may run a takeover on predicted inputs first (unparking on
            // a later frame whose input it already had, or not at all) and parks or unparks on the right frame when the redo runs the inputs
            // that came, so its log can show a line for a later frame before the right one; the state is the redo's
            if (const uint32_t said = wotm_sync::g_index << 1 | (want ? 1u : 0u); g_parkSaid[s] != said + 1u)
            {
                g_parkSaid[s] = said + 1u;
                std::fprintf(stderr, "[world] seat %d %s from frame %u (special weapon %u%s)\n", s + 1, want ? "parked" : "unparked (a player takes it)",
                             wotm_sync::g_index, static_cast<unsigned>(FAST_READ8(m + wotm_multi::kMonSpecial)), released);
            }
        }
        uint32_t parked = 0;   // for the drawing: a spectator does not follow a parked seat
        for (int s = 0; s < kParkSeats; ++s)
            parked |= g_parked[s] ? 1u << s : 0u;
        wotm_netstatus::g_parkedSeats.store(parked, std::memory_order_relaxed);
    }

    void readTestEnv();
    void reset(uint8_t *rdram, int slots, bool monstersLive = false)
    {
        std::fill(std::begin(g_parked), std::end(g_parked), uint8_t{0});   // the next frame parks the free seats again
        wotm_netstatus::g_parkedSeats.store(0u, std::memory_order_relaxed);
        std::fill(std::begin(g_parkSaid), std::end(g_parkSaid), 0u);
        g_slotsSaid = false;
        readTestEnv();
        if (monstersLive)
            for (int s = 0; s < kSlots; ++s)
                if (g_state.scaled[s])
                    md::writeCsScale(rdram, PS2_RAM_SIZE, FAST_READ32(wotm_lms::slot(s) + kMonCs) & 0x1FFFFFFFu, 1.f);
        g_state = State{};
        g_logged = Logged{};
        if (wanted())
            wotm_lms::g_book.reset(0, kSlots);
        if (!wotm_rollback::hidden())
            publish(rdram, slots);
    }

    // Shell::LoadLevelFiles entry (wotm_modifiers::fightStart, once the fight's modifiers are latched)
    void fightStart(uint8_t *rdram)
    {
        reset(rdram, g_matchPlayers + g_padAIs + g_matchAIs);   // the monsters are not in TheGame's slots yet
        if (!wanted())
            return;
        std::fprintf(stderr, "[world] fight: counting kills and deaths%s%s\n", on(md::Glass) ? ", glass" : "", on(md::Grow) ? ", grow" : "");
    }

    // back to the menus (wotm_modifiers::userintMainModsOff, once the modifiers are off): the page's cells stop counting
    void fightEnd(uint8_t *rdram)
    {
        reset(rdram, 0);
    }

    // Shell::InitPlayerLives, which PLAY AGAIN runs again without loading the stage: the new match counts from nothing
    PS2Runtime::RecompiledFunction g_origInitPlayerLives = nullptr;
    void initPlayerLives(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const bool entry = ctx->pc == wotm::fn::InitPlayerLives__5Shell;
        const uint32_t ra = GPR_U32(ctx, 31);
        g_origInitPlayerLives(rdram, ctx, runtime);
        if (entry && ctx->pc == ra && wanted())
            reset(rdram, wotm_lms::slotCount(rdram), true);
    }

    // StateDeath::transitionInto (a0 = the state, which holds its owner and its killer)
    void deathInto(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t state = GPR_U32(ctx, 4) & 0x1FFFFFFFu;
        if (ctx->pc == kDeathInto && counting(rdram) && state >= 0x1000u && state + kDeathKiller + 4u <= PS2_RAM_SIZE)
        {
            const int victim = slotOf(rdram, FAST_READ32(state + kStateOwner));
            if (victim >= 0 && !g_state.counted[victim])
            {
                const int killer = slotOf(rdram, FAST_READ32(state + kDeathKiller));
                g_state.counted[victim] = 1;
                wotm_lms::g_book.recordDeath(victim, killer);
                g_state.streak[victim] = 0;
                if (killer >= 0 && killer != victim)
                    ++g_state.streak[killer];
                if (!wotm_rollback::hidden())
                    publish(rdram);
                std::fprintf(stderr, "[world] slot %d down (killer slot %d): kills %d deaths %d streak %d\n", victim, killer,
                             killer >= 0 && killer != victim ? wotm_lms::g_book.kills(killer) : -1, wotm_lms::g_book.deaths(victim),
                             killer >= 0 && killer != victim ? g_state.streak[killer] : 0);
            }
        }
        g_origDeathInto(rdram, ctx, runtime);
    }

    // Monster::update entry: a monster that stands again can be counted again; Grow's size
    void update(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t m = GPR_U32(ctx, 4) & 0x1FFFFFFFu;
        if (ctx->pc == kUpdate && parkedMonster(rdram, m))   // a parked seat does nothing
        {
            ctx->pc = GPR_U32(ctx, 31);
            return;
        }
        if (ctx->pc == kUpdate && m && (counting(rdram) || on(md::Grow)))
        {
            const int s = slotOf(rdram, m);
            if (s >= 0)
            {
                if (g_state.counted[s] && standing(rdram, m))
                    g_state.counted[s] = 0;
                if (counting(rdram) && !wotm_rollback::hidden())
                    publish(rdram);
                const int milli = sizeMilliOf(s);
                if (g_posEvery > 0 && !wotm_rollback::hidden() && wotm_sync::g_index % static_cast<uint32_t>(g_posEvery) == 0 && g_logged.pos[s] != wotm_sync::g_index + 1u)
                    if (const uint32_t cs = FAST_READ32(m + kMonCs) & 0x1FFFFFFFu; cs >= 0x1000u && cs + 0x1Cu <= PS2_RAM_SIZE)
                    {
                        g_logged.pos[s] = wotm_sync::g_index + 1u;
                        std::fprintf(stderr, "[pos] f=%u s=%d x=%.1f y=%.1f z=%.1f hp=%.1f dead=%d\n", wotm_sync::g_index, s, rdFloat(rdram, cs + 0x10u), rdFloat(rdram, cs + 0x14u),
                                     rdFloat(rdram, cs + 0x18u), rdFloat(rdram, m + kMonHealth), FAST_READ8(m + kMonDead));
                    }
                if (on(md::Grow) && (milli != 1000 || g_state.scaled[s]))   // at the game's own size nothing is written
                    if (md::writeCsScale(rdram, PS2_RAM_SIZE, FAST_READ32(m + kMonCs) & 0x1FFFFFFFu, thousandths(milli)))
                    {
                        g_state.scaled[s] = 1;
                        if (g_logged.size[s] != milli)
                            std::fprintf(stderr, "[world] slot %d drawn at %d/1000 (streak %d)\n", s, g_logged.size[s] = milli, streakOf(s));
                    }
            }
        }
        g_origUpdate(rdram, ctx, runtime);
    }

    // Monster::takeDamage(this = victim, damage in $f12, force, attacker in $a2): Glass on the victim, Grow on the attacker
    void takeDamage(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kTakeDamage && parkedMonster(rdram, GPR_U32(ctx, 4) & 0x1FFFFFFFu))   // a parked seat takes no hit
        {
            ctx->pc = GPR_U32(ctx, 31);
            return;
        }
        if (ctx->pc == kTakeDamage && counting(rdram))
        {
            // a monster that has risen again can be counted again from this hit on, before its own update has run this frame
            const uint32_t victim = GPR_U32(ctx, 4) & 0x1FFFFFFFu;
            const int v = victim >= 0x1000u && victim + kMonHealth + 4u <= PS2_RAM_SIZE ? slotOf(rdram, victim) : -1;
            if (v >= 0 && g_state.counted[v] && standing(rdram, victim))
                g_state.counted[v] = 0;
        }
        if (ctx->pc == kTakeDamage && ctx->f[12] > 0.f && (on(md::Glass) || on(md::Grow)))
        {
            const float before = ctx->f[12];
            float damage = before;
            if (on(md::Glass))
                damage *= thousandths(md::glassTakenMilli());
            const int attacker = on(md::Grow) ? slotOf(rdram, GPR_U32(ctx, 6)) : -1;
            if (attacker >= 0 && attacker != slotOf(rdram, GPR_U32(ctx, 4)))   // a monster hurting itself is not helped by its streak
                damage *= thousandths(md::growPowerMilli(streakOf(attacker)));
            ctx->f[12] = damage;
            if (g_logged.hits < 6 && damage != before)
                std::fprintf(stderr, "[world] damage %.1f -> %.1f (victim slot %d, attacker slot %d)\n", before, damage,
                             slotOf(rdram, GPR_U32(ctx, 4)), attacker), ++g_logged.hits;
        }
        g_origTakeDamage(rdram, ctx, runtime);
    }

    // the orbit camera's distance from monster `m`, as a factor: 1 unless Grow has made it bigger
    float cameraScale(uint8_t *rdram, uint32_t m)
    {
        if (!on(md::Grow))
            return 1.f;
        const int s = slotOf(rdram, m);
        return s < 0 ? 1.f : thousandths(g_testMilli > 0 ? g_testMilli : md::growCameraMilli(streakOf(s)));
    }

    // Grow makes the hit volumes as big as the drawn model. The translated game reads the body dimensions in about seventy places (the getters
    // Monster::getHeight, getHeightAboveCOG, getWidth, getRearOffset, the climb's probes, the collision tests, the AI...) and the runtime can wrap
    // a function but not one load inside it, so the dimensions of every fighting monster are scaled by its size for one stretch of game code
    // (md::BodyScope, wotm_modifiers.hpp: TheGame::Update, the monsters' updates, moves and fights, and Update2, the collisions) and put back by
    // address when it returns. Nothing in the game writes them during a fight (only Monster::initDynamics and collisInitPoints do, from the
    // level's load), and the rollback snapshot is taken from rtMain's fight loop only, never inside a stretch (boundary checks g_scopeDepth).
    int g_scopeDepth = 0;   // above 0 while a BodyScope is open
    bool fighting(uint8_t *rdram, uint32_t m) { return FAST_READ32(m + wotm_lms::kPlayerNum) != 0 && wotm_lms::fightMode(rdram); }
    void withGrownBodies(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t entry, PS2Runtime::RecompiledFunction orig)
    {
        uint32_t addrs[kSlots];
        int milli[kSlots], slotOfEntry[kSlots], n = 0;
        if (ctx->pc == entry && on(md::Grow))
            for (int s = 0, count = std::min(wotm_lms::slotCount(rdram), kSlots); s < count; ++s)
                if (const uint32_t m = wotm_lms::slot(s) & 0x1FFFFFFFu; fighting(rdram, m))
                    addrs[n] = m, milli[n] = sizeMilliOf(s), slotOfEntry[n++] = s;
        md::BodyScope scope(rdram, PS2_RAM_SIZE, g_scopeDepth, addrs, milli, n);
        for (int i = 0; i < n && scope.active(); ++i)
            if (g_logged.body[slotOfEntry[i]] != milli[i])
                std::fprintf(stderr, "[world] slot %d hit volumes at %d/1000\n", slotOfEntry[i], g_logged.body[slotOfEntry[i]] = milli[i]);
        orig(rdram, ctx, runtime);
        if (const int changed = scope.restore(); changed > 0)   // not expected: the game wrote a body dimension during the stretch
            std::fprintf(stderr, "[world] %d body dimension(s) were rewritten during the game's update: the base went back\n", changed);
    }
    void gameUpdate(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kGameUpdate)
            parkSeats(rdram, ctx, runtime);
        withGrownBodies(rdram, ctx, runtime, kGameUpdate, g_origGameUpdate);
        if (ctx->pc == kGameUpdate)   // diag (not for merge): the fewest free _cs during the fight, every 900 updates
        {
            static unsigned calls = 0, low = 5000, lowAll = 5000;
            const unsigned f = wotmDiagCsFree(rdram);
            low = std::min(low, f), lowAll = std::min(lowAll, f);
            if (++calls % 900u == 0)
            {
                std::fprintf(stderr, "[diag] cspool update %u: free %u, fewest %u in the last 900, fewest %u overall\n", calls, f, low, lowAll);
                low = 5000;
            }
        }
    }
    void gameUpdate2(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime) { withGrownBodies(rdram, ctx, runtime, kGameUpdate2, g_origGameUpdate2); }

    // The four getters, when something outside a stretch asks (inside one the fields are scaled already): the grown monster's value, from the
    // guest's own fields, as the original computes it (a sum for getHeight: m_bodyHeight + m_heightAboveCOG).
    PS2Runtime::RecompiledFunction g_origGetHeight = nullptr, g_origGetHeightAboveCOG = nullptr, g_origGetWidth = nullptr, g_origGetRearOffset = nullptr;
    bool grownGetter(uint8_t *rdram, R5900Context *ctx, uint32_t entry, uint32_t first, uint32_t second)
    {
        if (ctx->pc != entry || g_scopeDepth != 0 || !on(md::Grow))
            return false;
        const uint32_t m = GPR_U32(ctx, 4) & 0x1FFFFFFFu;
        const int s = slotOf(rdram, m);
        if (s < 0 || !fighting(rdram, m) || sizeMilliOf(s) == 1000)
            return false;
        const float factor = thousandths(sizeMilliOf(s));
        float value = rdFloat(rdram, m + first) * factor;
        if (second)
            value = FPU_ADD_S(value, rdFloat(rdram, m + second) * factor);
        ctx->f[0] = value;
        ctx->pc = GPR_U32(ctx, 31);
        return true;
    }
    void getHeight(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (!grownGetter(rdram, ctx, wotm::fn::getHeight__C7Monster, 0xB4u, 0xB8u))
            g_origGetHeight(rdram, ctx, runtime);
    }
    void getHeightAboveCOG(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (!grownGetter(rdram, ctx, wotm::fn::getHeightAboveCOG__C7Monster, 0xB8u, 0u))
            g_origGetHeightAboveCOG(rdram, ctx, runtime);
    }
    void getWidth(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (!grownGetter(rdram, ctx, wotm::fn::getWidth__C7Monster, 0xC4u, 0u))
            g_origGetWidth(rdram, ctx, runtime);
    }
    void getRearOffset(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (!grownGetter(rdram, ctx, wotm::fn::getRearOffset__C7Monster, 0xC0u, 0u))
            g_origGetRearOffset(rdram, ctx, runtime);
    }

    // StateClimb::transitionInto (a0 = the state, which holds its owner): with WOTM_POSLOG, each climb a monster starts is logged ([climb] lines,
    // tools/grow_stuck.py: how high the climbs get at each size)
    PS2Runtime::RecompiledFunction g_origClimbInto = nullptr;
    void climbInto(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == wotm::fn::transitionInto__10StateClimb && g_posEvery > 0 && !wotm_rollback::hidden())
        {
            const uint32_t state = GPR_U32(ctx, 4) & 0x1FFFFFFFu;
            if (state >= 0x1000u && state + kStateOwner + 4u <= PS2_RAM_SIZE)
                if (const int s = slotOf(rdram, FAST_READ32(state + kStateOwner)); s >= 0)
                    std::fprintf(stderr, "[climb] f=%u s=%d\n", wotm_sync::g_index, s);
        }
        g_origClimbInto(rdram, ctx, runtime);
    }

    // StateClimb::transitionOK and StateClimb::transitionFeasible (a0 = the state): the checks the game runs before a climb may start. With
    // WOTM_POSLOG each answer is logged ([climbtry] lines, check=ok or feasible, v = the verdict in v0), so a size at which no climb starts
    // tells whether nobody tried or the game refused (tools/grow_stuck.py)
    PS2Runtime::RecompiledFunction g_origClimbOK = nullptr, g_origClimbFeasible = nullptr;
    void climbCheck(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, PS2Runtime::RecompiledFunction orig, const char *check)
    {
        int s = -1;
        if (g_posEvery > 0 && !wotm_rollback::hidden())
        {
            const uint32_t state = GPR_U32(ctx, 4) & 0x1FFFFFFFu;
            if (state >= 0x1000u && state + kStateOwner + 4u <= PS2_RAM_SIZE)
                s = slotOf(rdram, FAST_READ32(state + kStateOwner));
        }
        const uint32_t ra = GPR_U32(ctx, 31);
        orig(rdram, ctx, runtime);
        if (s >= 0 && ctx->pc == ra)
            std::fprintf(stderr, "[climbtry] f=%u s=%d check=%s v=%u\n", wotm_sync::g_index, s, check, GPR_U32(ctx, 2) & 0xFFu);
    }
    void climbOK(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == wotm::fn::transitionOK__10StateClimb)
            climbCheck(rdram, ctx, runtime, g_origClimbOK, "ok");
        else
            g_origClimbOK(rdram, ctx, runtime);
    }
    void climbFeasible(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == wotm::fn::transitionFeasible__10StateClimb)
            climbCheck(rdram, ctx, runtime, g_origClimbFeasible, "feasible");
        else
            g_origClimbFeasible(rdram, ctx, runtime);
    }

    // WOTM_GROW_STREAK is read for each fight (the load, PLAY AGAIN), and never in a network match
    void readTestEnv()
    {
        g_testStreak = -1;
        g_testMilli = 0;
        g_posEvery = 0;
        if (!wotm::settings::g_netProfile.load(std::memory_order_relaxed))
        {
            if (const char *e = std::getenv("WOTM_GROW_MILLI"); e && *e)
            {
                g_testMilli = std::clamp(std::atoi(e), 1000, 4000);
                std::fprintf(stderr, "[world] WOTM_GROW_MILLI=%d: every monster is sized at that, past the cap (offline test)\n", g_testMilli);
            }
            if (const char *e = std::getenv("WOTM_POSLOG"); e && *e)
                g_posEvery = std::clamp(std::atoi(e), 1, 3600);
        }
        if (const char *e = std::getenv("WOTM_GROW_STREAK"); e && *e && !wotm::settings::g_netProfile.load(std::memory_order_relaxed))
        {
            g_testStreak = std::clamp(std::atoi(e), 0, md::kGrowMaxKills);
            std::fprintf(stderr, "[world] WOTM_GROW_STREAK=%d: every monster plays as if on that streak (offline test)\n", g_testStreak);
        }
    }

    PS2Runtime::RecompiledFunction hookOf(PS2Runtime &runtime, uint32_t addr, PS2Runtime::RecompiledFunction hook)
    {
        PS2Runtime::RecompiledFunction orig = runtime.lookupFunction(addr);
        if (orig)
            runtime.registerFunction(addr, hook);
        return orig;
    }

    // before the debug cheats' hooks (wotm_overrides.cpp), which wrap Monster::update and Monster::takeDamage and so call these
    void install(PS2Runtime &runtime)
    {
        if (const char *e = std::getenv("WOTM_NETPARK"); e && std::atoi(e) >= 1 && std::atoi(e) <= 4)   // the game's players, 1 to 4
        {
            g_parkFight = true;
            std::fprintf(stderr, "[world] parked seats: a free seat is hidden and out of the fight until a player takes it; the game has %d "
                                 "player(s), the seats after them are pad seats\n", std::atoi(e));
        }
        g_origDeathInto = hookOf(runtime, kDeathInto, &deathInto);
        g_origUpdate = hookOf(runtime, kUpdate, &update);
        g_origTakeDamage = hookOf(runtime, kTakeDamage, &takeDamage);
        g_origGameUpdate = hookOf(runtime, kGameUpdate, &gameUpdate);
        g_origGameUpdate2 = hookOf(runtime, kGameUpdate2, &gameUpdate2);
        g_origClimbInto = hookOf(runtime, wotm::fn::transitionInto__10StateClimb, &climbInto);
        g_origClimbOK = hookOf(runtime, wotm::fn::transitionOK__10StateClimb, &climbOK);
        g_origClimbFeasible = hookOf(runtime, wotm::fn::transitionFeasible__10StateClimb, &climbFeasible);
        g_origGetHeight = hookOf(runtime, wotm::fn::getHeight__C7Monster, &getHeight);
        g_origGetHeightAboveCOG = hookOf(runtime, wotm::fn::getHeightAboveCOG__C7Monster, &getHeightAboveCOG);
        g_origGetWidth = hookOf(runtime, wotm::fn::getWidth__C7Monster, &getWidth);
        g_origGetRearOffset = hookOf(runtime, wotm::fn::getRearOffset__C7Monster, &getRearOffset);
        g_origInitPlayerLives = hookOf(runtime, wotm::fn::InitPlayerLives__5Shell, &initPlayerLives);
    }
}
