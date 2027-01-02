// ABOUTME: Rollback in the runtime: the game state a snapshot holds (guest RAM in use, scratchpad, CPU context, VU0, host state the game
// ABOUTME: reads back, the sound engine) and WOTM_SYNCTEST=<n>, which goes n frames back at every fight frame and checks the redo.
//
// The snapshot is taken at rtMain's frame boundary (entry of timerWaitForMinUpdateRate, right before wotm_sync::frame), where the game's
// frame is finished, the next one has not started and the guest has nothing parked in a host call: the restored CPU context resumes at
// the same pc. Anything that can't be undone there is a barrier: a stage load (wotm_sync::levelLoad), a frame of a dialog loop (its
// boundary is a sceGsSyncV, wotm_overrides.cpp syncVTapped).
//
// WOTM_SYNCTEST=<n> (1..15; fixed step, offline): GGPO's synctest. At every fight frame after n frames of history the state is saved,
// the one from n frames back is restored, and those frames run again with the same inputs (the input timeline is not part of the
// snapshot: the redo reads what the first run read). Resimulated frames skip the drawing capture, the pacing wait, sound output and input
// sampling (resimulating()). Back at the frame where it started, the state is compared byte by byte with the one saved there; a
// difference names the piece, the guest address or offset and how many bytes differ ([synctest] MISMATCH), and every 300 frames a line
// gives the cost: save, restore, compare, and the redone frames' time per frame.
//   WOTM_SYNCTEST_SKIP=<piece>[,<piece>...]: leaves those pieces out of the snapshot (by name prefix: "sound", "orbit", "fixed-step"...),
//     to see what a missing piece breaks.
//   WOTM_SYNCTEST_REDO_SKIP=<hex address>[,...]: those guest functions return at once in the redone frames that are never shown, to
//     find what a redo can leave out (installRedoSkips).
//   WOTM_SYNCTEST_RAM=full: the whole 64 MB host RAM instead of the parts in use (finds state kept somewhere the snapshot doesn't cover).
//
// The RAM in use is paged (rb::State::addPaged): every store the recompiled code makes sets its 4 KB page's flag (the runtime
// seam g_ps2WrittenPages, tools/runtime_patch/README.md), and a save or a restore copies only the pages written since that snapshot.
// Host code that writes guest RAM another way marks the pages it writes (ps2MarkWritten).
//   WOTM_ROLLBACK_PAGED=0: copies all of the RAM in use at every save and restore instead (for comparisons).
//   WOTM_ROLLBACK_VERIFY=1: after every save, compares the paged snapshot with the RAM ([rollback] VERIFY: the first page that
//     differs, a write that set no flag); costs a full compare per save (diagnostics).
namespace wotm_rollback
{
    namespace rb = wotm::rollback;
    using clk = std::chrono::steady_clock;

    rb::State g_state;
    std::unique_ptr<rb::SyncTest> g_test;
    std::vector<rb::Snapshot> g_slots;
    rb::Snapshot g_live;          // the state back at the target, compared with the slot saved there
    bool g_fullRam = false;
    PS2Runtime *g_runtime = nullptr;
    R5900Context *g_ctx = nullptr;   // the context the boundary saw (the fight's thread)

    // the hybrid netcode (WOTM_ROLLBACK, below): a redo is running, back to the present frame
    bool g_redo = false;
    uint32_t g_presentFrame = 0;
    namespace hybrid
    {
        void init();
        void barrier();
    }

    bool resimulating() { return (g_test && g_test->resimulating()) || g_redo; }

    // the frame the game runs after the last boundary (synctest); a redone frame before the last one of a redo is never shown
    uint32_t g_frame = 0;
    bool hidden()
    {
        if (g_redo)
            return wotm_sync::g_index < g_presentFrame;
        return resimulating() && g_frame + 1u < g_test->target();
    }

    // ---- WOTM_SYNCTEST_REDO_SKIP=<guest address>[,...]: those functions return at once in the hidden redone frames, to find what a
    // redo can leave out without changing the state (a function whose work only feeds the drawing). The hook goes on last, over
    // any other hook of the function.
    constexpr int kRedoSkips = 8;
    uint32_t g_redoSkipAddr[kRedoSkips] = {};
    PS2Runtime::RecompiledFunction g_redoSkipOrig[kRedoSkips] = {};
    uint64_t g_redoSkipped[kRedoSkips] = {};

    template <int I> void redoSkippable(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == g_redoSkipAddr[I] && hidden())
        {
            ++g_redoSkipped[I];
            ctx->pc = GPR_U32(ctx, 31);
            return;
        }
        g_redoSkipOrig[I](rdram, ctx, runtime);
    }

    template <int... I> constexpr std::array<PS2Runtime::RecompiledFunction, sizeof...(I)> redoSkipHooks(std::integer_sequence<int, I...>)
    {
        return {&redoSkippable<I>...};
    }

    void installRedoSkips(PS2Runtime &runtime)
    {
        const char *e = std::getenv("WOTM_SYNCTEST_REDO_SKIP");
        if (!g_test || !e)
            return;
        static constexpr auto hooks = redoSkipHooks(std::make_integer_sequence<int, kRedoSkips>{});
        int n = 0;
        for (const char *p = e; *p && n < kRedoSkips;)
        {
            char *end = nullptr;
            const uint32_t addr = static_cast<uint32_t>(std::strtoul(p, &end, 16));
            if (end == p)
                break;
            if (PS2Runtime::RecompiledFunction f = runtime.lookupFunction(addr))
            {
                g_redoSkipAddr[n] = addr, g_redoSkipOrig[n] = f;
                runtime.registerFunction(addr, hooks[static_cast<size_t>(n)]);
                std::fprintf(stderr, "[synctest] hidden redone frames skip the function at 0x%06x\n", addr);
                ++n;
            }
            else
                std::fprintf(stderr, "[synctest] WOTM_SYNCTEST_REDO_SKIP: no function at 0x%06x\n", addr);
            p = *end == ',' ? end + 1 : end;
        }
    }

    // ---- cost (one line per kReportFrames frames)
    constexpr uint32_t kReportFrames = 300u;
    struct Cost
    {
        double sum = 0.0, max = 0.0;
        void add(double v) { sum += v, max = std::max(max, v); }
    };
    Cost g_save, g_restore, g_compare, g_resim, g_present;
    uint32_t g_reported = 0, g_mismatches = 0, g_mismatchesTotal = 0, g_checks = 0, g_barriers = 0;
    clk::time_point g_restoreEnd, g_presentStart;
    bool g_presentValid = false;

    double ms(clk::time_point a, clk::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); }

    void report(uint32_t frame)
    {
        if (++g_reported < kReportFrames)
            return;
        const double n = g_reported, back = g_test->frames();
        std::fprintf(stderr,
                     "[synctest] frame %u, %u frames back, avg/max over %u frames: save %.2f/%.2f ms, restore %.2f/%.2f ms, compare "
                     "%.2f/%.2f ms, resimulated frame %.2f/%.2f ms, present frame %.2f/%.2f ms; snapshot %.1f MB; %u checks, %u "
                     "mismatches (%u in all), %u barriers\n",
                     frame, g_test->frames(), g_reported, g_save.sum / n, g_save.max, g_restore.sum / n, g_restore.max,
                     g_compare.sum / n, g_compare.max, g_resim.sum / n / back, g_resim.max / back, g_present.sum / n, g_present.max,
                     (g_slots[0].bytes.size() + g_slots[0].paged.size()) / 1048576.0, g_checks, g_mismatches, g_mismatchesTotal, g_barriers);
        for (int i = 0; i < kRedoSkips && g_redoSkipAddr[i]; ++i)
        {
            std::fprintf(stderr, "[synctest]   0x%06x skipped %llu times in hidden redone frames\n", g_redoSkipAddr[i],
                         static_cast<unsigned long long>(g_redoSkipped[i]));
            g_redoSkipped[i] = 0;   // per report, like the costs above
        }
        g_save = g_restore = g_compare = g_resim = g_present = Cost{};
        g_reported = g_mismatches = g_checks = 0;
    }

    // Every differing range of every piece (runs of differing bytes, joined across gaps under 64 bytes), up to 24 lines: the first
    // difference is often a consequence; the list shows all the state that went another way
    void logRanges(const rb::Snapshot &original, const rb::Snapshot &redone)
    {
        int lines = 0;
        for (size_t i = 0; i < g_state.size() && lines < 24; ++i)
        {
            const rb::Piece &p = g_state.piece(i);
            const size_t at = i ? original.ends[i - 1] : 0, atB = i ? redone.ends[i - 1] : 0;
            const size_t n = p.paged ? std::min(original.paged.size(), redone.paged.size()) : std::min(original.ends[i] - at, redone.ends[i] - atB);
            const uint8_t *a = p.paged ? original.paged.data() : original.bytes.data() + at, *b = p.paged ? redone.paged.data() : redone.bytes.data() + atB;
            for (size_t k = 0; k < n && lines < 24;)
            {
                if (a[k] == b[k])
                {
                    const size_t step = std::min<size_t>(4096u, n - k);
                    if ((k & 4095u) == 0 && std::memcmp(a + k, b + k, step) == 0)
                        k += step;
                    else
                        ++k;
                    continue;
                }
                size_t end = k + 1, differing = 1;
                for (size_t gap = 0; end < n && gap < 64u; ++end)
                    gap = a[end] == b[end] ? gap + 1 : (++differing, 0u);
                if (p.paged)
                    std::fprintf(stderr, "[synctest]   %s 0x%08x-0x%08x: %zu bytes differ\n", p.name.c_str(), rb::State::pagedAddress(original, k),
                                 rb::State::pagedAddress(original, end - 1) + 1u, differing);
                else if (p.address != rb::Piece::kNoAddress)
                    std::fprintf(stderr, "[synctest]   %s 0x%08zx-0x%08zx: %zu bytes differ\n", p.name.c_str(), p.address + k, p.address + end,
                                 differing);
                else
                    std::fprintf(stderr, "[synctest]   %s offset 0x%zx-0x%zx: %zu bytes differ\n", p.name.c_str(), k, end, differing);
                ++lines;
                k = end;
            }
        }
    }

    void logSizes(const rb::Snapshot &s)
    {
        std::fprintf(stderr, "[synctest] frame %u, snapshot %zu bytes:", s.frame, s.bytes.size() + s.paged.size());
        for (size_t i = 0; i < g_state.size(); ++i)
            std::fprintf(stderr, "%s %s %zu", i ? "," : "", g_state.piece(i).name.c_str(),
                         g_state.piece(i).paged ? s.paged.size() : s.ends[i] - (i ? s.ends[i - 1] : 0));
        std::fprintf(stderr, "; %zu stream blob(s)\n", s.blobs.size());
    }

    void logMismatch(const rb::State::Diff &d, const rb::Snapshot &original, const rb::Snapshot &redone)
    {
        ++g_mismatches;
        if (++g_mismatchesTotal > 40u)
            return;
        if (d.piece >= g_state.size())
        {
            std::fprintf(stderr, "[synctest] MISMATCH at frame %u: the shared stream data differs\n", original.frame);
            return;
        }
        const rb::Piece &p = g_state.piece(d.piece);
        const size_t at = d.piece ? original.ends[d.piece - 1] : 0;
        char where[64];
        if (p.paged)
            std::snprintf(where, sizeof where, "guest 0x%08x", rb::State::pagedAddress(original, d.offset));
        else if (p.address != rb::Piece::kNoAddress)
            std::snprintf(where, sizeof where, "guest 0x%08zx", static_cast<size_t>(p.address) + d.offset);
        else
            std::snprintf(where, sizeof where, "offset 0x%zx", d.offset);
        std::fprintf(stderr, "[synctest] MISMATCH at frame %u (redone from %u): %s, %s, %zu bytes differ; original vs redone:",
                     original.frame, original.frame - g_test->frames(), p.name.c_str(), where, d.bytes);
        const size_t from = d.offset & ~size_t(15);
        const size_t end = p.paged ? std::min(original.paged.size(), redone.paged.size()) : std::min(original.ends[d.piece], redone.ends[d.piece]) - at;
        const uint8_t *pa = p.paged ? original.paged.data() : original.bytes.data() + at, *pb = p.paged ? redone.paged.data() : redone.bytes.data() + at;
        for (size_t k = from; k < from + 32u && k < end; k += 4u)
        {
            uint32_t a, b;
            std::memcpy(&a, pa + k, 4);
            std::memcpy(&b, pb + k, 4);
            std::fprintf(stderr, " %08x/%08x", a, b);
        }
        std::fputc('\n', stderr);
        if (g_mismatchesTotal <= 3u)
        {
            logRanges(original, redone);
            std::fprintf(stderr, "[synctest]   guest calls queued so far: interrupt %u, alarm %u, GS callback %u, RPC callback %u, syscall %u, exit %u, "
                         "HLE %u, SIF command %u (last at 0x%x)\n",
                         g_wotmInvocations[0].load(), g_wotmInvocations[1].load(), g_wotmInvocations[2].load(), g_wotmInvocations[3].load(),
                         g_wotmInvocations[4].load(), g_wotmInvocations[5].load(), g_wotmInvocations[6].load(), g_wotmInvocations[7].load(),
                         g_wotmLastInvocationPc.load());
        }
    }

    // ---- WOTM_SYNCTEST_TRACE=<frame>: the guest calls of that frame, first run and redo (wotm_sync's CallRecord); at the comparison,
    // the first call where they part ways (the function running just before it computed the first different value)
    uint32_t g_traceFrame = 0xFFFFFFFFu;
    std::vector<wotm_sync::CallRecord> g_traceRuns[2];   // [0] the first run, [1] the redo
    bool g_traceDone[2] = {};

    void traceCall(const R5900Context *ctx, uint32_t target)
    {
        if (wotm_sync::g_index != g_traceFrame)
            return;
        const int run = resimulating() ? 1 : 0;
        if (g_traceDone[run])
            return;
        wotm_sync::CallRecord r{wotm_sync::g_index, target, GPR_U32(ctx, 31), 0u,
                                wotm_sync::hashBytes(reinterpret_cast<const uint8_t *>(ctx->r), sizeof ctx->r),
                                wotm_sync::hashBytes(reinterpret_cast<const uint8_t *>(ctx->f), sizeof ctx->f),
                                wotm_sync::hashBytes(reinterpret_cast<const uint8_t *>(ctx->vu0_vf), sizeof ctx->vu0_vf)};
        g_traceRuns[run].push_back(r);
    }

    void traceReport()
    {
        const auto &a = g_traceRuns[0], &b = g_traceRuns[1];
        size_t i = 0;
        while (i < a.size() && i < b.size() && a[i].target == b[i].target && a[i].ra == b[i].ra && a[i].gpr == b[i].gpr &&
               a[i].fpr == b[i].fpr && a[i].vu0 == b[i].vu0)
            ++i;
        std::fprintf(stderr, "[synctest] trace of frame %u: %zu calls first run, %zu redo; the first %zu are the same\n", g_traceFrame, a.size(),
                     b.size(), i);
        for (size_t k = i >= 6 ? i - 6 : 0; k < i + 4 && (k < a.size() || k < b.size()); ++k)
        {
            auto line = [](const char *what, const std::vector<wotm_sync::CallRecord> &v, size_t k) {
                if (k >= v.size())
                    return (void)std::fprintf(stderr, "[synctest]   %s #%zu: -\n", what, k);
                std::fprintf(stderr, "[synctest]   %s #%zu: call 0x%08x from 0x%08x gpr %016llx fpr %016llx vu0 %016llx\n", what, k,
                             v[k].target, v[k].ra, static_cast<unsigned long long>(v[k].gpr), static_cast<unsigned long long>(v[k].fpr),
                             static_cast<unsigned long long>(v[k].vu0));
            };
            line("first", a, k);
            line("redo ", b, k);
        }
    }

    // ---- the pieces of the state
    bool skipped(const std::string &name)
    {
        static const std::string skip = [] { const char *e = std::getenv("WOTM_SYNCTEST_SKIP"); return e ? std::string(",") + e + "," : std::string(); }();
        for (size_t at = skip.find(','); at != std::string::npos && at + 1 < skip.size(); at = skip.find(',', at + 1))
        {
            const size_t next = skip.find(',', at + 1);
            const std::string prefix = skip.substr(at + 1, next - at - 1);
            if (!prefix.empty() && name.compare(0, prefix.size(), prefix) == 0)
                return true;
        }
        return false;
    }

    void add(rb::Piece p)
    {
        if (skipped(p.name))
        {
            std::fprintf(stderr, "[synctest] piece left out: %s\n", p.name.c_str());
            return;
        }
        g_state.add(std::move(p));
    }

    // The RAM above 32 MB in use: the stage's and monsters' files from 0x2000000 to the end of the load (wotmCheckLoadEnd), the map
    // creator's reserve, a level patch's arena and the top-of-RAM slots the port's hooks write (texts, view definitions: the last 4 KB of the 64 MB layout),
    // and in a runtime with more RAM (the server's copy) the files that went above that layout, a super map's moved tables and the
    // past-16 tables
    rb::Ranges upperRamRanges()
    {
        rb::Ranges r;
        const uint32_t end = (g_lastLoadEnd + 0xFFFu) & ~0xFFFu, loadEnd = std::min<uint32_t>(end, wotm::stagemap::kReserve);
        if (loadEnd > kHighBase)
            r.emplace_back(kHighBase, loadEnd);
        // a level patch's arena, as far as this load's patch wrote (wotm_levelpatch.inc refuses a patch when the load reaches it);
        // from the load's end if files ever came into it after the patch (the load log says so), so the ranges never overlap. The
        // big arena (the big-map gate's, above the 64 MB layout) goes after the spilled files, which stop under it
        const uint32_t arena = wotm_levelpatch::arenaBase(), arenaUsed = wotm_levelpatch::arenaTop();
        const bool bigArena = arena == wotm::levelpatch::kBigArena;
        const uint32_t arenaFrom = std::max(arena, loadEnd);
        const uint32_t top = (arenaUsed + 0xFFFu) & ~0xFFFu;
        if (!bigArena && arenaUsed > arena && top > arenaFrom)
            r.emplace_back(arenaFrom, top);
        if (wotm_bigfight::active() && loadEnd <= wotm::bigfight::kBase)   // a big fight's tables, one page under the reserve
            r.emplace_back(wotm::bigfight::kBase, wotm::bigfight::kTablesEnd);
        r.emplace_back(wotm::stagemap::kReserve, wotm::guestmem::kLayoutTop);   // the reserve (4 MB) and the slots above it
        const uint32_t spillEnd = std::min<uint32_t>(end, wotm::bigfight::spillCap(PS2_RAM_SIZE));
        if (spillEnd > wotm::guestmem::kLayoutTop)   // files above the 64 MB layout (wotm_bigfight.hpp loadAddr)
            r.emplace_back(wotm::guestmem::kLayoutTop, spillEnd);
        if (wotm_bigmap::bigPool())   // the global memory stack's big-map pool (wotm_bigmap.hpp memStackPool), between the spill and the arena
            r.emplace_back(wotm::bigmap::kMemPool, wotm::bigmap::kMemPool + wotm::bigmap::kMemPoolBytes);
        if (bigArena && arenaUsed > arena)   // the big arena (spillCap ends at it; the moved tables start where it ends)
            r.emplace_back(arena, top);
        if (uint32_t lo, hi; wotm::bigmap::rollbackRange(g_wotmBigMap, lo, hi))   // a super map's moved tables (wotm_bigmap.hpp)
            r.emplace_back(lo, hi);
        if (wotm_bigfight::past16Active())   // past-16 extra slots, pointer arrays and widened EnemyInfo (kExtraSlots..kPast16TablePageEnd)
            r.emplace_back(wotm::bigfight::kExtraSlots, wotm::bigfight::kPast16TablePageEnd);
        return r;
    }

    // The guest's 32 MB and the RAM above it in use, for the paged snapshot (the guest RAM first: a slot's paged bytes start with it)
    rb::Ranges ramRanges()
    {
        rb::Ranges r{{0u, PS2_GUEST_RAM_SIZE}};
        for (const auto &range : upperRamRanges())
            r.push_back(range);
        return r;
    }
    static_assert(rb::kPageBytes == 1u << PS2_PAGE_SHIFT, "the snapshot's pages are the runtime's written-page flags' pages");

    bool pagedRam()
    {
        static const bool on = [] { const char *e = std::getenv("WOTM_ROLLBACK_PAGED"); return !(e && std::strcmp(e, "0") == 0); }();
        return on;
    }

    // WOTM_ROLLBACK_VERIFY: the slot just saved against the RAM (a page written without its flag); true when they match
    bool verifySaved(const rb::Snapshot &slot)
    {
        static const bool on = [] { const char *e = std::getenv("WOTM_ROLLBACK_VERIFY"); return e && std::strcmp(e, "1") == 0; }();
        if (!on || slot.paged.empty())
            return true;
        const size_t at = g_state.verify(slot);
        if (at == rb::State::kVerified)
            return true;
        static unsigned reported = 0;
        if (++reported <= 40u)
            std::fprintf(stderr, "[rollback] VERIFY: frame %u: the snapshot differs from the RAM at guest 0x%08x (a write that set no "
                         "written-page flag)\n", slot.frame, rb::State::pagedAddress(slot, at));
        return false;
    }

    rb::Piece upperRamPiece(uint8_t *rdram)
    {
        auto ranges = upperRamRanges;
        return {"upper RAM",
                [rdram, ranges](rb::Writer &w) {
                    const rb::Ranges rs = ranges();
                    w.pod(static_cast<uint32_t>(rs.size()));   // the count saved: the ranges can differ by the time of the restore
                    for (const auto &[from, to] : rs)
                        w.pod(from), w.pod(to), w.bytes(rdram + from, to - from);
                },
                [rdram](rb::Reader &r) {
                    const uint32_t count = r.pod<uint32_t>();
                    if (count > 8u)
                        r.ok = false;
                    for (uint32_t n = count; n > 0 && r.ok; --n)
                    {
                        const uint32_t from = r.pod<uint32_t>(), to = r.pod<uint32_t>();
                        if (from < kHighBase || to > PS2_RAM_SIZE || to < from)
                            r.ok = false;
                        else
                            r.bytes(rdram + from, to - from);
                    }
                },
                kHighBase};
    }

    template <class T> rb::Piece atomicPiece(std::string name, std::atomic<T> &a)
    {
        return {std::move(name), [&a](rb::Writer &w) { w.pod(a.load()); }, [&a](rb::Reader &r) { a.store(r.pod<T>()); }};
    }

    rb::Piece fastClipsPiece()
    {
        return {"modifiers: fast clips",
                [](rb::Writer &w) {
                    std::vector<std::pair<uint32_t, float>> v(wotm_modifiers::g_fastClips.begin(), wotm_modifiers::g_fastClips.end());
                    std::sort(v.begin(), v.end());
                    w.pod(static_cast<uint32_t>(v.size()));
                    for (const auto &[k, f] : v)
                        w.pod(k), w.pod(f);
                },
                [](rb::Reader &r) {
                    wotm_modifiers::g_fastClips.clear();
                    for (uint32_t n = r.pod<uint32_t>(); n > 0 && r.ok; --n)
                    {
                        const uint32_t k = r.pod<uint32_t>();
                        wotm_modifiers::g_fastClips[k] = r.pod<float>();
                    }
                }};
    }

    void addPieces(uint8_t *rdram, R5900Context *ctx)
    {
        PS2Memory &mem = g_runtime->memory();
        if (g_fullRam)
            add(rb::memoryPiece("RAM (all of the runtime's)", rdram, PS2_RAM_SIZE, 0u));
        else if (pagedRam())
            g_state.addPaged("RAM", rdram, g_ps2WrittenPages, ramRanges, 0u);
        else
        {
            add(rb::memoryPiece("guest RAM", rdram, PS2_GUEST_RAM_SIZE, 0u));
            add(upperRamPiece(rdram));
        }
        add(rb::memoryPiece("scratchpad", mem.getScratchpad(), PS2_SCRATCHPAD_SIZE, PS2_SCRATCHPAD_BASE));
        add(rb::memoryPiece("CPU context", ctx, sizeof *ctx));
        add(rb::memoryPiece("VU0 data", mem.getVU0Data(), PS2_VU0_DATA_SIZE, PS2_VU0_DATA_BASE));
        for (const ps2_stubs::HostStateBlock &b : ps2_stubs::hostStateBlocks())
            add(rb::memoryPiece(std::string("runtime: ") + b.name, b.data, b.size));
        add(rb::memoryPiece("fixed-step: virtual clock", &wotm_sync::g_virtualTics, sizeof wotm_sync::g_virtualTics));
        add(rb::memoryPiece("fixed-step: clock calls", &wotm_sync::g_ticCalls, sizeof wotm_sync::g_ticCalls));
        add(rb::memoryPiece("fixed-step: vsync parity", &wotm_sync::g_syncCalls, sizeof wotm_sync::g_syncCalls));
        add(rb::memoryPiece("fixed-step: frame index", &wotm_sync::g_index, sizeof wotm_sync::g_index));
        add(rb::memoryPiece("fixed-step: step", &wotm_sync::g_fixedStep, sizeof wotm_sync::g_fixedStep));   // (#124: the step of that index)
        add(rb::memoryPiece("orbit camera: cameras", orbit::g_cam, sizeof orbit::g_cam));
        add(rb::memoryPiece("orbit camera: inputs", orbit::g_in, sizeof orbit::g_in));
        add(wotm_split4::rollbackPiece());
        add(rb::memoryPiece("modifiers: gravity", &wotm_modifiers::g_gravityWritten, sizeof wotm_modifiers::g_gravityWritten));
        add(rb::memoryPiece("world: kill streaks and deaths counted", &wotm_world::g_state, sizeof wotm_world::g_state));   // the fight book is the lms piece
        add(fastClipsPiece());
        add(atomicPiece("intro skip armed", wotm_training::g_introArmed));
        add(rb::memoryPiece("cheats: god mode applied", &g_godApplied, sizeof g_godApplied));   // WOTM_CHEATS (tests)
        add(rb::memoryPiece("cheats: last automatic win", &g_autoWinLast, sizeof g_autoWinLast));
        add(atomicPiece("cheats: win requested", g_wotmCheatWin));
        // Last Monster Standing: the fight's host state (who is out, who won, the respawns, kills and deaths); a redo must find it as it was
        add(rb::memoryPiece("lms: respawns", &wotm_lms::g_respawns, sizeof wotm_lms::g_respawns));
        add(rb::memoryPiece("lms: players out", wotm_lms::g_humOut, sizeof wotm_lms::g_humOut));
        add(rb::memoryPiece("lms: CPUs out", wotm_lms::g_aiOut, sizeof wotm_lms::g_aiOut));
        add(rb::memoryPiece("lms: end of fight", &wotm_lms::g_winFrames, sizeof wotm_lms::g_winFrames));
        add(rb::memoryPiece("lms: ended", &wotm_lms::g_ended, sizeof wotm_lms::g_ended));
        add(rb::memoryPiece("lms: winner", &wotm_lms::g_winner, sizeof wotm_lms::g_winner));
        add(rb::memoryPiece("lms: last out", &wotm_lms::g_lastOut, sizeof wotm_lms::g_lastOut));
        add(rb::memoryPiece("lms: dialog camera", &wotm_lms::g_dialogCs, sizeof wotm_lms::g_dialogCs));
        add(rb::memoryPiece("lms: dialog camera calls", &wotm_lms::g_dialogCsCalls, sizeof wotm_lms::g_dialogCsCalls));
        add(rb::memoryPiece("lms: fight book", &wotm_lms::g_book, sizeof wotm_lms::g_book));
        add(rb::memoryPiece("custom: move rules", &wotm_custom::g_moves, sizeof wotm_custom::g_moves));   // rootTurn, fallBlend, landOnTouch
        add(rb::memoryPiece("custom: mechas", wotm_custom::g_mechas, sizeof wotm_custom::g_mechas));   // shield, turret (their game structures are guest RAM)
        // The co-op layer that Last Monster Standing's revive and eliminate go through (also the co-op campaign's): who is out, the views
        // with whoever remains and the temporary swaps of the HUD and of InitPlayers
        add(rb::memoryPiece("co-op: players out", wotm_coop::g_out, sizeof wotm_coop::g_out));
        add(rb::memoryPiece("co-op: views", &wotm_coop::g_views, sizeof wotm_coop::g_views));
        add(rb::memoryPiece("co-op: view map", wotm_coop::g_map, sizeof wotm_coop::g_map));
        add(rb::memoryPiece("co-op: view slots saved", wotm_coop::g_viewSlotSaved, sizeof wotm_coop::g_viewSlotSaved));
        add(rb::memoryPiece("co-op: HUD swap", &wotm_coop::g_hudSwap, sizeof wotm_coop::g_hudSwap));
        add(rb::memoryPiece("co-op: InitPlayers state", &wotm_coop::g_initAfter, sizeof wotm_coop::g_initAfter));
        add(rb::memoryPiece("split4: co-op views", &wotm_split4::g_coopViews, sizeof wotm_split4::g_coopViews));
        add(wotm_multi::seatsPiece());       // a world fight's seats 5 to 30: the AI's or a player's
        add(rb::memoryPiece("world: parked seats", wotm_world::g_parked, sizeof wotm_world::g_parked));   // WOTM_NETPARK
        add(wotm_multi::padPortsPiece());    // seats 9 to 30: their words of the input library (wotm_padports.hpp)
        add(wotmSoundRollbackPiece());
        std::fprintf(stderr, "[synctest] snapshot: %zu pieces:", g_state.size());
        for (size_t i = 0; i < g_state.size(); ++i)
            std::fprintf(stderr, "%s %s", i ? "," : "", g_state.piece(i).name.c_str());
        std::fputc('\n', stderr);
        // the guest threads besides the fight's: their contexts and the kernel objects they wait on are not in the snapshot
        const EeKernelSnapshot k = g_runtime->eeScheduler().snapshot();
        std::fprintf(stderr, "[synctest] guest threads (running %d):", k.runningThreadId);
        for (const EeThreadSnapshot &t : k.threads)
            std::fprintf(stderr, " {id %d entry 0x%x pc 0x%x status %d wait %d/%d}", t.id, t.entry, t.pc, static_cast<int>(t.status),
                         static_cast<int>(t.waitReason), t.waitId);
        std::fprintf(stderr, "; %zu semaphores, %zu event flags\n", k.semaphores.size(), k.eventFlags.size());
    }

    void init(PS2Runtime &runtime)
    {
        g_runtime = &runtime;
        hybrid::init();
        const char *e = std::getenv("WOTM_SYNCTEST");
        if (!e || std::atoi(e) <= 0)   // unset or 0: off
            return;
        if (!wotm_sync::g_fixedStep || wotm_sync::g_net)
        {
            std::fprintf(stderr, "[synctest] WOTM_SYNCTEST needs WOTM_FIXEDSTEP and no WOTM_NET: off\n");
            return;
        }
        g_runtime = &runtime;
        g_test = std::make_unique<rb::SyncTest>(static_cast<uint32_t>(std::clamp(std::atoi(e), 1, 15)));
        g_slots.resize(g_test->slots());
        const char *ram = std::getenv("WOTM_SYNCTEST_RAM");
        g_fullRam = ram && std::strcmp(ram, "full") == 0;
        std::fprintf(stderr, "[synctest] on: %u frame(s) back at every fight frame%s\n", g_test->frames(), g_fullRam ? ", whole 64 MB RAM" : "");
        if (const char *t = std::getenv("WOTM_SYNCTEST_TRACE"); t && *t)
        {
            g_traceFrame = static_cast<uint32_t>(std::atol(t));
            g_wotmCallTrace = &traceCall;
        }
    }

    // A point the state can't be rolled back across (a stage load, a dialog loop's frame)
    void barrier(const char *why)
    {
        hybrid::barrier();
        if (!g_test)
            return;
        ++g_barriers;
        g_state.forgetPaged();   // the history starts over: its first saves copy all of the RAM
        if (g_test->barrier())
            std::fprintf(stderr, "[synctest] MISMATCH: %s in the middle of a resimulation (the original frames had none there)\n", why);
        g_presentValid = false;
    }

    // rtMain's frame boundary (waitMinRateByVblanks, right before wotm_sync::frame), in a fight
    void boundary(uint8_t *rdram, R5900Context *ctx)
    {
        if (!g_test || !wotm_sync::g_levelLoaded)
            return;
        // timerWaitForMinUpdateRate is also called by the menus (uiMain) and the shell's loop: only rtMain's call is a fight frame, and a
        // snapshot restored from another caller would resume on another host call chain
        if (GPR_U32(ctx, 31) - kFightLoop >= kFightLoopSize)
            return barrier("frame outside the fight loop");
        // Grow scales the monsters' body dimensions for one stretch of game code and puts them back; a snapshot taken inside it would keep the scaled values
        if (wotm_world::g_scopeDepth != 0)
            return barrier("snapshot inside a scaled stretch (wotm_world)");
        if (g_state.size() == 0)
        {
            g_ctx = ctx;
            addPieces(rdram, ctx);
        }
        if (ctx != g_ctx)
        {
            std::fprintf(stderr, "[synctest] the boundary runs on another guest thread's context: barrier\n");
            g_ctx = ctx;
            g_state = rb::State{};   // the "CPU context" piece points at the context it was built with
            addPieces(rdram, ctx);
            barrier("thread change");
            return;
        }
        const uint32_t frame = wotm_sync::g_index;
        g_frame = frame;
        const auto t0 = clk::now();
        switch (g_test->boundary(frame))
        {
        case rb::SyncTest::Step::Resimulated:
            return;
        case rb::SyncTest::Step::Overshot:
            ++g_mismatches, ++g_mismatchesTotal;
            std::fprintf(stderr, "[synctest] MISMATCH: the redo reached frame %u without passing frame %u, where it started\n", frame,
                         g_test->target());
            break;
        case rb::SyncTest::Step::Compare:
        {
            g_resim.add(ms(g_restoreEnd, t0));
            if (frame == g_traceFrame && !g_traceDone[1])
            {
                g_traceDone[1] = true;
                traceReport();
            }
            const rb::Snapshot &original = g_slots[g_test->slot(frame)];
            g_state.save(g_live, frame);
            verifySaved(g_live);
            const rb::State::Diff d = g_state.compare(original, g_live);
            ++g_checks;
            if (!d.equal)
                logMismatch(d, original, g_live);
            const auto t1 = clk::now();
            g_compare.add(ms(t0, t1));
            report(frame);
            g_presentStart = t1;
            g_presentValid = true;
            return;
        }
        case rb::SyncTest::Step::Save:
        case rb::SyncTest::Step::SaveAndBack:
            break;
        }
        if (g_presentValid)
            g_present.add(ms(g_presentStart, t0) - g_paceWaitMs);
        if (frame == g_traceFrame)
            g_traceDone[0] = true;
        g_state.save(g_slots[g_test->slot(frame)], frame);
        g_save.add(ms(t0, clk::now()));
        verifySaved(g_slots[g_test->slot(frame)]);
        const auto t1 = clk::now();   // after the check: the restore's time leaves it out
        if (frame % 3000u == 0u)   // the pieces' sizes now and then (the sound engine's and the upper RAM's vary)
            logSizes(g_slots[g_test->slot(frame)]);
        if (!g_test->resimulating())
        {
            g_presentStart = t1;
            g_presentValid = true;
            return;
        }
        if (!g_state.load(g_slots[g_test->slot(g_test->back())]))
        {
            // some pieces may be restored and others not: the game can't go on from that
            std::fprintf(stderr, "[synctest] MISMATCH: the snapshot of frame %u can't be restored: the game stops\n", g_test->back());
            g_runtime->requestStop();
            g_test.reset();
            return;
        }
        g_frame = g_test->back();
        wotm_sync::callTraceRestored();
        g_restoreEnd = clk::now();
        g_restore.add(ms(t1, g_restoreEnd));
        g_presentValid = false;
    }

    // ---- The hybrid netcode (WOTM_ROLLBACK=<cap>, a network match; docs/ONLINE.md "Rollback") ----
    // This PC runs up to g_window frames past its newest confirmed input, predicting the inputs that haven't arrived (the player's newest
    // one), and tells the server g_window (MatchClient::setBudget): the server cuts the other players' delays by the smallest budget among
    // the PCs that receive them (proto::delayCut). At rtMain's frame boundary, before the drawing capture, the predictions are checked
    // against the inputs that arrived; on a wrong one the state saved after the frame before it comes back and the frames up to the present
    // run again (hidden: no capture, sound output, pacing or sampling), then the corrected present frame is drawn. A frame is final once
    // every input up to it arrived and was checked: only final frames go into the desync hash, from the live RAM or from their slot.
    // A dialog loop's frame (pause, round end) and a frame boundary outside rtMain are lockstep points (lockstepBoundary): they wait for
    // every input up to them, and a wrong prediction found there restores an rtMain slot through the unwind (the hook returns with the
    // restored pc: the recompiled callers return and the EE resumes there). No state is kept at a lockstep point.
    //   WOTM_ROLLBACK_WINDOW=<n>: declare and run with n frames instead of what the measured costs afford (tests).
    //   WOTM_ROLLBACK_MISPREDICT=1: every prediction is wrong (a button flipped), so every predicted frame rolls back; 2: the left
    //     stick flipped instead, a correction that may wait (WOTM_ROLLBACK_DEFER) (tests).
    //   WOTM_ROLLBACK_DEFER=<k> (the server's MATCH rbk, 1 to 3): a prediction wrong only in the sticks, the mouse or the camera settings
    //     is corrected once k frames have run since it was seen (wotm_prediction.hpp correctNow); a wrong button at once.
    //   WOTM_ROLLBACK_LOG=<from>,<to>: a [rollback] line for every save, restore and final frame hashed (live or from its slot) in those
    //     frames (diagnostics).
    namespace hybrid
    {
        constexpr uint32_t kNone = wotm_net::PredictedInputs::kNone;
        // a state: the guest RAM in use (57 MB measured at 16 monsters) and the host pieces (scratchpad, context, sound: under 1 MB)
        constexpr size_t kStateBytes = size_t(64) << 20, kStatePieceBytes = size_t(1) << 20;
        uint32_t g_cap = 0;           // WOTM_ROLLBACK: the most frames this PC may run past its newest confirmed input (0: lockstep)
        int g_fixedWindow = -1;       // WOTM_ROLLBACK_WINDOW
        int g_mispredict = 0;         // WOTM_ROLLBACK_MISPREDICT: 1 a button, 2 the left stick
        uint32_t g_defer = 1;         // WOTM_ROLLBACK_DEFER
        uint32_t g_deferSince = kNone;   // the boundary a correction began to wait at (kNone: none waits)
        uint32_t g_logFrom = 1, g_logTo = 0;   // WOTM_ROLLBACK_LOG
        bool logged(uint32_t frame) { return frame >= g_logFrom && frame <= g_logTo; }
        uint32_t g_window = 0;        // the frames it runs past its newest confirmed input now (declared to the server)
        wotm_net::WindowChooser g_chooser;
        wotm_net::OverrunWatch g_overrun;   // the present frames' whole cost between measuring windows
        wotm_net::PredictedInputs g_predicted;
        std::vector<uint32_t> g_slotFrame;   // the frame whose state each slot holds (kNone: none)
        uint32_t g_hashed = kNone;           // the newest frame that went into the desync hash
        bool g_resume = false;               // a slot was just restored: the next boundary entry resumes right after it
        bool g_lockstep = false;             // this boundary is a lockstep point (a dialog frame, or outside rtMain)
        uint32_t g_skipSamples = 0;          // a redo that ended early (at a dialog) gave back these frames: their samples are skipped

        // costs of the current measuring window (ms), and the window's counts
        constexpr uint32_t kWindowFrames = 300u;
        // a fight's first two measuring windows are short, so the window can rise (after two windows with room) a few seconds in
        constexpr uint32_t kFirstWindowFrames = 60u;
        uint32_t g_measured = 0;   // measuring windows since the stage load
        std::vector<double> g_played, g_saves, g_restores, g_redos;
        uint32_t g_frames = 0, g_rollbacks = 0, g_redone = 0, g_depthMax = 0;
        double g_redoSaveMs = 0.0;   // the window's saves made inside redos (part of the redone frames' cost)
        uint32_t g_finalFrames = 0, g_changedFrames = 0, g_buttonFrames = 0;   // the window's final frames, and those where another
        // player's input changed, and its buttons
        // since the game started (never reset: the page's diagnostics take differences, wotmWebRollbackStats)
        uint32_t g_allRollbacks = 0, g_allRedone = 0, g_allSaves = 0;
        double g_allRedoMs = 0.0, g_allSaveMs = 0.0;
        clk::time_point g_frameBegin, g_redoStart;
        uint32_t g_redoFrom = 0;     // the first frame the running redo runs again
        bool g_frameValid = false;   // g_frameBegin marks the present frame's start
        bool g_rolledBack = false;   // the present frame rolled back: its cost is no played frame's
        double g_frameSaveMs = 0.0;  // the state kept at the present frame's start (part of the frame's cost)

        bool on() { return g_cap > 0 && wotm_sync::g_net; }
        uint32_t slot(uint32_t frame) { return frame % static_cast<uint32_t>(g_slotFrame.size()); }
        // a frame's length (ms): its fields at 60 Hz
        double frameMs() { return 1000.0 / 60.0 * wotm::modifiers::vsyncsPerFrame(wotm_sync::g_fixedStep, wotm_sync::g_mods); }

        double median(std::vector<double> &v)
        {
            if (v.empty())
                return 0.0;
            std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(v.size() / 2), v.end());
            return v[v.size() / 2];
        }

        // final frame `f` (every input up to it arrived): did another player's input change from the frame before, and its buttons? A
        // prediction (the newest input repeated) goes wrong on such frames, and a wrong button is corrected at once (correctNow)
        void countChange(uint32_t f)
        {
            const wotm_net::MatchClient &net = *wotm_sync::g_net;
            if (f == 0u)
                return;
            ++g_finalFrames;
            bool changed = false, buttons = false;
            for (int p = 0; p < net.players(); ++p)
            {
                wotm_net::PadState a, b;
                if (p != net.localPlayer() && net.arrived(p, f, a) && net.arrived(p, f - 1u, b) && a != b)
                {
                    changed = true;
                    buttons = buttons || a.buttons != b.buttons;
                }
            }
            g_changedFrames += changed ? 1u : 0u;
            g_buttonFrames += buttons ? 1u : 0u;
        }

        void declare(uint32_t window)
        {
            if (window != g_window)
            {
                std::fprintf(stderr, "[rollback] window %u -> %u frame(s) at frame %u\n", g_window, window, wotm_sync::g_index);
                g_overrun.clear();   // the frames it watched ran with the other window
            }
            g_window = window;
            wotm_sync::g_net->setBudget(window);
        }

        // the state of `frame` into its slot; returns what it took (ms)
        double save(uint32_t frame)
        {
            const auto t0 = clk::now();
            g_state.save(g_slots[slot(frame)], frame);
            g_slotFrame[slot(frame)] = frame;
            g_saves.push_back(ms(t0, clk::now()));
            verifySaved(g_slots[slot(frame)]);
            if (logged(frame))
                std::fprintf(stderr, "[rollback] save frame %u%s\n", frame, g_redo ? " (redo)" : "");
            if (g_redo)
                g_redoSaveMs += g_saves.back();
            ++g_allSaves;
            g_allSaveMs += g_saves.back();
            return g_saves.back();
        }

        // the state after `frame`'s boundary comes back; false (and the match stops) when it isn't kept
        bool restore(uint32_t frame)
        {
            if (g_slotFrame.empty() || g_slotFrame[slot(frame)] != frame)
            {
                wotm_sync::netFail("rollback: the state of frame " + std::to_string(frame) + " is not kept (a bug: please report it)");
                return false;
            }
            const auto t0 = clk::now();
            const uint32_t from = wotm_sync::g_index;
            if (!g_state.load(g_slots[slot(frame)]))
            {
                wotm_sync::netFail("rollback: the state of frame " + std::to_string(frame) + " can't be restored (a bug: please report it)");
                return false;
            }
            g_redoStart = clk::now();
            g_restores.push_back(ms(t0, g_redoStart));
            wotm_sync::callTraceRestored();
            if (g_logFrom <= g_logTo && frame <= g_logTo && from >= g_logFrom)   // the kept frame or one the redo runs again is logged
                std::fprintf(stderr, "[rollback] restore frame %u at frame %u\n", frame, from);
            return true;
        }

        // every input up to `frame` (a lockstep point)
        void waitThrough(uint32_t frame)
        {
            using Status = wotm_net::MatchClient::Status;
            for (uint32_t next; (next = wotm_sync::g_net->firstMissing()) <= frame && !wotm_sync::stopRequested() &&
                                wotm_sync::g_net->status() == Status::Running;)
                wotm_sync::netWaitFrame(next);
            if (wotm_sync::g_net->status() != Status::Running && !wotm_sync::stopRequested())
                wotm_sync::netFail(wotm_sync::g_net->message());
        }

        // the first frame that ran on a wrong prediction, among the inputs that arrived (kNone: none); the right ones are dropped
        uint32_t firstWrong()
        {
            return g_predicted.firstWrong([](int player, uint32_t frame, wotm_net::PadState &s) {
                return wotm_sync::g_net->arrived(player, frame, s);
            });
        }

        // Checks the predictions against the inputs that arrived; on a wrong one, restores the state after the frame before it and starts
        // a redo back to `present`, unless the correction may wait (wotm_prediction.hpp correctNow: a prediction wrong only in the sticks,
        // the mouse or the camera settings, WOTM_ROLLBACK_DEFER; never at a lockstep point). True when it restored
        bool correct(uint32_t present, bool lockstep)
        {
            const wotm_net::PredictedInputs::Wrong w = g_predicted.check([](int player, uint32_t frame, wotm_net::PadState &s) {
                return wotm_sync::g_net->arrived(player, frame, s);
            });
            if (w.frame == kNone)
            {
                g_deferSince = kNone;
                return false;
            }
            if (!wotm_net::correctNow(w, present, g_deferSince, g_defer, lockstep))
            {
                if (g_deferSince == kNone)
                    g_deferSince = present;
                return false;
            }
            g_deferSince = kNone;
            g_predicted.dropFrom(w.frame);
            const uint32_t wrong = w.frame;
            if (wrong == 0u)   // frames 0 .. delay - 1 are neutral for everyone: never predicted
            {
                wotm_sync::netFail("rollback: frame 0 ran on a wrong prediction (a bug: please report it)");
                return false;
            }
            if (!restore(wrong - 1u))
                return false;
            wotmCaptureDrop();
            g_redo = true;
            g_presentFrame = present;
            g_redoFrom = wrong;
            g_rolledBack = true;
            ++g_rollbacks;
            ++g_allRollbacks;
            return true;
        }

        // the redo is back at the present (or ended early at a lockstep point: the frames it gave back are not sampled again)
        void backAtPresent()
        {
            if (!g_redo)
                return;
            const uint32_t frame = wotm_sync::g_index;
            if (frame < g_presentFrame)
            {
                g_skipSamples += g_presentFrame - frame;
                std::fprintf(stderr, "[rollback] the redo from frame %u reached a lockstep point at frame %u, %u frame(s) before frame %u: it ends there\n",
                             g_redoFrom, frame, g_presentFrame - frame, g_presentFrame);
            }
            g_redo = false;
            if (frame < g_redoFrom)
                return;
            const uint32_t frames = frame - g_redoFrom + 1u;
            const double spent = ms(g_redoStart, clk::now());
            g_redos.push_back(spent / frames);
            g_redone += frames;
            g_depthMax = std::max(g_depthMax, frames);
            g_allRedone += frames;
            g_allRedoMs += spent;
        }

        // a measuring window starts with no frames and no costs
        void startWindow()
        {
            g_played.clear(), g_saves.clear(), g_restores.clear(), g_redos.clear();
            g_frames = g_rollbacks = g_redone = g_depthMax = 0;
            g_redoSaveMs = 0.0;
            g_finalFrames = g_changedFrames = g_buttonFrames = 0;
        }

        // Every kWindowFrames present frames (kFirstWindowFrames for a fight's first two): the costs measured (a save and a restore of the
        // same state now and then when no rollback measured them) give the window this PC can afford
        void measure()
        {
            const uint32_t frames = g_measured < 2u ? kFirstWindowFrames : kWindowFrames;
            // the calibration below copies the pages written in as many frames as the slots hold, like a slot's save: its state is
            // brought up to date that many frames before the window ends
            if (++g_frames + static_cast<uint32_t>(g_slotFrame.size()) == frames && g_restores.size() < 3u && pagedRam())
                g_state.save(g_live, wotm_sync::g_index);
            if (g_frames < frames)
                return;
            ++g_measured;
            if (g_restores.size() < 3u)   // calibration: save and restore the state of now (unchanged: the game carries on the same)
            {
                const bool primed = g_state.owns(g_live);
                const rb::Ranges ranges = g_live.pagedRanges;
                const uint64_t through = g_live.pagedThrough;
                const auto t0 = clk::now();
                g_state.save(g_live, wotm_sync::g_index);
                const auto t1 = clk::now();
                // the restore copies back the pages that save copied (they hold the RAM of now): all of them when it copied everything
                g_live.pagedThrough = primed && g_live.pagedRanges == ranges ? through : 0u;
                if (!g_state.load(g_live))
                    return wotm_sync::netFail("rollback: the calibration restore failed (a bug: please report it)");
                g_saves.push_back(ms(t0, t1));
                g_restores.push_back(ms(t1, clk::now()));
            }
            const double frameMs = hybrid::frameMs();
            wotm_net::FrameCosts c;
            c.played = median(g_played);
            c.save = median(g_saves);
            c.restore = median(g_restores);
            c.redo = g_redos.size() >= 10u ? median(g_redos) : c.played;   // until measured: a redone frame costs about a played one
            c.changes = g_finalFrames ? static_cast<double>(g_changedFrames) / g_finalFrames : 1.0;   // until measured: every frame
            c.buttons = g_finalFrames ? static_cast<double>(g_buttonFrames) / g_finalFrames : 1.0;    // until measured: every change a button
            const uint32_t affordable = wotm_net::affordableWindow(c, frameMs, g_cap, g_defer);
            declare(g_fixedWindow >= 0 ? static_cast<uint32_t>(g_fixedWindow) : g_chooser.update(affordable));
            std::fprintf(stderr,
                         "[rollback] frame %u: played %.2f, save %.2f, restore %.2f, redone %.2f%s (saves %.2f) ms of %.1f; inputs change "
                         "on %.0f%% of frames (buttons on %.0f%%); affords %u, window %u; %u rollbacks, %u frames redone, deepest %u\n",
                         wotm_sync::g_index, c.played, c.save, c.restore, c.redo, g_redos.size() >= 10u ? "" : " (estimate)",
                         g_redone ? g_redoSaveMs / g_redone : 0.0, frameMs, 100.0 * c.changes, 100.0 * c.buttons, affordable, g_window,
                         g_rollbacks, g_redone, g_depthMax);
            startWindow();
        }

        void init()
        {
            // a member that runs the game: not a spectator (the server's copy is one, WOTM_NETWATCH) nor a plain thin player
            const char *watch = std::getenv("WOTM_NETWATCH");
            const bool seated = !(watch && std::strcmp(watch, "1") == 0) && (!wotmThin() || wotmStreamFirst());
            const uint32_t cap = wotm_net::rollbackCap(std::getenv("WOTM_ROLLBACK"), wotm_sync::g_netClock, seated);
            if (cap == 0)
                return;
            if (!wotm_sync::g_net)
            {
                std::fprintf(stderr, "[rollback] WOTM_ROLLBACK needs a network match (WOTM_NET): off\n");
                return;
            }
            if (g_matchMode && g_matchPlayers >= 3)   // wotm_modes4.inc keeps the modes' counters (hits, continues, wins, scores) in host state no snapshot holds
            {
                std::fprintf(stderr, "[rollback] off with a game mode (WOTM_MODE=%d): today's lockstep\n", g_matchMode);
                return;
            }
            g_cap = cap;
            if (const char *w = std::getenv("WOTM_ROLLBACK_WINDOW"); w && *w)
                g_fixedWindow = std::clamp(std::atoi(w), 0, static_cast<int>(g_cap));
            if (const char *m = std::getenv("WOTM_ROLLBACK_MISPREDICT"); m && std::atoi(m) > 0)
            {
                g_mispredict = std::atoi(m) == 2 ? 2 : 1;
                std::fprintf(stderr, "[rollback] WOTM_ROLLBACK_MISPREDICT: every prediction is wrong (%s)\n",
                             g_mispredict == 2 ? "the left stick" : "a button");
            }
            if (const char *l = std::getenv("WOTM_ROLLBACK_LOG"); l && *l)
            {
                char *end = nullptr;
                g_logFrom = static_cast<uint32_t>(std::strtoul(l, &end, 10));
                g_logTo = *end == ',' ? static_cast<uint32_t>(std::strtoul(end + 1, nullptr, 10)) : g_logFrom;
            }
            if (const char *d = std::getenv("WOTM_ROLLBACK_DEFER"); d && *d)
                g_defer = static_cast<uint32_t>(std::clamp(std::atoi(d), 1, 3));
            // the states it keeps (the cap + 1 + g_defer slots: a correction that waits k frames goes back k - 1 frames further; and the
            // timing one), each the guest RAM in use and the host pieces: a device short of memory gets a smaller cap, or none, and each
            // state's room is taken now, so no save allocates mid-fight (a failed wasm allocation aborts the game; with memory growth a
            // failed malloc returns null, which the count sees)
            const uint32_t states = wotm_net::blocksThatFit(g_cap + 2u + g_defer, kStateBytes, [](size_t n) { return std::malloc(n); },
                                                            [](void *p) { std::free(p); });
            if (const uint32_t fits = wotm_net::capThatFits(g_cap, states, g_defer); fits < g_cap)
            {
                std::fprintf(stderr, "[rollback] room for %u state(s) of %zu MB: cap %u -> %u%s\n", states, kStateBytes >> 20, g_cap, fits,
                             fits ? "" : ", off");
                g_cap = fits;
                if (g_cap == 0)
                    return;
                g_fixedWindow = std::min(g_fixedWindow, static_cast<int>(g_cap));
            }
            g_slots.resize(g_cap + 1u + g_defer);
            g_slotFrame.assign(g_cap + 1u + g_defer, kNone);
            g_live.paged.reserve(kStateBytes);
            g_live.bytes.reserve(kStatePieceBytes);
            for (rb::Snapshot &s : g_slots)
            {
                s.paged.reserve(kStateBytes);
                s.bytes.reserve(kStatePieceBytes);
            }
            std::fprintf(stderr, "[rollback] on: up to %u frame(s) past the newest confirmed input%s; a wrong stick waits %u frame(s)\n",
                         g_cap, g_fixedWindow >= 0 ? (", fixed at " + std::to_string(g_fixedWindow)).c_str() : "", g_defer);
        }

        // a stage load: nothing before it can be rolled back, and the new match's frames are hashed from frame 0
        void barrier()
        {
            if (on())   // the next stage's fight builds its pieces on the context its rtMain runs on
                g_state = rb::State{};
            g_predicted.clear();
            g_deferSince = kNone;
            std::fill(g_slotFrame.begin(), g_slotFrame.end(), kNone);
            g_redo = g_resume = false;
            g_hashed = kNone;
            g_skipSamples = 0;
            g_measured = 0;
            startWindow();
            g_overrun.clear();
            g_frameValid = false;
        }
    }

    bool on() { return hybrid::on(); }
    uint32_t window() { return hybrid::on() && !hybrid::g_lockstep ? hybrid::g_window : 0u; }

    // a frame that is final (every input up to it arrived and every prediction before it was checked) and went into the desync hash:
    // no rollback can go back before it
    bool isFinal(uint32_t frame) { return hybrid::on() && hybrid::g_hashed != hybrid::kNone && frame <= hybrid::g_hashed; }

    // a late joiner restored the room's state of `frame` (wotm_dropin.inc): the states kept and the predictions made before it are of
    // another history, and the desync hash goes on from that frame
    void droppedIn(uint32_t frame)
    {
        if (!hybrid::on())
            return;
        hybrid::g_predicted.clear();
        hybrid::g_deferSince = hybrid::kNone;
        std::fill(hybrid::g_slotFrame.begin(), hybrid::g_slotFrame.end(), hybrid::kNone);
        g_redo = hybrid::g_resume = false;
        hybrid::g_skipSamples = 0;
        hybrid::g_hashed = frame ? frame - 1u : hybrid::kNone;
        hybrid::g_frameValid = false;
    }

    // the input a frame runs with: the player's when it has arrived, else a prediction (the newest that arrived), recorded for the check.
    // A frame that already ran on a prediction keeps it for its later pad reads, even when the real input arrives in between: the check
    // compares the recorded prediction, so the frame must not mix it with another input
    wotm_net::PadState input(int controller, uint32_t frame)
    {
        wotm_net::PadState s;
        if (hybrid::g_predicted.used(frame, controller, s) || wotm_sync::g_net->arrived(controller, frame, s))
            return s;
        s = wotm_sync::g_net->prediction(controller, frame);   // on the server clock this PC's own seat is a prediction too: its proposal
        if (hybrid::g_mispredict == 1)
            s.buttons ^= 0x0001u;   // L2 (active low): pressed or released the other way
        else if (hybrid::g_mispredict == 2)
            s.lx ^= 0x01u;          // the left stick a step off: a correction that may wait (WOTM_ROLLBACK_DEFER)
        hybrid::g_predicted.predicted(frame, controller, s);
        return s;
    }

    // The entry of timerWaitForMinUpdateRate, before anything else: true when this boundary resumes a restored state (the hook goes
    // straight to the game's function). Ends a redo back at the present; at the present, corrects the wrong predictions (which restores and
    // returns true); outside rtMain it is a lockstep point.
    bool resume(uint8_t *rdram, R5900Context *ctx)
    {
        if (!hybrid::on() || !wotm_sync::g_levelLoaded)
            return false;
        if (hybrid::g_resume)
        {
            hybrid::g_resume = false;
            return true;
        }
        const uint32_t frame = wotm_sync::g_index;
        hybrid::g_lockstep = GPR_U32(ctx, 31) - kFightLoop >= kFightLoopSize;
        if (g_redo && frame < g_presentFrame && !hybrid::g_lockstep)
        {
            wotmCaptureDrop();   // a hidden redone frame: what its hooks queued is never drawn
            return false;
        }
        const bool redone = g_redo;
        hybrid::backAtPresent();
        // the boundary on another guest thread's context (in the fight loop or outside it): the states kept so far hold the old one (the
        // "CPU context" piece points at the context it was built with) and can't come back, so every input up to now is checked here (a
        // lockstep point) and none is restored; they still give the desync hash the final frames it hasn't taken yet
        const bool otherContext = g_state.size() != 0 && ctx != g_ctx;
        if (otherContext)
        {
            std::fprintf(stderr, "[rollback] the boundary runs on another guest thread's context before frame %u: lockstep point\n", frame);
            hybrid::g_lockstep = true;
        }
        if (!hybrid::g_lockstep && g_state.size() == 0)
        {
            g_ctx = ctx;
            addPieces(rdram, ctx);
        }
        if (hybrid::g_lockstep)
            hybrid::waitThrough(frame);
        else if (redone)
            return false;   // one rollback per frame: the next boundary checks what arrived during this redo
        if (otherContext)
        {
            if (hybrid::firstWrong() != hybrid::kNone)
                wotm_sync::netFail("rollback: a boundary on another guest thread found a wrong prediction (a bug: please report it)");
            else if (GPR_U32(ctx, 31) - kFightLoop < kFightLoopSize)
            {   // rtMain's loop runs on this context now: the states kept from here on are this context's
                g_ctx = ctx;
                g_state = rb::State{};
                addPieces(rdram, ctx);
            }
            return false;
        }
        return hybrid::correct(frame, hybrid::g_lockstep);   // restored: the hook goes straight on from the restored boundary
    }

    // A dialog loop's frame boundary (wotm_overrides.cpp syncVTapped, before wotm_sync::frame): a lockstep point. True when it restored a
    // fight frame: the hook returns without calling sceGsSyncV, the recompiled callers unwind and the EE resumes at the restored pc (the
    // entry of timerWaitForMinUpdateRate, where resume() goes straight on)
    bool lockstepBoundary(uint8_t *rdram, R5900Context *ctx)
    {
        (void)rdram;
        if (!hybrid::on())
        {
            barrier("dialog loop");
            return false;
        }
        if (!wotm_sync::g_levelLoaded)
            return false;
        hybrid::g_lockstep = true;
        hybrid::backAtPresent();
        hybrid::waitThrough(wotm_sync::g_index);
        // the kept states are rtMain's thread's: a dialog on another guest thread can't unwind into them
        if (ctx != g_ctx)
        {
            if (hybrid::firstWrong() != hybrid::kNone)
                wotm_sync::netFail("rollback: a dialog on another guest thread found a wrong prediction (a bug: please report it)");
            return false;
        }
        // restored: the unwind reaches the entry of timerWaitForMinUpdateRate, where resume() goes straight on
        hybrid::g_resume = hybrid::correct(wotm_sync::g_index, true);
        if (hybrid::g_resume)
            std::fprintf(stderr, "[rollback] dialog frame %u: back to frame %u through the unwind\n", g_presentFrame, hybrid::g_redoFrom);
        return hybrid::g_resume;
    }

    // a sample the next present boundary skips (a redo that ended early at a dialog gave back its frames)
    bool skipSample()
    {
        if (hybrid::g_skipSamples == 0u)
            return false;
        --hybrid::g_skipSamples;
        return true;
    }

    // wotm_sync::frame, right after the frame's index advanced (`index`: the frame that just ended; the state now is the one a slot keeps):
    // keeps the state when a rollback could need it and puts the final frames into the desync hash; at the present, waits for the inputs
    // the next frame needs (all of them at a lockstep point, else up to g_window frames fewer)
    void netFrame(uint8_t *rdram, uint32_t index, bool redo)
    {
        using namespace hybrid;
        wotm_net::MatchClient &net = *wotm_sync::g_net;
        // a rollback may come back to this state: the next frame runs on a prediction, or this one did and isn't final yet (in a redo too:
        // a redone frame whose inputs have all arrived is final at once)
        double savedMs = 0.0;
        if (!g_lockstep && g_state.size() != 0 && (net.firstMissing() <= index + 1u || g_predicted.oldest() <= index))
            savedMs = save(index);
        // final: every input up to it arrived (frame 0 is always complete: the first frames are neutral) and no prediction is left unchecked
        const uint32_t first = net.firstMissing(), oldest = g_predicted.oldest();
        const uint32_t finalUpTo = std::min({first == 0u ? 0u : first - 1u, oldest == 0u ? 0u : oldest - 1u, index});
        wotm::memhash::Ranges liveRanges;   // filled only when the live frame is hashed (not on every call, redos included)
        for (uint32_t f = g_hashed == kNone ? 0u : g_hashed + 1u; f <= finalUpTo; ++f)
        {
            // the live RAM, or the kept state's (the guest RAM is a snapshot's first piece; a paged one also has the RAM above it in use)
            wotm::memhash::Ram ram;
            if (f == index)
            {
                liveRanges = ramRanges();
                ram = {rdram, &liveRanges, false};
            }
            else if (g_slotFrame[slot(f)] == f)
            {
                const rb::Snapshot &s = g_slots[slot(f)];
                ram = s.paged.empty() ? wotm::memhash::Ram{s.bytes.data(), nullptr, false} : wotm::memhash::Ram{s.paged.data(), &s.pagedRanges, true};
            }
            if (!ram.data)
                return wotm_sync::netFail("rollback: frame " + std::to_string(f) + " is final but its state was not kept (a bug: please report it)");
            if (logged(f))
                std::fprintf(stderr, "[rollback] frame %u final at frame %u%s, hashed from %s\n", f, index, redo ? " (redo)" : "",
                             f == index ? "the live RAM" : "its slot");
            wotm_sync::stateHash(ram, f);
            wotm_sync::netHash(ram, f);
            wotm_sync::recordInputs(f);
            if (!(g_lockstep && f == index))   // a dialog frame (pause, round end): inputs there don't move the window
                countChange(f);
            g_hashed = f;
        }
        if (redo)
            return;
        if (!g_lockstep && g_state.size() != 0)
            measure();
#ifdef __EMSCRIPTEN__
        wotmWebRollbackStats(g_window, g_allRollbacks, g_allRedone, g_allRedoMs, g_allSaves, g_allSaveMs);
#endif
        const uint32_t next = wotm_sync::g_index, ahead = g_lockstep ? 0u : g_window;
        if (next >= ahead)
            waitThrough(next - ahead);
        if (g_fixedWindow >= 0 && g_window != static_cast<uint32_t>(g_fixedWindow))
            declare(static_cast<uint32_t>(g_fixedWindow));
        g_lockstep = false;
        g_frameBegin = clk::now();
        g_frameValid = true;
        g_rolledBack = false;
        g_frameSaveMs = savedMs;
    }

    // after the pacing wait of a present rtMain frame (boundary): its played cost, without the wait. Its whole cost (the state kept at its
    // start, and a rollback's restore and redone frames) goes to the over-run watch: frames that keep running past their length bring the
    // window down a frame at once (WOTM_ROLLBACK_WINDOW fixes it)
    void played()
    {
        using namespace hybrid;
        if (!hybrid::on() || !g_frameValid || g_lockstep || g_redo)
            return;
        const double cost = ms(g_frameBegin, clk::now()) - g_paceWaitMs;
        if (!g_rolledBack)
            g_played.push_back(cost);
        if (g_fixedWindow >= 0 || g_window == 0u)
            return;
        if (g_overrun.add(g_frameSaveMs + cost, frameMs()))
        {
            std::fprintf(stderr, "[rollback] the last %u frames ran past the frame on average at frame %u: the window comes down\n",
                         wotm_net::OverrunWatch::kFrames, wotm_sync::g_index);
            declare(g_chooser.update(g_window - 1u));
        }
    }
}
