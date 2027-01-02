// ABOUTME: Deterministic mode and network match: fixed step and virtual clock (WOTM_FIXEDSTEP), fixed seed (WOTM_SEED), per-frame
// ABOUTME: input (delay, record/replay, network WOTM_NET), state hash and RAM dump. Included by wotm_overrides.cpp; runs at the frame boundary.
//
// Frame boundary: entry of timerWaitForMinUpdateRate (waitMinRateByVblanks), with the game's frame finished and the next one not yet
// started. The frame index restarts at the entry of Shell::LoadLevelFiles (levelLoad), so two runs with the same WOTM_MATCH compare
// the same frame of the fight even when their boots took different times.
//   WOTM_FIXEDSTEP=<n>: every frame is exactly n fields (updateRate = 60 / n, dt = n / 60) instead of the vblanks measured by the host
//     clock. Without it dt depends on how long the frame took on this machine.
//   WOTM_STATEHASH=<file>: per frame writes {index, g_frame, total hash, 256 hashes of 128 KB blocks} of the 32 MB the game sees
//     (tools/statediff.py compares two runs and reports the first frame and the blocks that differ).
//   WOTM_STATEDUMP=<index>[,<index>...]: writes the runtime's RAM (64 MB, or 128 in the server's copy) at those frames to state_<index>.bin
//     in the current folder (the discroot); with a rollback, the frame's final state (the game's 32 MB).
//   WOTM_CALLTRACE=<file>[,<index>]: register hashes at every guest call while frame <index> is computed (see callTraced).
//   WOTM_CALLDUMP=<call>[,<call>...]: with WOTM_CALLTRACE, the raw VU0 and FPU registers at those calls of the trace (see dumpRegisters).
//   WOTM_PADLOG=<frames>: logs every scePad* call the game makes in its first <frames> frames (see padLogged).
//   WOTM_NET=<host>:<port>, WOTM_NETTOKEN=<token>, WOTM_NETNAME=<name>: network match through wotm_server (see "Network match" below).
//   WOTM_NETBOTS=<seats>, WOTM_NETJOIN=1: a world fight's bot seats (MATCH bots=) and a late joiner's join (MATCH join=1; wotm_dropin.inc).
//   WOTM_NETWATCH=1: a spectator (MATCH watch=1): it runs the fight from every seat's inputs and sends none of its own (wotm_dropin.inc).
//   WOTM_NETCLOCK=1: a fight on the server clock (MATCH clock=1): this PC's inputs are proposals, every seat's comes back sealed by the
//     server, its own included, and the game catches up unpaced when it falls behind the server's frames (clockBehind).
namespace wotm_sync
{
    constexpr uint32_t kGuestRam = 32u * 1024u * 1024u, kBlocks = 256u, kBlockSize = kGuestRam / kBlocks;

    struct FrameHash
    {
        uint32_t index = 0, gFrame = 0;
        uint64_t total = 0;
        uint64_t blocks[kBlocks] = {};
    };

    uint64_t hashBytes(const uint8_t *p, size_t n) { return wotm::memhash::bytes(p, n); }   // FNV-1a over 64-bit words

    // WOTM_SEED=<n>: fixed seed for both of the game's random generators (srand and gRand, Mersenne Twister). mathfRandInit(0) takes
    // it from the CD clock (second + minute * 60), so two runs (or two PCs) started the fight with different random sequences.
    constexpr uint32_t kRandInit = wotm::fn::mathfRandInit__Fii;
    PS2Runtime::RecompiledFunction g_origRandInit = nullptr;
    long long g_seed = -1;

    void randInitSeeded(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kRandInit && g_seed >= 0)
        {
            std::fprintf(stderr, "[sync] seed %lld (the game asked for %d)\n", g_seed, static_cast<int32_t>(GPR_U32(ctx, 4)));
            ctx->r[4] = _mm_set_epi64x(0, g_seed);
        }
        g_origRandInit(rdram, ctx, runtime);
    }

    // Per-frame input (the base of the netcode): scePadRead(port, slot, data) returns 32 bytes per controller (controller = port + 2 *
    // slot, players 1..8) and the game reads each controller twice per frame. With the fixed step, each controller's state (buttons,
    // sticks and, on the keyboard's player, the mouse motion for the modern camera: wotm_net::PadState) comes from a per-frame timeline (native/net/wotm_lockstep.hpp): local devices are sampled at the frame
    // boundary and apply WOTM_INPUTDELAY frames later (the lockstep delay; default 0), and both reads of a frame see the same state.
    // The runtime formats it like a real controller (setPadOverrideState: mode and pressure come from the port's state).
    //   WOTM_INPUTREC=<file>: writes {frame, controller, state} of the input applied in every frame since the level load.
    //   WOTM_INPUTPLAY=<file>: the game sees the recorded input (by frame index) instead of the devices'.
    constexpr uint32_t kPadRead = wotm::fn::scePadRead;
    // 2 ports x 4 multitap slots: players 1..8 (5..8 on the AIs); 9..30 on AIs only (wotm_multi.inc), past 16 in a big-map world
    constexpr int kControllers = wotm_net::proto::kMaxSeats;
    using wotm_net::InputRecord;   // the recording file's format: wotm_inputfile.hpp
    PS2Runtime *g_runtime = nullptr;
    PS2Runtime::RecompiledFunction g_origPadRead = nullptr;
    uint32_t g_inputDelay = 0;
    wotm_net::InputTimeline g_inputs(kControllers, 0);
    FILE *g_inputRec = nullptr;
    bool g_inputRecHeader = false;   // the header goes in with the first fight's records, once its modifiers are latched
    std::vector<InputRecord> g_inputPlay;
    int g_inputPlayMods = -1;        // gameplay modifiers of the recording being replayed (-1 = not recorded: this PC's apply)
    bool g_levelLoaded = false;   // a level has been loaded (recording and replay count its frames)
    uint32_t g_index = 0;         // frame since the level load
    int g_mods = 0;               // gameplay modifiers of the current fight (wotm::modifiers bits; wotm_modifiers.inc latches them)
    bool g_loggedLocal = false, g_loggedApplied = false;
    // a network match: the last sample this PC sent and the net frame it fills (a thin player's press echo reads it), and every frame
    // it filled with what (a delay step repeats the sample before or carries a skipped one's mouse: a thin player's local camera reads it)
    uint32_t g_sentFrame = 0xFFFFFFFFu;
    wotm_net::PadState g_sentSample;
    std::vector<std::pair<uint32_t, wotm_net::PadState>> g_sentFills;

    // Network match (WOTM_NET=<host>:<port> and WOTM_NETTOKEN=<token>, given by the lobby: the launcher or tools/net_lobby.py). Every PC
    // runs the whole simulation in deterministic mode and only the inputs travel (native/net). The local controller (keyboard and first
    // controller, player 1's without network) drives the player the server assigned to this PC; the others come from the server.
    // Before the level load the input is neutral (the boot is the same everywhere), and a frame only starts once it has everyone's
    // inputs for it (netWaitFrame).
    std::unique_ptr<wotm_net::MatchClient> g_net;
    bool g_netClock = false;   // WOTM_NETCLOCK=1: the fight runs on the server's frames (docs/ONLINE.md "The server clock")

    // On the server clock the sealed frames pace the game, not this PC's vsync grid (which drifts against the server's clock, and a PC that
    // stalled would stay behind for good): `index` is the frame that just ran, `window` the frames a rollback runs past its newest sealed
    // one (0 without). While the next frame would still be within that, the pacing wait is skipped (wotm_overrides.cpp
    // waitMinRateByVblanks), so a PC without rollback runs each frame as soon as it is sealed and one with rollback stays its window ahead.
    // Boot frames (before the level load) are not the fight's and keep their pacing
    bool clockBehind(uint32_t index, uint32_t window)
    {
        return g_net && g_netClock && g_levelLoaded && g_net->firstMissing() + window > index + 1u;
    }

    // WOTM_SEATPLAN=<seat>:<from>-<to>,... (offline only, tools/synctest.sh): a world fight's seats joining and leaving with no server.
    // A seat named in the plan is a player inside its windows (a pad that walks, turns, punches and grabs, a function of the frame alone) and
    // carries the bot mark outside them, as the server's bot inputs do; seats left out keep their own inputs. Seats count from 1, frames
    // are input indices; a seat may be named more than once
    struct SeatWindow
    {
        int controller;
        uint32_t from, to;
    };
    const std::vector<SeatWindow> &seatPlan()
    {
        static const std::vector<SeatWindow> plan = [] {
            std::vector<SeatWindow> v;
            const char *e = std::getenv("WOTM_SEATPLAN");
            for (const char *p = e; p && *p;)
            {
                int seat = 0;
                unsigned from = 0, to = 0;
                if (std::sscanf(p, "%d:%u-%u", &seat, &from, &to) == 3 && seat >= 1 && seat <= kControllers && from <= to)
                    v.push_back({seat - 1, from, to});
                const char *comma = std::strchr(p, ',');
                p = comma ? comma + 1 : nullptr;
            }
            if (!v.empty())
                std::fprintf(stderr, "[sync] WOTM_SEATPLAN: %zu window(s) of seats joining and leaving (offline test)\n", v.size());
            return v;
        }();
        return plan;
    }
    bool plannedInput(int controller, uint32_t frame, wotm_net::PadState &out)
    {
        // a WOTM_NETBOTS seat with no window of its own is the AI's (bot mark) for the whole fight, as on the server
        static const std::vector<bool> bots = [] {
            const char *e = std::getenv("WOTM_NETBOTS");
            return e ? wotm_net::proto::seatList(e, kControllers) : std::vector<bool>(kControllers, false);
        }();
        bool named = controller >= 0 && controller < kControllers && bots[static_cast<size_t>(controller)];
        for (const SeatWindow &w : seatPlan())
        {
            if (w.controller != controller)
                continue;
            named = true;
            if (frame >= w.from && frame <= w.to)
            {
                out = {};
                out.ly = 0x00u;                                             // forward
                out.lx = static_cast<uint8_t>(0x80u + ((frame / 90u) % 3u) * 0x30u - 0x30u);   // turning left, straight, right
                if (frame % 40u < 4u)
                    out.buttons = static_cast<uint16_t>(0xFFFFu & ~0x8000u);   // square: a punch
                else if (frame % 60u >= 30u && frame % 60u < 36u)
                    out.buttons = static_cast<uint16_t>(0xFFFFu & ~0x2000u);   // circle: a grab
                return true;
            }
        }
        if (named)
            out = wotm_net::PadState::botInput();
        return named;
    }

    wotm_net::PadState inputFor(int controller, uint32_t frame)
    {
        if (g_net && (!g_levelLoaded || controller >= g_net->players()))
            return {};
        if (g_net)   // a rollback (WOTM_ROLLBACK) runs ahead of the inputs that arrived, on predictions
            return wotm_rollback::on() ? wotm_rollback::input(controller, frame) : g_net->input(controller, frame);
        if (wotm_net::PadState planned; !seatPlan().empty() && plannedInput(controller, frame, planned))
            return planned;
        return g_inputs.get(controller, frame);
    }

    // Mouse motion of the keyboard's player since the last sample (wotm_mouse.hpp), in whole pixels; the fraction carries over to the
    // next frame (macOS reports fractional motion). Only the whole pixels travel, so every PC turns the camera by the same amount.
    // Mouseless test: WOTM_ORBITMOUSE="frame:frames:dx:dy;..." adds (dx, dy) pixels per frame (y down, like the mouse) to the keyboard
    // player's mouse from the given frame for that many frames. With the fixed step the frame is the input index and the motion is
    // sampled like a real one (it travels online and gets recorded); without it, wotm_orbit.inc counts Cameras::Update calls.
    void scriptedMouse(unsigned frame, float &dx, float &dy)
    {
        struct Step { unsigned f0, n; float x, y; };
        static const std::vector<Step> steps = [] {
            std::vector<Step> v;
            if (const char *e = std::getenv("WOTM_ORBITMOUSE"))
                for (const char *p = e; *p;)
                {
                    Step s{};
                    if (std::sscanf(p, "%u:%u:%f:%f", &s.f0, &s.n, &s.x, &s.y) == 4)
                        v.push_back(s);
                    const char *semi = std::strchr(p, ';');
                    if (!semi)
                        break;
                    p = semi + 1;
                }
            return v;
        }();
        for (const Step &s : steps)
            if (frame >= s.f0 && frame < s.f0 + s.n)
            {
                dx += s.x;
                dy += s.y;
            }
    }

    // Stickless test: WOTM_RIGHTSTICK="frame:frames:rx:ry;..." holds this PC's right stick at those raw values (0 to 255, 128 the middle,
    // ry low = up) from the given frame for that many, in the samples a network match sends (the frame as WOTM_ORBITMOUSE's: the input
    // index)
    void scriptedStick(unsigned frame, wotm_net::PadState &s)
    {
        struct Step { unsigned f0, n, rx, ry; };
        static const std::vector<Step> steps = [] {
            std::vector<Step> v;
            if (const char *e = std::getenv("WOTM_RIGHTSTICK"))
                for (const char *p = e; *p;)
                {
                    Step st{};
                    if (std::sscanf(p, "%u:%u:%u:%u", &st.f0, &st.n, &st.rx, &st.ry) == 4 && st.rx < 256u && st.ry < 256u)
                        v.push_back(st);
                    const char *semi = std::strchr(p, ';');
                    if (!semi)
                        break;
                    p = semi + 1;
                }
            return v;
        }();
        for (const Step &st : steps)
            if (frame >= st.f0 && frame < st.f0 + st.n)
                s.rx = static_cast<uint8_t>(st.rx), s.ry = static_cast<uint8_t>(st.ry);
    }

    void sampleMouse(wotm_net::PadState &s, uint32_t index)
    {
        static float restX = 0.f, restY = 0.f;
        float dx = 0.f, dy = 0.f;
        wotm::mouse::take(dx, dy);
        scriptedMouse(index, dx, dy);
        dx += restX;
        dy += restY;
        const float x = std::clamp(std::trunc(dx), -32768.f, 32767.f), y = std::clamp(std::trunc(dy), -32768.f, 32767.f);
        restX = dx - x;
        restY = dy - y;
        s.mouseX = static_cast<int16_t>(x);
        s.mouseY = static_cast<int16_t>(y);
    }

    // This PC's camera settings (the panel's CAMERA tab), packed into every sampled controller's input so that every PC turns that
    // player's camera with them (wotm_orbit.inc camSettingsFor)
    wotm::camsettings::Settings localCamSettings()
    {
        namespace st = wotm::settings;
        return {st::on(st::Camera), st::on(st::CamRecenter), st::on(st::CamInvertY), st::get(st::CamSens)};
    }

    // no button, stick or mouse (the camera settings don't count: they are in every sampled state)
    bool idle(wotm_net::PadState s)
    {
        s.cam = 0;
        return s == wotm_net::PadState{};
    }

    wotm_net::PadState sampleLocal(int controller)
    {
        uint8_t d[32];
        wotm_net::PadState s;
        if (controller < 8 && g_runtime && g_runtime->padBackend().readState(controller & 1, controller >> 1, d, sizeof d))   // no local pad past 8
        {
            s.buttons = static_cast<uint16_t>(d[2] | (d[3] << 8));
            s.rx = d[4];
            s.ry = d[5];
            s.lx = d[6];
            s.ly = d[7];
        }
        s.cam = wotm::camsettings::pack(localCamSettings());
        return s;
    }

    // presses this PC's pad made while the match waited for the network (wotm_keylatch.hpp): netWaitFrame polls, sampleInputs delivers
    wotm::keylatch::Taps g_taps;
    double tapClockMs() { return wotm::latency::nowMs(); }   // the latency stats' clock: a late press's time is their start

    uint32_t g_netStalls = 0;    // waits for the other players' input in the match (netWaitFrame)
    double g_netStallMs = 0.0;

    // Input latency (wotm_latency.hpp, the page's diagnostics report): a sample that presses a button no earlier sample held starts a
    // probe for the frame that carries it, timed from the earliest key or button the page saw go down since the previous sample
    // (wotmWebTakeInputAt; each sample takes it, pressed or not)
    uint16_t g_latencyButtons = 0xFFFFu;   // the buttons of the previous sample (reset at each match start, latencyReset)

    void latencyReset()
    {
        g_latencyButtons = 0xFFFFu;
        wotm::latency::tracker().reset();
#ifdef __EMSCRIPTEN__
        wotmWebTakeInputAt();
#endif
    }

    // `lateAt`: when a press that waited in the queue (wotm_keylatch.hpp) was first seen, else 0; `live`: the sample is the pad as it is.
    // A late press is timed from then and takes the page's press time with it (set during its wait); a live sample is timed from the
    // page's; a sample a late press shaped otherwise (its release, a press held back behind it) leaves the page's for the press it belongs to
    void latencyProbe(const wotm_net::PadState &s, uint32_t frame, double lateAt, bool live)
    {
        const double now = wotm::latency::nowMs();
        const bool pressed = (g_latencyButtons & static_cast<uint16_t>(~s.buttons)) != 0u;   // active low: a bit that went 1 -> 0
        g_latencyButtons = s.buttons;
#ifdef __EMSCRIPTEN__
        const double pageAt = live || lateAt > 0.0 ? wotmWebTakeInputAt() : 0.0;
        const double pressAt = lateAt > 0.0 ? lateAt : pageAt;
#else
        const double pressAt = lateAt;
        (void)live;
#endif
        if (pressed && frame != wotm_net::MatchClient::kNoFrame)
            wotm::latency::tracker().sampled(frame, pressAt, now, g_netStallMs);
    }

    // start of frame `index`: samples the local controllers (they apply at index + delay)
    void sampleInputs(uint32_t index)
    {
        if (!g_inputPlay.empty())
        {
            wotm::mouse::clear();   // replay: the recorded motion turns the camera, the live one is dropped
            return;
        }
        if (g_net)
        {
            if (!g_levelLoaded || g_net->status() != wotm_net::MatchClient::Status::Running || wotm_rollback::skipSample())
                return;
            wotm_net::PadState s = sampleLocal(0);
            // RECOMPILED OPTIONS (personal pause) reads the devices itself: the presses queued while it is open are its own
            if (wotmPersonalOptions())
                g_taps.drop();
            s.buttons = g_taps.sample(s.buttons, tapClockMs());   // a press made during the last network wait comes first
            sampleMouse(s, index);   // the mouse is this PC's player's, like game pad 0
            scriptedStick(index, s);
            // personal pause (#16): with this player's own menu open (and until its buttons are released) the monster gets neutral
            // input, the camera settings still travel; PAUSE MATCH FOR EVERYONE sends one frame of Start alone
            bool start = false;
            const bool neutral = wotmPersonalPause(s.buttons, s.ly, start);
            if (wotmPersonalOptions())   // opened by this sample: what the wait queued is its own too
                g_taps.drop();
            if (neutral)
            {
                const uint16_t cam = s.cam;
                s = wotm_net::PadState{};
                s.cam = cam;
                if (start)
                    s.buttons &= static_cast<uint16_t>(~wotm::personalpause::kStart);
            }
            const uint32_t at = g_net->pushSample(s, &g_sentFills);   // fills frame index + its delay (which may step: LocalSchedule)
            g_sentFrame = at, g_sentSample = s;
            latencyProbe(s, at, g_taps.pressAt(), g_taps.live());
            if (!g_loggedLocal && !idle(s))
            {
                g_loggedLocal = true;
                std::fprintf(stderr, "[sync] first local input: sample of frame %u applies at frame %u\n", index, index + g_net->delay());
            }
            return;
        }
        const int kbPlayer = wotm::mouse::g_kbPlayer.load(std::memory_order_relaxed);
        for (int c = 0; c < kControllers; ++c)
        {
            wotm_net::PadState s = sampleLocal(c);
            if (c == kbPlayer)
                sampleMouse(s, index);
            const uint32_t at = g_inputs.scheduleLocal(c, index, s);
            if (g_levelLoaded && !g_loggedLocal && !idle(s))
            {
                g_loggedLocal = true;
                std::fprintf(stderr, "[sync] first local input: sample of frame %u applies at frame %u\n", index, at);
            }
        }
        g_inputs.discardBefore(index > 64u ? index - 64u : 0u);
    }

    void padReadLatched(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t port = GPR_U32(ctx, 4), slot = GPR_U32(ctx, 5);
        const bool ours = ctx->pc == kPadRead && port <= 1u && slot <= 3u;
        const wotm_net::PadState s = ours ? inputFor(static_cast<int>(port + 2u * slot), g_index) : wotm_net::PadState{};
        if (ours)
            ps2_stubs::setPadOverrideState(s.buttons, s.lx, s.ly, s.rx, s.ry);
        if (ours && g_net && g_levelLoaded && !wotm_rollback::resimulating())
            wotm::latency::tracker().frameStarted(g_index, wotm::latency::nowMs(), g_netStallMs);   // the frame applies its input
        g_origPadRead(rdram, ctx, runtime);
        if (!ours)
            return;
        ps2_stubs::clearPadOverrideState();
        if (g_levelLoaded && !g_loggedApplied && !idle(s))
        {
            g_loggedApplied = true;
            std::fprintf(stderr, "[sync] first non-neutral input applied at frame %u\n", g_index);
        }
    }

    int g_fixedStep = 0;
    uint32_t g_virtualTics = 0;   // the game's clock in fixed step (timer 1 ticks: 9619 per field), advanced in frame()
    // A private match that drops to 30 Hz (#124: the server's Step, when a member's game cannot hold 60): from fight frame g_stepFrom
    // every frame is g_stepTo fields, before it (and before the fight's stage loads) g_stepBase. g_fixedStep is always the step of the
    // frame that runs, stepAt(g_index): set whenever the index moves (frame(), levelLoad) and kept by a rollback with the index (its
    // piece), so a frame run again has its own step from its first instruction. A stage loaded again after the switch (REBUILD LEVEL)
    // stays at the new step. WOTM_STEP_AT=<frame> (test, offline: synctest, determinism_check): the same switch at that frame, to 2
    constexpr uint32_t kNoStepSwitch = 0xFFFFFFFFu;
    uint32_t g_stepFrom = kNoStepSwitch;
    int g_stepBase = 0, g_stepTo = 0;
    uint32_t g_indexTop = 0;   // the newest fight frame this game has run (rollbacks run some again): a Step must come before it
    constexpr const char *kStepSwitchMessage = "A player's device could not keep up: the match runs at 30 frames a second from here";
    constexpr uint32_t kStepSwitchMessageFrames = 150;   // 5 s at 30 Hz

    int stepAt(uint32_t index)
    {
        return g_levelLoaded && g_stepFrom != kNoStepSwitch && index >= g_stepFrom ? g_stepTo : g_stepBase;
    }

    void switchStep(uint32_t from, int to)
    {
        g_stepFrom = from, g_stepTo = to;
        std::fprintf(stderr, "[net] the match runs at %d Hz from frame %u\n", 60 / to, from);
    }
    uint32_t g_ticCalls = 0;      // the game's timerGetCurTics calls in this frame
    // timerGetCurTics in fixed step: the frame's virtual clock plus one quantum per call (64 ticks, ~0.1 ms). That way the loops that
    // wait for the clock to move (fadeOutMusicBlocking: 101 ms) finish, and the time the game measures depends only on the frame and
    // on how many times it asked, never on how long the host took.
    uint32_t callTics() { return g_virtualTics + 64u * g_ticCalls++; }

    // sceGsSyncV returns the field parity (the game keeps it in RAM); in fixed step it comes from a count of the calls
    constexpr uint32_t kSyncV = wotm::fn::sceGsSyncV;
    PS2Runtime::RecompiledFunction g_origSyncV = nullptr;
    uint32_t g_syncCalls = 0;

    // timer1Handler, at the end of every rtMain frame, waits here for the next vsync, after the frame is complete and before
    // timerWaitForMinUpdateRate captures it for drawing. In fixed step the frame is paced at its boundary instead, after the capture
    // (wotm_overrides.cpp waitMinRateByVblanks), so this call only counts the parity: the finished frame reaches the screen without
    // waiting for a vsync, and a frame that runs past its budget doesn't wait for one more. Only rtMain's call: the dialog and menu loops
    // (ShellRtLoop, uiMain) keep their own wait
    constexpr uint32_t kTimer1HandlerSize = 0xC0u;   // kTimer1Handler: wotm_overrides.cpp
    bool g_timer1InFight = false;   // the running timer1Handler was called by rtMain (wotm_overrides.cpp timer1HandlerNative)

    // WOTM_MATCH's stage is not in this PC's mods/ and the match is online (wotm_overrides.cpp, wotm::matchstage::onlineRefusal): the
    // line shown instead of joining, since this PC can never play that fight; "" to join. The server's check of the configuration
    // (the mods digest) still refuses such a PC if it joins anyway
    std::string g_matchRefusal;
    void netFail(const std::string &why);   // below, with the network match

    void syncVParity(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        // a match this PC refused (init): it ends at the first vsync as a match the server refused does, halted behind the line on
        // screen and on the page (or with status 3, headless), before the intro or a menu takes input
        if (static bool refused = false; !refused && !g_matchRefusal.empty())
        {
            refused = true;
            netFail(g_matchRefusal);
        }
        const bool entry = ctx->pc == kSyncV;
        const uint32_t ra = GPR_U32(ctx, 31);
        if (entry && g_timer1InFight && ra - kTimer1Handler < kTimer1HandlerSize)
        {
            SET_GPR_U32(ctx, 2, g_syncCalls++ & 1u);
            ctx->pc = ra;
            return;
        }
        g_origSyncV(rdram, ctx, runtime);
        if (entry && ctx->pc == ra)
            SET_GPR_U32(ctx, 2, g_syncCalls++ & 1u);
    }

    // sceCdReadClock(sceCdCLOCK *) in fixed step: a fixed date (00:00:00 on 01/01/03, BCD) instead of the PC's clock; the game uses it
    // in globalTimeString and, with seed 0, to seed the random generators
    constexpr uint32_t kReadClock = wotm::fn::sceCdReadClock;

    void readClockFixed(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t p = GPR_U32(ctx, 4) & 0x1FFFFFFFu;
        const uint8_t clock[8] = {0, 0x00, 0x00, 0x00, 0, 0x01, 0x01, 0x03};   // stat, second, minute, hour, -, day, month, year
        if (p + sizeof clock <= kGuestRam)
            wotm::guestmem::copy(rdram, p, clock, sizeof clock);
        SET_GPR_U32(ctx, 2, 1u);
        ctx->pc = GPR_U32(ctx, 31);
    }
    FILE *g_hashFile = nullptr;
    std::vector<uint32_t> g_dumpAt;   // WOTM_STATEDUMP's frames

    // WOTM_CALLTRACE=<file>[,<index>]: while the game computes frame <index> (default 1, the first update after the frame-0 state)
    // writes one CallRecord per guest call. Registers only, no RAM: comparing two machines' files (calltrace.py in wotlane-coord),
    // the first record whose hashes differ names the function that computed the first different value (the one running since the
    // previous record). Threads are numbered in order of first call, the same on every machine with the one-thread EE scheduler. A
    // rollback (WOTM_ROLLBACK) may compute the frame more than once: each computation starts the file over, and it closes once the frame
    // is final (stateHash), so it holds the computation whose state counts.
    struct CallRecord
    {
        uint32_t index, target, ra, thread;
        uint64_t gpr, fpr, vu0;
    };
    FILE *g_traceFile = nullptr;
    std::string g_tracePath;
    uint32_t g_traceAt = 1;
    std::vector<const R5900Context *> g_traceThreads;
    // WOTM_CALLDUMP=<call>[,<call>...]: at those records of the trace, the raw VU0 and FPU registers in hex on stderr, to see which
    // register a differing vu0/fpr hash comes from (and whether it holds a NaN/infinity, which x86 and ARM encode differently)
    std::vector<uint32_t> g_dumpCalls;
    uint32_t g_traceCalls = 0;
    bool g_traceInside = false;   // the last guest call was in the traced frame (a call outside it ends a computation)

    void dumpRegisters(const R5900Context *ctx, uint32_t call)
    {
        auto lanes = [](const __m128 &v, uint32_t (&w)[4]) { std::memcpy(w, &v, sizeof w); };
        uint32_t w[4];
        for (int k = 0; k < 32; ++k)
        {
            lanes(ctx->vu0_vf[k], w);
            std::fprintf(stderr, "[sync] call %u vf%02d %08x %08x %08x %08x\n", call, k, w[0], w[1], w[2], w[3]);
        }
        lanes(ctx->vu0_acc, w);
        std::fprintf(stderr, "[sync] call %u acc  %08x %08x %08x %08x\n", call, w[0], w[1], w[2], w[3]);
        uint32_t q, p, i;
        std::memcpy(&q, &ctx->vu0_q, 4);
        std::memcpy(&p, &ctx->vu0_p, 4);
        std::memcpy(&i, &ctx->vu0_i, 4);
        std::fprintf(stderr, "[sync] call %u q %08x p %08x i %08x\n", call, q, p, i);
        for (int k = 0; k < 32; k += 8)
        {
            uint32_t f[8];
            std::memcpy(f, &ctx->f[k], sizeof f);
            std::fprintf(stderr, "[sync] call %u f%02d-f%02d %08x %08x %08x %08x %08x %08x %08x %08x\n", call, k, k + 7, f[0], f[1], f[2],
                         f[3], f[4], f[5], f[6], f[7]);
        }
    }

    void callTraced(const R5900Context *ctx, uint32_t target)
    {
        if (!g_levelLoaded || g_index != g_traceAt || !g_traceFile)
        {
            g_traceInside = false;
            return;
        }
        if (!g_traceInside && g_traceCalls != 0)   // the frame is computed again (a rollback's redo): only the last computation counts
        {
            if (!(g_traceFile = std::freopen(g_tracePath.c_str(), "wb", g_traceFile)))
                return (void)std::fprintf(stderr, "[sync] WOTM_CALLTRACE: cannot start %s over\n", g_tracePath.c_str());
            g_traceThreads.clear();
            g_traceCalls = 0;
        }
        g_traceInside = true;
        size_t thread = static_cast<size_t>(std::find(g_traceThreads.begin(), g_traceThreads.end(), ctx) - g_traceThreads.begin());
        if (thread == g_traceThreads.size())
            g_traceThreads.push_back(ctx);
        struct
        {
            __m128 vf[32], acc;
            float q, p, i, pad;
        } vu{};
        std::memcpy(vu.vf, ctx->vu0_vf, sizeof vu.vf);
        vu.acc = ctx->vu0_acc;
        vu.q = ctx->vu0_q;
        vu.p = ctx->vu0_p;
        vu.i = ctx->vu0_i;
        const CallRecord r{g_index, target, GPR_U32(ctx, 31), static_cast<uint32_t>(thread),
                           hashBytes(reinterpret_cast<const uint8_t *>(ctx->r), sizeof ctx->r),
                           hashBytes(reinterpret_cast<const uint8_t *>(ctx->f), sizeof ctx->f),
                           hashBytes(reinterpret_cast<const uint8_t *>(&vu), sizeof vu)};
        std::fwrite(&r, sizeof r, 1, g_traceFile);
        if (std::find(g_dumpCalls.begin(), g_dumpCalls.end(), g_traceCalls) != g_dumpCalls.end())
            dumpRegisters(ctx, g_traceCalls);
        ++g_traceCalls;
    }

    void callTraceInit(const char *spec)
    {
        std::string path(spec);
        if (const size_t comma = path.rfind(','); comma != std::string::npos)
        {
            g_traceAt = static_cast<uint32_t>(std::atol(path.c_str() + comma + 1));
            path.resize(comma);
        }
        g_tracePath = path;
        if (!(g_traceFile = std::fopen(path.c_str(), "wb")))
            return (void)std::fprintf(stderr, "[sync] WOTM_CALLTRACE: cannot write %s\n", path.c_str());
        g_wotmCallTrace = &callTraced;
        std::fprintf(stderr, "[sync] call trace of frame %u into %s\n", g_traceAt, path.c_str());
        if (const char *e = std::getenv("WOTM_CALLDUMP"); e && *e)
            for (const char *s = e; *s;)
            {
                char *end = nullptr;
                g_dumpCalls.push_back(static_cast<uint32_t>(std::strtoul(s, &end, 10)));
                s = *end == ',' ? end + 1 : end + std::strlen(end);
            }
    }

    // a rollback restored a state: the traced frame's computation so far doesn't count (its redo starts the file over)
    void callTraceRestored() { g_traceInside = false; }

    // frame `index` is final (stateHash): the traced frame's last computation is complete
    void callTraceFrameDone(uint32_t index)
    {
        if (!g_traceFile || !g_levelLoaded || index != g_traceAt)   // boot frames count from 0 too, before the level load
            return;
        g_wotmCallTrace = nullptr;
        const long bytes = std::ftell(g_traceFile);
        std::fclose(g_traceFile);
        g_traceFile = nullptr;
        std::fprintf(stderr, "[sync] call trace of frame %u: %ld calls, %zu thread(s)\n", index, bytes / static_cast<long>(sizeof(CallRecord)),
                     g_traceThreads.size());
    }
    // WOTM_PADLOG=<frames>: logs the game's scePadGetState/InfoMode/SetMainMode/Read calls (port, slot, a2, a3, return value and the
    // first 8 bytes scePadRead wrote) during frames 0..<frames>-1 after the level load. The pad stubs answer from this machine (ports
    // open, pad mode, local devices): two machines in one match must log the same lines.
    uint32_t g_padLogFrames = 0;
    constexpr uint32_t kPadLogFns[] = {wotm::fn::scePadGetState, wotm::fn::scePadInfoMode, wotm::fn::scePadSetMainMode, wotm::fn::scePadRead};
    constexpr const char *kPadLogNames[] = {"scePadGetState", "scePadInfoMode", "scePadSetMainMode", "scePadRead"};
    PS2Runtime::RecompiledFunction g_padLogOrig[4] = {};

    template <int K>
    void padLogged(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t port = GPR_U32(ctx, 4), slot = GPR_U32(ctx, 5), a2 = GPR_U32(ctx, 6), a3 = GPR_U32(ctx, 7);
        g_padLogOrig[K](rdram, ctx, runtime);
        if (!g_levelLoaded || g_index >= g_padLogFrames)
            return;
        std::fprintf(stderr, "[padlog] frame %u %s(port %u, slot %u, %08x, %08x) -> %d", g_index, kPadLogNames[K], port, slot, a2, a3,
                     GPR_S32(ctx, 2));
        if (K == 3)
            std::fprintf(stderr, " data %08x %08x", Ps2FastRead32(rdram, a2), Ps2FastRead32(rdram, a2 + 4));
        std::fputc('\n', stderr);
    }

    template <int... K>
    void padLogInstall(PS2Runtime &runtime, std::integer_sequence<int, K...>)
    {
        const PS2Runtime::RecompiledFunction hooks[] = {&padLogged<K>...};
        for (int k = 0; k < 4; ++k)
            if ((g_padLogOrig[k] = runtime.lookupFunction(kPadLogFns[k])))
                runtime.registerFunction(kPadLogFns[k], hooks[k]);
        std::fprintf(stderr, "[sync] pad log of frames 0..%u (WOTM_PADLOG)\n", g_padLogFrames - 1u);
    }

    // WOTM_STATERING=<n>: copy of the RAM of the last n frames, written (state_<index>.bin) when the network match stops; a desync is
    // only seen at the next hash (up to 32 frames later), so the copy of the first differing frame is still here
    // WOTM_STATERING=<n>:<start>+<size>,...: only those ranges (the rest of the file is zeros); copying 32 MB per frame changes the
    // frame time enough to hide a desync that depends on it
    std::vector<std::vector<uint8_t>> g_ring;
    std::vector<uint32_t> g_ringIndex;
    std::vector<std::pair<uint32_t, uint32_t>> g_ringRanges;   // {start, size}

    void ringKeep(const uint8_t *rdram, uint32_t index)
    {
        const size_t k = index % g_ring.size();
        g_ring[k].resize(kGuestRam);
        for (const auto &[at, size] : g_ringRanges)
            std::memcpy(g_ring[k].data() + at, rdram + at, size);
        g_ringIndex[k] = index;
    }

    void ringInit(const char *spec)
    {
        g_ring.resize(static_cast<size_t>(std::clamp(std::atoi(spec), 1, 64)));
        g_ringIndex.assign(g_ring.size(), 0u);
        for (const char *p = std::strchr(spec, ':'); p && *p; p = std::strchr(p, ','))
        {
            char *end = nullptr;
            const uint32_t at = static_cast<uint32_t>(std::strtoul(p + 1, &end, 0));
            const uint32_t size = end && *end == '+' ? static_cast<uint32_t>(std::strtoul(end + 1, &end, 0)) : 0u;
            if (size && at < kGuestRam)
                g_ringRanges.emplace_back(at, std::min(size, kGuestRam - at));
            p = end;
        }
        if (g_ringRanges.empty())
            g_ringRanges.emplace_back(0u, kGuestRam);
    }

    void ringWrite()
    {
        for (size_t k = 0; k < g_ring.size(); ++k)
        {
            if (g_ring[k].empty())
                continue;
            const std::string name = "state_" + std::to_string(g_ringIndex[k]) + ".bin";
            if (FILE *f = std::fopen(name.c_str(), "wb"))
            {
                std::fwrite(g_ring[k].data(), 1, g_ring[k].size(), f);
                std::fclose(f);
            }
        }
        std::fprintf(stderr, "[sync] RAM of the last %zu frames written (state_<index>.bin)\n", g_ring.size());
        g_ring.clear();
    }

    void loadInputPlay(const char *path)
    {
        std::vector<uint8_t> bytes;
        if (FILE *f = std::fopen(path, "rb"))
        {
            uint8_t buf[65536];
            for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;)
                bytes.insert(bytes.end(), buf, buf + n);
            std::fclose(f);
        }
        std::string err;
        if (!wotm_net::readInputRecords(bytes, g_inputPlay, g_inputPlayMods, err))
            std::fprintf(stderr, "[sync] %s: %s\n", path, err.c_str());
        // an explicit WOTM_MODIFIERS wins over the recorded set: one recording replayed with each modifier off and on (modcheck)
        if (const char *m = std::getenv("WOTM_MODIFIERS"); m && g_inputPlayMods >= 0)
        {
            std::fprintf(stderr, "[sync] WOTM_MODIFIERS=%s replaces the recording's modifiers\n", m);
            g_inputPlayMods = -1;
        }
        std::fprintf(stderr, "[sync] recorded input: %zu records from %s, modifiers %s\n", g_inputPlay.size(), path,
                     g_inputPlayMods < 0 ? "from this PC's settings" : ("\"" + wotm::modifiers::format(g_inputPlayMods) + "\"").c_str());
    }

    // ---- network match ----
    bool stopRequested() { return g_runtime && g_runtime->isStopRequested(); }

    // the match can't go on (refused, desync, dropped connection): the message stays on screen and the game halts until the window closes
    void netLogBlocks(uint32_t frame);   // below, with netHash
    void netFail(const std::string &why)
    {
        std::fprintf(stderr, "[net] stopped: %s\n", why.c_str());
#ifdef __EMSCRIPTEN__
        wotmWebNetStall(-1, why.c_str());   // the page shows it with a way back to the front page
#endif
        if (g_net && g_net->status() == wotm_net::MatchClient::Status::Desynced)
            netLogBlocks(g_net->desyncFrame());
        if (!g_ring.empty())
            ringWrite();
        if (wotmHeadless())   // no window to close: the server's copy of the fight ends with its match (exit status 3), its files whole
        {
            wotmThinFinish();   // its last frames of drawing out first: _Exit runs no destructor and no atexit
            std::fflush(nullptr);
            std::_Exit(3);
        }
        wotm_netstatus::setMessage(why + "  (close the window)");
        wotm_netstatus::g_waiting = true;
        while (!stopRequested())
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    // Entry of Shell::LoadLevelFiles: waits for everyone to reach the match (the server measures the ping and picks the delay)
    void netStart()
    {
        using Status = wotm_net::MatchClient::Status;
        wotm_netstatus::g_waiting = true;
        while (!g_net->waitStarted(100) && !stopRequested())
        {
            const Status s = g_net->status();
            if (s != Status::Connecting && s != Status::Waiting)
                return netFail(g_net->message());
            wotm_netstatus::setMessage(s == Status::Connecting ? g_net->message() : "Waiting for the other players to reach the match");
        }
        if (stopRequested())
            return;   // window closed before the match started
        wotm_netstatus::g_waiting = false;
        wotm_netstatus::setMessage("");
        g_inputDelay = g_net->delay();
        wotm_netstatus::g_delay = g_inputDelay;
        wotm_netstatus::g_watching = g_net->watching();
        wotm_netstatus::setNames(g_net->names());
        wotm::mouse::g_netPlayer.store(g_net->localPlayer(), std::memory_order_relaxed);   // -1 for a spectator: the keyboard and mouse drive no seat
        wotm_dropin::started(g_inputDelay);
        if (g_net->watching())
            std::fprintf(stderr, "[net] start: watching the fight of %d, delay %u frames, ping %u ms\n", g_net->players(), g_inputDelay, g_net->rttMs());
        else
            std::fprintf(stderr, "[net] start: player %d of %d, delay %u frames, ping %u ms\n", g_net->localPlayer() + 1, g_net->players(),
                         g_inputDelay, g_net->rttMs());
    }

    // End of the frame: the next one only starts with everyone's inputs for it. Stalled for more than 250 ms, the screen says who is
    // missing; afterwards shiftHostDeadlines drops the vsyncs that fell due during the stall (without that, they became a burst of
    // frames), and the game scheduler's vblank grid, which kept running, gives the next one on time.
    // the waits of the current pace window (netPace); the whole match's are g_netStalls and g_netStallMs (above, with latencyProbe)
    uint32_t g_paceStalls = 0;
    double g_paceStallMs = 0.0;

    // browser: tells the others when this tab is hidden or back, so their "Waiting for" message says why (the game keeps running in a
    // hidden tab, but the browser may slow or freeze it)
    void netAwayUpdate()
    {
#ifdef __EMSCRIPTEN__
        static bool sent = false;
        if (const bool hidden = wotmWebHidden(); hidden != sent)
            g_net->setAway(sent = hidden);
#endif
    }

    void netWaitFrame(uint32_t frame)
    {
        wotm_netstatus::g_pingMs = g_net->rttMs();
        if (g_net->watching())   // how far behind the newest input this spectator runs (the corner's "n frames behind")
            wotm_netstatus::g_lag = g_net->newestFrame() > frame ? g_net->newestFrame() - frame : 0u;
        netAwayUpdate();
        if (g_net->waitFrame(frame, 0))
            return;
        const auto t0 = std::chrono::steady_clock::now();
        const bool hiddenThin = wotmStreamFirstHidden();
        if (!hiddenThin)
            wotm_netstatus::g_waiting = true;
        bool shown = false;
        // every 10 ms (2 ms while stream-first draws the copy's stream) the pad is polled: a tap shorter than the wait still reaches the
        // next sample (g_taps); the polls keep the menu mode the wait began in and leave the wheel to the frame's own reads
        // (wotmPadWaitPoll), until the wait ends however it ends
        wotmPadWaitPoll(true);
        struct EndPolls { ~EndPolls() { wotmPadWaitPoll(false); } } endPolls;
        while (!g_net->waitFrame(frame, hiddenThin ? 2 : 10) && !stopRequested())
        {
            if (hiddenThin)
                wotmThinStep();
            g_taps.poll(sampleLocal(0).buttons, tapClockMs());
            netAwayUpdate();
            if (g_net->status() != wotm_net::MatchClient::Status::Running)
                return netFail(g_net->message());
            if (!hiddenThin && std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(250))
            {
                const std::string text = g_net->waitingText(frame);
                wotm_netstatus::setMessage(text);
#ifdef __EMSCRIPTEN__
                wotmWebNetStall(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), text.c_str());
#endif
                shown = true;
            }
        }
        if (shown)
        {
            wotm_netstatus::setMessage("");
#ifdef __EMSCRIPTEN__
            wotmWebNetStall(0, "");
#endif
        }
        if (!hiddenThin)
            wotm_netstatus::g_waiting = false;
        const auto waited = std::chrono::steady_clock::now() - t0;
        g_runtime->eeScheduler().shiftHostDeadlines(waited);
        ++g_netStalls;
        g_netStallMs += std::chrono::duration<double, std::milli>(waited).count();
        ++g_paceStalls;
        g_paceStallMs += std::chrono::duration<double, std::milli>(waited).count();
        if ((g_netStalls & 63u) == 1u)
            std::fprintf(stderr, "[net] frame %u: %u waits for the network, %.0f ms in total\n", frame, g_netStalls, g_netStallMs);
    }

    // the game frames by length since the match started (netPace, for the page): without their network waits, in frame periods, up to
    // 1.25, 1.75, 2.25 and longer; a frame that rounds up to a whole extra vsync lands in the third. Pauses and hidden tabs land in
    // the last. Reset at the match start (levelLoad)
    uint32_t g_framePeriods[4] = {};
    double g_framePeriodAt = 0.0, g_framePeriodStallMs = 0.0;
    // Every frame: notes a change of this player's input delay (the server's Pace advice). Every 600 frames: the delay, ping and the
    // stalls of the window, the numbers the felt lag comes from (tools/net_check.py sums them up per player)
    constexpr uint32_t kPaceFrames = 600u;

    void netPace(uint32_t frame)
    {
#ifdef __EMSCRIPTEN__
        // For the page's diagnostics report: the game thread's idle time (the EE scheduler's, EeSchedulerGame.cpp wotmIdleWait), its
        // frames by length (g_framePeriods) and the vblank clock's wakes (how late a timer wakes on this browser and system)
        const double now = wotm::latency::nowMs();
        const double period = 1000.0 / 60.0 * wotm::modifiers::vsyncsPerFrame(g_fixedStep, g_mods);
        if (g_framePeriodAt > 0.0)
        {
            const double r = (now - g_framePeriodAt - (g_netStallMs - g_framePeriodStallMs)) / period;
            ++g_framePeriods[r <= 1.25 ? 0 : r <= 1.75 ? 1 : r <= 2.25 ? 2 : 3];
        }
        g_framePeriodAt = now;
        g_framePeriodStallMs = g_netStallMs;
        wotmWebNetStats(frame, g_netStalls, g_netStallMs, g_net->delay(), g_net->rttMs(), ::g_wotmIdleUs.load(std::memory_order_relaxed) / 1000.0,
                        g_framePeriods, ::g_wotmVblankLateUs.load(std::memory_order_relaxed) / 1000.0,
                        static_cast<double>(::g_wotmVblankWakes.load(std::memory_order_relaxed)),
                        static_cast<double>(::g_wotmVblankSlowWakes.load(std::memory_order_relaxed)));
#endif
        if (const uint32_t d = g_net->delay(); d != wotm_netstatus::g_delay.load())
        {
            std::fprintf(stderr, "[net] delay %u -> %u frames at frame %u\n", wotm_netstatus::g_delay.load(), d, frame);
            wotm_netstatus::g_delay = d;
        }
        if (frame == 0u || frame % kPaceFrames != 0u)
            return;
        std::fprintf(stderr, "[net] pace: frame %u, delay %u, ping %u ms, %u stalls (%.1f ms) in the last %u frames\n", frame,
                     g_net->delay(), g_net->rttMs(), g_paceStalls, g_paceStallMs, kPaceFrames);
        g_paceStalls = 0;
        g_paceStallMs = 0.0;
    }

    // Hash of the game's RAM for the server to compare between PCs: 1 MB per frame (its 8 blocks of 128 KB, the same blocks as
    // WOTM_STATEHASH), 32 frames per hash (spreads the cost). The hash sent is the fold of the 256 block hashes, which go with it, so
    // a desync names the block (server checkHashes; python tools/statediff.py --blocks). The last two windows stay here: on a desync
    // the one the server named is written to the log, and two PCs' logs name the block too (statediff.py --logs)
    // The RAM above 32 MB the game uses (the stage's and monsters' files, the map reserve, the top-of-RAM slots: the ranges the rollback
    // snapshot keeps) goes as 256 more block hashes after those (wotm::memhash::upperBlock), 8 per frame too; the server compares them
    // report-only (they are not in the total, which it enforces). A window with a frame hashed from a state kept whole
    // (WOTM_ROLLBACK_PAGED=0) sends only the lower 256.
    constexpr uint32_t kNetHashFrames = 32u, kNetBlocksPerFrame = kBlocks / kNetHashFrames;
    uint64_t g_netHash = 0;
    uint32_t g_netHashes = 0;
    bool g_netUpperWhole = true;   // every frame of this window had its upper RAM to hash
    std::vector<uint64_t> g_netBlocks(kBlocks + wotm::memhash::kUpperBlocks);
    uint32_t g_netHashFrom = 0;   // a late joiner's first full window after the state it restored (wotm_dropin.inc): none sent before it
    struct NetWindow { uint32_t frame = 0xFFFFFFFFu; std::vector<uint64_t> blocks; } g_netWindows[2];

    void netHash(const wotm::memhash::Ram &ram, uint32_t index)
    {
        const uint32_t k = index % kNetHashFrames;
        if (k == 0u)
            g_netHash = 0xcbf29ce484222325ull, g_netUpperWhole = true;
        for (uint32_t j = 0; j < kNetBlocksPerFrame; ++j)
        {
            const uint32_t b = k * kNetBlocksPerFrame + j;
            g_netBlocks[b] = hashBytes(ram.data + b * kBlockSize, kBlockSize);
            g_netHash = (g_netHash ^ g_netBlocks[b]) * 0x100000001b3ull;
            if (ram.ranges)
                g_netBlocks[kBlocks + b] = wotm::memhash::upperBlock(ram, b);
        }
        g_netUpperWhole = g_netUpperWhole && ram.ranges;
        if (k != kNetHashFrames - 1u || index + 1u - kNetHashFrames < g_netHashFrom || wotmStreamFirstHidden() || wotm_dropin::repairing())   // stale window, stream-first before promotion, or repair catch-up
            return;
        g_netHash = wotm::memhash::foldRange(g_netHash, ram, wotm::bigfight::kExtraSlots, wotm::bigfight::kPast16TablePageEnd);
        NetWindow &w = g_netWindows[(index / kNetHashFrames) & 1u];
        w.frame = index;
        w.blocks.assign(g_netBlocks.begin(), g_netBlocks.begin() + (g_netUpperWhole ? g_netBlocks.size() : kBlocks));
        g_net->sendHash(index, g_netHash, w.blocks);
        if ((g_netHashes++ % 16u) == 0u)
            std::fprintf(stderr, "[net] hash of frame %u: %016llx (%zu block hashes)\n", index, static_cast<unsigned long long>(g_netHash),
                         w.blocks.size());
    }

    // the 256 block hashes of the window the server reported (frame = the window's last frame), 16 per line, for statediff.py --logs
    void netLogBlocks(uint32_t frame)
    {
        for (const NetWindow &w : g_netWindows)
        {
            if (w.frame != frame || w.blocks.size() < kBlocks)   // the lower 256 (statediff.py --logs reads those)
                continue;
            std::fprintf(stderr, "[net] blocks of frame %u (%u of %u KB; python tools/statediff.py --logs A.err.log B.err.log):\n", frame, kBlocks,
                         kBlockSize / 1024u);
            for (uint32_t b = 0; b < kBlocks; b += 16u)
            {
                std::fprintf(stderr, "[net] blocks %3u:", b);
                for (uint32_t j = 0; j < 16u; ++j)
                    std::fprintf(stderr, " %016llx", static_cast<unsigned long long>(w.blocks[b + j]));
                std::fputc('\n', stderr);
            }
            return;
        }
        std::fprintf(stderr, "[net] blocks of frame %u: not kept here (only the last two windows are)\n", frame);
    }

    // Build identity (every PC needs the same exe): wotm.buildid next to the exe, written by tools\build_runtime.ps1. The browser
    // version has no exe folder: the page passes the id from version.json (tools/build_web.sh) in WOTM_BUILDID
    std::string netBuildId()
    {
#ifdef __EMSCRIPTEN__
        if (const char *web = std::getenv("WOTM_BUILDID"); web && *web)
            return web;
#endif
        char path[1024] = {};
        const unsigned long n = GetModuleFileNameA(nullptr, path, sizeof path);
        std::string dir(path, n);
        dir = dir.substr(0, dir.find_last_of("\\/") + 1);
        std::string id;
        if (FILE *f = std::fopen((dir + "wotm.buildid").c_str(), "rb"))
        {
            char buf[128] = {};
            const size_t r = std::fread(buf, 1, sizeof buf - 1, f);
            std::fclose(f);
            id.assign(buf, r);
            while (!id.empty() && (id.back() == '\n' || id.back() == '\r' || id.back() == ' '))
                id.pop_back();
        }
        return id.empty() ? "sem-buildid" : id;   // sentinel shared with tools/net_lobby.py and the launcher: keep the three equal
    }

    // Settings that change the game state (docs/plans/determinism-audit.md 1.7): the same on every PC or the server refuses
    std::string netConfigHash()
    {
        std::string all = wotm_net::confighash::envText([](const char *name) { return std::getenv(name); });
        // the enabled mods change the game data: the same set (names and contents) on every PC, or the server refuses. They travel
        // as the hash's second part, so the refusal can say whether the mods or the settings differ
        char mods[17];
        std::snprintf(mods, sizeof mods, "%016llx", static_cast<unsigned long long>(wotm::mods::digest(wotm::mods::Registry::get().dir())));
        std::fprintf(stderr, "[net] mods: %s\n", mods);
        // gameplay modifiers (the lobby's WOTM_MODIFIERS) in canonical order: "turbo,jump" and "jump,turbo" are the same match
        int modBits = 0;
        const char *modList = std::getenv("WOTM_MODIFIERS");
        wotm::modifiers::parse(modList ? modList : "", modBits);
        all += "modifiers=" + wotm::modifiers::format(modBits) + ";";
        all.resize((all.size() + 7u) & ~size_t(7), '\0');   // hashBytes reads 8-byte words
        char out[17];
        std::snprintf(out, sizeof out, "%016llx", static_cast<unsigned long long>(hashBytes(reinterpret_cast<const uint8_t *>(all.data()), all.size())));
        return wotm_net::confighash::compose(out, mods);
    }

    void netInit(const char *addr)
    {
        wotm_net::ClientConfig c;
        wotm_net::splitServerAddress(addr, c.host, c.port);
        const char *token = std::getenv("WOTM_NETTOKEN"), *name = std::getenv("WOTM_NETNAME");
        c.token = token ? token : "";
        c.name = name && *name ? name : "player";
        c.buildId = netBuildId();
        c.configHash = netConfigHash();
        // a world fight (MATCH bots=): the seats the AI holds from the start, and whether this PC joins it in progress (wotm_dropin.inc)
        c.bots = wotm_net::proto::seatList(std::getenv("WOTM_NETBOTS") ? std::getenv("WOTM_NETBOTS") : "", kControllers);
        c.lateJoin = std::getenv("WOTM_NETJOIN") && std::strcmp(std::getenv("WOTM_NETJOIN"), "1") == 0;
        c.thin = wotmThin() && !wotmStreamFirst();
        c.watch = std::getenv("WOTM_NETWATCH") && std::strcmp(std::getenv("WOTM_NETWATCH"), "1") == 0;   // a spectator (MATCH watch=1)
        c.clock = g_netClock = std::getenv("WOTM_NETCLOCK") && std::strcmp(std::getenv("WOTM_NETCLOCK"), "1") == 0;   // MATCH clock=1
        g_net = std::make_unique<wotm_net::MatchClient>();
        std::string err;
        if (!g_net->start(c, err))
        {
            std::fprintf(stderr, "[net] couldn't start the network: %s\n", err.c_str());
            g_net.reset();
            return;
        }
        wotm_netstatus::g_active = true;
        const std::string where = wotm_net::isWebSocketAddress(c.host) ? c.host : c.host + ":" + std::to_string(c.port);
        wotm_netstatus::setMessage("Connecting to " + where);
        std::fprintf(stderr, "[net] connecting to %s as %s (build %s, config %s)\n", where.c_str(), c.name.c_str(), c.buildId.c_str(),
                     c.configHash.c_str());
    }

    // rtPauseRT (Start or controller unplugged) calls rtReturnToShell(2, field) with the FIELD bit of the GS CSR, which the runtime's
    // scheduler flips on every host vblank: in the same frame one PC stored 1 and the other 0 (gRtReturn + 4) and the pause went on
    // differently. In fixed step the field comes from the virtual parity, the same one sceGsSyncV returns (syncVParity). It's the only
    // reader of the bit that keeps the value in the game's RAM (the others only program the GS: ieGsPutDispEnv, setPMODE, movies)
    constexpr uint32_t kRtReturnToShell = wotm::fn::rtReturnToShell__Fii, kRtPauseRT = wotm::fn::rtPauseRT__FUi;
    constexpr uint32_t kRtPauseRTSize = 0x278u;
    PS2Runtime::RecompiledFunction g_origRtReturn = nullptr;

    void rtReturnFixedField(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t ra = GPR_U32(ctx, 31);
        if (ctx->pc == kRtReturnToShell && ra - kRtPauseRT < kRtPauseRTSize)
            SET_GPR_U32(ctx, 5, g_syncCalls & 1u);
        g_origRtReturn(rdram, ctx, runtime);
    }

    void init(PS2Runtime &runtime)
    {
        g_runtime = &runtime;
        if (const char *e = std::getenv("WOTM_SEED"); e && *e && (g_origRandInit = runtime.lookupFunction(kRandInit)))
        {
            g_seed = std::clamp(std::atoll(e), 1LL, 0x7FFFFFFFLL);   // 0 would make the game read the clock
            runtime.registerFunction(kRandInit, &randInitSeeded);
        }
        if (const char *e = std::getenv("WOTM_FIXEDSTEP"); e && *e)
        {
            g_fixedStep = std::clamp(std::atoi(e), 1, 4);
            if ((g_origSyncV = runtime.lookupFunction(kSyncV)))
                runtime.registerFunction(kSyncV, &syncVParity);
            if ((g_origRtReturn = runtime.lookupFunction(kRtReturnToShell)))
                runtime.registerFunction(kRtReturnToShell, &rtReturnFixedField);
            runtime.registerFunction(kReadClock, &readClockFixed);
            if ((g_origPadRead = runtime.lookupFunction(kPadRead)))
                runtime.registerFunction(kPadRead, &padReadLatched);
            if (const char *r = std::getenv("WOTM_INPUTREC"); r && *r)
                g_inputRec = std::fopen(r, "wb");
            if (const char *p = std::getenv("WOTM_INPUTPLAY"); p && *p)
                loadInputPlay(p);
            if (const char *d = std::getenv("WOTM_INPUTDELAY"); d && *d)
                g_inputDelay = static_cast<uint32_t>(std::clamp(std::atoi(d), 0, 30));
            g_inputs = wotm_net::InputTimeline(kControllers, g_inputDelay);
            sampleInputs(0);
            std::fprintf(stderr, "[sync] input delay: %u frame(s)\n", g_inputDelay);
        }
        if (const char *e = std::getenv("WOTM_NET"); e && *e)
        {
            if (g_fixedStep && !g_matchRefusal.empty())
            {   // not connecting: no seat waits for this PC, and the first vsync stops the game behind the line (syncVParity)
                std::fprintf(stderr, "[net] not joining: %s\n", g_matchRefusal.c_str());
                wotm_netstatus::g_active = true;
            }
            else if (g_fixedStep)
                netInit(e);
            else
                std::fprintf(stderr, "[net] WOTM_NET needs WOTM_FIXEDSTEP (the launcher and tools/net_lobby.py set it): network off\n");
        }
        if (const char *e = std::getenv("WOTM_STATEHASH"); e && *e)
            g_hashFile = std::fopen(e, "wb");
        if (const char *e = std::getenv("WOTM_STATEDUMP"); e && *e)
            for (const char *d = e; *d;)
            {
                char *end = nullptr;
                g_dumpAt.push_back(static_cast<uint32_t>(std::strtoul(d, &end, 10)));
                d = *end == ',' ? end + 1 : end + std::strlen(end);
            }
        if (const char *e = std::getenv("WOTM_STATERING"); e && *e)
            ringInit(e);
        if (const char *e = std::getenv("WOTM_CALLTRACE"); e && *e)
            callTraceInit(e);
        if (const char *e = std::getenv("WOTM_PADLOG"); e && (g_padLogFrames = static_cast<uint32_t>(std::atol(e))) > 0)
            padLogInstall(runtime, std::make_integer_sequence<int, 4>{});
        g_stepBase = g_fixedStep;
        if (const char *e = std::getenv("WOTM_STEP_AT"); e && *e && g_fixedStep == 1)
        {
            const long long at = std::atoll(e);   // (64-bit: a long is 32 bits on Windows, where 0xFFFFFFFF does not fit)
            if (const char *net = std::getenv("WOTM_NET"); net && *net)   // a network match switches at the server's Step only
                std::fprintf(stderr, "[sync] WOTM_STEP_AT is for offline runs: ignored in a network match\n");
            else if (at > 0 && at < static_cast<long long>(kNoStepSwitch))
                switchStep(static_cast<uint32_t>(at), 2);
        }
        if (g_fixedStep || g_hashFile || !g_dumpAt.empty())
            std::fprintf(stderr, "[sync] fixed step %d field(s), hash %s, %zu frame(s) to dump\n", g_fixedStep, g_hashFile ? "on" : "off",
                         g_dumpAt.size());
    }

    // Entry of Shell::LoadLevelFiles (loadLevelFilesTapped): the frame index restarts right here, before the fight's first frame
    // (that frame's pad reads use index 0 in both runs, however long the boot took)
    void levelLoad()
    {
        if (g_net && g_levelLoaded)
            std::fprintf(stderr, "[net] WARNING: second level load in the network match (the frame index restarts; it will desync)\n");
        wotm_rollback::barrier("stage load");
        if (g_levelLoaded && g_stepFrom != kNoStepSwitch && g_index >= g_stepFrom)
            g_stepFrom = 0;   // a stage loaded again after the switch: the new step from its first frame
        wotm_netstatus::clearMessage(kStepSwitchMessage);   // (a load within the 5 s of the line leaves none behind)
        g_index = g_indexTop = 0;
        g_levelLoaded = true;
        if (!g_fixedStep)
            return;
        g_fixedStep = stepAt(0);
        if (g_net)
        {
            netStart();
            latencyReset();
            g_taps.clear();   // presses from before this match never reach it
            std::fill(std::begin(g_framePeriods), std::end(g_framePeriods), 0u);
            g_framePeriodAt = 0.0;
        }
        g_inputs = wotm_net::InputTimeline(kControllers, g_inputDelay);
        for (const InputRecord &r : g_inputPlay)
            g_inputs.set(static_cast<int>(r.controller), r.index, r.state);
        sampleInputs(0);
    }

    // WOTM_STATEHASH and WOTM_STATEDUMP: the state of frame `index` (the game's 32 MB at `ram.data`, plus any past-16 native table
    // range present in `ram.ranges`: the live RAM, or a rollback's kept state once the frame is final). The dump writes `dumpBytes` of it:
    // the live RAM's whole runtime RAM (64 or 128 MB, past what the hash covers), a kept state's 32 MB
    void stateHash(const wotm::memhash::Ram &ram, uint32_t index, size_t dumpBytes = kGuestRam)
    {
        callTraceFrameDone(index);
        if (!g_ring.empty() && g_levelLoaded)
            ringKeep(ram.data, index);
        if (std::find(g_dumpAt.begin(), g_dumpAt.end(), index) != g_dumpAt.end())
        {
            const std::string name = "state_" + std::to_string(index) + ".bin";
            if (FILE *f = std::fopen(name.c_str(), "wb"))
            {
                std::fwrite(ram.data, 1, dumpBytes, f);
                std::fclose(f);
                std::fprintf(stderr, "[sync] RAM of frame %u in %s\n", index, name.c_str());
            }
        }
        if (!g_hashFile)
            return;
        FrameHash fh;
        fh.index = index;
        fh.gFrame = Ps2FastRead32(ram.data, wotm::sym::g_frame);
        for (uint32_t b = 0; b < kBlocks; ++b)
            fh.blocks[b] = hashBytes(ram.data + b * kBlockSize, kBlockSize);
        fh.total = hashBytes(reinterpret_cast<const uint8_t *>(fh.blocks), sizeof fh.blocks);
        fh.total = wotm::memhash::foldRange(fh.total, ram, wotm::bigfight::kExtraSlots, wotm::bigfight::kPast16TablePageEnd);
        std::fwrite(&fh, sizeof fh, 1, g_hashFile);
        if ((index & 63u) == 0u)
            std::fflush(g_hashFile);
    }

    // WOTM_INPUTREC: the inputs frame `frame` ran with, once they are final (a rollback's predictions never go in)
    void recordInputs(uint32_t frame)
    {
        if (!g_inputRec || !g_levelLoaded)
            return;
        if (!g_inputRecHeader)
        {
            const std::vector<uint8_t> header = wotm_net::encodeInputHeader(g_mods);
            std::fwrite(header.data(), 1, header.size(), g_inputRec);
            g_inputRecHeader = true;
        }
        for (int c = 0; c < kControllers; ++c)
        {
            const std::vector<uint8_t> r = wotm_net::encodeInputRecord({frame, static_cast<uint32_t>(c), inputFor(c, frame)});
            std::fwrite(r.data(), 1, r.size(), g_inputRec);
        }
        if ((frame & 63u) == 0u)
            std::fflush(g_inputRec);
    }

    // WOTM_HEADLESS: every kHeadlessEvery fight frames, how fast the game ran them and the process CPU they took (what the server pays
    // per fight; the waits for inputs cost none). Offline the fight runs unpaced, so frames/s is the most this machine computes
    constexpr uint32_t kHeadlessEvery = 600u;
    double processCpuMs()
    {
#ifdef _WIN32
        return 0.0;   // the server's copy of a fight runs on POSIX; the line then reports the rate only
#else
        timespec t{};
        clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
        return static_cast<double>(t.tv_sec) * 1000.0 + static_cast<double>(t.tv_nsec) / 1e6;
#endif
    }

    void headlessProgress(uint32_t index)
    {
        static std::chrono::steady_clock::time_point at{};
        static double cpuAt = 0.0;
        if (!wotmHeadless() || !g_levelLoaded || index % kHeadlessEvery != 0u)
            return;
        const auto now = std::chrono::steady_clock::now();
        const double cpu = processCpuMs();
        if (index > 0u && at != std::chrono::steady_clock::time_point{})
        {
            const double wallMs = std::chrono::duration<double, std::milli>(now - at).count();
            std::fprintf(stderr, "[headless] fight frame %u: %.1f frames/s, %.2f ms of process CPU per frame over the last %u\n", index,
                         wallMs > 0.0 ? kHeadlessEvery * 1000.0 / wallMs : 0.0, (cpu - cpuAt) / kHeadlessEvery, kHeadlessEvery);
        }
        at = now;
        cpuAt = cpu;
    }

    // A network match: the server's Step, taken once, at the end of each frame (g_index: the frame ending, its step already chosen). The
    // server picks its frame past every member's delay and the most a rollback window can be, and holds back every input from that frame
    // less kMaxClockWindow + 1 until the member said StepSeen (Server::switchToHalfRate, stepHold): no game can start the frame before
    // the switch one before it has the Step (it waits for those inputs at the end of the frame before it, in wotm_rollback::netFrame
    // or netWaitFrame, and MatchClient answers a Step with StepSeen as it arrives; sampleInputs waits for nothing). One that ran the switch frame or a later one anyway (the frame ending included) would run
    // it on another step than the others: the match stops here, rather than desync
    void takeStep()
    {
        if (g_stepFrom != kNoStepSwitch || !g_net)
            return;
        uint8_t to = 0;
        const uint32_t from = g_net->stepFrom(to);
        if (from == wotm_net::MatchClient::kNoFrame || (to != 1u && to != 2u))
            return;
        if (g_levelLoaded && from <= std::max(g_indexTop, g_index))
            return netFail("the match's switch to 30 Hz came after this game ran its frame (" + std::to_string(from) + "): it cannot go on");
        switchStep(from, to);
    }

    // fieldCounterAtStart/fieldCounter: D_006F8DC0/D_006F8DBC; fieldsForAverage: D_006F8DE4 (fields since timerSetFrameStart)
    void frame(uint8_t *rdram, uint32_t fieldCounter, uint32_t fieldCounterAtStart, uint32_t fieldsForAverage)
    {
        const bool redo = wotm_rollback::resimulating();   // a frame run again by a rollback: its output and input already happened
        if (g_fixedStep)
        {
            takeStep();
            if (!redo && g_levelLoaded && g_stepFrom != kNoStepSwitch && g_stepFrom > 0u)   // the players are told, for 5 s
            {
                if (g_index == g_stepFrom)
                    wotm_netstatus::setMessage(kStepSwitchMessage);
                else if (g_index == g_stepFrom + kStepSwitchMessageFrames)
                    wotm_netstatus::clearMessage(kStepSwitchMessage);
            }
            const uint32_t step = static_cast<uint32_t>(wotm::modifiers::fieldsPerFrame(g_fixedStep, g_mods));
            Ps2FastWrite32(rdram, fieldCounter, Ps2FastRead32(rdram, fieldCounterAtStart) + step);
            Ps2FastWrite32(rdram, fieldsForAverage, Ps2FastRead32(rdram, fieldsForAverage) + step);
            g_virtualTics += step * 9619u;
            g_ticCalls = 0;
            // sound advances by the frame's real length, on the game thread (when each sound ends becomes a function of the frames);
            // in a turbo fight that is 1 vsync for 2 fields, so sound keeps its normal speed instead of overfilling the output
            wotmSoundBankChurn(g_index);
            wotmSoundFrame(static_cast<unsigned>(wotm::modifiers::vsyncsPerFrame(g_fixedStep, g_mods)),
                           !redo && !wotm_dropin::catchingUp() && !wotmStreamFirstHidden() && !wotmHeadless());
            if (!redo && !(g_net && wotm_rollback::on()))   // a rollback records final frames only (wotm_rollback.inc netFrame)
                recordInputs(g_index);
            if (!redo && !wotmStreamFirstHidden() && (!wotm_dropin::repairing() || !g_net || g_net->sampleDue()))
                sampleInputs(g_index + 1u);
        }
        const uint32_t index = g_index++;
        if (g_fixedStep)   // the next frame's step, before a rollback saves or restores anything
            g_fixedStep = stepAt(g_index);
        if (g_levelLoaded)
            g_indexTop = std::max(g_indexTop, index);
        if (redo)
        {
            if (g_net && wotm_rollback::on())
                wotm_rollback::netFrame(rdram, index, true);
            return;
        }
        // WOTM_DESYNC_AT=<frame>[,<frame>...] (tests of the desync and repair checks only, left out of the config hash): at each listed
        // fight frame (once per entry) this PC's g_frame gains 1, so its state differs from every other PC's from then on
        static const std::vector<uint32_t> desyncFrames = wotm_net::parseDesyncFrames(std::getenv("WOTM_DESYNC_AT"));
        static size_t desyncNext = 0;
        while (g_levelLoaded && desyncNext < desyncFrames.size() && desyncFrames[desyncNext] < index)
            ++desyncNext;
        if (g_levelLoaded && desyncNext < desyncFrames.size() && index == desyncFrames[desyncNext])
        {
            ++desyncNext;
            wotm::guestmem::put<uint32_t>(rdram, wotm::sym::g_frame, Ps2FastRead32(rdram, wotm::sym::g_frame) + 1u);
            std::fprintf(stderr, "[sync] WOTM_DESYNC_AT: this PC's state made to differ at frame %u\n", index);
        }
        if (!(g_net && wotm_rollback::on() && g_levelLoaded && g_fixedStep))   // a rollback writes final frames only (wotm_rollback.inc netFrame)
        {
            wotm::memhash::Ranges ranges;
            if (g_hashFile)
                ranges = wotm_rollback::ramRanges();
            stateHash({rdram, g_hashFile ? &ranges : nullptr, false}, index, size_t(wotm::guestmem::kRamMask) + 1u);
        }
        headlessProgress(index);
        if (g_net && g_levelLoaded && g_fixedStep)
        {
            if (wotm_rollback::on())   // hashes final frames only, and runs ahead of the inputs (wotm_rollback.inc netFrame)
                wotm_rollback::netFrame(rdram, index, false);
            else
            {
                const wotm::memhash::Ranges ranges = wotm_rollback::ramRanges();
                netHash({rdram, &ranges, false}, index);
                netWaitFrame(g_index);
            }
            netPace(g_index);
        }
    }
}
