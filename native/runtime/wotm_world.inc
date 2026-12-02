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
    constexpr uint32_t kDeathInto = wotm::fn::transitionInto__10StateDeath, kUpdate = wotm::fn::update__7Monster,
                       kTakeDamage = wotm::fn::takeDamage__7MonsterfbP7Monster;
    constexpr uint32_t kStateOwner = 0xCu, kDeathKiller = 0x1Cu;     // MonsterState: owner; StateDeath: killer
    constexpr uint32_t kMonCs = 0xCu, kMonDead = 0xE8u, kMonOut = 0xF6u, kMonHealth = 0x44Cu;   // Monster: m_dead (byte), m_out (byte), m_health
    constexpr uint32_t kCsScaleMe = 0xFu, kCsScale = 0x80u;          // _cs (include/hieri_types.h): scaleMe, scale (x, y, z)
    constexpr int kSlots = wotm::fightbook::kMaxSlots;

    struct State
    {
        int32_t streak[kSlots];    // kills since the slot's last death
        uint8_t counted[kSlots];   // 1 from the slot's death being counted until it stands again
        uint8_t scaled[kSlots];    // 1 once Grow has written the slot's _cs scale: the size is left alone until it first differs from the game's
    };
    static_assert(std::is_trivially_copyable_v<State>, "the rollback snapshot copies the state as plain bytes");
    State g_state{};
    PS2Runtime::RecompiledFunction g_origDeathInto = nullptr, g_origUpdate = nullptr, g_origTakeDamage = nullptr;

    bool on(int bit) { return (wotm_sync::g_mods & bit) != 0; }
    bool counting() { return on(md::Kills) && !wotm_lms::on(); }
    float rdFloat(uint8_t *rdram, uint32_t a) { float v; std::memcpy(&v, rdram + a, 4); return v; }
    float thousandths(int milli) { return static_cast<float>(milli) / 1000.f; }

    // the monster slot (TheGame's monster array, players first) of the monster at game address `m`, -1 when it is none
    int slotOf(uint8_t *rdram, uint32_t m)
    {
        const int s = wotm_lms::slotOfMonster(rdram, m);
        return s >= 0 && s < kSlots ? s : -1;
    }

    // the book's numbers for the page: on a counted death, at the fight's start, and once a frame from slot 0's update (a rollback that
    // takes a predicted death back must not leave it on the page)
    void publish()
    {
        int kills[kSlots], deaths[kSlots];
        for (int s = 0; s < kSlots; ++s)
            kills[s] = wotm_lms::g_book.kills(s), deaths[s] = wotm_lms::g_book.deaths(s);
        wotm::matchresult::publishKillsAndDeaths(counting(), kills, deaths, g_matchPlayers + g_padAIs + g_matchAIs);
    }

    // Shell::LoadLevelFiles entry (wotm_modifiers::fightStart, once the fight's modifiers are latched)
    void fightStart()
    {
        g_state = State{};
        if (!counting())
        {
            publish();   // not counting: the page's cells say so
            return;
        }
        wotm_lms::g_book.reset(0, kSlots);
        publish();
        std::fprintf(stderr, "[world] fight: counting kills and deaths%s%s\n", on(md::Glass) ? ", glass" : "", on(md::Grow) ? ", grow" : "");
    }

    // StateDeath::transitionInto (a0 = the state, which holds its owner and its killer)
    void deathInto(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kDeathInto && counting())
        {
            const uint32_t state = GPR_U32(ctx, 4) & 0x1FFFFFFFu;
            const int victim = slotOf(rdram, FAST_READ32(state + kStateOwner));
            if (victim >= 0 && !g_state.counted[victim])
            {
                const int killer = slotOf(rdram, FAST_READ32(state + kDeathKiller));
                g_state.counted[victim] = 1;
                wotm_lms::g_book.recordDeath(victim, killer);
                g_state.streak[victim] = 0;
                if (killer >= 0 && killer != victim)
                    ++g_state.streak[killer];
                publish();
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
        if (ctx->pc == kUpdate && m && (counting() || on(md::Grow)))
        {
            const int s = slotOf(rdram, m);
            if (s >= 0)
            {
                if (g_state.counted[s] && !FAST_READ8(m + kMonDead) && !FAST_READ8(m + kMonOut) && rdFloat(rdram, m + kMonHealth) > 0.f)
                    g_state.counted[s] = 0;
                if (s == 0 && counting())
                    publish();
                const int milli = md::growSizeMilli(g_state.streak[s]);
                if (on(md::Grow) && (milli != 1000 || g_state.scaled[s]))   // at the game's own size nothing is written
                    if (const uint32_t cs = FAST_READ32(m + kMonCs) & 0x1FFFFFFFu; cs >= 0x1000u && cs + kCsScale + 12u <= PS2_RAM_SIZE)
                    {
                        const float size = thousandths(milli);
                        g_state.scaled[s] = 1;
                        rdram[cs + kCsScaleMe] = 1;
                        for (uint32_t i = 0; i < 3; ++i)
                            std::memcpy(rdram + cs + kCsScale + 4u * i, &size, 4);
                        static int logged[kSlots];   // the log only: when a slot's size changes (not part of the fight's state)
                        if (logged[s] != milli)
                            std::fprintf(stderr, "[world] slot %d drawn at %d/1000 (streak %d)\n", s, logged[s] = milli, g_state.streak[s]);
                    }
            }
        }
        g_origUpdate(rdram, ctx, runtime);
    }

    // Monster::takeDamage(this = victim, damage in $f12, force, attacker in $a2): Glass on the victim, Grow on the attacker
    void takeDamage(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kTakeDamage && ctx->f[12] > 0.f && (on(md::Glass) || on(md::Grow)))
        {
            const float before = ctx->f[12];
            float damage = before;
            if (on(md::Glass))
                damage *= thousandths(md::glassTakenMilli());
            const int attacker = on(md::Grow) ? slotOf(rdram, GPR_U32(ctx, 6)) : -1;
            if (attacker >= 0 && attacker != slotOf(rdram, GPR_U32(ctx, 4)))   // a monster hurting itself is not helped by its streak
                damage *= thousandths(md::growPowerMilli(g_state.streak[attacker]));
            ctx->f[12] = damage;
            static int logged = 0;   // the log only: the first few hits of a run
            if (logged < 6 && damage != before)
                std::fprintf(stderr, "[world] damage %.1f -> %.1f (victim slot %d, attacker slot %d)\n", before, damage,
                             slotOf(rdram, GPR_U32(ctx, 4)), attacker), ++logged;
        }
        g_origTakeDamage(rdram, ctx, runtime);
    }

    // the orbit camera's distance from monster `m`, as a factor: 1 unless Grow has made it bigger
    float cameraScale(uint8_t *rdram, uint32_t m)
    {
        if (!on(md::Grow))
            return 1.f;
        const int s = slotOf(rdram, m);
        return s < 0 ? 1.f : thousandths(md::growCameraMilli(g_state.streak[s]));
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
        g_origDeathInto = hookOf(runtime, kDeathInto, &deathInto);
        g_origUpdate = hookOf(runtime, kUpdate, &update);
        g_origTakeDamage = hookOf(runtime, kTakeDamage, &takeDamage);
    }
}
