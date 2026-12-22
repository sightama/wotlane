// ABOUTME: Per-player views for 2 players with WOTM_LOCALPLAYER (both views in viewport 0), and the seats past the game's players as AIs
// ABOUTME: driven by their pads (WOTM_PLAYERS=5..30, or a parked fight's; past 8 through the input library's port 7).
// The 3- and 4-player quadrants are in wotm_split4.inc. Included by wotm_overrides.cpp.
//
// 2 players with WOTM_LOCALPLAYER (each on their own PC sees their own view fullscreen): TheGame::gameReestablishViews in mode 3 becomes
// viewSetNumViews(2) and viewCreate(0, v) for both, like retail mode 8 does with two views in viewport 0; the fullscreen view keeps the
// 4:3 aspect, so the game's projection, clipping and cameras stay correct, without the 2:3 halves of retail split screen. The HUD
// isn't: with 2 players Hud::update places it with the split-screen offset (hudCornerOffset below).
namespace wotm_multi
{
    constexpr uint32_t kReestablishViews = wotm::fn::gameReestablishViews__7TheGame;
    constexpr uint32_t kGameMode = kGame + 0x1203C8, kMonsters = kGame + 0x120380;
    constexpr uint32_t kCameras = wotm::sym::x_7Cameras_m_cameras, kCameraStride = 0xEB0, kNumCameras = wotm::sym::x_7Cameras_m_numCameras;

    PS2Runtime::RecompiledFunction g_origReestablish = nullptr;

    // One view in viewport 0 per player and no unified view: 2 players with WOTM_LOCALPLAYER
    bool perPlayerViews()
    {
        static const bool local = [] { const char *e = std::getenv("WOTM_LOCALPLAYER"); return e && std::atoi(e) >= 1; }();
        return local && g_matchPlayers == 2;
    }

    void reestablishViewsPerPlayer(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc != kReestablishViews || !perPlayerViews() || READ32(kGameMode) != 3u)
        {
            g_origReestablish(rdram, ctx, runtime);
            return;
        }
        const uint32_t n = static_cast<uint32_t>(g_matchPlayers);
        wotm_save::guestCall(rdram, ctx, runtime, wotm::fn::viewSetNumViews__Fi, {n});
        for (uint32_t v = 0; v < n; ++v)
            wotm_save::guestCall(rdram, ctx, runtime, wotm::fn::viewCreate__F10_viewportsi, {0u, v});
        WRITE32(kNumCameras, n);
        for (uint32_t i = 0; i < n; ++i)
            wotm_save::guestCall(rdram, ctx, runtime, wotm::fn::SetCameraPOV__7CamerasiQ26Camera9CameraPOV,
                                 {i, READ32(kCameras + i * kCameraStride + 0xCF8)});
        static bool logged = false;
        if (!logged)
        {
            logged = true;
            std::fprintf(stderr, "[multi] %u views in viewport 0, %u cameras\n", n, n);
        }
        ctx->pc = GPR_U32(ctx, 31);
    }

    // ---- Players 5..30 (WOTM_PLAYERS=5..30, g_padAIs): monsters in AIs m_monsters[4..29] driven by pads 4..29 (in a parked fight, the
    // seats after the game's players: padSeat) ----
    // Human and AI fill the same monster GamePad (+0x5024, 0x1C bytes) and PadFlags::interpretInputs reads both the same way; the
    // Ai::updateInputs of these AIs becomes the game's own GamePad::loadPadInputs(pad, padSeat(m_index)) (retail debug mode Ai::s_mode 3
    // does the same with pad 0). They stay marked as AI (m_playerNum 2): as players they would fall into tables sized for 4 and
    // for 2 (PlayerDat, sound events, tokens, HUD and camera). What only the AI has is corrected: aiInit clears the special weapon (we keep
    // the one Monster::init gave, as in playerInit), the Ai damage factor (+0x152C) becomes 1, and updateAirMotion doesn't double the
    // air acceleration (it runs with m_playerNum 1 only during the call). Free-for-all movement doesn't depend on a camera (CR map in
    // PadFlags), so they don't need one. Investigation: docs/plans/8p-investigation.md (local).
    constexpr uint32_t kAiUpdateInputs = wotm::fn::updateInputs__2Ai, kLoadPadInputs = wotm::fn::loadPadInputs__7GamePadi,
                       kMonsterInit = wotm::fn::init__7Monster, kAirMotion = wotm::fn::updateAirMotion__15MonsterDynamicsff;
    constexpr uint32_t kMonPlayerNum = 0x18, kMonIndex = 0x24, kMonCs = 0xC, kMonSpecial = 0xF3, kMonAi = 0x4E0, kAiPad = 0x44,
                       kAiDamageFactor = 0x152C, kMonDynamics = 0x100;
    PS2Runtime::RecompiledFunction g_origAiUpdateInputs = nullptr, g_loadPadInputs = nullptr, g_origMonsterInit = nullptr,
                                   g_origAirMotion = nullptr, g_origAiInit = nullptr;
    uint32_t g_padInitMonster = 0;   // aiInit in progress for a player AI: Monster::init stores the special weapon it gave
    uint8_t g_padInitSpecial = 0;

    // the seat (from 0) whose pad drives player AI k: the seats after the game's players (seats 5 to 30, or a parked fight's from its
    // starters on: wotm::seats::slotOfSeat)
    int padSeat(int k) { return g_matchPlayers + k; }

    // index (0..g_padAIs-1) of the player AI that this monster is, or -1
    int padAI(uint8_t *rdram, uint32_t m)
    {
        if (!m || g_padAIs <= 0)
            return -1;
        const uint32_t k = FAST_READ32(m + kMonIndex);
        return k < static_cast<uint32_t>(g_padAIs) && FAST_READ32(wotm::bigfight::monsterEntryAddr(kGame, 4 + k)) == m ? static_cast<int>(k) : -1;
    }

    // A world fight (WOTM_NETBOTS, wotm_dropin.inc): the pad seats (5 to 30, or a parked fight's: padSeat) change hands between the game's AI and a player at a frame. Each
    // frame, a seat's Ai::updateInputs follows the bot mark of the seat's input for that frame (the server's bot inputs carry it, a
    // player's never do): the AI's own updateInputs while it does, the pad's otherwise, and the AI-only damage factor goes with it
    // (native/wotm_seats.hpp). Every PC reads the same inputs, so every PC switches the seat at the same frame. The seats are host
    // state in the rollback snapshot (seatsPiece), which a late joiner gets with the rest.
    constexpr int kPadSeats = wotm_sync::kControllers - 4;   // pad AIs, in m_monsters[4..29] (past 15 on the past-16 table)
    bool g_takeable = false;
    wotm::seats::Seat g_seats[kPadSeats];

    void initSeats()
    {
        const char *bots = std::getenv("WOTM_NETBOTS");
        if (!bots || g_padAIs <= 0)   // empty in a world fight of 8 humans: every seat a player's, each one takeable when left
            return;
        g_takeable = true;
        const std::vector<bool> seats = wotm_net::proto::seatList(bots, wotm_sync::kControllers);
        for (int k = 0; k < kPadSeats; ++k)
            g_seats[k] = seats[static_cast<size_t>(padSeat(k))] ? wotm::seats::Seat::bot() : wotm::seats::Seat::player();
    }

    // the player AI this monster is, when a pad drives it now (a takeable seat under the AI is the game's AI in every way), or -1
    int padDriven(uint8_t *rdram, uint32_t m)
    {
        const int k = padAI(rdram, m);
        return k >= 0 && g_takeable && g_seats[k].ai ? -1 : k;
    }

    wotm::rollback::Piece seatsPiece() { return wotm::rollback::memoryPiece("seats 5 to 30: AI or player", g_seats, sizeof g_seats); }

    // Proof that the pad reaches the monster (tools/net_check.ps1): from the first non-neutral input of each player 5..30, how far the
    // monster moved 2 s of game time (g_frame) later
    struct PadMove
    {
        uint32_t startFrame = 0;
        float start[3] = {};
        bool started = false, done = false;
    };
    PadMove g_padMove[kPadSeats];

    void logPadMove(uint8_t *rdram, int k, uint32_t m, uint32_t pad)
    {
        PadMove &pm = g_padMove[k];
        if (pm.done || wotm_rollback::resimulating())   // a rollback runs g_frame back: only the frames that stay count
            return;
        const uint32_t cs = FAST_READ32(m + kMonCs), g = FAST_READ32(wotm::sym::g_frame);
        float pos[3];
        for (int i = 0; i < 3; ++i)
        {
            const uint32_t bits = FAST_READ32(cs + 0x10 + 4 * i);
            std::memcpy(&pos[i], &bits, 4);
        }
        if (!pm.started)
        {
            bool any = false;
            for (uint32_t b = 0; b < 0x14; ++b)
                any = any || FAST_READ8(pad + b) != 0;
            if (!any)
                return;
            pm.started = true;
            pm.startFrame = g;
            std::memcpy(pm.start, pos, sizeof pos);
            return;
        }
        if (static_cast<int32_t>(g - pm.startFrame) < 120)
            return;
        pm.done = true;
        const float dx = pos[0] - pm.start[0], dy = pos[1] - pm.start[1], dz = pos[2] - pm.start[2];
        std::fprintf(stderr, "[multi] player %d moved %.0f units in %u frames since the first input on pad %d\n", padSeat(k) + 1,
                     std::sqrt(dx * dx + dy * dy + dz * dz), g - pm.startFrame, padSeat(k) + 1);
    }

    // ---- Seats 9 to 30: the input library has 8 ports (native/wotm_padports.hpp). Their loadPadInputs borrows port 7: the seat's own
    // words in, the seat's pad data written by the runtime's scePadRead stub for port 7's controller with the seat's input as the
    // override, loadPadInputs(pad, 7) run to its end, the seat's words kept and port 7's put back. Every PC does it at the same point
    // of the frame. The seats' words are host state in the rollback snapshot (padPortsPiece).
    namespace pp = wotm::padports;
    pp::Seat g_padPorts[kPadSeats];   // [4..25]: seats 9 to 30

    // WOTM_PADCHECK=1 (measurement) tallies: seat 8's GamePad through the borrowed port against the normal path's (padCheck), every
    // borrowed read's pad bytes against its own seat's input, and port 7 after every borrowing against port 7 before it
    struct PadCheck
    {
        bool on = false;
        uint64_t seat8 = 0, seat8Diffs = 0, reads = 0, bindDiffs = 0, restoreDiffs = 0;
        void print() const
        {
            std::fprintf(stderr, "[multi] pad check: seat 8 read %llu times through the borrowed port, %llu differ; %llu borrowed reads, "
                                 "%llu with other pad bytes than their seat's input, %llu left port 7 changed\n",
                         static_cast<unsigned long long>(seat8), static_cast<unsigned long long>(seat8Diffs),
                         static_cast<unsigned long long>(reads), static_cast<unsigned long long>(bindDiffs),
                         static_cast<unsigned long long>(restoreDiffs));
        }
    } g_padCheck;

    wotm::rollback::Piece padPortsPiece()
    {
        return wotm::rollback::memoryPiece("seats 9 to 30: input library words", g_padPorts, sizeof g_padPorts);
    }

    // the runtime's own scePadRead stub (not the hook in front of it, which answers port 7 with controller 7's input) writes the
    // controller's input into port 7's pad data; returns that input
    wotm_net::PadState writeSeatPadData(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, int controller)
    {
        const wotm_net::PadState s = wotm_sync::inputFor(controller, wotm_sync::g_index);
        const R5900Context saved = *ctx;
        ps2_stubs::setPadOverrideState(s.buttons, s.lx, s.ly, s.rx, s.ry);
        SET_GPR_U32(ctx, 4, pp::kPadPort);
        SET_GPR_U32(ctx, 5, pp::kPadSlot);
        SET_GPR_U32(ctx, 6, pp::kPadData + 32u * pp::kPort);
        ctx->pc = wotm::fn::scePadRead;
        ps2_stubs::scePadRead(rdram, ctx, runtime);
        ps2_stubs::clearPadOverrideState();
        *ctx = saved;
        return s;
    }

    void loadBorrowed(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t pad, int controller, pp::Seat &seat)
    {
        pp::Borrow b;
        b.begin(rdram, seat);
        const wotm_net::PadState s = writeSeatPadData(rdram, ctx, runtime, controller);
        if (g_padCheck.on)
        {
            const uint32_t a = pp::kPadData + 32u * pp::kPort;
            const uint8_t want[6] = {static_cast<uint8_t>(s.buttons), static_cast<uint8_t>(s.buttons >> 8), s.rx, s.ry, s.lx, s.ly};
            ++g_padCheck.reads;
            if (std::memcmp(rdram + a + 2, want, sizeof want) != 0 && g_padCheck.bindDiffs++ < 8)
                std::fprintf(stderr, "[multi] pad check: controller %d's pad bytes are not its input at frame %u\n", controller,
                             wotm_sync::g_index);
        }
        wotm_save::guestCall(rdram, ctx, runtime, kLoadPadInputs, {pad, pp::kPort});
        b.end(rdram, seat);
        if (g_padCheck.on && (std::memcmp(rdram + pp::kPadData + 32u * pp::kPort, b.pad, sizeof b.pad) != 0 ||
                              FAST_READ32(pp::kLatch + 4u * pp::kPort) != b.port.latch ||
                              FAST_READ32(pp::kRepeatCount + 4u * pp::kPort) != b.port.count ||
                              FAST_READ32(pp::kRepeatAfter + 4u * pp::kPort) != b.port.after))
            ++g_padCheck.restoreDiffs;
    }

    // The virtual ports' key repeat is not advanced (only inputUpdate's ports 0 to 7 are); it matters in input mode 0 (menus) only
    void checkInputMode(uint8_t *rdram, R5900Context *ctx)
    {
        static bool logged = false;
        if (!logged && FAST_READ32(GPR_U32(ctx, 28) - 0x6B64u) == 0u)   // inputGetInputMode
        {
            logged = true;
            std::fprintf(stderr, "[multi] ERROR: seats past 8 read their pads in input mode 0 (menus), whose key repeat they don't have\n");
        }
    }

    // WOTM_PADCHECK=1: seat 8 (port 7 itself) also goes through the borrowed path, from its own input and port 7's own words, and the
    // GamePad it loads is compared with the normal path's; both run to their end here, the normal one last
    void padCheck(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t pad)
    {
        constexpr uint32_t kGamePadBytes = 0x1C;
        uint8_t before[kGamePadBytes], borrowed[kGamePadBytes];
        std::memcpy(before, rdram + pad, kGamePadBytes);
        pp::Seat own{FAST_READ32(pp::kLatch + 4u * pp::kPort), FAST_READ32(pp::kRepeatCount + 4u * pp::kPort),
                     FAST_READ32(pp::kRepeatAfter + 4u * pp::kPort)};
        loadBorrowed(rdram, ctx, runtime, pad, static_cast<int>(pp::kPort), own);
        std::memcpy(borrowed, rdram + pad, kGamePadBytes);
        wotm::guestmem::copy(rdram, pad, before, kGamePadBytes);
        wotm_save::guestCall(rdram, ctx, runtime, kLoadPadInputs, {pad, pp::kPort});
        ++g_padCheck.seat8;
        if (std::memcmp(borrowed, rdram + pad, kGamePadBytes) != 0 && g_padCheck.seat8Diffs++ < 8)
            std::fprintf(stderr, "[multi] pad check: seat 8's GamePad differs through the borrowed port at frame %u\n", wotm_sync::g_index);
        if (g_padCheck.seat8 % 600u == 0u)
            g_padCheck.print();
    }

    void aiUpdateInputsFromPad(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kAiUpdateInputs)
        {
            const uint32_t ai = GPR_U32(ctx, 4), m = FAST_READ32(ai);
            if (const int seat = padAI(rdram, m); seat >= 0 && g_takeable)
            {
                const bool bot = wotm_sync::inputFor(padSeat(seat), wotm_sync::g_index).bot();
                const uint8_t was = g_seats[seat].ai;
                const wotm::seats::Change c = wotm::seats::update(g_seats[seat], bot, FAST_READ32(m + kMonAi + kAiDamageFactor));
                if (c.write)
                    FAST_WRITE32(m + kMonAi + kAiDamageFactor, c.damage);
                if (g_seats[seat].ai != was && !wotm_rollback::resimulating())
                    std::fprintf(stderr, "[multi] seat %d: %s from frame %u\n", padSeat(seat) + 1, bot ? "the AI's" : "a player's", wotm_sync::g_index);
            }
            if (const int k = padDriven(rdram, m); k >= 0)
            {   // loadPadInputs in place of the body of updateInputs: returns straight to Monster::update
                const uint32_t pad = FAST_READ32(ai + kAiPad), ra = GPR_U32(ctx, 31);
                if (pp::borrows(padSeat(k)) || (g_padCheck.on && padSeat(k) == static_cast<int>(pp::kPort)))
                {
                    if (pp::borrows(padSeat(k)))
                    {
                        checkInputMode(rdram, ctx);
                        loadBorrowed(rdram, ctx, runtime, pad, padSeat(k), g_padPorts[k]);
                    }
                    else
                        padCheck(rdram, ctx, runtime, pad);
                    ctx->pc = ra;
                    logPadMove(rdram, k, m, pad);
                    return;
                }
                SET_GPR_U32(ctx, 4, pad);
                SET_GPR_U32(ctx, 5, static_cast<uint32_t>(padSeat(k)));
                ctx->pc = kLoadPadInputs;
                g_loadPadInputs(rdram, ctx, runtime);
                if (ctx->pc == ra)
                    logPadMove(rdram, k, m, pad);
                return;
            }
        }
        g_origAiUpdateInputs(rdram, ctx, runtime);
    }

    void monsterInitKeepsSpecial(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t m = GPR_U32(ctx, 4), ra = GPR_U32(ctx, 31);
        const bool watch = ctx->pc == kMonsterInit && m == g_padInitMonster;
        g_origMonsterInit(rdram, ctx, runtime);
        if (watch && ctx->pc == ra)
            g_padInitSpecial = FAST_READ8(m + kMonSpecial);
    }

    void airMotionAsPlayer(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t m = GPR_U32(ctx, 4) - kMonDynamics, ra = GPR_U32(ctx, 31);
        if (ctx->pc != kAirMotion || padDriven(rdram, m) < 0)
            return g_origAirMotion(rdram, ctx, runtime);
        FAST_WRITE32(m + kMonPlayerNum, 1u);
        g_origAirMotion(rdram, ctx, runtime);
        if (ctx->pc == ra)
            FAST_WRITE32(m + kMonPlayerNum, 2u);
    }

    // Monster::aiInit of a player AI (spawn and respawn): keeps the special weapon and a damage factor of 1
    void aiInitKeepsPadPlayers(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t m = GPR_U32(ctx, 4);
        if (ctx->pc != kAiInit || padDriven(rdram, m) < 0)
            return g_origAiInit(rdram, ctx, runtime);
        const uint32_t ra = GPR_U32(ctx, 31);
        g_padInitMonster = m;
        g_padInitSpecial = FAST_READ8(m + kMonSpecial);
        g_origAiInit(rdram, ctx, runtime);
        g_padInitMonster = 0;
        if (ctx->pc == ra)
        {
            FAST_WRITE8(m + kMonSpecial, g_padInitSpecial);
            const float one = 1.f;
            uint32_t bits;
            std::memcpy(&bits, &one, 4);
            FAST_WRITE32(m + kMonAi + kAiDamageFactor, bits);
        }
    }

    // Close combat: Cameras::InitCCCamera/InitCCCameraFromThrow turn on gUseUnifiedView and put camera 2 on POV 1; with the unified
    // view viewGetNumViews returns 1 and the other player has no screen. With one view per player they do nothing.
    // Cinematics (doCinema/endCinema) toggle split screen (viewToggleSplitScreen), which with 2 views goes back to one or to the 2:3 halves;
    // with one view per player the gameReestablishViews views stay.
    constexpr uint32_t kInitCC = wotm::fn::InitCCCamera__7CamerasP7MonsterT1, kInitCCThrow = wotm::fn::InitCCCameraFromThrow__7CamerasP7MonsterT1,
                       kToggleSplit = wotm::fn::viewToggleSplitScreen__FbT0;
    PS2Runtime::RecompiledFunction g_origInitCC = nullptr, g_origInitCCThrow = nullptr, g_origToggleSplit = nullptr;

    // viewGrappleConfig (end of rtMain, so on every pause, and the unified view switch): with gUseUnifiedView on it gives view 0 the
    // unified view's _cs (view 2) and viewport. With one view per player there is no view 2: view 0 got a null _cs, the pause's frames
    // had no camera and every PC showed a black screen. Here it always takes the split branch (view 0 back to its own _cs and viewport);
    // the flag is restored afterwards, and every PC does the same, so the state stays identical.
    constexpr uint32_t kGrapple = wotm::fn::viewGrappleConfig__Fv, kUseUnifiedView = wotm::sym::gUseUnifiedView;
    PS2Runtime::RecompiledFunction g_origGrapple = nullptr;

    void grappleKeepsPlayerViews(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t unified = ctx->pc == kGrapple ? READ32(kUseUnifiedView) : 0u;
        if (unified)
            WRITE32(kUseUnifiedView, 0u);
        g_origGrapple(rdram, ctx, runtime);
        if (unified)
            WRITE32(kUseUnifiedView, unified);
    }

    // Hud::update places each player's HUD (portrait, health and energy bars) in front of their camera with one of three camera-space
    // offsets that Hud::initBefore stores in the Hud: +0x100 the full-screen corner (1, 3 or 4 players), +0x110 the 2:3 split-screen half
    // (2 players) and +0x120 the unified view. With one full view per player the split one put it mid-top: the corner one replaces it.
    // Every PC writes the same values, so the state stays identical.
    constexpr uint32_t kHudInitBefore = wotm::fn::initBefore__3Hudi, kHudCorner = 0x100, kHudSplit = 0x110;
    PS2Runtime::RecompiledFunction g_origHudInitBefore = nullptr;

    void hudCornerOffset(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t hud = GPR_U32(ctx, 4), ra = GPR_U32(ctx, 31);
        const bool entry = ctx->pc == kHudInitBefore;
        g_origHudInitBefore(rdram, ctx, runtime);
        if (!entry || ctx->pc != ra)
            return;
        for (uint32_t i = 0; i < 3; ++i)
            WRITE32(hud + kHudSplit + 4 * i, READ32(hud + kHudCorner + 4 * i));
        static bool logged = false;
        if (!logged)
        {
            logged = true;
            std::fprintf(stderr, "[multi] HUD in the corner of each player's full view\n");
        }
    }

    template <uint32_t Entry, PS2Runtime::RecompiledFunction *Orig> void skipWithPlayerViews(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == Entry && perPlayerViews())
        {
            SET_GPR_S32(ctx, 2, 0);
            ctx->pc = GPR_U32(ctx, 31);
            return;
        }
        (*Orig)(rdram, ctx, runtime);
    }

    void install(PS2Runtime &runtime)
    {
        initSeats();
        if (const char *e = std::getenv("WOTM_PADCHECK"); e && std::strcmp(e, "1") == 0 && padSeat(g_padAIs) > static_cast<int>(pp::kPort))
            g_padCheck.on = true;
        if (g_padAIs > 0 && (g_origAiUpdateInputs = runtime.lookupFunction(kAiUpdateInputs)) &&
            (g_loadPadInputs = runtime.lookupFunction(kLoadPadInputs)) && (g_origMonsterInit = runtime.lookupFunction(kMonsterInit)) &&
            (g_origAirMotion = runtime.lookupFunction(kAirMotion)) && (g_origAiInit = runtime.lookupFunction(kAiInit)))
        {
            runtime.registerFunction(kAiUpdateInputs, &aiUpdateInputsFromPad);
            runtime.registerFunction(kMonsterInit, &monsterInitKeepsSpecial);
            runtime.registerFunction(kAirMotion, &airMotionAsPlayer);
            runtime.registerFunction(kAiInit, &aiInitKeepsPadPlayers);
            std::fprintf(stderr, "[multi] players %d to %d on AIs 1 to %d, via pads %d to %d\n", padSeat(0) + 1, padSeat(g_padAIs), g_padAIs,
                         padSeat(0) + 1, padSeat(g_padAIs));
        }
        if (!perPlayerViews())
            return;
        if ((g_origReestablish = runtime.lookupFunction(kReestablishViews)) && (g_origInitCC = runtime.lookupFunction(kInitCC)) &&
            (g_origInitCCThrow = runtime.lookupFunction(kInitCCThrow)) && (g_origToggleSplit = runtime.lookupFunction(kToggleSplit)) &&
            (g_origGrapple = runtime.lookupFunction(kGrapple)) && (g_origHudInitBefore = runtime.lookupFunction(kHudInitBefore)))
        {
            runtime.registerFunction(kHudInitBefore, &hudCornerOffset);
            runtime.registerFunction(kReestablishViews, &reestablishViewsPerPlayer);
            runtime.registerFunction(kGrapple, &grappleKeepsPlayerViews);
            runtime.registerFunction(kInitCC, &skipWithPlayerViews<kInitCC, &g_origInitCC>);
            runtime.registerFunction(kInitCCThrow, &skipWithPlayerViews<kInitCCThrow, &g_origInitCCThrow>);
            runtime.registerFunction(kToggleSplit, &skipWithPlayerViews<kToggleSplit, &g_origToggleSplit>);
            std::fprintf(stderr, "[multi] 2 players, one view per player in viewport 0 (WOTM_LOCALPLAYER)\n");
        }
        else
            std::fprintf(stderr, "[multi] game functions missing from the runtime: per-player view unavailable\n");
    }
}
