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
    void reset(uint8_t *rdram, int slots, bool monstersLive = false)
    {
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

    // Grow makes the hit volumes as big as the drawn model: the body dimensions of every monster are scaled by its size for the length of one
    // call (TheGame::Update: the monsters' updates, their moves, the fights; Update2: the collisions) and put back as they were when it returns
    // (modifiers.hpp scaleBody), so what a snapshot or a joiner sees is never scaled. The base is read from guest memory at each call.
    void withGrownBodies(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t entry, PS2Runtime::RecompiledFunction orig)
    {
        md::BodyScale saved[kSlots];
        const int n = ctx->pc == entry && on(md::Grow) ? std::min(wotm_lms::slotCount(rdram), kSlots) : 0;
        for (int s = 0; s < n; ++s)
        {
            md::scaleBody(rdram, PS2_RAM_SIZE, wotm_lms::slot(s) & 0x1FFFFFFFu, sizeMilliOf(s), saved[s]);
            const int milli = saved[s].on ? sizeMilliOf(s) : 1000;
            if (g_logged.body[s] != milli)
                std::fprintf(stderr, "[world] slot %d hit volumes at %d/1000 (body %.1f x %.1f)\n", s, g_logged.body[s] = milli, saved[s].on ? saved[s].base[3] : 0.f,
                             saved[s].on ? saved[s].scaled[3] : 0.f);
        }
        orig(rdram, ctx, runtime);
        for (int s = n - 1; s >= 0; --s)
            md::restoreBody(rdram, PS2_RAM_SIZE, wotm_lms::slot(s) & 0x1FFFFFFFu, saved[s]);
    }
    void gameUpdate(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime) { withGrownBodies(rdram, ctx, runtime, kGameUpdate, g_origGameUpdate); }
    void gameUpdate2(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime) { withGrownBodies(rdram, ctx, runtime, kGameUpdate2, g_origGameUpdate2); }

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
        g_origDeathInto = hookOf(runtime, kDeathInto, &deathInto);
        g_origUpdate = hookOf(runtime, kUpdate, &update);
        g_origTakeDamage = hookOf(runtime, kTakeDamage, &takeDamage);
        g_origGameUpdate = hookOf(runtime, kGameUpdate, &gameUpdate);
        g_origGameUpdate2 = hookOf(runtime, kGameUpdate2, &gameUpdate2);
        if (const char *e = std::getenv("WOTM_GROW_MILLI"); e && *e && !wotm::settings::g_netProfile.load(std::memory_order_relaxed))
        {
            g_testMilli = std::clamp(std::atoi(e), 1000, 4000);
            std::fprintf(stderr, "[world] WOTM_GROW_MILLI=%d: every monster is sized at that, past the cap (offline test)\n", g_testMilli);
        }
        if (const char *e = std::getenv("WOTM_POSLOG"); e && *e && !wotm::settings::g_netProfile.load(std::memory_order_relaxed))
            g_posEvery = std::clamp(std::atoi(e), 1, 3600);
        if (const char *e = std::getenv("WOTM_GROW_STREAK"); e && *e && !wotm::settings::g_netProfile.load(std::memory_order_relaxed))
        {
            g_testStreak = std::clamp(std::atoi(e), 0, md::kGrowMaxKills);
            std::fprintf(stderr, "[world] WOTM_GROW_STREAK=%d: every monster plays as if on that streak (offline test)\n", g_testStreak);
        }
        g_origInitPlayerLives = hookOf(runtime, wotm::fn::InitPlayerLives__5Shell, &initPlayerLives);
    }
}
