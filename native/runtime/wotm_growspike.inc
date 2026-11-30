// ABOUTME: Throwaway spike (WOTM_GROWSPIKE): scales one fight monster's drawn size, optionally its body dimensions and damage dealt.
// ABOUTME: Never merged. Included by wotm_overrides.cpp; off unless WOTM_GROWSPIKE is set. See docs/investigacoes/2026-11-30/grow-spike.
//
//   WOTM_GROWSPIKE=<s>           fixed size factor, e.g. 1.5
//   WOTM_GROWSPIKE=kills:<k>     size = 1 + k * Monster::m_winsThisGame (guest state, so a pure function of the simulation)
//   WOTM_GROWSPIKE_SLOT=<n>      TheGame::m_monsters index that grows (default 0)
//   WOTM_GROWSPIKE_SIM=1         also scale m_width, m_bodyHeight, m_heightAboveCOG and the dynamics' centre-of-gravity offset
//   WOTM_GROWSPIKE_POWER=1       damage the grown monster deals x size (Monster::takeDamage attacker = the monster)
//
// The size is the monster's own _cs (include/hieri_types.h): scaleMe = 1 and scale = (s, s, s), which the hierarchy traversal and the
// native scene both honor. It is written on entry to Monster::update, every frame, from guest state only.
namespace wotm_growspike
{
    constexpr uint32_t kUpdate = wotm::fn::update__7Monster, kTakeDamage = wotm::fn::takeDamage__7MonsterfbP7Monster;
    constexpr uint32_t kMonsters = 0x120380u;   // TheGame::m_monsters[0]
    constexpr uint32_t kMonCs = 0xCu, kMonWins = 0x3Cu, kMonBodyHeight = 0xB4u, kMonHeightAboveCog = 0xB8u, kMonWidth = 0xC4u,
                       kMonCogZ = 0x128u;   // Monster::m_cs, m_winsThisGame, m_bodyHeight, m_heightAboveCOG, m_width, m_dynamics.m_cogOffset.z
    constexpr uint32_t kCsScaleMe = 0xFu, kCsScale = 0x80u;
    PS2Runtime::RecompiledFunction g_origUpdate = nullptr, g_origTakeDamage = nullptr;
    bool g_enabled = false, g_perKill = false, g_sim = false, g_power = false;
    float g_factor = 1.f;
    int g_slot = 0;
    struct Base { uint32_t monster; float width, bodyHeight, heightAboveCog, cogZ; };
    Base g_base{};   // host memory: fine for a spike, not for rollback (a real version needs the base in guest memory or recomputed)

    uint32_t slotMonster(uint8_t *rdram)
    {
        return FAST_READ32(wotm::sym::shellGame + kMonsters + 4u * static_cast<uint32_t>(g_slot)) & 0x1FFFFFFFu;
    }

    float sizeOf(uint8_t *rdram, uint32_t monster)
    {
        return g_perKill ? 1.f + g_factor * static_cast<float>(static_cast<int32_t>(FAST_READ32(monster + kMonWins))) : g_factor;
    }

    void wrF(uint8_t *rdram, uint32_t a, float v) { std::memcpy(rdram + a, &v, 4); }

    void update(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t m = GPR_U32(ctx, 4) & 0x1FFFFFFFu;
        if (ctx->pc == kUpdate && m && m == slotMonster(rdram))
        {
            const float s = sizeOf(rdram, m);
            const uint32_t cs = FAST_READ32(m + kMonCs) & 0x1FFFFFFFu;
            if (cs)
            {
                rdram[cs + kCsScaleMe] = 1;
                wrF(rdram, cs + kCsScale, s), wrF(rdram, cs + kCsScale + 4u, s), wrF(rdram, cs + kCsScale + 8u, s);
            }
            if (g_sim)
            {
                if (g_base.monster != m)
                    g_base = {m, rdF(rdram, m + kMonWidth), rdF(rdram, m + kMonBodyHeight), rdF(rdram, m + kMonHeightAboveCog),
                              rdF(rdram, m + kMonCogZ)};
                wrF(rdram, m + kMonWidth, g_base.width * s), wrF(rdram, m + kMonBodyHeight, g_base.bodyHeight * s);
                wrF(rdram, m + kMonHeightAboveCog, g_base.heightAboveCog * s), wrF(rdram, m + kMonCogZ, g_base.cogZ * s);
            }
        }
        g_origUpdate(rdram, ctx, runtime);
    }

    // takeDamage(this = victim, damage in $f12, force, attacker in $a2)
    void takeDamage(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t attacker = GPR_U32(ctx, 6) & 0x1FFFFFFFu;
        if (ctx->pc == kTakeDamage && g_power && attacker && attacker == slotMonster(rdram))
            ctx->f[12] *= sizeOf(rdram, attacker);
        g_origTakeDamage(rdram, ctx, runtime);
    }

    void install(PS2Runtime &runtime)
    {
        const char *spec = std::getenv("WOTM_GROWSPIKE");
        if (!spec || !spec[0])
            return;
        g_perKill = std::strncmp(spec, "kills:", 6) == 0;
        g_factor = static_cast<float>(std::atof(g_perKill ? spec + 6 : spec));
        g_slot = std::getenv("WOTM_GROWSPIKE_SLOT") ? std::atoi(std::getenv("WOTM_GROWSPIKE_SLOT")) : 0;
        g_sim = std::getenv("WOTM_GROWSPIKE_SIM") && std::getenv("WOTM_GROWSPIKE_SIM")[0] == '1';
        g_power = std::getenv("WOTM_GROWSPIKE_POWER") && std::getenv("WOTM_GROWSPIKE_POWER")[0] == '1';
        if ((g_origUpdate = runtime.lookupFunction(kUpdate)))
            runtime.registerFunction(kUpdate, &update);
        if ((g_origTakeDamage = runtime.lookupFunction(kTakeDamage)))
            runtime.registerFunction(kTakeDamage, &takeDamage);
        g_enabled = true;
        std::fprintf(stderr, "[growspike] %s factor %.3f slot %d sim %d power %d\n", g_perKill ? "per kill" : "fixed", g_factor, g_slot, g_sim,
                     g_power);
    }
}
