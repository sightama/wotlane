// ABOUTME: Unit tests for the pure parts of the native layer (no game, no window): frame interpolation from wotm_interp.hpp (matrices,
// ABOUTME: camera, cuts, projection), the settings profile for network matches, the mod digest, the map creator's stagemap and lock-on target cycling, the input latency stages. Build and run: tools\test_native.bat
#include "wotm_interp.hpp"
#include "wotm_matchresult.hpp"
#include "wotm_voicepos.hpp"
#include "wotm_settings.hpp"
#include "wotm_snd.hpp"
#include "wotm_snd_web.hpp"
#include "wotm_rollback.hpp"
#include "wotm_dropin.hpp"
#include "wotm_seats.hpp"
#include "wotm_windowfit.hpp"
#include "wotm_discchunks.hpp"
#include "wotm_savemirror.hpp"
#include "wotm_personalpause.hpp"
#include "wotm_pauseview.hpp"
#include "wotm_mods.hpp"
#include "wotm_disc.hpp"
#include "wotm_texindex.hpp"
#include "wotm_custommoves.hpp"
#include "wotm_firecolor.hpp"
#include "wotm_mecha.hpp"
#include "wotm_training.h"
#include "wotm_detmath.hpp"
#include "wotm_freecam.h"
#include "wotm_glsl.hpp"
#include "wotm_fightbook.hpp"
#include "wotm_lockon.hpp"
#include "keyboard_layout4_cases.h"
#include "web_after_first_frame.h"
#include "wotm_hudedge.hpp"
#include "wotm_chasecam.hpp"
#include "wotm_orbitturn.hpp"
#include "wotm_orbitahead.hpp"
#include "wotm_bsp.hpp"
#include "wotm_pace.hpp"
#include "wotm_lazydevice.hpp"
#include "wotm_pad_clock.hpp"
#include "wotm_keylatch.hpp"
#include "wotm_latency.hpp"
#include "wotm_framephase.hpp"
#include "wotm_present_speedup.hpp"
#include "wotm_trig_goldens.hpp"
#include "net/wotm_modifiers.hpp"
#include "wotm_bigfight.hpp"
#include "wotm_bigmap.hpp"
#include "wotm_fileview.hpp"
#include "wotm_padports.hpp"
#include "wotm_netstatus.h"
#include "wotm_tint.hpp"
#include "wotm_creator.hpp"
#include "wotm_stagemap.hpp"
#include "wotm_levelpatch.hpp"
#include "wotm_levelsig.hpp"
#include "wotm_levelreload.hpp"
#include "runtime/wotm_stages.h"
#include "wotm_zip.hpp"
#include "wotm_memhash.hpp"
#include "wotm_guestmem.hpp"
#include "wotm_mapedit.hpp"
#include "wotm_mouse.hpp"
#include "wotm_scenestream.hpp"
#include "wotm_soundstream.hpp"
#include "wotm_ordered_worker.hpp"
#include "wotm_parallel.hpp"
#include "wotm_aoi.hpp"
#include "wotm_matchstage.hpp"
#include "wotm_mapedit_live.h"
#include "net/wotm_camsettings.hpp"
#include "net/wotm_inputfile.hpp"
#include "net/wotm_confighash.hpp"
#include "wotm_dust.hpp"
#include "wotm_gpumesh.hpp"
#include "wotm_frameshots.hpp"
#include "wotm_shadowkey.hpp"
#include "wotm_flare_gpu.hpp"
#include "wotm_part_gpu.hpp"
#include "wotm_shadowpkt.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cfenv>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <functional>
#include <atomic>
#include <thread>
#include <iterator>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <vector>
#if defined(_MSC_VER)   // the SSE intrinsics, the way the runtime's ps2_runtime_macros.h includes them
#include <intrin.h>
#elif defined(USE_SSE2NEON)
#include "sse2neon.h"
#else
#include <immintrin.h>
#endif
#ifdef _MSC_VER
#include <io.h>
#else
#include <unistd.h>
#endif
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
#include <csignal>
#include <sys/wait.h>
#endif

namespace
{
    int g_failures = 0, g_checks = 0;

#define CHECK(expr)                                                                                                                  \
    do                                                                                                                               \
    {                                                                                                                                \
        ++g_checks;                                                                                                                  \
        if (!(expr))                                                                                                                 \
        {                                                                                                                            \
            ++g_failures;                                                                                                            \
            std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #expr);                                                          \
        }                                                                                                                            \
    } while (0)

    struct Test
    {
        const char *name;
        std::function<void()> run;
    };
    std::vector<Test> &tests()
    {
        static std::vector<Test> t;
        return t;
    }
    struct Register
    {
        Register(const char *name, std::function<void()> run) { tests().push_back({name, std::move(run)}); }
    };
#define TEST(name)                                                                                                                   \
    void name();                                                                                                                     \
    Register reg_##name(#name, name);                                                                                                \
    void name()

    namespace ip = wotm::interp;
    using wotm::GameCamera;
    using wotm::M4;

    bool near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps * std::max(1.f, std::fabs(b)); }

    // A digest that must be the same on every machine: printed only when it differs, with the value it should have
    bool digestIs(const char *what, uint64_t got, uint64_t want)
    {
        if (got != want)
            std::printf("  %s digest %016llx, want %016llx\n", what, static_cast<unsigned long long>(got), static_cast<unsigned long long>(want));
        return got == want;
    }

    // What the code under test writes to stderr (the mods registry's [mods] and [stages] lines) while it lives, so the test asserts
    // those lines instead of letting them into the test output
    class StderrCapture
    {
      public:
        StderrCapture()
        {
            std::fflush(stderr);
            m_file = std::tmpfile();
            m_saved = dupFd(fdOf(stderr));
            if (m_file && m_saved >= 0)
                dup2Fd(fdOf(m_file), fdOf(stderr));
        }
        ~StderrCapture() { restore(); }
        // everything written so far; stderr goes back to the test output
        std::string take()
        {
            restore();
            std::string text;
            if (!m_file)
                return text;
            std::rewind(m_file);
            char buf[4096];
            for (size_t n; (n = std::fread(buf, 1, sizeof buf, m_file)) > 0;)
                text.append(buf, n);
            std::fclose(m_file);
            m_file = nullptr;
            return text;
        }

      private:
        void restore()
        {
            if (m_saved < 0)
                return;
            std::fflush(stderr);
            dup2Fd(m_saved, fdOf(stderr));
            closeFd(m_saved);
            m_saved = -1;
        }
#ifdef _MSC_VER
        static int fdOf(FILE *f) { return _fileno(f); }
        static int dupFd(int fd) { return _dup(fd); }
        static int dup2Fd(int from, int to) { return _dup2(from, to); }
        static void closeFd(int fd) { _close(fd); }
#else
        static int fdOf(FILE *f) { return fileno(f); }
        static int dupFd(int fd) { return dup(fd); }
        static int dup2Fd(int from, int to) { return dup2(from, to); }
        static void closeFd(int fd) { close(fd); }
#endif
        FILE *m_file = nullptr;
        int m_saved = -1;
    };

    // rotation around Z (row vectors: row 0 = image of the X axis), per-row scale and translation
    M4 rotZ(float deg, float sx = 1.f, float sy = 1.f, float sz = 1.f, float tx = 0.f, float ty = 0.f, float tz = 0.f)
    {
        const float a = deg * 3.14159265f / 180.f, c = std::cos(a), s = std::sin(a);
        M4 m = wotm::ident();
        m.m[0][0] = c * sx, m.m[0][1] = s * sx;
        m.m[1][0] = -s * sy, m.m[1][1] = c * sy;
        m.m[2][2] = sz;
        m.m[3][0] = tx, m.m[3][1] = ty, m.m[3][2] = tz;
        return m;
    }

    float rowLen(const M4 &m, int r) { return std::sqrt(m.m[r][0] * m.m[r][0] + m.m[r][1] * m.m[r][1] + m.m[r][2] * m.m[r][2]); }

    float det3(const M4 &m)
    {
        return m.m[0][0] * (m.m[1][1] * m.m[2][2] - m.m[1][2] * m.m[2][1]) - m.m[0][1] * (m.m[1][0] * m.m[2][2] - m.m[1][2] * m.m[2][0]) +
               m.m[0][2] * (m.m[1][0] * m.m[2][1] - m.m[1][1] * m.m[2][0]);
    }

    M4 mulM4(const M4 &a, const M4 &b)   // a first, then b (like wotm::mul in wotm_native.hpp, which pulls in raylib)
    {
        M4 r{};
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 4; ++j)
                for (int k = 0; k < 4; ++k)
                    r.m[i][j] += a.m[i][k] * b.m[k][j];
        return r;
    }

    bool sameM4(const M4 &a, const M4 &b, float eps)
    {
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 4; ++j)
                if (!near(a.m[i][j], b.m[i][j], eps))
                    return false;
        return true;
    }

    TEST(lerp_ends_are_the_inputs)
    {
        const M4 a = rotZ(10.f, 1.f, 1.f, 1.f, 5.f, 6.f, 7.f), b = rotZ(70.f, 1.f, 1.f, 1.f, 8.f, 9.f, 10.f);
        CHECK(sameM4(ip::lerpM4(a, b, 0.f), a, 1e-4f));
        CHECK(sameM4(ip::lerpM4(a, b, 1.f), b, 1e-4f));
    }

    TEST(lerp_rotates_without_shrinking)
    {
        const M4 r = ip::lerpM4(rotZ(0.f), rotZ(90.f), 0.5f), want = rotZ(45.f);
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                CHECK(near(r.m[i][j], want.m[i][j], 1e-3f));
        CHECK(near(rowLen(r, 0), 1.f) && near(rowLen(r, 1), 1.f));   // a per-component lerp would give 0.707
    }

    TEST(lerp_keeps_per_row_scale_and_translation)
    {
        const M4 r = ip::lerpM4(rotZ(0.f, 2.f, 1.f, 3.f), rotZ(60.f, 4.f, 1.f, 3.f, 10.f, -20.f, 4.f), 0.5f);
        CHECK(near(rowLen(r, 0), 3.f, 1e-3f) && near(rowLen(r, 1), 1.f, 1e-3f) && near(rowLen(r, 2), 3.f, 1e-3f));
        CHECK(near(r.m[3][0], 5.f) && near(r.m[3][1], -10.f) && near(r.m[3][2], 2.f) && near(r.m[3][3], 1.f));
        CHECK(near(std::atan2(r.m[0][1], r.m[0][0]) * 180.f / 3.14159265f, 30.f, 1e-3f));
    }

    TEST(lerp_keeps_mirrored_matrices_mirrored)
    {
        const M4 r = ip::lerpM4(rotZ(0.f, -1.f), rotZ(40.f, -1.f), 0.5f);   // both mirrored in X
        CHECK(det3(r) < 0.f);
        CHECK(near(rowLen(r, 0), 1.f, 1e-3f) && near(rowLen(r, 1), 1.f, 1e-3f));
    }

    TEST(lerp_falls_back_to_components_on_shear)
    {
        M4 b = rotZ(0.f);
        b.m[1][0] = 0.8f;   // row 1 is not perpendicular to row 0
        const M4 r = ip::lerpM4(rotZ(0.f), b, 0.5f);
        CHECK(near(r.m[1][0], 0.4f) && near(r.m[0][0], 1.f) && near(r.m[1][1], 1.f));
    }

    TEST(slerp_takes_the_short_way)
    {
        const ip::Quat a{1.f, 0.f, 0.f, 0.f}, b{-0.9999f, 0.f, 0.f, 0.0141f};   // almost the same rotation, opposite sign
        CHECK(std::fabs(ip::slerp(a, b, 0.5f).w) > 0.999f);
    }

    GameCamera cam(float x, float y, float z, float yawDeg, float fovy = 60.f)
    {
        GameCamera c;
        const float a = yawDeg * 3.14159265f / 180.f;
        c.ok = true;
        c.pos[0] = x, c.pos[1] = y, c.pos[2] = z;
        c.fwd[0] = std::cos(a), c.fwd[1] = std::sin(a), c.fwd[2] = 0.f;
        c.up[0] = 0.f, c.up[1] = 0.f, c.up[2] = 1.f;
        c.fovy = fovy;
        return c;
    }

    TEST(camera_lerp_moves_turns_and_zooms)
    {
        const GameCamera r = ip::lerpCamera(cam(0, 0, 0, 0, 60.f), cam(10, 0, 2, 30, 70.f), 0.5f);
        CHECK(near(r.pos[0], 5.f) && near(r.pos[2], 1.f) && near(r.fovy, 65.f));
        CHECK(near(std::atan2(r.fwd[1], r.fwd[0]) * 180.f / 3.14159265f, 15.f, 1e-3f));
        CHECK(near(r.fwd[0] * r.fwd[0] + r.fwd[1] * r.fwd[1] + r.fwd[2] * r.fwd[2], 1.f));
    }

    // A HUD element (the health bar's fill, scaled by the health) goes to the blended camera as Scene::showBlend does it: the newest
    // frame's matrix, rebased from its camera to the blended one. The older frame's HUD is not an input, so a previous health
    // value cannot be presented, and the bar keeps its pose and size relative to the camera at every blend point
    TEST(hud_blend_keeps_the_newest_health_and_its_place_on_screen)
    {
        const GameCamera a = cam(0, 0, 5, 0), b = cam(40, 10, 8, 20);
        const M4 invB = ip::rigidInverse(ip::cameraToWorld(b));
        for (const float health : {1.0f, 0.4f, 0.05f})
        {
            M4 bar = wotm::ident();   // placed in front of camera B, x scaled by the health fraction
            bar.m[0][0] = health * 30.f, bar.m[1][1] = 4.f, bar.m[2][2] = 1.f;
            bar.m[3][0] = 12.f, bar.m[3][1] = 3.f, bar.m[3][2] = 60.f;
            const M4 inWorldB = mulM4(bar, ip::cameraToWorld(b));
            for (const float alpha : {0.f, 0.25f, 0.5f, 0.99f, 1.f})
            {
                const GameCamera c = ip::lerpCamera(a, b, alpha);
                const M4 shown = mulM4(mulM4(inWorldB, invB), ip::cameraToWorld(c));
                CHECK(sameM4(mulM4(shown, ip::rigidInverse(ip::cameraToWorld(c))), bar, 1e-2f));   // same place on screen
                float len = 0.f;
                for (int k = 0; k < 3; ++k) len += shown.m[0][k] * shown.m[0][k];
                CHECK(near(std::sqrt(len), health * 30.f, 1e-2f));   // the bar's length is the newest health's
            }
            CHECK(sameM4(mulM4(mulM4(inWorldB, invB), ip::cameraToWorld(ip::lerpCamera(a, b, 1.f))), inWorldB, 1e-2f));
        }
    }

    // Blending is wanted with the option on and the present above 60 Hz (or up to 60 with the game at 30), unless the present is
    // suspended or collects itself (replay); never in a network match, where the game frame it shows late is input latency
    TEST(interp_wanted_only_offline)
    {
        CHECK(ip::wanted(true, 144, false, false, false, false));
        CHECK(ip::wanted(true, 60, true, false, false, false));     // the game at 30 on a 60 Hz screen
        CHECK(!ip::wanted(true, 60, false, false, false, false));   // the game at 60 on a 60 Hz screen: nothing to blend
        CHECK(!ip::wanted(false, 144, false, false, false, false));
        CHECK(!ip::wanted(true, 144, false, true, false, false));   // suspended
        CHECK(!ip::wanted(true, 144, false, false, true, false));   // replay
        CHECK(!ip::wanted(true, 144, false, false, false, true));   // network match
        CHECK(!ip::wanted(true, 60, true, false, false, true));
    }

    // A check run (WOTM_BACKGROUND set) never captures the real cursor: a person may be using the computer, and the checks steer the
    // camera with WOTM_ORBITMOUSE, not the mouse. WOTM_MOUSECAM=0 turns capture off too.
    TEST(cursor_capture_never_in_background_runs)
    {
        namespace ms = wotm::mouse;
        CHECK(ms::mayCaptureCursor(nullptr, nullptr));
        CHECK(ms::mayCaptureCursor("", nullptr));
        CHECK(ms::mayCaptureCursor("0", "1"));
        CHECK(!ms::mayCaptureCursor("1", nullptr));
        CHECK(!ms::mayCaptureCursor("2", nullptr));
        CHECK(!ms::mayCaptureCursor(nullptr, "0"));
        CHECK(!ms::mayCaptureCursor("1", "1"));
        CHECK(!ms::mayCaptureCursor("0", "0"));
    }

    // PS2X_PAD scripts count seconds from the first pad read: the browser's GetTime() is a wall-clock time (about 1.8e9 s), so
    // a script step at 1 s would never come up if it were compared to it directly
    TEST(pad_script_clock_starts_at_the_first_reading)
    {
        wotm::padclock::SinceFirstCall clock;
        CHECK(clock.seconds(1794790626.9) == 0.0);
        CHECK(clock.seconds(1794790628.4) > 1.49 && clock.seconds(1794790628.4) < 1.51);
    }

    TEST(pad_script_clock_keeps_counting_from_a_small_raw_time)
    {
        wotm::padclock::SinceFirstCall clock;
        CHECK(clock.seconds(3.0) == 0.0);
        CHECK(clock.seconds(5.5) == 2.5);
    }

    // Online, the game samples this PC's pad once per frame and may then wait a second or more for the network; the pad is polled during
    // the wait (wotm_sync.inc netWaitFrame) so a press that came and went in it still reaches a sample. Buttons are active low, as the
    // pad's. `pressed(b)`: only b down
    constexpr uint16_t kTapNone = 0xFFFF, kTapUp = 0x0010, kTapDown = 0x0040, kTapCross = 0x4000;
    uint16_t pressed(uint16_t b) { return static_cast<uint16_t>(~b); }

    // a tap during a wait reaches the next sample, then a sample without it
    TEST(pad_tap_during_a_wait_reaches_the_next_sample_once)
    {
        wotm::keylatch::Taps taps;
        taps.poll(pressed(kTapDown), 0.0);
        taps.poll(kTapNone, 10.0);
        CHECK(taps.sample(kTapNone, 20.0) == pressed(kTapDown));
        CHECK(taps.sample(kTapNone, 36.0) == kTapNone);
        CHECK(taps.sample(kTapNone, 52.0) == kTapNone);
    }

    // taps in one wait reach the samples one at a time and in order, each followed by a sample without it (DOWN, DOWN moves a menu two
    // rows; UP then X moves, then confirms)
    TEST(pad_taps_in_one_wait_reach_the_samples_one_by_one_in_order)
    {
        wotm::keylatch::Taps taps;
        double t = 0.0;
        for (uint16_t b : {kTapDown, kTapNone, kTapDown, kTapNone, kTapUp, kTapNone, kTapCross, kTapNone})
            taps.poll(b == kTapNone ? kTapNone : pressed(b), t += 10.0);
        for (uint16_t want : {kTapDown, kTapNone, kTapDown, kTapNone, kTapUp, kTapNone, kTapCross, kTapNone, kTapNone})
            CHECK(taps.sample(kTapNone, t += 16.0) == (want == kTapNone ? kTapNone : pressed(want)));
    }

    // a button held through the samples is one press: no release is made up in the middle of it
    TEST(pad_button_held_through_the_samples_stays_one_press)
    {
        wotm::keylatch::Taps taps;
        taps.poll(pressed(kTapCross), 0.0);
        CHECK(taps.sample(pressed(kTapCross), 16.0) == pressed(kTapCross));
        CHECK(taps.sample(pressed(kTapCross), 32.0) == pressed(kTapCross));
        CHECK(taps.sample(kTapNone, 48.0) == kTapNone);
        CHECK(taps.sample(kTapNone, 64.0) == kTapNone);
    }

    // DOWN tapped, then DOWN pressed again and still held at the sample: two presses, with a release between them
    TEST(pad_tap_then_hold_of_the_same_button_is_two_presses)
    {
        wotm::keylatch::Taps taps;
        taps.poll(pressed(kTapDown), 0.0);
        taps.poll(kTapNone, 250.0);
        taps.poll(pressed(kTapDown), 700.0);
        CHECK(taps.sample(pressed(kTapDown), 750.0) == pressed(kTapDown));
        CHECK(taps.sample(pressed(kTapDown), 766.0) == kTapNone);
        CHECK(taps.sample(pressed(kTapDown), 782.0) == pressed(kTapDown));
        CHECK(taps.sample(pressed(kTapDown), 798.0) == pressed(kTapDown));
    }

    // DOWN tapped, then X pressed and still held at the sample: DOWN first, X after it and only once
    TEST(pad_tap_then_hold_of_another_button_keeps_their_order)
    {
        wotm::keylatch::Taps taps;
        taps.poll(pressed(kTapDown), 0.0);
        taps.poll(kTapNone, 16.0);
        taps.poll(pressed(kTapCross), 100.0);
        CHECK(taps.sample(pressed(kTapCross), 110.0) == pressed(kTapDown));
        CHECK(taps.sample(pressed(kTapCross), 126.0) == kTapNone);
        CHECK(taps.sample(pressed(kTapCross), 142.0) == pressed(kTapCross));
        CHECK(taps.sample(pressed(kTapCross), 158.0) == pressed(kTapCross));
        CHECK(taps.sample(kTapNone, 174.0) == kTapNone);
        CHECK(taps.sample(kTapNone, 190.0) == kTapNone);
    }

    // UP held through the samples and let go during a wait, X tapped in the same wait: a sample with nothing down comes between them.
    // The game's menus take one press per player until a frame where no button is down (inputGetInput's latch, cleared by inputUpdate),
    // so UP running straight into X made the confirmation miss X (#334)
    TEST(pad_tap_after_a_hold_released_in_the_wait_comes_after_a_sample_with_nothing_down)
    {
        wotm::keylatch::Taps taps;
        CHECK(taps.sample(pressed(kTapUp), 0.0) == pressed(kTapUp));
        CHECK(taps.sample(pressed(kTapUp), 16.0) == pressed(kTapUp));
        taps.poll(kTapNone, 40.0);
        taps.poll(pressed(kTapCross), 300.0);
        taps.poll(kTapNone, 500.0);
        CHECK(taps.sample(kTapNone, 700.0) == kTapNone);
        CHECK(taps.sample(kTapNone, 716.0) == pressed(kTapCross));
        CHECK(taps.sample(kTapNone, 732.0) == kTapNone);
    }

    // UP let go during a wait (seen by its poll) and X pressed only as the wait ends (first seen by the sample): a sample with nothing
    // down still comes first, as the release really came before X
    TEST(pad_press_at_the_end_of_a_wait_after_a_release_in_it_comes_after_a_sample_with_nothing_down)
    {
        wotm::keylatch::Taps taps;
        CHECK(taps.sample(pressed(kTapUp), 0.0) == pressed(kTapUp));
        CHECK(taps.sample(pressed(kTapUp), 16.0) == pressed(kTapUp));
        taps.poll(kTapNone, 40.0);
        CHECK(taps.sample(pressed(kTapCross), 700.0) == kTapNone);
        CHECK(taps.sample(pressed(kTapCross), 716.0) == pressed(kTapCross));
        CHECK(taps.sample(kTapNone, 732.0) == kTapNone);
    }

    // with no wait, a press of X in the same sample that lets go of UP goes out with that sample, as the pad has it (no frame added
    // to live play)
    TEST(pad_live_roll_from_one_button_to_another_is_not_delayed)
    {
        wotm::keylatch::Taps taps;
        CHECK(taps.sample(pressed(kTapUp), 0.0) == pressed(kTapUp));
        CHECK(taps.sample(pressed(kTapCross), 16.0) == pressed(kTapCross));
        CHECK(taps.live());
        CHECK(taps.sample(kTapNone, 32.0) == kTapNone);
    }

    // a button held before the wait (walking, blocking) stays held while a tap of another one goes through
    TEST(pad_tap_during_a_hold_keeps_the_hold)
    {
        const uint16_t down = pressed(kTapDown), both = static_cast<uint16_t>(~(kTapDown | kTapCross));
        wotm::keylatch::Taps taps;
        CHECK(taps.sample(down, 0.0) == down);
        taps.poll(both, 10.0);
        taps.poll(down, 20.0);
        CHECK(taps.sample(down, 30.0) == both);
        CHECK(taps.sample(down, 46.0) == down);
        CHECK(taps.sample(down, 62.0) == down);
    }

    // presses older than any network wait are dropped, and they never keep a newer one out of the queue
    TEST(pad_taps_older_than_the_longest_wait_are_dropped)
    {
        constexpr double kOld = wotm::keylatch::Taps::kMaxAgeMs;
        wotm::keylatch::Taps taps;
        taps.poll(pressed(kTapCross), 0.0);
        taps.poll(kTapNone, 50.0);
        CHECK(taps.sample(kTapNone, kOld + 1.0) == kTapNone);
        double t = 1000.0;
        for (size_t i = 0; i < wotm::keylatch::Taps::kMaxTaps; ++i)
        {
            taps.poll(pressed(kTapUp), t += 10.0);
            taps.poll(kTapNone, t += 10.0);
        }
        t += kOld + 1.0;
        taps.poll(pressed(kTapDown), t);
        taps.poll(kTapNone, t + 10.0);
        CHECK(taps.sample(kTapNone, t + 20.0) == pressed(kTapDown));
    }

    // a new match starts with nothing queued
    TEST(pad_taps_clear_forgets_what_was_queued)
    {
        wotm::keylatch::Taps taps;
        taps.poll(pressed(kTapCross), 0.0);
        taps.poll(kTapNone, 10.0);
        taps.clear();
        CHECK(taps.sample(kTapNone, 20.0) == kTapNone);
    }

    // DOWN held at one sample, released and pressed again during the wait: the next samples show it go up, then down (two presses)
    TEST(pad_press_again_of_a_button_the_last_sample_held_gets_its_release_first)
    {
        wotm::keylatch::Taps taps;
        CHECK(taps.sample(pressed(kTapDown), 0.0) == pressed(kTapDown));
        taps.poll(kTapNone, 50.0);
        taps.poll(pressed(kTapDown), 120.0);
        taps.poll(kTapNone, 180.0);
        CHECK(taps.sample(kTapNone, 250.0) == kTapNone);
        CHECK(taps.sample(kTapNone, 266.0) == pressed(kTapDown));
        CHECK(taps.sample(kTapNone, 282.0) == kTapNone);
    }

    // the latency stats time a late press from when the wait's poll saw it go down; a live press has no such time (the page's own)
    TEST(pad_late_press_carries_the_time_the_poll_saw_it)
    {
        wotm::keylatch::Taps taps;
        taps.poll(pressed(kTapCross), 40.0);
        taps.poll(kTapNone, 50.0);
        CHECK(taps.sample(kTapNone, 100.0) == pressed(kTapCross));
        CHECK(taps.pressAt() == 40.0);
        CHECK(taps.sample(kTapNone, 116.0) == kTapNone);
        CHECK(taps.pressAt() == 0.0);
        CHECK(taps.sample(pressed(kTapUp), 132.0) == pressed(kTapUp));   // pressed and still held at the sample: a live press
        CHECK(taps.pressAt() == 0.0);
    }

    // a sample is the live pad (the page's press time is its own, for the latency stats) only when nothing late shaped it: not while a
    // late press, its release or a held-back press is under way
    TEST(pad_taps_say_when_a_sample_is_the_live_pad)
    {
        wotm::keylatch::Taps taps;
        taps.sample(kTapNone, 0.0);
        CHECK(taps.live());
        taps.poll(pressed(kTapDown), 10.0);
        taps.poll(kTapNone, 20.0);
        taps.poll(pressed(kTapUp), 30.0);
        taps.poll(kTapNone, 40.0);
        taps.sample(kTapNone, 50.0);   // DOWN, late
        CHECK(!taps.live());
        taps.sample(kTapNone, 66.0);   // its release
        CHECK(!taps.live());
        taps.sample(kTapNone, 82.0);   // UP, late
        taps.sample(kTapNone, 98.0);   // its release
        CHECK(!taps.live());
        taps.sample(kTapNone, 114.0);
        CHECK(taps.live());
        CHECK(taps.sample(pressed(kTapCross), 130.0) == pressed(kTapCross));   // pressed and held at the sample: live
        CHECK(taps.live());
    }

    // more presses in one wait than the queue holds: the extra ones join the last queued press (in order behind the others) instead of
    // reaching a sample ahead of them
    TEST(pad_taps_beyond_the_queue_join_its_last_press)
    {
        wotm::keylatch::Taps taps;
        double t = 0.0;
        for (size_t i = 0; i < wotm::keylatch::Taps::kMaxTaps; ++i)
        {
            taps.poll(pressed(kTapUp), t += 10.0);
            taps.poll(kTapNone, t += 10.0);
        }
        taps.poll(pressed(kTapCross), t += 10.0);   // a ninth press, still held at the sample
        for (size_t i = 0; i + 1 < wotm::keylatch::Taps::kMaxTaps; ++i)
        {
            CHECK(taps.sample(pressed(kTapCross), t += 16.0) == pressed(kTapUp));
            CHECK(taps.sample(pressed(kTapCross), t += 16.0) == kTapNone);
        }
        CHECK(taps.sample(pressed(kTapCross), t += 16.0) == pressed(static_cast<uint16_t>(kTapUp | kTapCross)));
    }

    // the pad reads of a network wait see the menu modes the wait began in (the menus refresh them once per frame, and the wait holds the
    // frames back) and leave the wheel's notches to the frame's own reads; outside a wait, the reads see the modes as they are
    TEST(pad_wait_polls_keep_the_menu_modes_and_leave_the_wheel)
    {
        wotm::keylatch::WaitModes w;
        CHECK(w.inMenus(true) && !w.inMenus(false) && w.inGameMenu(true) && w.stepsWheel());
        w.begin(true, false);   // a wait in a menu screen
        CHECK(w.inMenus(false) && !w.inGameMenu(true) && !w.stepsWheel());
        // the wait ends: the modes it began in are stamped again, or the first sample after a long stall would read them lapsed
        const wotm::keylatch::WaitModes::Modes renew = w.end();
        CHECK(renew.menus && !renew.gameMenu);
        CHECK(!w.inMenus(false) && w.inGameMenu(true) && w.stepsWheel());
        w.begin(false, true);   // a wait in the pause (the game's mouse menu)
        CHECK(!w.inMenus(true) && w.inGameMenu(false));
        const wotm::keylatch::WaitModes::Modes renew2 = w.end();
        CHECK(!renew2.menus && renew2.gameMenu);
    }

    // a menu that reads the devices itself (RECOMPILED OPTIONS) takes the presses: drop() forgets the queue but not what is held, so a
    // button still down is no new press afterwards
    TEST(pad_taps_drop_keeps_what_is_held)
    {
        wotm::keylatch::Taps taps;
        taps.poll(pressed(kTapCross), 0.0);
        taps.poll(pressed(static_cast<uint16_t>(kTapCross | kTapUp)), 10.0);
        taps.drop();
        CHECK(taps.sample(pressed(static_cast<uint16_t>(kTapCross | kTapUp)), 20.0) == pressed(static_cast<uint16_t>(kTapCross | kTapUp)));
        CHECK(taps.live());
    }

    // The browser's blending guard (PaceGuard): judged by the present interval actually reached, since the drawing's cost is in
    // the browser's GPU process, out of sight of this thread
    TEST(pace_guard_keeps_blending_while_frames_keep_the_period)
    {
        ip::PaceGuard g;
        double t = 0.0;
        for (int i = 0; i < 600; ++i)
            CHECK(!g.update(t += 1.0 / 120.0, 120, true));
    }

    TEST(pace_guard_suspends_when_frames_come_late_and_retries_later)
    {
        ip::PaceGuard g;
        double t = 0.0;
        bool off = false;
        for (int i = 0; i < 60 && !off; ++i)
            off = g.update(t += 1.0 / 30.0, 120, true);   // blending, but frames at 30
        CHECK(off);
        const double since = t;
        while (g.update(t += 1.0 / 120.0, 120, false) && t - since < 1000.0) {}   // suspended: no blending, frames at 120 again
        CHECK(t - since >= ip::PaceGuard::kFirstRetrySec - 0.01 && t - since < ip::PaceGuard::kFirstRetrySec + 0.1);
        // the retry fails again: the next wait is twice as long
        off = false;
        for (int i = 0; i < 60 && !off; ++i)
            off = g.update(t += 1.0 / 30.0, 120, true);
        CHECK(off);
        const double since2 = t;
        while (g.update(t += 1.0 / 120.0, 120, false) && t - since2 < 1000.0) {}
        CHECK(t - since2 >= 2 * ip::PaceGuard::kFirstRetrySec - 0.01);
    }

    TEST(pace_guard_ignores_one_long_gap)
    {
        ip::PaceGuard g;
        double t = 0.0;
        for (int i = 0; i < 120; ++i) g.update(t += 1.0 / 120.0, 120, true);
        CHECK(!g.update(t += 2.0, 120, true));   // a hidden tab or a stall: one sample, capped
        for (int i = 0; i < 120; ++i) CHECK(!g.update(t += 1.0 / 120.0, 120, true));
    }

    TEST(camera_cuts_are_not_blended)
    {
        CHECK(!ip::cameraCut(cam(0, 0, 0, 0), cam(30, 0, 0, 20)));
        CHECK(ip::cameraCut(cam(0, 0, 0, 0), cam(500, 0, 0, 0)));            // position jump
        CHECK(ip::cameraCut(cam(0, 0, 0, 0), cam(0, 0, 0, 60)));             // sudden turn (dot < 0.7)
        CHECK(ip::cameraCut(cam(0, 0, 0, 0, 60.f), cam(0, 0, 0, 0, 70.f)));  // sudden zoom
        GameCamera bad = cam(0, 0, 0, 0);
        bad.ok = false;
        CHECK(ip::cameraCut(bad, cam(0, 0, 0, 0)));                          // unreadable camera: no blending
    }

    // camera -> world and the rigid inverse: round trip of a point and a direction, and C * inverse = identity
    TEST(camera_to_world_and_back)
    {
        const GameCamera c = cam(100, 50, 10, 25);
        const M4 C = ip::cameraToWorld(c), inv = ip::rigidInverse(C);
        const float p[3] = {130.f, 70.f, 12.f}, d[3] = {0.3f, -0.2f, 0.9f};
        float q[3], back[3];
        ip::toCam(C, p, true, q);
        ip::fromCam(C, q, true, back);
        CHECK(near(back[0], p[0], 1e-3f) && near(back[1], p[1], 1e-3f) && near(back[2], p[2], 1e-3f));
        ip::toCam(C, d, false, q);
        ip::fromCam(C, q, false, back);
        CHECK(near(back[0], d[0], 1e-3f) && near(back[1], d[1], 1e-3f) && near(back[2], d[2], 1e-3f));
        CHECK(sameM4(mulM4(C, inv), wotm::ident(), 1e-4f));
    }

    // projection with the game's focal length: a point straight ahead lands in the center, to the right gives x > 0, above gives
    // y < 0 (lines go down), behind the camera doesn't project; the focal length comes out of the world -> screen matrix
    TEST(project_matches_the_game_focus)
    {
        const GameCamera c = cam(0, 0, 0, 0);
        const M4 C = ip::cameraToWorld(c);
        ip::Focus f;
        float x = 0.f, y = 0.f;
        const float ahead[3] = {100.f, 0.f, 0.f}, right[3] = {100.f, -10.f, 0.f}, up[3] = {100.f, 0.f, 10.f}, behind[3] = {-100.f, 0.f, 0.f};
        CHECK(ip::project(C, f, ahead, x, y) && near(x, 0.f) && near(y, 0.f));
        CHECK(ip::project(C, f, right, x, y) && near(x, 38.4f, 1e-3f));   // right = forward x up: -Y with forward +X and up +Z
        CHECK(ip::project(C, f, up, x, y) && near(y, -18.048f, 1e-3f));
        CHECK(!ip::project(C, f, behind, x, y));
        // rows: 0 = fh*right + c*forward, 1 = -fv*up + c*forward, 3 = forward (the camera above: forward +X, right -Y, up +Z)
        const float M[16] = {2048.f, -384.f, 0.f, 0.f, 2048.f, 0.f, -180.48f, 0.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f};
        ip::Focus g;
        CHECK(ip::focusOf(M, g) && near(g.fh, 384.f, 1e-3f) && near(g.fv, 180.48f, 1e-3f));
    }

    // Gameplay modifiers (net/wotm_modifiers.hpp): the name list the lobby, the launcher and WOTM_MODIFIERS use, in canonical order;
    // turbo's frame shape (2 fields per frame, paced at 1 vsync) and the offline turbo clock
    TEST(modifier_list_parse_and_format)
    {
        namespace md = wotm::modifiers;
        int bits = -1;
        CHECK(md::parse("turbo,jump", bits) && bits == (md::Jump | md::Turbo));
        CHECK(md::format(bits) == "jump,turbo");
        CHECK(md::parse("", bits) && bits == 0 && md::format(0).empty());
        CHECK(md::parse("fast, fast", bits) && bits == md::Fast);
        CHECK(md::parse("jump,fast,turbo", bits) && md::format(bits) == "jump,fast,turbo");
        bits = 7;
        CHECK(!md::parse("moon", bits) && bits == 7);
        CHECK(!md::parse("jump,", bits));
        // the world's rules: Glass (damage taken x3), Grow (power and drawn size by the kill streak), Kills (the fight counts kills
        // and deaths per monster); canonical order after turbo
        CHECK(md::Glass == 8 && md::Grow == 16 && md::Kills == 32 && md::kCount == 6);
        CHECK(md::parse("kills,grow,glass", bits) && bits == (md::Glass | md::Grow | md::Kills));
        CHECK(md::format(bits) == "glass,grow,kills");
        CHECK(md::parse("jump,fast,turbo,glass,grow,kills", bits) && bits == 63 && md::format(bits) == "jump,fast,turbo,glass,grow,kills");
        bits = 5;
        CHECK(!md::parse("glass,grwo", bits) && bits == 5);
        CHECK(md::fieldsPerFrame(1, md::Turbo) == 2 && md::fieldsPerFrame(2, 0) == 2 && md::fieldsPerFrame(1, md::Jump) == 1);
        CHECK(md::vsyncsPerFrame(2, md::Turbo) == 1 && md::vsyncsPerFrame(2, 0) == 2 && md::vsyncsPerFrame(1, md::Turbo) == 1);
        CHECK(md::scaledClock(110u, 100u, 500u, 2u) == 520u);
        CHECK(md::scaledClock(5u, 0xFFFFFFF0u, 0u, 2u) == 42u);   // the host clock wrapped around
    }

    // Glass and Grow (the global world): integer thousandths, so every PC computes the same numbers whatever its floating point.
    // Glass multiplies the damage a monster takes; Grow scales the damage a monster deals by its kill count and the size it is drawn
    // at (capped, with the camera distance following the size)
    TEST(glass_and_grow_factors_are_integer_thousandths)
    {
        namespace md = wotm::modifiers;
        CHECK(md::glassTakenMilli() == 3000);
        CHECK(md::growPowerMilli(0) == 1000 && md::growPowerMilli(1) == 1080 && md::growPowerMilli(10) == 1800);
        CHECK(md::growPowerMilli(-3) == 1000);                          // a negative count is no count
        CHECK(md::growPowerMilli(100000) == md::growPowerMilli(1000));   // the count is capped, no overflow
        CHECK(md::growSizeMilli(0) == 1000 && md::growSizeMilli(4) == 1200 && md::growSizeMilli(10) == 1500);
        CHECK(md::growSizeMilli(11) == 1500 && md::growSizeMilli(100000) == 1500);   // the size stops at 1.5x
        CHECK(md::growCameraMilli(10) == md::growSizeMilli(10) && md::growCameraMilli(0) == 1000);   // the camera stays outside the monster
    }

    // Grow writes a monster's drawn size into its _cs (scaleMe at +0xF, scale x, y, z at +0x80); a _cs outside the RAM is left alone, so a stale
    // pointer never writes past the guest's memory. PLAY AGAIN gives the normal size back through the same writer.
    TEST(grow_writes_the_cs_scale_only_inside_the_ram)
    {
        namespace md = wotm::modifiers;
        std::vector<uint8_t> ram(0x4000, 0xAA);
        CHECK(md::writeCsScale(ram.data(), static_cast<uint32_t>(ram.size()), 0x2000, 1.25f));
        float s[3];
        std::memcpy(s, &ram[0x2000 + 0x80], sizeof s);
        CHECK(s[0] == 1.25f && s[1] == 1.25f && s[2] == 1.25f && ram[0x2000 + 0xF] == 1);
        CHECK(ram[0x2000 + 0x80 + 12] == 0xAA && ram[0x2000 + 0x7F] == 0xAA);   // nothing else is touched
        CHECK(md::writeCsScale(ram.data(), static_cast<uint32_t>(ram.size()), 0x2000, 1.f));
        std::memcpy(s, &ram[0x2000 + 0x80], sizeof s);
        CHECK(s[0] == 1.f && s[1] == 1.f && s[2] == 1.f);
        CHECK(!md::writeCsScale(ram.data(), static_cast<uint32_t>(ram.size()), 0x4000 - 0x8C + 1, 2.f));   // the last float would end past the RAM
        CHECK(!md::writeCsScale(ram.data(), static_cast<uint32_t>(ram.size()), 0, 2.f) && !md::writeCsScale(ram.data(), static_cast<uint32_t>(ram.size()), 0xFFF, 2.f));                     // a null pointer, and a low one
        CHECK(!md::writeCsScale(ram.data(), static_cast<uint32_t>(ram.size()), 0xFFFFFFF0u, 2.f));          // no wrap around
    }

    // Grow makes the hit volumes as big as the monster is drawn by scaling its body dimensions (m_bodyHeight 0xB4, m_heightAboveCOG 0xB8,
    // m_rearOffset 0xC0, m_width 0xC4 and the reach at 0x2BC) for one stretch of game code. BodyScope scales the monsters it is given, once: a scope
    // inside another does nothing; it puts the saved bits back by the addresses it was given, whatever happened in between, also when an exception
    // leaves the stretch
    TEST(grow_scales_the_body_for_one_stretch_and_puts_the_exact_bits_back)
    {
        namespace md = wotm::modifiers;
        std::vector<uint8_t> ram(0x4000, 0);
        const uint32_t m0 = 0x1000, m1 = 0x2000;
        const float base[md::kBodyDims] = {10.f, 20.f, 3.f, 40.f, 7.f};
        for (uint32_t m : {m0, m1})
            for (uint32_t i = 0; i < md::kBodyDims; ++i)
                std::memcpy(&ram[m + md::kBodyDimOffsets[i]], &base[i], 4);
        const std::vector<uint8_t> before = ram;
        auto at = [&](uint32_t m, uint32_t off) { float f; std::memcpy(&f, &ram[m + off], 4); return f; };
        const uint32_t size = static_cast<uint32_t>(ram.size());
        int depth = 0;

        {   // both monsters scaled by their own factor; the exact bits come back at the end
            const uint32_t addrs[2] = {m0, m1};
            const int milli[2] = {1500, 1250};
            md::BodyScope scope(ram.data(), size, depth, addrs, milli, 2);
            CHECK(depth == 1 && scope.active());
            for (uint32_t i = 0; i < md::kBodyDims; ++i)
                CHECK(at(m0, md::kBodyDimOffsets[i]) == base[i] * 1.5f && at(m1, md::kBodyDimOffsets[i]) == base[i] * 1.25f);
        }
        CHECK(ram == before && depth == 0);

        {   // the game's own size (1000) and a monster that is no monster (null-ish, or ending past the RAM) are left alone
            const uint32_t addrs[3] = {m0, 0x10, 0x4000 - 8};
            const int milli[3] = {1000, 1500, 1500};
            md::BodyScope scope(ram.data(), size, depth, addrs, milli, 3);
            CHECK(ram == before);
        }
        CHECK(ram == before && depth == 0);

        {   // a scope inside a scope does nothing: the size is applied once, and only the outer one puts the bits back
            const uint32_t addrs[1] = {m0};
            const int milli[1] = {1500};
            md::BodyScope outer(ram.data(), size, depth, addrs, milli, 1);
            {
                md::BodyScope inner(ram.data(), size, depth, addrs, milli, 1);
                CHECK(!inner.active() && depth == 1);
                CHECK(at(m0, 0xC4) == 40.f * 1.5f);   // not 40 * 1.5 * 1.5
            }
            CHECK(at(m0, 0xC4) == 40.f * 1.5f && depth == 1);
        }
        CHECK(ram == before && depth == 0);

#ifndef __EMSCRIPTEN__   // the browser build has no C++ exceptions, so nothing unwinds through a stretch there
        try   // an exception leaving the stretch (an unwind) still puts the bits back
        {
            const uint32_t addrs[1] = {m1};
            const int milli[1] = {2000};
            md::BodyScope scope(ram.data(), size, depth, addrs, milli, 1);
            CHECK(at(m1, 0xB8) == 40.f);
            throw 1;
        }
        catch (int) {}
        CHECK(ram == before && depth == 0);
#endif

        {   // the addresses are copied when the scope opens: changing the caller's table afterwards does not move the restore
            uint32_t addrs[1] = {m0};
            const int milli[1] = {1500};
            md::BodyScope scope(ram.data(), size, depth, addrs, milli, 1);
            addrs[0] = m1;
            (void)scope;
        }
        CHECK(ram == before);

        {   // the game rewrote a dimension inside the stretch (nothing is known to: initDynamics only runs at the level's load): the base still goes back, and it is counted
            const uint32_t addrs[1] = {m0};
            const int milli[1] = {1500};
            md::BodyScope scope(ram.data(), size, depth, addrs, milli, 1);
            const float fresh = 99.f;
            std::memcpy(&ram[m0 + 0xC4], &fresh, 4);
            CHECK(scope.restore() == 1);
            CHECK(at(m0, 0xC4) == 40.f && depth == 0);
            CHECK(scope.restore() == 0);   // restoring twice does nothing more
        }
        CHECK(ram == before);
    }

    // Fast Monsters: full speed almost at once (acceleration well above the speed factor) and every animation of a monster at
    // kFastAnim. A clip's speed changes without a jump in its time: running, its time keeps counting from the switch at the new rate;
    // paused, it stays where it was. The inverse factor gives the original speed back.
    TEST(fast_monsters_factors_and_clip_rescale)
    {
        namespace md = wotm::modifiers;
        CHECK(md::kFastSpeed == 1.5f && md::kFastAnim == 1.5f && md::kFastAccel >= 2.f * md::kFastSpeed);
        md::ClipClock run{100u, 5.f, 1.f};
        CHECK(md::clipTime(run, true, 130u) == 35.f);
        md::rescaleClip(run, true, 130u, md::kFastAnim);
        CHECK(md::clipTime(run, true, 130u) == 35.f && md::clipTime(run, true, 140u) == 50.f && run.deltaTime == 1.5f);
        md::ClipClock paused{20u, 5.f, -1.f};   // paused: startField holds the fields it had run
        CHECK(md::clipTime(paused, false, 999u) == -15.f);
        md::rescaleClip(paused, false, 999u, md::kFastAnim);
        CHECK(md::clipTime(paused, false, 999u) == -15.f && paused.deltaTime == -1.5f);
        md::rescaleClip(run, true, 140u, 1.f / md::kFastAnim);
        CHECK(md::clipTime(run, true, 150u) == 60.f && run.deltaTime == 1.f);
    }

    // The world's bits (glass, grow, kills) have no setting of their own: offline they come from WOTM_MODIFIERS only (never saved), in a
    // network match from the lobby's list, and the three keys stay as they were
    TEST(world_modifier_bits_have_no_setting)
    {
        namespace st = wotm::settings;
        namespace md = wotm::modifiers;
        st::g_netProfile.store(false);
        st::g_netMods.store(0);
        st::g_val[st::SuperJump].store(0), st::g_val[st::FastMonsters].store(0), st::g_val[st::Turbo].store(0);
        CHECK(st::modifiers() == 0);
        CHECK(st::applyModifierList("glass,grow,kills,jump"));
        CHECK(st::modifiers() == (md::Glass | md::Grow | md::Kills | md::Jump));
        CHECK(st::g_val[st::SuperJump].load() == 1 && st::g_val[st::FastMonsters].load() == 0 && st::g_val[st::Turbo].load() == 0);
        CHECK(st::applyModifierList("fast"));   // a new list replaces the whole set
        CHECK(st::modifiers() == md::Fast);
        st::g_netProfile.store(true);
        st::g_netMods.store(md::Glass | md::Kills);
        CHECK(st::modifiers() == (md::Glass | md::Kills));   // the lobby's list, not the player's keys
        st::g_netProfile.store(false);
        st::g_netMods.store(0);
        st::applyModifierList("");
    }

    // Modifier options (wotm_settings.hpp): three on/off keys offline; WOTM_MODIFIERS sets all three; in a network match the lobby's
    // list (g_netMods) is forced and the player's own values stay stored
    TEST(modifier_settings_and_net_lock)
    {
        namespace st = wotm::settings;
        namespace md = wotm::modifiers;
        st::g_netProfile.store(false);
        st::g_val[st::SuperJump].store(1);
        st::g_val[st::FastMonsters].store(0);
        st::g_val[st::Turbo].store(0);
        CHECK(st::modifiers() == md::Jump && !st::forced(st::SuperJump));
        CHECK(st::applyModifierList("fast,turbo"));
        CHECK(st::modifiers() == (md::Fast | md::Turbo));
        CHECK(!st::applyModifierList("moon") && st::modifiers() == (md::Fast | md::Turbo));
        st::g_val[st::SuperJump].store(1);
        st::g_netProfile.store(true);
        st::g_netMods.store(md::Turbo);
        CHECK(st::modifiers() == md::Turbo);
        CHECK(st::forced(st::SuperJump) && st::forced(st::Turbo) && st::get(st::SuperJump) == 0 && st::get(st::Turbo) == 1);
        CHECK(st::g_val[st::SuperJump].load() == 1);   // the player's own choice is still stored
        // the lobby's list: an unknown name is reported (false) and plays as none on every PC, like the config hash
        CHECK(st::setNetModifiers("jump,fast") && st::g_netMods.load() == (md::Jump | md::Fast));
        CHECK(!st::setNetModifiers("moon") && st::g_netMods.load() == 0);
        CHECK(st::setNetModifiers(nullptr) && st::g_netMods.load() == 0);
        st::g_netProfile.store(false);
        st::g_netMods.store(0);
        CHECK(st::modifiers() == (md::Jump | md::Fast | md::Turbo));
        int v = -1;
        CHECK(st::parse(st::Turbo, "1", v) && v == 1 && st::parse(st::Turbo, "0", v) && v == 0);
        CHECK(std::string(st::kEnv[st::SuperJump]) == "WOTM_SUPERJUMP" && std::string(st::kEnv[st::Turbo]) == "WOTM_TURBO");
        st::g_val[st::SuperJump].store(0), st::g_val[st::FastMonsters].store(0), st::g_val[st::Turbo].store(0);
    }

    // The variables in a network match's config hash (the server refuses a player whose hash differs): adding or removing one
    // decides who can play together, so the list is pinned here
    TEST(config_hash_variables_are_pinned)
    {
        const std::vector<std::string> want = {"WOTM_MATCH",     "WOTM_PLAYERS", "WOTM_AIVSAI", "WOTM_RATEMIN",    "WOTM_FIXEDSTEP",
                                               "WOTM_SEED",      "WOTM_HIGHRAM", "WOTM_ENEMYBARS", "WOTM_CHEATS",  "WOTM_CLOAK",
                                               "WOTM_SAVEJSON",  "WOTM_FREECAM", "WOTM_KILLTARGET", "WOTM_30HZ",   "WOTM_MODE",
                                               "WOTM_NETBOTS",   "WOTM_NETPARK", "PS2X_NOOP",    "WOTM_SHADOWGUARD",
                                               "WOTM_BIGMAP"};
        const std::vector<std::string> got(std::begin(wotm_net::confighash::kVars), std::end(wotm_net::confighash::kVars));
        CHECK(got == want);
    }

    // Movies never play inside a match's frames (it boots straight into the fight): a native player with movies on (PS2X_FMV) and a
    // browser player, which skips them (no FFmpeg), share a match. Measured: tools/determinism_check.py --env-b with the switches.
    TEST(config_hash_ignores_movie_switches)
    {
        using Env = std::vector<std::pair<std::string, std::string>>;
        auto text = [](const Env &env) {
            return wotm_net::confighash::envText([&env](const char *name) -> const char * {
                for (const auto &[k, v] : env)
                    if (k == name)
                        return v.c_str();
                return nullptr;
            });
        };
        const Env native = {{"WOTM_SEED", "7"}, {"PS2X_FMV", "1"}};
        const Env browser = {{"WOTM_SEED", "7"}, {"PS2X_SKIP_MOVIES", "1"}, {"PS2X_SKIP_CMOVIE", "1"}};
        CHECK(text(native) == text(browser));
        CHECK(text(native) != text({{"WOTM_SEED", "8"}, {"PS2X_FMV", "1"}}));
        CHECK(text({{"WOTM_SEED", "7"}}).find("WOTM_SEED=7;") != std::string::npos);
    }

    // Whether WOTM_LOCALPLAYER is set changes the game (wotm_multi::perPlayerViews: one view per player in a 2-player fight), its value
    // does not (each PC shows its own seat): the hash counts the presence only, so a client launched without it is refused at join
    TEST(config_hash_counts_whether_a_local_player_is_set)
    {
        using Env = std::vector<std::pair<std::string, std::string>>;
        auto text = [](const Env &env) {
            return wotm_net::confighash::envText([&env](const char *name) -> const char * {
                for (const auto &[k, v] : env)
                    if (k == name)
                        return v.c_str();
                return nullptr;
            });
        };
        CHECK(text({{"WOTM_SEED", "7"}, {"WOTM_LOCALPLAYER", "1"}}) == text({{"WOTM_SEED", "7"}, {"WOTM_LOCALPLAYER", "5"}}));
        CHECK(text({{"WOTM_SEED", "7"}, {"WOTM_LOCALPLAYER", "1"}}) != text({{"WOTM_SEED", "7"}}));
        CHECK(text({{"WOTM_SEED", "7"}, {"WOTM_LOCALPLAYER", "0"}}) == text({{"WOTM_SEED", "7"}}));   // 0 is no local player, as unset
    }

    // Effects and music volume (AUDIO tab, #7): per-PC percentages 0..100, default 75 for the effects and 25 for the music (quiet enough
    // to hear the proximity voice chat), from WOTM_VOL_SFX / WOTM_VOL_MUSIC or settings.ini; never forced by the network profile (they
    // change what you hear, not the game)
    TEST(volume_settings_are_per_pc_percentages)
    {
        namespace st = wotm::settings;
        CHECK(std::string(st::kEnv[st::VolSfx]) == "WOTM_VOL_SFX" && std::string(st::kEnv[st::VolMusic]) == "WOTM_VOL_MUSIC");
        CHECK(st::kDefault[st::VolSfx] == 75 && st::kDefault[st::VolMusic] == 25);
        CHECK(st::g_val[st::VolSfx].load() == 75 && st::g_val[st::VolMusic].load() == 25);
        int v = -1;
        CHECK(st::parse(st::VolSfx, "40", v) && v == 40);
        CHECK(st::parse(st::VolMusic, "0", v) && v == 0);
        CHECK(st::parse(st::VolMusic, "250", v) && v == 100);
        CHECK(st::parse(st::VolSfx, "-5", v) && v == 0);
        CHECK(!st::parse(st::VolSfx, "loud", v));
        st::g_netProfile.store(true);
        CHECK(!st::forced(st::VolSfx) && !st::forced(st::VolMusic));
        st::g_netProfile.store(false);
    }
    // A settings.ini from before SETTINGS_VERSION 1 holds 100 for both volumes unless the player changed one (every save writes every
    // key back): once, such a file moves to the quieter defaults; any other pair, or a file of the current version, keeps its values
    TEST(old_settings_file_at_full_volume_moves_to_the_quieter_defaults_once)
    {
        namespace st = wotm::settings;
        CHECK(st::kSettingsVersion == 1);
        CHECK(st::iniText().find("\nSETTINGS_VERSION=1\n") != std::string::npos);
        auto volumes = [](int sfx, int music) { st::g_val[st::VolSfx].store(sfx); st::g_val[st::VolMusic].store(music); };
        auto are = [](int sfx, int music) { return st::get(st::VolSfx) == sfx && st::get(st::VolMusic) == music; };
        volumes(100, 100);
        CHECK(st::migrateVolumes(0));
        CHECK(are(75, 25));
        volumes(100, 50);   // the player turned the music down: both stay
        CHECK(!st::migrateVolumes(0));
        CHECK(are(100, 50));
        volumes(50, 100);
        CHECK(!st::migrateVolumes(0));
        CHECK(are(50, 100));
        volumes(100, 100);   // chosen in a file of the current version
        CHECK(!st::migrateVolumes(st::kSettingsVersion));
        CHECK(are(100, 100));
        volumes(st::kDefault[st::VolSfx], st::kDefault[st::VolMusic]);
    }
    // Loading settings.ini (loadFrom, the body of load): an older file is rewritten from its own values, before the environment and a
    // network match's profile and modifiers apply, so none of them lands in the player's file; a file of the current version at 100 and
    // 100 keeps them across loads
    TEST(settings_load_rewrites_an_old_file_from_its_own_values)
    {
        namespace st = wotm::settings;
        namespace fs = std::filesystem;
        int before[st::kKeys];
        for (int k = 0; k < st::kKeys; ++k)
            before[k] = st::g_val[k].load();
        auto env = [](const char *k, const char *v) {
#ifdef _WIN32
            _putenv_s(k, v ? v : "");
#else
            v ? setenv(k, v, 1) : unsetenv(k);
#endif
        };
        const fs::path dir = fs::temp_directory_path() / "wotm_test_settings_load";
        fs::remove_all(dir);
        fs::create_directories(dir);
        auto write = [&](const std::string &t) { std::ofstream(dir / "settings.ini", std::ios::trunc) << t; };
        auto read = [&] {
            std::ifstream f(dir / "settings.ini");
            std::stringstream s;
            s << f.rdbuf();
            return s.str();
        };
        auto has = [](const std::string &t, const std::string &line) { return ("\n" + t).find("\n" + line + "\n") != std::string::npos; };

        write("WOTM_SUPERJUMP=0\nWOTM_VOL_SFX=100\nWOTM_VOL_MUSIC=100\nWOTM_RES=1080\n");
        env("WOTM_SETTINGS", nullptr);
        env("WOTM_NET", "127.0.0.1:7811");
        env("WOTM_MODIFIERS", "jump,fast");
        env("WOTM_RES", "480");
        st::loadFrom(dir);
        std::string t = read();
        CHECK(has(t, "SETTINGS_VERSION=1"));
        CHECK(has(t, "WOTM_VOL_SFX=75") && has(t, "WOTM_VOL_MUSIC=25"));
        CHECK(has(t, "WOTM_RES=1080") && has(t, "WOTM_SUPERJUMP=0") && has(t, "WOTM_FASTMONSTERS=0"));
        CHECK(st::get(st::Res) == 480);   // the environment still applies to this run
        env("WOTM_NET", nullptr);
        env("WOTM_MODIFIERS", nullptr);
        env("WOTM_RES", nullptr);
        st::g_netProfile.store(false);
        st::g_netMods.store(0);

        write("WOTM_VOL_SFX=100\nWOTM_VOL_MUSIC=50\n");   // the player turned the music down: both stay, the file is stamped
        st::loadFrom(dir);
        t = read();
        CHECK(st::get(st::VolSfx) == 100 && st::get(st::VolMusic) == 50);
        CHECK(has(t, "SETTINGS_VERSION=1") && has(t, "WOTM_VOL_SFX=100") && has(t, "WOTM_VOL_MUSIC=50"));

        const std::string chosen = "SETTINGS_VERSION=1\nWOTM_VOL_SFX=100\nWOTM_VOL_MUSIC=100\n";
        write(chosen);
        for (int i = 0; i < 2; ++i)
        {
            st::loadFrom(dir);
            CHECK(st::get(st::VolSfx) == 100 && st::get(st::VolMusic) == 100);
            CHECK(read() == chosen);   // not rewritten
        }

        st::g_path.clear();
        st::g_pathPending = false;
        for (int k = 0; k < st::kKeys; ++k)
            st::g_val[k].store(before[k]);
        fs::remove_all(dir);
    }

    // a setting changed during a network match (F11's display mode, the pause menu's options) saves the file with the player's own values:
    // the lobby's modifiers and the match profile are forced for this run only and never land in settings.ini (#523)
    TEST(settings_saved_in_a_network_match_keep_the_players_own_values)
    {
        namespace st = wotm::settings;
        namespace fs = std::filesystem;
        int before[st::kKeys];
        for (int k = 0; k < st::kKeys; ++k)
            before[k] = st::g_val[k].load();
        auto env = [](const char *k, const char *v) {
#ifdef _WIN32
            _putenv_s(k, v ? v : "");
#else
            v ? setenv(k, v, 1) : unsetenv(k);
#endif
        };
        const fs::path dir = fs::temp_directory_path() / "wotm_test_settings_net_save";
        fs::remove_all(dir);
        fs::create_directories(dir);
        std::ofstream(dir / "settings.ini", std::ios::trunc)
            << "SETTINGS_VERSION=1\nWOTM_SUPERJUMP=0\nWOTM_FASTMONSTERS=0\nWOTM_LOCKTOGGLE=1\nWOTM_CLOSECAM=0\nWOTM_VERSUSWINS=0\n";
        env("WOTM_SETTINGS", nullptr);
        env("WOTM_NET", "127.0.0.1:7811");
        env("WOTM_MODIFIERS", "jump,fast");
        st::loadFrom(dir);
        CHECK(st::get(st::SuperJump) == 1 && st::get(st::FastMonsters) == 1);   // forced for this match
        CHECK(st::get(st::LockToggle) == 0 && st::get(st::CloseCam) == 1);
        st::set(st::Display, st::get(st::Display) ? 0 : 1);   // F11 in the fight
        std::string t = "\n";
        {   // closed before remove_all below: Windows does not delete a file that is still open (remove_all throws)
            std::ifstream f(dir / "settings.ini");
            std::stringstream s;
            s << f.rdbuf();
            t += s.str();
        }
        auto has = [&](const std::string &line) { return t.find("\n" + line + "\n") != std::string::npos; };
        CHECK(has("WOTM_SUPERJUMP=0") && has("WOTM_FASTMONSTERS=0"));
        CHECK(has("WOTM_LOCKTOGGLE=1") && has("WOTM_CLOSECAM=0") && has("WOTM_VERSUSWINS=0"));
        CHECK(st::get(st::SuperJump) == 1 && st::get(st::LockToggle) == 0);   // and the match still plays the forced values
        env("WOTM_NET", nullptr);
        env("WOTM_MODIFIERS", nullptr);
        st::g_netProfile.store(false);
        st::g_netMods.store(0);
        st::g_path.clear();
        st::g_pathPending = false;
        for (int k = 0; k < st::kKeys; ++k)
            st::g_val[k].store(before[k]);
        fs::remove_all(dir);
    }

    // a value the game's environment sets for this run (the page's light drawing for a slow device's match: WOTM_HZ=60,
    // WOTM_RENDERSCALE=75; WOTM_MODIFIERS offline) applies to the run and is never saved: a later save keeps the player's own value,
    // and a change the player makes to that same option is theirs and is saved (#543)
    TEST(settings_from_the_environment_apply_to_the_run_and_are_not_saved)
    {
        namespace st = wotm::settings;
        namespace fs = std::filesystem;
        CHECK(std::string(st::kEnv[st::Rate]) == "WOTM_HZ" && std::string(st::kEnv[st::RenderScale]) == "WOTM_RENDERSCALE");
        int before[st::kKeys];
        for (int k = 0; k < st::kKeys; ++k)
            before[k] = st::g_val[k].load();
        auto env = [](const char *k, const char *v) {
#ifdef _WIN32
            _putenv_s(k, v ? v : "");
#else
            v ? setenv(k, v, 1) : unsetenv(k);
#endif
        };
        const fs::path dir = fs::temp_directory_path() / "wotm_test_settings_env_save";
        fs::remove_all(dir);
        fs::create_directories(dir);
        auto read = [&] {   // the stream closes before the next write and before remove_all (Windows deletes no open file)
            std::ifstream f(dir / "settings.ini");
            std::stringstream s;
            s << f.rdbuf();
            return "\n" + s.str();
        };
        auto has = [](const std::string &t, const std::string &line) { return t.find("\n" + line + "\n") != std::string::npos; };
        std::ofstream(dir / "settings.ini", std::ios::trunc) << "SETTINGS_VERSION=1\nWOTM_HZ=120\nWOTM_RENDERSCALE=100\nWOTM_SUPERJUMP=0\n";
        env("WOTM_SETTINGS", nullptr);
        env("WOTM_NET", "127.0.0.1:7811");   // an online match on a slow device: the page gives the game its light drawing
        env("WOTM_HZ", "60");
        env("WOTM_RENDERSCALE", "75");
        st::loadFrom(dir);
        CHECK(st::get(st::Rate) == 60 && st::get(st::RenderScale) == 75);   // the run draws light
        st::set(st::Display, st::get(st::Display) ? 0 : 1);   // an option changed during the match
        std::string t = read();
        CHECK(has(t, "WOTM_HZ=120") && has(t, "WOTM_RENDERSCALE=100"));
        st::set(st::Rate, 30);   // the player picks the rate itself: that one is theirs
        t = read();
        CHECK(has(t, "WOTM_HZ=30") && has(t, "WOTM_RENDERSCALE=100") && st::get(st::Rate) == 30);
        env("WOTM_NET", nullptr);
        env("WOTM_HZ", nullptr);
        env("WOTM_RENDERSCALE", nullptr);
        st::g_netProfile.store(false);
        st::g_netMods.store(0);

        env("WOTM_MODIFIERS", "jump");   // offline, the launcher's or a test's modifiers for this run
        st::loadFrom(dir);
        CHECK(st::get(st::SuperJump) == 1);
        st::set(st::Display, st::get(st::Display) ? 0 : 1);
        CHECK(has(read(), "WOTM_SUPERJUMP=0"));
        env("WOTM_MODIFIERS", nullptr);
        st::g_envMods.store(0);
        env("WOTM_SETTINGS", "0");   // a load with no file and no environment: nothing of this test stays for the next one
        st::loadFrom(dir);
        env("WOTM_SETTINGS", nullptr);
        st::g_path.clear();
        st::g_pathPending = false;
        for (int k = 0; k < st::kKeys; ++k)
            st::g_val[k].store(before[k]);
        fs::remove_all(dir);
    }

    // Wide HUD (FEATURES tab): the HUD at the edges of a wide window, on by default; off keeps the game's 4:3 placement. Drawing only, so
    // never forced by the network profile
    TEST(wide_hud_setting_defaults_on_and_is_per_pc)
    {
        namespace st = wotm::settings;
        CHECK(std::string(st::kEnv[st::HudWide]) == "WOTM_HUDWIDE");
        CHECK(st::kDefault[st::HudWide] == 1);
        for (int k = 0; k < st::kKeys; ++k)   // the live values start at the defaults
            CHECK(st::g_val[k].load() == st::kDefault[k]);
        int v = -1;
        CHECK(st::parse(st::HudWide, "0", v) && v == 0);
        CHECK(st::parse(st::HudWide, "1", v) && v == 1);
        st::g_netProfile.store(true);
        CHECK(!st::forced(st::HudWide));
        st::g_netProfile.store(false);
    }

    // The engine applies this PC's volume on top of the game's group volume: the game still reads back its own value
    // (snd_GetMasterVolume), effects and music are separate, 0 is silence
    TEST(sound_player_volume_keeps_effects_and_music_apart)
    {
        auto &e = wotm::snd::Engine::get();
        e.setMasterVolume(0, 0x400);
        e.setMasterVolume(1, 0x400);
        const int full = e.adjustToGroup(0x4000, 0);
        e.setPlayerVolume(0, 50);
        CHECK(e.adjustToGroup(0x4000, 0) < full && e.adjustToGroup(0x4000, 0) > 0);
        CHECK(e.adjustToGroup(0x4000, 1) == full);   // music untouched
        CHECK(e.masterVolume(0) == 0x400);            // the game's own value is unchanged
        e.setPlayerVolume(1, 0);
        CHECK(e.adjustToGroup(0x4000, 1) == 0);
        e.setPlayerVolume(0, 100);
        e.setPlayerVolume(1, 100);
        CHECK(e.adjustToGroup(0x4000, 0) == full && e.adjustToGroup(0x4000, 1) == full);
    }

    // The game spreads its effects over several groups (voices 3, ambient 4 and 5, the pause menu's 2, announcer 6, fades 8): this PC's
    // effects volume reaches every one of them, and only group 1 is music
    TEST(sound_player_effects_volume_reaches_every_effects_group)
    {
        auto &e = wotm::snd::Engine::get();
        for (int g = 0; g < 32; ++g)
            e.setMasterVolume(g, 0x400);
        e.setPlayerVolume(0, 0);
        e.setPlayerVolume(1, 100);
        const int groups[] = {0, 2, 3, 4, 5, 6, 8, 14, 15, 31};
        for (const int g : groups)
            CHECK(e.adjustToGroup(0x4000, g) == 0);
        CHECK(e.adjustToGroup(0x4000, 1) > 0);   // music keeps playing
        e.setPlayerVolume(0, 100);
        int full[sizeof groups / sizeof groups[0]];
        for (size_t i = 0; i < sizeof groups / sizeof groups[0]; ++i)
            full[i] = e.adjustToGroup(0x4000, groups[i]);
        e.setPlayerVolume(0, 50);
        for (size_t i = 0; i < sizeof groups / sizeof groups[0]; ++i)
            CHECK(e.adjustToGroup(0x4000, groups[i]) < full[i] && e.adjustToGroup(0x4000, groups[i]) > 0);
        e.setPlayerVolume(0, 100);
    }

    namespace rb = wotm::rollback;

    // A snapshot brings every piece back to what it held when it was saved
    TEST(rollback_snapshot_restores_every_piece)
    {
        uint8_t ram[64];
        uint32_t seed = 7;
        for (int i = 0; i < 64; ++i)
            ram[i] = uint8_t(i);
        rb::State st;
        st.add(rb::memoryPiece("ram", ram, sizeof ram, 0x100000u));
        st.add(rb::memoryPiece("seed", &seed, sizeof seed));
        rb::Snapshot s;
        st.save(s, 12);
        CHECK(s.frame == 12 && s.ends.size() == 2 && s.bytes.size() == 68);
        ram[5] = 99;
        seed = 1234;
        CHECK(st.load(s));
        CHECK(ram[5] == 5 && seed == 7);
    }

    // A comparison names the first piece that differs, its first differing byte and how many differ
    TEST(rollback_compare_names_the_first_difference)
    {
        uint8_t ram[16] = {}, ctx[8] = {};
        rb::State st;
        st.add(rb::memoryPiece("ram", ram, sizeof ram, 0x2000u));
        st.add(rb::memoryPiece("context", ctx, sizeof ctx));
        rb::Snapshot a, b;
        st.save(a, 1);
        st.save(b, 1);
        CHECK(st.compare(a, b).equal);
        ctx[3] = 1;
        ctx[6] = 1;
        st.save(b, 1);
        const rb::State::Diff d = st.compare(a, b);
        CHECK(!d.equal && d.piece == 1 && d.offset == 3 && d.bytes == 2);
        CHECK(st.piece(d.piece).name == "context" && st.piece(0).address == 0x2000u);
        ram[15] = 1;
        st.save(b, 1);
        const rb::State::Diff r = st.compare(a, b);
        CHECK(!r.equal && r.piece == 0 && r.offset == 15 && r.bytes == 1);
    }

    // A piece that saves a different amount of data (a sound playing in one and not in the other) differs in size
    TEST(rollback_compare_sees_a_piece_of_another_size)
    {
        std::vector<uint8_t> items = {1, 2};
        rb::State st;
        st.add({"items", [&](rb::Writer &w) { w.pod(uint32_t(items.size())); w.bytes(items.data(), items.size()); },
                [&](rb::Reader &r) { items.resize(r.pod<uint32_t>()); r.bytes(items.data(), items.size()); }});
        rb::Snapshot a, b;
        st.save(a, 0);
        items.push_back(3);
        st.save(b, 0);
        const rb::State::Diff d = st.compare(a, b);
        CHECK(!d.equal && d.piece == 0);
        CHECK(st.load(a) && items.size() == 2);
    }

    // Data that never changes once made (a stream's samples) is shared by the snapshots, not copied
    TEST(rollback_blobs_are_shared_not_copied)
    {
        auto data = std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>(1000, 9));
        rb::Blob held = data;
        rb::State st;
        st.add({"stream", [&](rb::Writer &w) { w.blob(held); }, [&](rb::Reader &r) { held = r.blob(); }});
        rb::Snapshot s;
        st.save(s, 0);
        CHECK(s.bytes.size() == 4 && s.blobs.size() == 1 && s.blobs[0] == data);
        held.reset();
        CHECK(st.load(s) && held == data);
    }

    // A redone frame that starts a stream again reads it again: another blob with the same bytes is the same state; other bytes are not
    TEST(rollback_blobs_compare_by_content)
    {
        rb::Blob held = std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>(1000, 9));
        rb::State st;
        st.add({"stream", [&](rb::Writer &w) { w.blob(held); }, [&](rb::Reader &r) { held = r.blob(); }});
        rb::Snapshot a, b, c;
        st.save(a, 0);
        held = std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>(1000, 9));
        st.save(b, 0);
        CHECK(st.compare(a, b).equal);
        std::vector<uint8_t> other(1000, 9);
        other[500] = 1;
        held = std::make_shared<const std::vector<uint8_t>>(other);
        st.save(c, 0);
        const rb::State::Diff d = st.compare(a, c);
        CHECK(!d.equal && d.piece == st.size());   // past the pieces: the shared data
    }

    // The table has one entry per blob saved, whether two of them are one buffer (two sounds sharing one load) or not: its shape is
    // the state's, the same on every PC, so equal states save the same bytes and compare equal however their loads were shared
    TEST(rollback_blob_table_has_one_entry_per_blob_saved)
    {
        rb::Blob first, second;
        rb::State st;
        st.add({"streams", [&](rb::Writer &w) { w.blob(first); w.blob(second); }, [&](rb::Reader &r) { first = r.blob(); second = r.blob(); }});
        first = std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>(1000, 9));
        second = first;   // one shared load
        rb::Snapshot shared, apart;
        st.save(shared, 0);
        CHECK(shared.blobs.size() == 2u);
        second = std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>(1000, 9));   // a load each, the same samples
        st.save(apart, 0);
        CHECK(apart.blobs.size() == 2u && shared.bytes == apart.bytes);
        CHECK(st.compare(shared, apart).equal);
    }

    // a blob its piece can make again on its own (a stream it reads from the disc) is marked so in the snapshot's table
    TEST(rollback_blob_its_piece_can_make_again_is_marked)
    {
        const rb::Blob kept = std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>(10, 1)), read = kept;
        rb::State st;
        st.add({"streams", [&](rb::Writer &w) { w.blob(kept); w.blob(read, true); }, [&](rb::Reader &r) { r.blob(); r.blob(); }});
        rb::Snapshot s;
        st.save(s, 0);
        CHECK(s.blobs.size() == 2u && s.remade == std::vector<uint8_t>({0, 1}));
        st.save(s, 0);   // a save starts the table again
        CHECK(s.remade.size() == 2u);
    }

    // A snapshot from code that saved more or less than it loads is refused
    TEST(rollback_load_refuses_a_snapshot_of_another_shape)
    {
        uint32_t a = 1, b = 2;
        rb::State one, two;
        one.add(rb::memoryPiece("a", &a, sizeof a));
        two.add(rb::memoryPiece("a", &a, sizeof a));
        two.add(rb::memoryPiece("b", &b, sizeof b));
        rb::Snapshot s;
        one.save(s, 0);
        CHECK(!two.load(s));
        uint64_t wide = 0;
        rb::State three;
        three.add(rb::memoryPiece("wide", &wide, sizeof wide));
        CHECK(!three.load(s));
    }

    // Paged memory (guest RAM): the RAM, its written-page flags (what the runtime's stores set) and the ranges in use
    struct PagedRam
    {
        static constexpr uint32_t kPages = 8;
        std::vector<uint8_t> ram = std::vector<uint8_t>(kPages * rb::kPageBytes, 0);
        uint8_t flags[kPages] = {};
        std::vector<std::pair<uint32_t, uint32_t>> ranges = {{0u, kPages * rb::kPageBytes}};
        void write(uint32_t at, uint8_t v)   // a guest store: the byte and its page's flag
        {
            ram[at] = v;
            flags[at / rb::kPageBytes] = 1;
        }
        void add(rb::State &st) { st.addPaged("ram", ram.data(), flags, [this] { return ranges; }, 0x100u); }
    };

    // A paged region's first save copies every page; later saves copy only the pages written since that snapshot's last save
    TEST(rollback_paged_saves_copy_only_written_pages)
    {
        PagedRam m;
        rb::State st;
        m.add(st);
        rb::Snapshot s;
        st.save(s, 1);
        CHECK(s.pagedCopied == PagedRam::kPages && s.paged.size() == m.ram.size());
        m.write(3 * rb::kPageBytes + 7, 5);
        st.save(s, 2);
        CHECK(s.pagedCopied == 1 && s.paged[3 * rb::kPageBytes + 7] == 5);
        st.save(s, 3);
        CHECK(s.pagedCopied == 0);
    }

    // A load copies back only the pages written since the snapshot, and leaves memory as it was at the save
    TEST(rollback_paged_load_restores_the_written_pages)
    {
        PagedRam m;
        rb::State st;
        m.add(st);
        m.write(10, 1);
        rb::Snapshot s;
        st.save(s, 1);
        m.write(10, 2);
        m.write(5 * rb::kPageBytes, 9);
        CHECK(st.load(s));
        CHECK(s.pagedCopied == 2 && m.ram[10] == 1 && m.ram[5 * rb::kPageBytes] == 0);
    }

    // Slots saved at different frames stay right across loads: a page a load brings back counts as written for every other snapshot
    TEST(rollback_paged_slots_stay_right_across_loads)
    {
        PagedRam m;
        rb::State st;
        m.add(st);
        rb::Snapshot a, b;
        st.save(a, 1);   // page 2 holds 0
        m.write(2 * rb::kPageBytes, 7);
        st.save(b, 2);   // page 2 holds 7
        CHECK(st.load(a) && m.ram[2 * rb::kPageBytes] == 0);
        st.save(b, 3);   // b now holds the restored 0, although nothing stored into page 2 since b's last save
        CHECK(b.paged[2 * rb::kPageBytes] == 0);
        CHECK(st.load(b) && m.ram[2 * rb::kPageBytes] == 0);
        m.write(2 * rb::kPageBytes, 8);
        st.save(a, 4);
        CHECK(a.paged[2 * rb::kPageBytes] == 8);
    }

    // Other ranges (a stage load moved the end of the upper RAM) or another State (the pieces rebuilt) copy everything again
    TEST(rollback_paged_new_ranges_or_state_copy_everything)
    {
        PagedRam m;
        rb::State st;
        m.add(st);
        rb::Snapshot s;
        st.save(s, 1);
        m.ranges = {{0u, 2 * rb::kPageBytes}, {4 * rb::kPageBytes, 8 * rb::kPageBytes}};
        st.save(s, 2);
        CHECK(s.pagedCopied == 6 && s.paged.size() == 6 * rb::kPageBytes);
        rb::State again;
        m.add(again);
        again.save(s, 3);
        CHECK(s.pagedCopied == 6);
    }

    // After forgetPaged (a barrier: a stage load, a dialog) every snapshot copies all of the paged memory at its next save, even a page
    // written without its flag
    TEST(rollback_paged_forget_copies_everything)
    {
        PagedRam m;
        rb::State st;
        m.add(st);
        rb::Snapshot s;
        st.save(s, 1);
        m.ram[2 * rb::kPageBytes] = 6;   // a write that set no flag
        st.forgetPaged();
        st.save(s, 2);
        CHECK(s.pagedCopied == PagedRam::kPages && s.paged[2 * rb::kPageBytes] == 6);
    }

    // The hybrid's cost calibration: a save, then a load with the save's pagedThrough rewound, copies back the same pages the save
    // copied and leaves memory as it is
    TEST(rollback_paged_calibration_restore_copies_the_saved_pages)
    {
        PagedRam m;
        rb::State st;
        m.add(st);
        rb::Snapshot s;
        st.save(s, 1);
        m.write(1 * rb::kPageBytes, 3);
        m.write(6 * rb::kPageBytes + 9, 4);
        const uint64_t through = s.pagedThrough;
        st.save(s, 2);
        CHECK(s.pagedCopied == 2);
        const std::vector<uint8_t> before = m.ram;
        s.pagedThrough = through;
        CHECK(st.load(s) && s.pagedCopied == 2 && m.ram == before);
    }

    // owns: a snapshot this State saved (its pages can be copied in part); not one from another State or after forgetPaged
    TEST(rollback_paged_owns)
    {
        PagedRam m;
        rb::State st, other;
        m.add(st);
        m.add(other);
        rb::Snapshot s;
        CHECK(!st.owns(s));
        st.save(s, 1);
        CHECK(st.owns(s) && !other.owns(s));
        st.forgetPaged();
        CHECK(!st.owns(s));
    }

    // A comparison names the paged region and the offset of its first differing byte; verify finds a page written without its flag
    TEST(rollback_paged_compare_and_verify)
    {
        PagedRam m;
        rb::State st;
        uint32_t seed = 1;
        st.add(rb::memoryPiece("seed", &seed, sizeof seed));
        m.add(st);
        rb::Snapshot a, b;
        st.save(a, 1);
        st.save(b, 1);
        CHECK(st.compare(a, b).equal);
        m.write(4 * rb::kPageBytes + 1, 3);
        st.save(b, 2);
        const rb::State::Diff d = st.compare(a, b);
        CHECK(!d.equal && d.piece == 1 && d.offset == 4 * rb::kPageBytes + 1 && d.bytes == 1);
        CHECK(st.verify(b) == rb::State::kVerified);
        m.ram[6 * rb::kPageBytes + 2] = 4;   // a host write that set no flag
        st.save(b, 3);
        CHECK(st.verify(b) == 6 * rb::kPageBytes + 2);
    }

    // The way the hybrid netcode uses a ring of slots (saves every frame, restores to a slot a few frames back, saves again during the
    // redo), with random flagged writes: every load leaves memory exactly as a full copy taken at that save would, and every slot's
    // paged bytes equal that full copy
    TEST(rollback_paged_ring_matches_full_copies)
    {
        PagedRam m;
        rb::State st;
        m.add(st);
        constexpr uint32_t kSlots = 4;
        std::vector<rb::Snapshot> slots(kSlots);
        std::vector<std::vector<uint8_t>> full(kSlots);
        std::vector<bool> kept(kSlots, false);
        uint32_t rng = 12345;
        auto next = [&rng] { return rng = rng * 1664525u + 1013904223u; };
        bool ok = true;
        for (uint32_t frame = 0; frame < 3000 && ok; ++frame)
        {
            for (uint32_t n = next() % 6; n > 0; --n)
                m.write(next() % m.ram.size(), static_cast<uint8_t>(next() >> 24));
            const uint32_t slot = frame % kSlots;
            st.save(slots[slot], frame);
            full[slot] = m.ram;
            kept[slot] = true;
            ok = slots[slot].paged == full[slot];
            if (ok && next() % 3 == 0)
            {
                const uint32_t back = (slot + kSlots - 1 - next() % (kSlots - 1)) % kSlots;
                if (kept[back])
                    ok = st.load(slots[back]) && m.ram == full[back];
            }
        }
        CHECK(ok);
    }

    // Host writes into guest RAM (wotm::guestmem): the same bytes as the raw memcpy/memmove/memset/store they replace
    TEST(guestmem_writes_the_same_bytes)
    {
        std::vector<uint8_t> ram(64, 0);
        const uint8_t src[4] = {1, 2, 3, 4};
        wotm::guestmem::copy(ram.data(), 8, src, sizeof src);
        CHECK(ram[8] == 1 && ram[11] == 4 && ram[12] == 0);
        wotm::guestmem::move(ram.data(), 9, 8, 4);   // overlapping, like memmove
        CHECK(ram[9] == 1 && ram[10] == 2 && ram[12] == 4);
        wotm::guestmem::fill(ram.data(), 20, 0x80, 3);
        CHECK(ram[19] == 0 && ram[20] == 0x80 && ram[22] == 0x80 && ram[23] == 0);
        wotm::guestmem::put<uint32_t>(ram.data(), 32, 0x11223344u);
        wotm::guestmem::put<uint8_t>(ram.data(), 40, 7);
        CHECK(ram[32] == 0x44 && ram[35] == 0x11 && ram[40] == 7);
    }

    // The synctest schedule with n = 2: two frames of history, then every frame saves, goes 2 frames back, runs them again and
    // compares at the frame where it started
    TEST(rollback_synctest_goes_back_n_frames_every_frame)
    {
        using S = rb::SyncTest::Step;
        rb::SyncTest t(2);
        CHECK(t.slots() == 3);
        CHECK(t.boundary(10) == S::Save);
        CHECK(t.boundary(11) == S::Save);
        CHECK(t.boundary(12) == S::SaveAndBack && t.back() == 10 && t.target() == 12 && t.resimulating());
        CHECK(t.boundary(11) == S::Resimulated);
        CHECK(t.boundary(12) == S::Compare && !t.resimulating());
        CHECK(t.boundary(13) == S::SaveAndBack && t.back() == 11);
        CHECK(t.slot(13) != t.slot(11));   // the frame being restored and the one just saved use different slots
        CHECK(t.boundary(12) == S::Resimulated);
        CHECK(t.boundary(13) == S::Compare);
    }

    // A barrier (stage load, dialog loop) starts the history over; one in the middle of a resimulation means the run diverged
    TEST(rollback_synctest_barrier_restarts_the_history)
    {
        using S = rb::SyncTest::Step;
        rb::SyncTest t(1);
        CHECK(t.boundary(0) == S::Save);
        CHECK(t.boundary(1) == S::SaveAndBack);
        CHECK(t.barrier());   // resimulating: diverged
        CHECK(t.boundary(5) == S::Save);
        CHECK(!t.barrier());
        CHECK(t.boundary(6) == S::Save);
        CHECK(t.boundary(7) == S::SaveAndBack && t.back() == 6);
    }

    // A redo that reaches a later frame than its target without passing it has diverged: it ends there instead of waiting forever,
    // and the history starts over
    TEST(rollback_synctest_a_redo_past_its_target_ends)
    {
        using S = rb::SyncTest::Step;
        rb::SyncTest t(2);
        t.boundary(0);
        t.boundary(1);
        CHECK(t.boundary(2) == S::SaveAndBack);
        CHECK(t.boundary(3) == S::Overshot && !t.resimulating());
        CHECK(t.boundary(4) == S::Save);   // the history starts over: the diverged present was never saved
        CHECK(t.boundary(5) == S::Save);
        CHECK(t.boundary(6) == S::SaveAndBack && t.back() == 4);
    }

    // ---- mid-fight drop-in: the room's state, from a donor's PC to a joiner's (wotm_dropin.hpp) ----

    constexpr uint32_t kDropInRam = PagedRam::kPages * rb::kPageBytes;   // the paged memory a joiner's restore may write

    // the first-frame hash a joiner checks a state against: its own first frame's (wotm::dropin::Baseline::firstFrameHash)
    uint64_t firstHash(const rb::State &st, const rb::Snapshot &firstFrame) { return wotm::dropin::baselineOf(st, firstFrame).firstFrameHash; }

    // One PC's state: paged RAM, a fixed piece, a piece whose size changes and a stream's samples (a blob). Two PCs that booted the same
    // fight start equal: a joiner's baseline (its own fight's first frame) is the donor's
    struct DropInPc
    {
        PagedRam ram;
        uint8_t ctx[100] = {};
        std::vector<uint8_t> items = {1, 2, 3};
        rb::Blob stream = std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>(5000, 9));
        rb::State st;
        DropInPc()
        {
            ram.add(st);
            st.add(rb::memoryPiece("context", ctx, sizeof ctx));
            st.add({"items", [this](rb::Writer &w) { w.pod(uint32_t(items.size())); w.bytes(items.data(), items.size()); },
                    [this](rb::Reader &r) { items.resize(r.count(1)); r.bytes(items.data(), items.size()); }});
            st.add({"stream", [this](rb::Writer &w) { w.blob(stream); }, [this](rb::Reader &r) { stream = r.blob(); }});
            for (uint32_t i = 0; i < ram.ram.size(); ++i)
                ram.ram[i] = static_cast<uint8_t>(i * 13 + 1);
        }
        bool sameAs(const DropInPc &o) const { return ram.ram == o.ram.ram && std::memcmp(ctx, o.ctx, sizeof ctx) == 0 && items == o.items && *stream == *o.stream; }
    };

    // the donor's state at frame 900 (2 pages, the context, a longer list and a new stream changed since the baseline)
    struct DropInPair
    {
        DropInPc donor, joiner;
        rb::Snapshot donorBase, joinerBase, now;
        wotm::dropin::Baseline baseline;
        DropInPair()
        {
            donor.st.save(donorBase, 0);
            joiner.st.save(joinerBase, 0);
            baseline = wotm::dropin::baselineOf(donor.st, donorBase);
            donor.ram.write(3 * rb::kPageBytes + 100, 77);
            donor.ram.write(6 * rb::kPageBytes, 78);
            donor.ctx[50] = 5;
            donor.items = {4, 5, 6, 7, 8};
            donor.stream = std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>(3000, 4));
            donor.st.save(now, 900);
        }
    };

    // the joiner rebuilds the donor's state over its own baseline and loads it: every piece equals the donor's
    TEST(dropin_state_rebuilds_the_donors_over_the_joiners_baseline)
    {
        DropInPair p;
        const std::vector<uint8_t> data = wotm::dropin::encode(p.donor.st, p.now, p.baseline);
        rb::Snapshot got;
        std::string why;
        CHECK(wotm::dropin::decode(p.joiner.st, p.joinerBase, firstHash(p.joiner.st, p.joinerBase), kDropInRam, data.data(), data.size(), got, why));
        CHECK(why.empty() && got.frame == 900u);
        CHECK(!p.joiner.sameAs(p.donor));
        CHECK(p.joiner.st.load(got));
        CHECK(p.joiner.sameAs(p.donor));
    }

    // only what changed since the baseline travels: the written pages and chunks, and a stream the baseline doesn't hold
    TEST(dropin_state_sends_only_what_changed_since_the_baseline)
    {
        DropInPair p;
        const std::vector<uint8_t> data = wotm::dropin::encode(p.donor.st, p.now, p.baseline);
        CHECK(data.size() > 2u * rb::kPageBytes + 3000u);
        CHECK(data.size() < 2u * rb::kPageBytes + 3000u + 600u);   // the 2 pages, the new stream, the small pieces and the headers
        p.donor.stream = p.joiner.stream;   // the stream of the baseline: its hash goes, not its 5000 bytes
        p.donor.st.save(p.now, 901);
        CHECK(wotm::dropin::encode(p.donor.st, p.now, p.baseline).size() < 2u * rb::kPageBytes + 600u);
    }

    // a stream's samples load while it plays (the sound engine's loader), so at the fight's first frame one donor may hold all of them and
    // another none yet: once the samples are in, both send the same state, the stream as held, and a joiner rebuilds it from its own
    TEST(dropin_state_is_the_same_however_much_of_a_stream_each_donor_had_at_the_first_frame)
    {
        DropInPc a, b, joiner;
        const auto loading = [](DropInPc &pc) {   // the stream as the loader sees it: zeros until it fills them in place
            auto bytes = std::make_shared<std::vector<uint8_t>>(5000, 0);
            pc.stream = bytes;
            return bytes;
        };
        const auto aBytes = loading(a), bBytes = loading(b), joinerBytes = loading(joiner);
        rb::Snapshot aBase, bBase, joinerBase, aNow, bNow;
        std::fill(bBytes->begin(), bBytes->end(), 9);   // b's download was done by the first frame, a's and the joiner's not
        a.st.save(aBase, 0);
        b.st.save(bBase, 0);
        joiner.st.save(joinerBase, 0);
        const wotm::dropin::Baseline aBaseline = wotm::dropin::baselineOf(a.st, aBase), bBaseline = wotm::dropin::baselineOf(b.st, bBase);
        std::fill(aBytes->begin(), aBytes->end(), 9);
        std::fill(joinerBytes->begin(), joinerBytes->end(), 9);
        a.ctx[10] = b.ctx[10] = 7;
        a.st.save(aNow, 900);
        b.st.save(bNow, 900);
        const std::vector<uint8_t> fromA = wotm::dropin::encode(a.st, aNow, aBaseline), fromB = wotm::dropin::encode(b.st, bNow, bBaseline);
        CHECK(fromA == fromB);
        CHECK(fromA.size() < 600u);   // the stream is held: its hash travels, not its 5000 bytes
        rb::Snapshot got;
        std::string why;
        CHECK(wotm::dropin::decode(joiner.st, joinerBase, firstHash(joiner.st, joinerBase), kDropInRam, fromA.data(), fromA.size(), got, why));
        CHECK(joiner.st.load(got) && joiner.sameAs(a));
    }

    // a joiner whose own download of a held stream is not done yet rebuilds the state at once: the stream is named by its place in the
    // first frame, which both PCs hold alike, not by its samples, and the joiner's buffer fills in place as the loader goes on (a stream's
    // samples are what it sounds like, never game state)
    TEST(dropin_state_rebuilds_while_the_joiners_stream_still_loads)
    {
        DropInPc donor, joiner;
        auto joinerBytes = std::make_shared<std::vector<uint8_t>>(5000, 0);   // the joiner's loader has not filled it yet
        joiner.stream = joinerBytes;
        rb::Snapshot donorBase, joinerBase, now;
        donor.st.save(donorBase, 0);
        joiner.st.save(joinerBase, 0);
        const wotm::dropin::Baseline baseline = wotm::dropin::baselineOf(donor.st, donorBase);
        donor.ctx[10] = 7;
        donor.st.save(now, 900);
        const std::vector<uint8_t> data = wotm::dropin::encode(donor.st, now, baseline);
        CHECK(data.size() < 600u);   // the stream is held: it does not travel
        rb::Snapshot got;
        std::string why;
        CHECK(wotm::dropin::decode(joiner.st, joinerBase, firstHash(joiner.st, joinerBase), kDropInRam, data.data(), data.size(), got, why));
        CHECK(why.empty() && joiner.st.load(got));
        CHECK(joiner.stream.get() == joinerBytes.get());   // its own buffer, still loading
        std::fill(joinerBytes->begin(), joinerBytes->end(), 9);   // the loader finishes
        CHECK(joiner.sameAs(donor));
    }

    // two sounds may share one load (a stream started again while it loads) on one PC and have a load each on another: the snapshot's
    // table has an entry per stream saved either way, so a held stream's place names the same sound on both PCs, the joiner restores
    // each sound's own stream (no samples travel), and two donors whose loads were shared differently send the same bytes
    TEST(dropin_state_restores_each_stream_however_each_pc_shared_its_loads)
    {
        struct Streams
        {
            rb::Blob a, b, c;
            rb::State st;
            Streams()
            {
                st.add({"streams", [this](rb::Writer &w) { w.blob(a); w.blob(b); w.blob(c); },
                        [this](rb::Reader &r) { a = r.blob(); b = r.blob(); c = r.blob(); }});
            }
            void load(bool shared)   // a and b one stream (5000 bytes of 9), c another of the same size (of 4)
            {
                a = std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>(5000, 9));
                b = shared ? a : std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>(5000, 9));
                c = std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>(5000, 4));
            }
        };
        std::vector<std::vector<uint8_t>> sent;
        for (const bool donorShared : {false, true})
        {
            Streams donor, joiner;
            donor.load(donorShared);
            joiner.load(!donorShared);
            rb::Snapshot donorBase, joinerBase, now;
            donor.st.save(donorBase, 0);
            joiner.st.save(joinerBase, 0);
            const wotm::dropin::Baseline baseline = wotm::dropin::baselineOf(donor.st, donorBase);
            donor.st.save(now, 900);
            sent.push_back(wotm::dropin::encode(donor.st, now, baseline));
            joiner.a = joiner.b = joiner.c = {};
            rb::Snapshot got;
            std::string why;
            CHECK(wotm::dropin::decode(joiner.st, joinerBase, firstHash(joiner.st, joinerBase), kDropInRam, sent.back().data(), sent.back().size(), got, why));
            CHECK(why.empty() && joiner.st.load(got));
            CHECK(sent.back().size() < 600u);   // no samples travel
            CHECK(joiner.a && joiner.b && joiner.c && (*joiner.a)[0] == 9 && (*joiner.b)[0] == 9 && (*joiner.c)[0] == 4);   // each sound's own
            // the joiner's own buffers: a and b as the first frame's first stream of their samples, c as its own
            CHECK(joiner.a.get() == joinerBase.blobs[0].get() && joiner.b.get() == joinerBase.blobs[0].get() &&
                  joiner.c.get() == joinerBase.blobs[2].get());
        }
        CHECK(sent[0] == sent[1]);   // the donors' loads were shared differently, their states are the same bytes
    }

    // streams that stop or start after the first frame move the others' places in the table, and one started after it may share a
    // first-frame load on one PC and have its own on another: two donors still send the same bytes, and the joiner gets each sound's own
    // stream, one the first frame held from its own first frame and a new one with its samples
    TEST(dropin_state_names_each_stream_after_streams_stop_and_start_however_each_pc_shared_its_loads)
    {
        struct Streams
        {
            std::vector<rb::Blob> playing;
            rb::State st;
            Streams()
            {
                st.add({"streams",
                        [this](rb::Writer &w) {
                            w.pod(static_cast<uint32_t>(playing.size()));
                            for (const rb::Blob &b : playing)
                                w.blob(b);
                        },
                        [this](rb::Reader &r) {
                            playing.resize(r.count(sizeof(uint32_t)));
                            for (rb::Blob &b : playing)
                                b = r.blob();
                        }});
            }
        };
        const auto samples = [](uint8_t v) { return std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>(5000, v)); };
        // the first frame: x1 and x2 one stream (of 9), y another (of 4); `shared`: x1 and x2 share one load
        const auto firstFrame = [&](Streams &pc, bool shared) {
            const rb::Blob x1 = samples(9);
            pc.playing = {x1, shared ? x1 : samples(9), samples(4)};
        };
        std::vector<std::vector<uint8_t>> sent;
        for (const bool donorShared : {false, true})
        {
            Streams donor, joiner;
            firstFrame(donor, donorShared);
            firstFrame(joiner, !donorShared);
            rb::Snapshot donorBase, joinerBase, now;
            donor.st.save(donorBase, 0);
            joiner.st.save(joinerBase, 0);
            const wotm::dropin::Baseline baseline = wotm::dropin::baselineOf(donor.st, donorBase);
            // by frame 900 x1 stopped (x2 and y move up a place), d started x's stream again (sharing x1's load where x1 and x2 shared
            // one, a load of its own where they did not) and z started one the first frame did not hold (of 5)
            const rb::Blob x1 = donor.playing[0], d = donorShared ? x1 : samples(9);
            donor.playing = {donor.playing[1], donor.playing[2], d, samples(5)};
            donor.st.save(now, 900);
            sent.push_back(wotm::dropin::encode(donor.st, now, baseline));
            CHECK(sent.back().size() < 5000u + 600u);   // only z's samples travel
            joiner.playing.clear();
            rb::Snapshot got;
            std::string why;
            CHECK(wotm::dropin::decode(joiner.st, joinerBase, firstHash(joiner.st, joinerBase), kDropInRam, sent.back().data(), sent.back().size(), got, why));
            CHECK(why.empty() && joiner.st.load(got) && joiner.playing.size() == 4u);
            if (joiner.playing.size() != 4u)
                continue;
            // x2 and d as the first frame's x (its first place), y as its own, z with the donor's samples
            CHECK(joiner.playing[0].get() == joinerBase.blobs[0].get() && joiner.playing[2].get() == joinerBase.blobs[0].get());
            CHECK(joiner.playing[1].get() == joinerBase.blobs[2].get());
            CHECK(joiner.playing[3] && *joiner.playing[3] == *samples(5));
            CHECK(*joiner.playing[0] == *samples(9) && *joiner.playing[1] == *samples(4));
        }
        CHECK(sent.size() == 2u && sent[0] == sent[1]);   // the donors' loads were shared differently, their states are the same bytes
    }

    // a stream its piece reads from the disc itself (rb::Writer::blob's `remade`) travels as neither samples nor a place: the joiner's
    // piece makes it again from its own state. So a donor whose read of it failed partway, or whose download is not done, sends the same
    // bytes as one that has it all, and a stream started since the first frame sends none of its samples
    TEST(dropin_state_names_a_stream_its_piece_reads_itself_and_sends_none_of_its_samples)
    {
        struct Pc
        {
            rb::Blob held, started;   // a stream of the first frame, and one started since
            uint32_t place = 0;       // where they are on the disc, in the piece's own bytes
            rb::State st;
            Pc()
            {
                st.add({"streams", [this](rb::Writer &w) { w.pod(place); w.blob(held, true); w.blob(started, true); },
                        [this](rb::Reader &r) { place = r.pod<uint32_t>(); held = r.blob(); started = r.blob(); }});
            }
        };
        const auto samples = [](size_t in) {   // 5000 bytes of 9, of which only the first `in` arrived (the rest is zeros)
            std::vector<uint8_t> v(5000, 0);
            std::fill(v.begin(), v.begin() + ptrdiff_t(in), 9);
            return std::make_shared<const std::vector<uint8_t>>(std::move(v));
        };
        std::vector<std::vector<uint8_t>> sent;
        for (const size_t in : {size_t(5000), size_t(1200)})   // a donor with all of it, one whose read failed after 1200 bytes
        {
            Pc donor, joiner;
            donor.held = samples(in);
            joiner.held = samples(5000);
            rb::Snapshot donorBase, joinerBase, now;
            donor.st.save(donorBase, 0);
            joiner.st.save(joinerBase, 0);
            const wotm::dropin::Baseline baseline = wotm::dropin::baselineOf(donor.st, donorBase);
            donor.place = 77;
            donor.started = samples(in);
            donor.st.save(now, 900);
            sent.push_back(wotm::dropin::encode(donor.st, now, baseline));
            CHECK(sent.back().size() < 600u);   // no samples travel, not even the new stream's
            rb::Snapshot got;
            std::string why;
            CHECK(wotm::dropin::decode(joiner.st, joinerBase, firstHash(joiner.st, joinerBase), kDropInRam, sent.back().data(), sent.back().size(), got, why));
            CHECK(why.empty() && got.blobs.size() == 2u && got.remade == std::vector<uint8_t>({1, 1}));
            CHECK(!got.blobs[0] && !got.blobs[1]);   // for the joiner's piece to make again
            CHECK(joiner.st.load(got) && joiner.place == 77u && !joiner.held && !joiner.started);
        }
        CHECK(sent[0] == sent[1]);   // the failed read changes nothing the donor sends
    }

    // a page outside the baseline's ranges (RAM in use that grew) travels whole; a joiner reading it gets the donor's ranges
    TEST(dropin_state_carries_pages_outside_the_baseline_ranges)
    {
        DropInPc donor, joiner;
        donor.ram.ranges = {{0u, 6u * rb::kPageBytes}, {7u * rb::kPageBytes, 8u * rb::kPageBytes}};
        joiner.ram.ranges = donor.ram.ranges;
        rb::Snapshot base, joinerBase, now;
        donor.st.save(base, 0);
        joiner.st.save(joinerBase, 0);
        const wotm::dropin::Baseline b = wotm::dropin::baselineOf(donor.st, base);
        donor.ram.ranges = {{0u, 8u * rb::kPageBytes}};
        donor.ram.write(6u * rb::kPageBytes + 1, 33);
        donor.st.save(now, 950);
        const std::vector<uint8_t> data = wotm::dropin::encode(donor.st, now, b);
        CHECK(data.size() < 2u * rb::kPageBytes + 600u);   // page 6 (outside the first frame's ranges) and the one written
        rb::Snapshot got;
        std::string why;
        CHECK(wotm::dropin::decode(joiner.st, joinerBase, firstHash(joiner.st, joinerBase), kDropInRam, data.data(), data.size(), got, why));
        CHECK(got.pagedRanges == now.pagedRanges && got.paged == now.paged);
    }

    // a donor that holds the first frame itself sends each changed chunk and page XORed with it: the joiner rebuilds the same snapshot
    // as from the plain state, and a page with one byte written travels as almost all zeros
    TEST(dropin_state_xored_with_the_first_frame_rebuilds_the_same_snapshot)
    {
        DropInPair p;
        const std::vector<uint8_t> plain = wotm::dropin::encode(p.donor.st, p.now, p.baseline);
        const std::vector<uint8_t> xored = wotm::dropin::encode(p.donor.st, p.now, p.baseline, &p.donorBase);
        CHECK(xored.size() == plain.size() && xored != plain);
        const auto zeros = [](const std::vector<uint8_t> &v) { return std::count(v.begin(), v.end(), uint8_t(0)); };
        CHECK(zeros(xored) > zeros(plain) + 2 * rb::kPageBytes - 100);   // the 2 pages written, a byte each
        rb::Snapshot fromPlain, fromXored;
        std::string why;
        CHECK(wotm::dropin::decode(p.joiner.st, p.joinerBase, firstHash(p.joiner.st, p.joinerBase), kDropInRam, plain.data(), plain.size(), fromPlain, why));
        CHECK(wotm::dropin::decode(p.joiner.st, p.joinerBase, firstHash(p.joiner.st, p.joinerBase), kDropInRam, xored.data(), xored.size(), fromXored, why));
        CHECK(why.empty() && fromXored.frame == 900u);
        CHECK(fromXored.bytes == fromPlain.bytes && fromXored.ends == fromPlain.ends && fromXored.paged == fromPlain.paged &&
              fromXored.pagedRanges == fromPlain.pagedRanges);
        CHECK(p.joiner.st.load(fromXored) && p.joiner.sameAs(p.donor));
    }

    // a piece whose size changed since the first frame has no counterpart there: in a XORed state its chunks travel as they are
    TEST(dropin_state_xored_carries_a_piece_whose_size_changed_as_it_is)
    {
        DropInPc donor, joiner;
        rb::Snapshot donorBase, joinerBase, now;
        donor.st.save(donorBase, 0);
        joiner.st.save(joinerBase, 0);
        const wotm::dropin::Baseline baseline = wotm::dropin::baselineOf(donor.st, donorBase);
        donor.items = {4, 5, 6, 7, 8};
        donor.st.save(now, 900);
        const std::vector<uint8_t> data = wotm::dropin::encode(donor.st, now, baseline, &donorBase);
        const std::vector<uint8_t> asItIs = {5, 0, 0, 0, 4, 5, 6, 7, 8};   // the piece's bytes: its count, then the list
        CHECK(std::search(data.begin(), data.end(), asItIs.begin(), asItIs.end()) != data.end());
        rb::Snapshot got;
        std::string why;
        CHECK(wotm::dropin::decode(joiner.st, joinerBase, firstHash(joiner.st, joinerBase), kDropInRam, data.data(), data.size(), got, why));
        CHECK(why.empty() && joiner.st.load(got) && joiner.sameAs(donor));
    }

    // a page outside the first frame's ranges (RAM in use that grew) has no counterpart there: it travels as it is, the pages beside it
    // XORed, and the joiner rebuilds the donor's ranges and bytes
    TEST(dropin_state_xored_carries_pages_outside_the_baseline_ranges)
    {
        DropInPc donor, joiner;
        donor.ram.ranges = {{0u, 6u * rb::kPageBytes}, {7u * rb::kPageBytes, 8u * rb::kPageBytes}};
        joiner.ram.ranges = donor.ram.ranges;
        rb::Snapshot base, joinerBase, now;
        donor.st.save(base, 0);
        joiner.st.save(joinerBase, 0);
        const wotm::dropin::Baseline b = wotm::dropin::baselineOf(donor.st, base);
        donor.ram.ranges = {{0u, 8u * rb::kPageBytes}};
        donor.ram.write(6u * rb::kPageBytes + 1, 33);
        donor.ram.write(5u * rb::kPageBytes + 9, 34);
        donor.st.save(now, 950);
        const std::vector<uint8_t> data = wotm::dropin::encode(donor.st, now, b, &base);
        const auto travels = [&data, &now](uint32_t page) {   // the page's bytes as they are, somewhere in the state
            const auto at = now.paged.begin() + std::ptrdiff_t(page * rb::kPageBytes);
            return std::search(data.begin(), data.end(), at, at + rb::kPageBytes) != data.end();
        };
        CHECK(travels(6));    // outside the first frame's ranges: as it is
        CHECK(!travels(5));   // inside them: XORed
        rb::Snapshot got;
        std::string why;
        CHECK(wotm::dropin::decode(joiner.st, joinerBase, firstHash(joiner.st, joinerBase), kDropInRam, data.data(), data.size(), got, why));
        CHECK(why.empty() && got.pagedRanges == now.pagedRanges && got.paged == now.paged);
    }

    // a joiner whose own first frame differs from the donor's would rebuild the wrong state (the chunks that did not travel, and with
    // XOR the ones that did, come from its own first frame): the state names the donor's first frame and such a joiner refuses it
    TEST(dropin_state_built_on_another_first_frame_is_refused)
    {
        DropInPair p;
        DropInPc other;
        other.ram.write(2 * rb::kPageBytes + 7, 99);
        rb::Snapshot otherBase;
        other.st.save(otherBase, 0);
        for (const rb::Snapshot *first : {static_cast<const rb::Snapshot *>(nullptr), static_cast<const rb::Snapshot *>(&p.donorBase)})
        {
            const std::vector<uint8_t> data = wotm::dropin::encode(p.donor.st, p.now, p.baseline, first);
            rb::Snapshot got;
            std::string why;
            CHECK(!wotm::dropin::decode(other.st, otherBase, firstHash(other.st, otherBase), kDropInRam, data.data(), data.size(), got, why));
            CHECK(why == "the state was built on another first frame");
        }
    }

    // the state comes from another player's machine: a build with other pieces, any cut and any damaged byte is refused or yields a
    // snapshot, never a crash or a read out of bounds, whether it travels plain or XORed with the first frame
    TEST(dropin_state_from_another_build_or_damaged_is_refused)
    {
        DropInPair p;
        for (const rb::Snapshot *first : {static_cast<const rb::Snapshot *>(nullptr), static_cast<const rb::Snapshot *>(&p.donorBase)})
        {
            const std::vector<uint8_t> data = wotm::dropin::encode(p.donor.st, p.now, p.baseline, first);
            rb::Snapshot got;
            std::string why;
            uint32_t extra = 0;
            rb::State other;
            p.joiner.ram.add(other);
            other.add(rb::memoryPiece("something else", &extra, sizeof extra));
            CHECK(!wotm::dropin::decode(other, p.joinerBase, firstHash(other, p.joinerBase), kDropInRam, data.data(), data.size(), got, why) && !why.empty());
            for (size_t n = 0; n < data.size(); n += 7)
                CHECK(!wotm::dropin::decode(p.joiner.st, p.joinerBase, firstHash(p.joiner.st, p.joinerBase), kDropInRam, data.data(), n, got, why));
            // a paged range whose end is not a page boundary (the snapshot's ranges always are)
            std::vector<uint8_t> unaligned = data;
            // magic, frame, layout, first-frame hash, XORed flag, piece count, range count, the first range's start
            const size_t rangeEnd = 4 + 4 + 8 + 8 + 1 + 4 + 4 + 4;
            const uint32_t odd = 8u * rb::kPageBytes - 100u;
            std::memcpy(unaligned.data() + rangeEnd, &odd, sizeof odd);
            CHECK(!wotm::dropin::decode(p.joiner.st, p.joinerBase, firstHash(p.joiner.st, p.joinerBase), kDropInRam, unaligned.data(), unaligned.size(), got, why) && why == "bad paged ranges");
            // a range past this PC's paged memory (its restore would write beyond the RAM), or a first range that doesn't start at 0
            std::vector<uint8_t> past = data;
            const uint32_t far = kDropInRam + rb::kPageBytes;
            std::memcpy(past.data() + rangeEnd, &far, sizeof far);
            CHECK(!wotm::dropin::decode(p.joiner.st, p.joinerBase, firstHash(p.joiner.st, p.joinerBase), kDropInRam, past.data(), past.size(), got, why) && why == "bad paged ranges");
            std::vector<uint8_t> offset = data;
            const uint32_t page = rb::kPageBytes;
            std::memcpy(offset.data() + rangeEnd - 4, &page, sizeof page);
            CHECK(!wotm::dropin::decode(p.joiner.st, p.joinerBase, firstHash(p.joiner.st, p.joinerBase), kDropInRam, offset.data(), offset.size(), got, why) && why == "bad paged ranges");
            std::mt19937 rng(5);
            for (int i = 0; i < 300; ++i)
            {
                std::vector<uint8_t> bad = data;
                for (int k = 0; k < 3; ++k)
                    bad[rng() % bad.size()] = static_cast<uint8_t>(rng());
                wotm::dropin::decode(p.joiner.st, p.joinerBase, firstHash(p.joiner.st, p.joinerBase), kDropInRam, bad.data(), bad.size(), got, why);
            }
        }
    }

    // ---- a member's answer to the server's ask for the room's state at a frame (wotm_dropin.hpp DonorAnswer) ----

    using Step = wotm::dropin::DonorAnswer::Step;
    constexpr uint32_t kNoAsk = wotm::dropin::kNoFrame;

    // without rollback the live state at the asked frame's boundary is the room's: sent there, once; a frame past it can't be sent
    TEST(dropin_donor_without_rollback_sends_the_live_state_at_the_frame_asked)
    {
        wotm::dropin::DonorAnswer d;
        CHECK(d.boundary(kNoAsk, 100, false, false, false) == Step::None);
        CHECK(d.boundary(105, 100, false, false, false) == Step::None);
        CHECK(d.boundary(105, 105, false, false, false) == Step::Send);
        CHECK(d.boundary(105, 106, false, false, false) == Step::None);   // answered: the ask stays up until the state is handed over
        CHECK(d.boundary(110, 112, false, false, false) == Step::Late);
        CHECK(d.boundary(110, 113, false, false, false) == Step::None);
    }

    // with rollback the boundary of the frame asked may run on predicted inputs: the live state is kept there and sent only once the
    // frame is final (every input up to it arrived and every prediction before it was checked)
    TEST(dropin_donor_with_rollback_sends_the_kept_state_once_the_frame_is_final)
    {
        wotm::dropin::DonorAnswer d;
        CHECK(d.boundary(105, 104, false, true, false) == Step::None);
        CHECK(d.boundary(105, 105, false, true, false) == Step::Keep);
        CHECK(d.boundary(105, 106, false, true, false) == Step::None);      // frame 105 isn't final yet
        CHECK(d.boundary(105, 107, false, true, true) == Step::SendKept);
        CHECK(d.boundary(105, 108, false, true, true) == Step::None);
    }

    // a redo that passes the frame asked again (a prediction before it was wrong) keeps the corrected state; redone frames past it do
    // nothing, and the state goes out at the present once the frame is final
    TEST(dropin_donor_with_rollback_keeps_the_state_again_when_a_redo_passes_the_frame)
    {
        wotm::dropin::DonorAnswer d;
        CHECK(d.boundary(105, 105, false, true, false) == Step::Keep);
        CHECK(d.boundary(105, 106, false, true, false) == Step::None);
        CHECK(d.boundary(105, 104, true, true, false) == Step::None);     // the redo from frame 104
        CHECK(d.boundary(105, 105, true, true, false) == Step::Keep);
        CHECK(d.boundary(105, 106, true, true, false) == Step::None);
        CHECK(d.boundary(105, 107, false, true, false) == Step::None);    // back at the present, 105 not final
        CHECK(d.boundary(105, 108, false, true, true) == Step::SendKept);
    }

    // an ask that arrives during a redo of the frame asked is answered from that pass; one whose frame went by before the ask came is
    // late only once that frame is final: until then a redo may still pass it (an ask delayed on the way can be answered from the redo)
    TEST(dropin_donor_with_rollback_keeps_a_redone_frame_and_is_late_past_one_never_passed)
    {
        wotm::dropin::DonorAnswer d;
        CHECK(d.boundary(105, 105, true, true, false) == Step::Keep);
        CHECK(d.boundary(105, 109, false, true, true) == Step::SendKept);
        wotm::dropin::DonorAnswer redo;
        CHECK(redo.boundary(105, 107, false, true, false) == Step::None);    // the ask came past the frame, which isn't final yet
        CHECK(redo.boundary(105, 105, true, true, false) == Step::Keep);     // a redo passes it: kept
        CHECK(redo.boundary(105, 108, false, true, true) == Step::SendKept);
        wotm::dropin::DonorAnswer late;
        CHECK(late.boundary(105, 107, false, true, false) == Step::None);
        CHECK(late.boundary(105, 108, false, true, true) == Step::Late);     // final and nothing kept: nothing to send
        CHECK(late.boundary(105, 109, false, true, true) == Step::None);
    }

    // ---- a world fight's seats 5 to 8 change hands between the game's AI and a player at a frame (wotm_seats.hpp) ----

    // the seat follows its input's bot mark: the AI while it carries it, the pad from the frame it doesn't; an unchanged seat writes nothing
    TEST(seat_follows_the_bot_mark_of_its_input)
    {
        wotm::seats::Seat s = wotm::seats::Seat::bot();
        const auto stay = wotm::seats::update(s, true, 0x3F000000u);
        CHECK(stay.ai && !stay.write);
        const auto taken = wotm::seats::update(s, false, 0x3F000000u);   // a joiner's frame: the pad, damage factor 1
        CHECK(!taken.ai && taken.write && taken.damage == wotm::seats::kOne);
        const auto again = wotm::seats::update(s, false, wotm::seats::kOne);
        CHECK(!again.ai && !again.write);
    }

    // handed back, the seat gets the AI's own damage factor again (the one it had when the player took it over)
    TEST(seat_handed_back_gets_the_ais_damage_factor_again)
    {
        wotm::seats::Seat s = wotm::seats::Seat::bot();
        wotm::seats::update(s, false, 0x3F400000u);   // 0.75, the AI's
        const auto back = wotm::seats::update(s, true, wotm::seats::kOne);
        CHECK(back.ai && back.write && back.damage == 0x3F400000u);
    }

    // a seat a player held from the start, handed to the AI: no AI factor was ever seen, so the current one stays (its next spawn sets the AI's)
    TEST(seat_held_from_the_start_keeps_its_factor_when_handed_back)
    {
        wotm::seats::Seat s = wotm::seats::Seat::player();
        const auto back = wotm::seats::update(s, true, wotm::seats::kOne);
        CHECK(back.ai && !back.write);
        const auto taken = wotm::seats::update(s, false, 0x3F200000u);
        CHECK(!taken.ai && taken.write && taken.damage == wotm::seats::kOne);
    }

    // a parked fight's game has its starters as players (WOTM_NETPARK=<n>): a seat of theirs is its own game slot, and the pad seats after
    // them are the game's AIs, which TheGame keeps from slot 4 on. With 4 players every seat is its own slot
    TEST(seat_slots_follow_the_games_players)
    {
        namespace st = wotm::seats;
        CHECK(st::slotOfSeat(0, 1) == 0 && st::slotOfSeat(1, 1) == 4 && st::slotOfSeat(7, 1) == 10);
        CHECK(st::slotOfSeat(1, 2) == 1 && st::slotOfSeat(2, 2) == 4 && st::slotOfSeat(3, 3) == 4);
        bool same = true, back = true;
        for (int seat = 0; seat < 16; ++seat)
            same = same && st::slotOfSeat(seat, 4) == seat;
        for (int players = 1; players <= 4; ++players)
            for (int seat = 0; seat < players + 12; ++seat)
                back = back && st::seatOfSlot(st::slotOfSeat(seat, players), players) == seat;
        CHECK(same && back);
        CHECK(st::seatOfSlot(2, 1) == -1 && st::seatOfSlot(3, 3) == -1);   // a player slot the game does not have
        CHECK(st::slotOfSeat(-1, 1) == -1 && st::seatOfSlot(-1, 1) == -1);
    }

    // WOTM_NETPARK=<n> (1 to 4) is the game's players; unset or anything else, the game's usual 4
    TEST(seat_game_players_come_from_the_park_variable)
    {
        namespace st = wotm::seats;
        CHECK(st::gamePlayers(nullptr) == 4 && st::gamePlayers("") == 4 && st::gamePlayers("0") == 4 && st::gamePlayers("5") == 4);
        CHECK(st::gamePlayers("1") == 1 && st::gamePlayers("2") == 2 && st::gamePlayers("4") == 4);
    }

    // the game holds 12 AIs (TheGame::m_monsters[4..15]), so a fight of n seats has at least n - 12 game players, whatever WOTM_NETPARK
    // asks: a park value too low for the seats never puts a seat past the 12 pad seats
    TEST(seat_game_players_are_at_least_the_seats_past_twelve)
    {
        namespace st = wotm::seats;
        CHECK(st::fightGamePlayers(8, 1) == 1 && st::fightGamePlayers(13, 1) == 1 && st::fightGamePlayers(14, 1) == 2);
        CHECK(st::fightGamePlayers(16, 1) == 4 && st::fightGamePlayers(16, 2) == 4 && st::fightGamePlayers(16, 4) == 4);
        CHECK(st::fightGamePlayers(2, 4) == 2 && st::fightGamePlayers(8, 4) == 4);
        bool inRange = true;
        for (int seats = 1; seats <= 16; ++seats)
            for (int want = 1; want <= 4; ++want)
                inRange = inRange && seats - 1 - st::fightGamePlayers(seats, want) < 12;   // the last seat's pad AI index
        CHECK(inRange);
    }

    // past 16 seats the game holds 26 AIs on the past-16 tables (TheGame::m_monsters[4..29], wotm_bigfight.hpp): a fight of 30 seats
    // has its 4 players and 26 pad seats, each with a chase camera
    TEST(seat_game_players_past_16_seats_use_the_past_16_tables)
    {
        namespace st = wotm::seats;
        CHECK(st::fightGamePlayers(30, 4) == 4 && st::fightGamePlayers(30, 1) == 4 && st::fightGamePlayers(29, 2) == 3);
        CHECK(st::fightGamePlayers(17, 1) == 1 && st::fightGamePlayers(16, 1) == 4);   // 16 seats: the game's 12 AIs, as before
        bool inRange = true;
        for (int seats = 17; seats <= 30; ++seats)
            for (int want = 1; want <= 4; ++want)
                inRange = inRange && seats - 1 - st::fightGamePlayers(seats, want) < 26;   // the last seat's pad AI index
        CHECK(inRange && wotm::chasecam::kSeats == 26);
    }

    // seats past 16 need the past-16 tables (WOTM_PAST16=1, 128 MB): without them the game holds 12 AIs, so WOTM_PLAYERS past 16 is
    // refused rather than putting pad seats on AI slots the fight has not formed
    TEST(seat_players_past_16_only_with_the_past_16_tables)
    {
        namespace st = wotm::seats;
        CHECK(st::maxSeats(false) == 16 && st::maxSeats(true) == 30);
        CHECK(st::maxSeats(false) - st::fightGamePlayers(st::maxSeats(false), 4) <= st::gameAiSeats(st::maxSeats(false)));
        CHECK(st::maxSeats(true) - st::fightGamePlayers(st::maxSeats(true), 4) <= st::gameAiSeats(st::maxSeats(true)));
        // the game players from the environment: WOTM_PLAYERS past 16 counts only on the past-16 tables (else the game ignores it, as the
        // runtime does: wotm_overrides.cpp), so the slots every reader of the seats computes match the game's
        CHECK(st::gamePlayersOf("30", "1", true) == 4 && st::gamePlayersOf("30", "1", false) == 1);
        CHECK(st::gamePlayersOf("20", "2", true) == 2 && st::gamePlayersOf("16", "1", false) == 4 && st::gamePlayersOf(nullptr, "2", false) == 2);
    }

    // a spectator never follows a parked seat (it would see the place far below the stage): one it picks or follows that parks moves
    // to the first seat not parked, and Tab skips the parked ones
    TEST(seat_a_spectator_follows_only_seats_not_parked)
    {
        namespace st = wotm::seats;
        const uint32_t parked = 0b11111110u;   // a solo start on 8 seats: seats 2 to 8 parked
        CHECK(st::followableSeat(0, parked, 8) == 0 && st::followableSeat(4, parked, 8) == 0);
        CHECK(st::followableSeat(4, 0b00001110u, 8) == 4 && st::followableSeat(-1, parked, 8) == -1);
        CHECK(st::followableSeat(3, 0xFFu, 8) == -1);   // nobody to follow: every view
        CHECK(st::nextFollowableSeat(0, 0b01101110u, 8) == 4 && st::nextFollowableSeat(4, 0b01101110u, 8) == 7);
        CHECK(st::nextFollowableSeat(7, 0b01101110u, 8) == 0 && st::nextFollowableSeat(2, 0xFFu, 8) == -1);
    }

    // the seats are host state a snapshot holds: plain bytes with no padding
    TEST(seat_is_plain_bytes)
    {
        CHECK(std::is_trivially_copyable_v<wotm::seats::Seat> && std::has_unique_object_representations_v<wotm::seats::Seat>);
    }

    // A count read from a snapshot can't ask for more items than the bytes left could hold (a damaged snapshot fails, it doesn't allocate)
    TEST(rollback_reader_counts_fit_the_bytes_left)
    {
        std::vector<uint8_t> bytes;
        std::vector<rb::Blob> blobs;
        rb::Writer w{bytes, blobs};
        w.pod(uint32_t(3));
        w.bytes("abcdef", 6);
        w.pod(uint32_t(0x7FFFFFFFu));
        rb::Reader r{bytes.data(), bytes.data() + bytes.size(), blobs};
        CHECK(r.count(2) == 3 && r.ok);
        char six[6];
        r.bytes(six, 6);
        CHECK(r.count(1) == 0 && !r.ok);
    }

    // Snapshots with a different number of pieces are not equal
    TEST(rollback_compare_sees_another_piece_count)
    {
        uint32_t a = 1, b = 2;
        rb::State one, two;
        one.add(rb::memoryPiece("a", &a, sizeof a));
        two.add(rb::memoryPiece("a", &a, sizeof a));
        two.add(rb::memoryPiece("b", &b, sizeof b));
        rb::Snapshot s1, s2;
        one.save(s1, 0);
        two.save(s2, 0);
        CHECK(!two.compare(s1, s2).equal);
    }

    // A bank of the game's format (Bank::parse): sound 0 is a tone, a RAND_PLAY between two tones (state kept in the grain) and an
    // LFO on the pitch; sound 1 a tone whose sample loops; sound 2 starts sound 1 as a child, then branches to sound 0. Sample 0
    // (offset 0) loops, sample 1 (offset 64) ends after 2 blocks.
    std::vector<uint8_t> testSoundBank()
    {
        struct G { uint32_t type; int32_t delay; uint8_t raw[0x20]; };
        auto tone = [](int32_t delay, uint32_t sample) {
            G g{wotm::snd::G_TONE, delay, {}};
            g.raw[1] = 100;   // vol
            g.raw[2] = 60;    // centerNote
            g.raw[6] = 0;
            g.raw[7] = 127;
            g.raw[10] = 0x0F;  // adsr1: fast attack
            g.raw[12] = 0xC0;  // adsr2
            std::memcpy(g.raw + 16, &sample, 4);
            return g;
        };
        auto param = [](G g, int i, int16_t v) { std::memcpy(g.raw + 2 * i, &v, 2); return g; };
        auto i32 = [](G g, int o, int32_t v) { std::memcpy(g.raw + o, &v, 4); return g; };
        G lfo{wotm::snd::G_LFO, 0, {}};
        lfo.raw[1] = wotm::snd::Lfo::PMod;
        lfo.raw[3] = wotm::snd::Lfo::Sine;
        lfo.raw[6] = 0x40;   // depth
        lfo.raw[12] = 0x10;  // step size
        const std::vector<std::vector<G>> sounds = {
            {lfo, tone(0, 64), param(param(G{wotm::snd::G_RAND_PLAY, 20, {}}, 0, 2), 1, 1), tone(0, 0), tone(0, 64), tone(30, 64)},
            {tone(0, 0)},
            {i32(G{wotm::snd::G_STARTCHILD, 0, {}}, 12, 1), i32(G{wotm::snd::G_BRANCH, 40, {}}, 12, 0)},
        };
        std::vector<uint8_t> blk(0x40, 0);
        std::memcpy(blk.data(), "SBlk", 4);
        blk[4] = 1;
        std::memcpy(blk.data() + 12, "TSET", 4);
        const int16_t n = int16_t(sounds.size());
        std::memcpy(blk.data() + 0x16, &n, 2);
        const uint32_t firstSound = 0x40, firstGrain = firstSound + 12u * uint32_t(sounds.size());
        std::memcpy(blk.data() + 0x1c, &firstSound, 4);
        std::memcpy(blk.data() + 0x20, &firstGrain, 4);
        uint32_t grainAt = 0;
        std::vector<uint8_t> grains;
        for (const auto &s : sounds)
        {
            uint8_t rec[12] = {100, 0, 0, 0, uint8_t(s.size()), 0, 0, 0};
            std::memcpy(rec + 8, &grainAt, 4);
            blk.insert(blk.end(), rec, rec + 12);
            for (const G &g : s)
            {
                const auto *b = reinterpret_cast<const uint8_t *>(&g);
                grains.insert(grains.end(), b, b + 0x28);
                grainAt += 0x28;
            }
        }
        blk.insert(blk.end(), grains.begin(), grains.end());
        std::vector<uint8_t> samples(96, 0);
        for (size_t b = 0; b < samples.size(); b += 16)
        {
            samples[b] = 0x12;   // shift 2, filter 1
            for (size_t i = 2; i < 16; ++i)
                samples[b + i] = uint8_t(0x35 + 7 * (b + i));
        }
        samples[1] = 4;        // sample 0: loop start
        samples[48 + 1] = 3;   // its 4th block: end, loop
        samples[80 + 1] = 1;   // sample 1 (offset 64): end
        std::vector<uint8_t> file(0x18, 0);
        const uint32_t hdr[6] = {0, 2, 0x18, uint32_t(blk.size()), uint32_t(0x18 + blk.size()), uint32_t(samples.size())};
        std::memcpy(file.data(), hdr, sizeof hdr);
        file.insert(file.end(), blk.begin(), blk.end());
        file.insert(file.end(), samples.begin(), samples.end());
        return file;
    }

    // The disc as the engine's reader sees it: the test bank at LSN 700, padded to whole sectors
    void useTestBankDisc(wotm::snd::Engine &e)
    {
        static std::vector<uint8_t> disc;
        disc = testSoundBank();
        disc.resize((disc.size() + 2047) / 2048 * 2048);
        e.setReader([](uint32_t lsn, uint32_t sectors, uint8_t *dst) {
            if (lsn != 700 || size_t(sectors) * 2048 > disc.size())
                return false;
            std::memcpy(dst, disc.data(), size_t(sectors) * 2048);
            return true;
        });
    }

    // The sound engine is game state in a deterministic match (the game polls it: playing, tick count). A snapshot restored brings back
    // every sound, voice, handle, grain state and random draw: the same calls afterwards give the same handles, ticks and samples, and
    // a sound started after the snapshot is gone
    TEST(sound_engine_snapshot_replays_the_same_frames)
    {
        auto &e = wotm::snd::Engine::get();
        useTestBankDisc(e);
        e.setFrameLocked(true);
        const uint32_t bank = e.loadBank(700, 0);
        CHECK(bank != 0);
        std::vector<int16_t> drain(2 * 800 * 4);
        auto frame = [&](std::vector<int16_t> &out) {
            e.advanceFrame(1);
            std::vector<int16_t> buf(2 * 800);
            e.mix(buf.data(), 800);
            out.insert(out.end(), buf.begin(), buf.end());
        };
        const uint32_t first = e.play(bank, 0, 0x400, 0, 0, 0), looping = e.play(bank, 1, 0x400, 30, 0, 0);
        std::vector<int16_t> warm;
        for (int f = 0; f < 3; ++f)
            frame(warm);
        rb::State st;
        st.add(e.rollbackPiece());
        rb::Snapshot before, after, again;
        st.save(before, 0);
        auto run = [&](std::vector<uint32_t> &events, std::vector<int16_t> &samples) {
            for (int f = 0; f < 24; ++f)
            {
                if (f == 2)
                    events.push_back(e.play(bank, 1, 0x300, -1, 0, 0));
                if (f == 3)
                    events.push_back(e.play(bank, 2, 0x300, -1, 0, 0));
                if (f == 5)
                    events.push_back(e.play(bank, 0, 0x400, 90, 0, 100));
                if (f == 9)
                    e.setVolPan(looping, 0x200, 45);
                frame(samples);
                events.push_back(e.tickCount());
                events.push_back(e.playing(first) ? 1u : 0u);
                events.push_back(e.playing(looping) ? 1u : 0u);
            }
        };
        std::vector<uint32_t> ev1, ev2;
        std::vector<int16_t> out1, out2;
        run(ev1, out1);
        st.save(after, 24);
        const uint32_t late = ev1[6];   // the looping sound played at f == 2 (after the snapshot; frames 0 and 1 pushed 3 each)
        CHECK(e.playing(late));
        CHECK(st.load(before));
        CHECK(!e.playing(late) && e.playing(looping));
        run(ev2, out2);
        st.save(again, 24);
        CHECK(ev1 == ev2);
        CHECK(out1 == out2);
        CHECK(st.compare(after, again).equal);
        CHECK(std::any_of(out1.begin(), out1.end(), [](int16_t s) { return s != 0; }));
        e.stopAll();
        e.unloadBank(bank);
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // Restoring a snapshot and saving again gives the same bytes at every frame, also while a sound still holds a voice that ended
    // (a voice saved without samples: its sample count is saved as the 0 it restores with)
    TEST(sound_engine_snapshot_saves_what_it_restored)
    {
        auto &e = wotm::snd::Engine::get();
        useTestBankDisc(e);
        e.setFrameLocked(true);
        const uint32_t bank = e.loadBank(700, 0);
        CHECK(bank != 0);
        rb::State st;
        st.add(e.rollbackPiece());
        int mismatches = 0;
        for (int f = 0; f < 200; ++f)
        {
            if (f % 50 == 0)
                e.play(bank, 0, 0x400, 0, 0, 0);
            e.advanceFrame(1);
            std::vector<int16_t> buf(2 * 800);
            e.mix(buf.data(), 800);
            rb::Snapshot saved, again;
            st.save(saved, uint32_t(f));
            CHECK(st.load(saved));
            st.save(again, uint32_t(f));
            mismatches += st.compare(saved, again).equal ? 0 : 1;
        }
        CHECK(mismatches == 0);
        e.stopAll();
        e.unloadBank(bank);
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // A .VAG stream (mono, big-endian header, ADPCM from 0x30) read through the engine's sector reader: music and voices are streams
    std::vector<uint8_t> testStream(size_t sectors = 3)
    {
        std::vector<uint8_t> f(2048 * sectors, 0);
        std::memcpy(f.data(), "VAGp", 4);
        const uint32_t size = uint32_t(f.size() - 0x30), rate = 24000;
        for (int i = 0; i < 4; ++i)
        {
            f[12 + i] = uint8_t(size >> (24 - 8 * i));
            f[16 + i] = uint8_t(rate >> (24 - 8 * i));
        }
        for (size_t b = 0x30; b + 16 <= f.size(); b += 16)
        {
            f[b] = 0x23;
            for (size_t i = 2; i < 16; ++i)
                f[b + i] = uint8_t(0x41 + 3 * (b + i));
        }
        return f;
    }

    // What the page build waits for and a desktop build does not: its streams are downloads, a desktop's are files on disk
#ifdef __EMSCRIPTEN__
    constexpr uint32_t kDefaultMusicFrames = 30, kDefaultMusicMs = 20000;
#else
    constexpr uint32_t kDefaultMusicFrames = 0, kDefaultMusicMs = 0;
#endif

    // Runs of a stream's samples as the loader read them: when each began and ended, and how many sectors it asked for
    struct LoadRun
    {
        std::chrono::steady_clock::time_point from, to;
        uint32_t sectors = 0;
    };
    struct RunLog
    {
        std::mutex m;
        std::vector<LoadRun> runs;
        std::vector<LoadRun> snapshot()
        {
            std::lock_guard<std::mutex> g(m);
            return runs;
        }
    };
    // A reader of `music` from LSN `at` (each run of more than one sector taking `runMs`, logged) and of short streams, one at each LSN from
    // `at` + kVoiceAt on (logged in `voice`; each fits one run). The loader reads a stream's run k at its LSN plus the run's first sector
    constexpr uint32_t kVoiceAt = 4000;
    wotm::snd::Engine::Reader timedReader(uint32_t at, const std::vector<uint8_t> &music, const std::vector<uint8_t> &small, int runMs, RunLog &log, RunLog &voice)
    {
        return [at, &music, &small, runMs, &log, &voice](uint32_t lsn, uint32_t sectors, uint8_t *dst) {
            const bool isMusic = lsn >= at && lsn < at + kVoiceAt;
            const std::vector<uint8_t> &f = isMusic ? music : small;
            const uint32_t from = isMusic ? lsn - at : 0;
            if (lsn < at || (uint64_t(from) + sectors) * 2048u > f.size())
                return false;
            LoadRun r{std::chrono::steady_clock::now(), {}, sectors};
            if (isMusic && sectors > 1)
                std::this_thread::sleep_for(std::chrono::milliseconds(runMs));
            std::memcpy(dst, f.data() + size_t(from) * 2048u, sectors * 2048u);
            r.to = std::chrono::steady_clock::now();
            if (sectors > 1)
            {
                RunLog &to = isMusic ? log : voice;
                std::lock_guard<std::mutex> g(to.m);
                to.runs.push_back(r);
            }
            return true;
        };
    }
    // A stream on the test's disc: its file from LSN `lsn` on, and how long its header read takes (a download: the music's waits apply)
    struct DiscFile
    {
        uint32_t lsn;
        const std::vector<uint8_t> *file;
        int headerMs = 0;
    };
    // A reader of whole streams: a stream's run k at its LSN plus the run's first sector, each run (every read but the header's, its first
    // sector alone) logged under its stream's LSN in `log`. A read out of every stream fails, and a load that breaks off reads fewer
    // sectors (sectorsOf)
    struct DiscLog
    {
        std::mutex m;
        std::vector<std::pair<uint32_t, uint32_t>> runs;   // stream LSN, sectors
    };
    wotm::snd::Engine::Reader discReader(std::vector<DiscFile> files, DiscLog &log)
    {
        return [files, &log](uint32_t lsn, uint32_t sectors, uint8_t *dst) {
            for (const DiscFile &d : files)
            {
                const uint32_t have = uint32_t(d.file->size() / 2048u);
                if (lsn < d.lsn || lsn >= d.lsn + have)
                    continue;
                const uint32_t from = lsn - d.lsn;
                if (from + sectors > have)
                    return false;
                if (from == 0 && sectors == 1 && d.headerMs)
                    std::this_thread::sleep_for(std::chrono::milliseconds(d.headerMs));
                std::memcpy(dst, d.file->data() + size_t(from) * 2048u, sectors * 2048u);
                if (from > 0 || sectors > 1)
                {
                    std::lock_guard<std::mutex> g(log.m);
                    log.runs.emplace_back(d.lsn, sectors);
                }
                return true;
            }
            return false;
        };
    }
    // The sectors read of the stream at `lsn` in its runs: all of them (testStream's count) once it loaded whole
    uint32_t sectorsOf(DiscLog &log, uint32_t lsn)
    {
        std::lock_guard<std::mutex> g(log.m);
        uint32_t n = 0;
        for (const auto &r : log.runs)
            if (r.first == lsn)
                n += r.second;
        return n;
    }
    double msBetween(std::chrono::steady_clock::time_point a, std::chrono::steady_clock::time_point b)
    {
        return std::chrono::duration<double, std::milli>(b - a).count();
    }
    void settleStreams(wotm::snd::Engine &e, int ms)
    {
        for (int i = 0; i < ms / 5 && !e.streamsLoaded(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    // Music is big: its samples are read only once the game has run frames (the stage is on screen), so the downloads of a first fight
    // are the fight's; a voice or any small stream loads at once, and a tool that waits for the streams does not wait for frames
    TEST(sound_engine_big_stream_loads_after_the_stage_is_on_screen)
    {
        auto &e = wotm::snd::Engine::get();
        const std::vector<uint8_t> big = testStream(1500);   // 3 MB: music
        const std::vector<uint8_t> small = testStream();
        DiscLog log;
        e.setReader(discReader({{700, &big, 200}, {2701, &small}}, log));   // 200 ms: a download, the header read of music that is not cached
        e.setFrameLocked(true);
        e.setMusicLoadDelay(30, 2500);
        const uint32_t voice = e.playStream(2701, 0x400, 0, 1);
        CHECK(voice != 0);
        auto settle = [&](auto done) {
            for (int i = 0; i < 400 && !done(); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
        };
        settle([&] { return e.streamsLoaded(); });
        CHECK(e.streamsLoaded());   // a small stream: no wait
        const uint32_t music = e.playStream(700, 0x400, 0, 1);
        CHECK(music != 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        CHECK(!e.streamsLoaded());
        CHECK(sectorsOf(log, 700) == 0);   // nothing of the music read before the game runs frames
        for (int f = 0; f < 5; ++f)
        {
            e.advanceFrame(1);
            std::vector<int16_t> buf(2 * 800);
            e.mix(buf.data(), 800);
        }
        CHECK(e.playing(music));   // silent, still playing: its position moves as if the samples were in
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        CHECK(sectorsOf(log, 700) == 0);   // too few frames
        for (int f = 0; f < 60; ++f)
        {
            e.advanceFrame(1);
            std::vector<int16_t> buf(2 * 800);
            e.mix(buf.data(), 800);
        }
        settle([&] { return e.streamsLoaded(); });
        CHECK(e.streamsLoaded());
        CHECK(sectorsOf(log, 700) == 1500);   // all of it: a load that broke off fails here
        e.setMusicLoadDelay(kDefaultMusicFrames, kDefaultMusicMs);
        e.stopAll();
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // A stream's header read that fails a few times on one player's PC (in the browser, a line down for longer than the fetch's own
    // retries) still starts the stream there as on every other PC: the same handle, and the same engine state, once the read went
    // through. The game thread waits for it, as the game's own disc reads do (#642); a call that does not wait (a spectator's) gets 0
    TEST(sound_engine_stream_whose_header_read_fails_at_first_starts_as_on_every_pc)
    {
        auto &e = wotm::snd::Engine::get();
        const std::vector<uint8_t> small = testStream();
        DiscLog log;
        const wotm::snd::Engine::Reader good = discReader({{870, &small}}, log);
        const wotm::snd::Engine::GameWait wait{[](uint32_t, uint32_t) { return true; }, [] { return false; }};
        auto frame = [&] {
            e.advanceFrame(1);
            std::vector<int16_t> buf(2 * 800);
            e.mix(buf.data(), 800);   // what the frame queued for the output: none of it is left for the next test
        };
        e.setFrameLocked(true);
        e.setReader(good);
        rb::State st;
        st.add(e.rollbackPiece());
        rb::Snapshot before, clean, failing;
        st.save(before, 0);
        const uint32_t cleanHandle = e.playStream(870, 0x400, 0, 1, &wait);
        frame();
        st.save(clean, 1);
        settleStreams(e, 2000);   // the clean stream's samples are in before its reader goes
        CHECK(e.streamsLoaded());
        CHECK(st.load(before));
        std::atomic<int> failures{3};
        e.setReader([&](uint32_t lsn, uint32_t sectors, uint8_t *dst) {
            if (lsn == 870 && sectors == 1 && failures.fetch_sub(1) > 0)
                return false;
            return good(lsn, sectors, dst);
        });
        const uint32_t failingHandle = e.playStream(870, 0x400, 0, 1, &wait);
        frame();
        st.save(failing, 1);
        settleStreams(e, 2000);
        e.setReader([](uint32_t, uint32_t, uint8_t *) { return false; });
        CHECK(e.playStream(870, 0x400, 0, 1) == 0);
        CHECK(cleanHandle != 0);
        CHECK(failingHandle == cleanHandle);
        CHECK(failures.load() < 0);   // the three failed reads were tried again until one went through
        CHECK(st.compare(clean, failing).equal);
        e.stopAll();
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // The game's wait for a read always ends: with the read, when the game stops (the window closes, its match is over), or when the
    // reader is taken away; soon after, inside a long back-off, not at its end
    TEST(sound_engine_wait_for_a_read_that_never_goes_through_ends_when_the_game_stops)
    {
        auto &e = wotm::snd::Engine::get();
        using Clock = std::chrono::steady_clock;
        std::atomic<bool> stopping{false}, waiting{false};
        const wotm::snd::Engine::GameWait wait{[](uint32_t, uint32_t) { return true; }, [&] { return stopping.load(); },
                                               [&](bool on) { waiting = on; }};
        auto waitEnds = [&](const std::function<void()> &stop, bool bank) {
            std::atomic<int> reads{0};
            e.setReader([&](uint32_t, uint32_t, uint8_t *) { return ++reads, false; });
            Clock::time_point stoppedAt{};
            bool waitingBeforeStop = false;
            std::thread stopper([&] {
                while (reads.load() < 7)   // the seventh failed try starts a back-off of 700 ms
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                waitingBeforeStop = waiting.load();
                stoppedAt = Clock::now();
                stop();
            });
            const uint32_t h = bank ? e.loadBank(700, 0, &wait) : e.playStream(870, 0x400, 0, 1, &wait);
            const Clock::time_point returnedAt = Clock::now();
            stopper.join();
            CHECK(h == 0);
            CHECK(reads.load() == 7);   // no try after the stop
            CHECK(waitingBeforeStop && !waiting.load());   // the game was told it waits, and that the wait ended
            CHECK(returnedAt >= stoppedAt);
            CHECK(returnedAt - stoppedAt < std::chrono::milliseconds(250));   // 600 ms were left of the back-off
        };
        waitEnds([&] { stopping = true; }, false);
        stopping = false;
        waitEnds([&] { stopping = true; }, true);
        stopping = false;
        waitEnds([&] { e.setReader(nullptr); }, false);
        waitEnds([&] { e.setReader(nullptr); }, true);
        e.setReader(nullptr);
    }

    // A bank whose reads fail a few times on one player's PC loads there as on every other PC: the same handle and engine state (#642)
    TEST(sound_engine_bank_whose_reads_fail_at_first_loads_as_on_every_pc)
    {
        auto &e = wotm::snd::Engine::get();
        std::vector<uint8_t> disc = testSoundBank();
        disc.resize((disc.size() + 2047) / 2048 * 2048);
        const wotm::snd::Engine::Reader good = [&](uint32_t lsn, uint32_t sectors, uint8_t *dst) {
            if (lsn != 700 || size_t(sectors) * 2048 > disc.size())
                return false;
            std::memcpy(dst, disc.data(), size_t(sectors) * 2048);
            return true;
        };
        const wotm::snd::Engine::GameWait wait{[](uint32_t, uint32_t) { return true; }, [] { return false; }};
        e.setReader(good);
        rb::State st;
        st.add(e.rollbackPiece());
        rb::Snapshot before, clean, failing;
        st.save(before, 0);
        const uint32_t cleanHandle = e.loadBank(700, 0, &wait);
        st.save(clean, 1);
        e.unloadBank(cleanHandle);   // not frame locked: the engine keeps no copy to bring back
        CHECK(st.load(before));
        std::atomic<int> reads{0};
        e.setReader([&](uint32_t lsn, uint32_t sectors, uint8_t *dst) {
            const int n = ++reads;
            if (n == 1 || n == 2 || n == 4)   // the header read fails twice, then the whole bank's once
                return false;
            return good(lsn, sectors, dst);
        });
        const uint32_t failingHandle = e.loadBank(700, 0, &wait);
        st.save(failing, 1);
        CHECK(cleanHandle != 0);
        CHECK(failingHandle == cleanHandle);
        CHECK(reads.load() == 5);   // both reads were tried again until they went through
        CHECK(st.compare(clean, failing).equal);
        e.setReader([](uint32_t, uint32_t, uint8_t *) { return false; });
        e.unloadBank(failingHandle);
        CHECK(e.loadBank(700, 0) == 0);   // a call that does not wait (a spectator's) gets 0 at once
        e.setReader(nullptr);
    }

    // A bank that ends too early on this PC (its header says more than the file holds) or whose header is broken fails at once: the
    // game waits only for the sectors a read asks for, and only where they are all there (wotm_snd.inc sectorsReadable)
    TEST(sound_engine_bank_that_ends_too_early_or_is_broken_fails_at_once)
    {
        auto &e = wotm::snd::Engine::get();
        auto put32 = [](std::vector<uint8_t> &b, size_t at, uint32_t v) { std::memcpy(b.data() + at, &v, 4); };
        auto loads = [&](const std::vector<uint8_t> &disc) {
            std::atomic<int> reads{0};
            e.setReader([&](uint32_t lsn, uint32_t sectors, uint8_t *dst) {
                ++reads;
                if (lsn != 700 || size_t(sectors) * 2048 > disc.size())
                    return false;
                std::memcpy(dst, disc.data(), size_t(sectors) * 2048);
                return true;
            });
            const wotm::snd::Engine::GameWait wait{[&](uint32_t lsn, uint32_t sectors) { return lsn == 700 && size_t(sectors) * 2048 <= disc.size(); },
                                                  [] { return false; }};
            const auto t0 = std::chrono::steady_clock::now();
            const uint32_t h = e.loadBank(700, 0, &wait);
            CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(50));   // no wait
            CHECK(h == 0);
            return reads.load();
        };
        std::vector<uint8_t> disc = testSoundBank();
        disc.resize(2048);
        CHECK(testSoundBank().size() <= 2048);
        std::vector<uint8_t> cut = disc;
        put32(cut, 12, 3 * 2048);   // the first part's size: past the one sector the file holds
        CHECK(loads(cut) == 2);     // the header, then the whole bank once
        std::vector<uint8_t> empty = disc;
        uint32_t parts = 0;
        std::memcpy(&parts, empty.data() + 4, 4);
        for (uint32_t i = 0; i < parts; ++i)
        {
            put32(empty, 8 + 8 * i, 0);
            put32(empty, 12 + 8 * i, 0);
        }
        CHECK(loads(empty) == 1);   // parts that end at 0: no second read
        std::vector<uint8_t> huge = disc;
        put32(huge, 8, 0xFFFFFFFFu);
        put32(huge, 12, 0xFFFFFFFFu);
        CHECK(loads(huge) == 1);    // a total past 32 bits: no second read
        e.setReader(nullptr);
    }

    // The game waits for a read only where all the sectors it asks for are inside a file that is there (wotm_snd.inc sectorsReadable)
    TEST(disc_sectors_in_a_file)
    {
        namespace fs = std::filesystem;
        const fs::path dir = fs::temp_directory_path() / "wotm_test_sectors_in";
        fs::remove_all(dir);
        fs::create_directories(dir);
        const fs::path file = dir / "TWO.BIN";
        std::ofstream(file, std::ios::binary) << std::string(2 * 2048 + 100, 'x');   // two sectors and a piece of a third
        CHECK(wotm::disc::sectorsIn(file, 0, 1));
        CHECK(wotm::disc::sectorsIn(file, 0, 2));
        CHECK(wotm::disc::sectorsIn(file, 2048, 1));
        CHECK(!wotm::disc::sectorsIn(file, 0, 3));          // the piece at the end is not a whole sector
        CHECK(!wotm::disc::sectorsIn(file, 2048, 2));
        CHECK(!wotm::disc::sectorsIn(file, 2 * 2048, 1));
        CHECK(!wotm::disc::sectorsIn(file, 0, 0));
        CHECK(!wotm::disc::sectorsIn(file, 0, 0xFFFFFFFFu));
        CHECK(!wotm::disc::sectorsIn(dir / "MISSING.BIN", 0, 1));
        CHECK(!wotm::disc::sectorsIn(fs::path(), 0, 1));
        fs::remove_all(dir);
    }

#ifndef __EMSCRIPTEN__
    TEST(sound_engine_music_loads_at_once_on_a_desktop_build)
    {
        auto &e = wotm::snd::Engine::get();
        const std::vector<uint8_t> big = testStream(1500);
        DiscLog log;
        e.setReader(discReader({{720, &big}}, log));
        for (bool locked : {false, true})   // single player and online: no frame runs, no delay passes
        {
            e.setFrameLocked(locked);
            CHECK(e.playStream(720, 0x400, 0, 1) != 0);
            for (int i = 0; i < 400 && !e.streamsLoaded(); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            CHECK(e.streamsLoaded());
            e.stopAll();
        }
        CHECK(sectorsOf(log, 720) == 1500);   // read whole, once: the second start shares the finished load
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }
#endif

    // Music whose first read comes at once (the page's cache has it) is not held back
    TEST(sound_engine_music_that_reads_at_once_is_not_held_back)
    {
        auto &e = wotm::snd::Engine::get();
        const std::vector<uint8_t> big = testStream(1500);
        DiscLog log;
        e.setReader(discReader({{730, &big}}, log));
        for (bool locked : {true, false})
        {
            e.setFrameLocked(locked);
            e.setMusicLoadDelay(30, 2500);
            CHECK(e.playStream(730, 0x400, 0, 1) != 0);
            for (int i = 0; i < 400 && !e.streamsLoaded(); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            CHECK(e.streamsLoaded());   // no frame ran and 2.5 s did not pass
            e.stopAll();
        }
        CHECK(sectorsOf(log, 730) == 1500);
        e.setMusicLoadDelay(kDefaultMusicFrames, kDefaultMusicMs);
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // Single player counts no frames: the music's gate is the page's stage on screen (the native layer says so), with a time as the cap
    TEST(sound_engine_music_loads_when_the_stage_is_on_screen)
    {
        auto &e = wotm::snd::Engine::get();
        const std::vector<uint8_t> big = testStream(1500);
        DiscLog log;
        e.setReader(discReader({{750, &big, 200}, {2751, &big, 200}}, log));
        e.setFrameLocked(false);
        e.setMusicLoadDelay(30, 5000);
        CHECK(e.playStream(750, 0x400, 0, 1) != 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(!e.streamsLoaded());   // the stage is not on screen yet
        e.stageOnScreen();
        for (int i = 0; i < 400 && !e.streamsLoaded(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(e.streamsLoaded() && sectorsOf(log, 750) == 1500);   // long before the 5 s cap
        // a stage that was on screen before this music started is not this music's stage: it waits for its own
        CHECK(e.playStream(2751, 0x400, 0, 1) != 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(!e.streamsLoaded());
        e.stageOnScreen();
        for (int i = 0; i < 400 && !e.streamsLoaded(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(e.streamsLoaded() && sectorsOf(log, 2751) == 1500);
        e.setMusicLoadDelay(kDefaultMusicFrames, kDefaultMusicMs);
        e.stopAll();
        e.setReader(nullptr);
    }

    // A stream-first joiner's music waits for its release (holdMusic), whatever its frames, the stage on screen or a read that comes at
    // once (a file, a cached download) say; a voice does not. Only the samples wait: the frames run while it is held leave the sound
    // state the same frames leave with the music heard
    TEST(sound_engine_held_music_loads_only_once_released_and_runs_as_heard_music_does)
    {
        auto &e = wotm::snd::Engine::get();
        const std::vector<uint8_t> big = testStream(1500);   // 3 MB: music
        const std::vector<uint8_t> small = testStream();
        RunLog log, voiceLog;
        e.setReader(timedReader(760, big, small, 0, log, voiceLog));   // at once: no download to wait for
        auto musicRuns = [&] { return log.snapshot().size(); };
        e.setFrameLocked(true);
        e.setMusicLoadDelay(30, 2500);
        auto frames = [&](int n, std::vector<int16_t> &out) {
            for (int f = 0; f < n; ++f)
            {
                e.advanceFrame(1);
                std::vector<int16_t> buf(2 * 800);
                e.mix(buf.data(), 800);
                out.insert(out.end(), buf.begin(), buf.end());
            }
        };
        auto loud = [](const std::vector<int16_t> &v) { return std::any_of(v.begin(), v.end(), [](int16_t s) { return s != 0; }); };
        auto settle = [&](auto done) {
            for (int i = 0; i < 200 && !done(); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
        };
        e.holdMusic(true);
        const uint32_t music = e.playStream(760, 0x400, 0, 1);
        CHECK(music != 0);
        rb::State st;
        st.add(e.rollbackPiece());
        rb::Snapshot start;
        st.save(start, 0);
        std::vector<int16_t> held;
        frames(40, held);   // past its 30 frames
        rb::Snapshot heldState;
        st.save(heldState, 0);
        e.stageOnScreen();
        const uint32_t voice = e.playStream(760 + kVoiceAt, 0x400, 0, 1);
        CHECK(voice != 0);
        settle([&] { return false; });
        CHECK(musicRuns() == 0 && !e.streamsLoaded());   // the voice loads, the music waits
        CHECK(!loud(held) && e.playing(music));        // it plays on, silent
        CHECK(e.holdMusic(false) == 1);
        settle([&] { return e.streamsLoaded(); });
        CHECK(musicRuns() == 3 && e.streamsLoaded());
        // in step: the same 40 frames from the same start, the music heard now, leave the state the held ones left
        CHECK(st.load(start));
        std::vector<int16_t> heard;
        frames(40, heard);
        rb::Snapshot heardState;
        st.save(heardState, 0);
        CHECK(loud(heard));
        CHECK(st.compare(heldState, heardState).equal);
        e.stopAll();
        e.setMusicLoadDelay(kDefaultMusicFrames, kDefaultMusicMs);
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // Music that was held loads paced once released: after each run that was a download the loader leaves the line as long again, so the
    // music takes at most about half of it, and a voice that comes meanwhile loads in the pause instead of after the whole music
    TEST(sound_engine_released_music_loads_paced_and_lets_a_voice_through)
    {
        auto &e = wotm::snd::Engine::get();
        const std::vector<uint8_t> big = testStream(1500), small = testStream(40);
        RunLog log, voice;
        e.setReader(timedReader(780, big, small, 150, log, voice));
        e.setFrameLocked(true);
        e.setMusicLoadDelay(0, 0);
        e.holdMusic(true);
        CHECK(e.playStream(780, 0x400, 0, 1) != 0);
        CHECK(e.holdMusic(false) == 1);
        std::this_thread::sleep_for(std::chrono::milliseconds(200));   // the first run takes 150 ms: this is its pause
        CHECK(e.playStream(780 + kVoiceAt, 0x400, 0, 1) != 0);
        settleStreams(e, 3000);
        CHECK(e.streamsLoaded());
        const auto runs = log.snapshot(), voiceRuns = voice.snapshot();
        CHECK(runs.size() == 3);
        for (size_t k = 1; k < runs.size(); ++k)
        {
            const double took = msBetween(runs[k - 1].from, runs[k - 1].to), gap = msBetween(runs[k - 1].to, runs[k].from);
            CHECK(gap >= 0.9 * took);
        }
        CHECK(voiceRuns.size() == 1);
        CHECK(!voiceRuns.empty() && !runs.empty() && voiceRuns[0].to < runs.back().from);   // the voice did not wait for the whole music
        e.stopAll();
        e.setMusicLoadDelay(kDefaultMusicFrames, kDefaultMusicMs);
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // Music that was never held loads as before, run after run, and so does held music whose runs come at once (the cache has it)
    TEST(sound_engine_music_never_held_or_cached_loads_unpaced)
    {
        auto &e = wotm::snd::Engine::get();
        const std::vector<uint8_t> big = testStream(1500), small = testStream(40);
        auto gaps = [&](uint32_t at, bool hold, int runMs) {
            RunLog log, voice;
            e.setReader(timedReader(at, big, small, runMs, log, voice));
            e.setFrameLocked(true);
            e.setMusicLoadDelay(0, 0);
            e.holdMusic(hold);
            CHECK(e.playStream(at, 0x400, 0, 1) != 0);
            e.stageOnScreen();
            if (hold)
                CHECK(e.holdMusic(false) == 1);
            settleStreams(e, 3000);
            CHECK(e.streamsLoaded());
            const auto runs = log.snapshot();
            CHECK(runs.size() == 3);
            double most = 0;
            for (size_t k = 1; k < runs.size(); ++k)
                most = std::max(most, msBetween(runs[k - 1].to, runs[k].from));
            e.stopAll();
            return most;
        };
        CHECK(gaps(790, false, 150) < 40.0);   // a download, never held
        CHECK(gaps(800, true, 0) < 40.0);      // held, but cached
        e.setMusicLoadDelay(kDefaultMusicFrames, kDefaultMusicMs);
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // Rollbacks and restored states while the music is held neither queue it twice nor drop it: one load waits, and it reads its samples
    // once when released
    TEST(sound_engine_held_music_survives_rollbacks_and_loads_once)
    {
        auto &e = wotm::snd::Engine::get();
        const std::vector<uint8_t> big = testStream(1500), small = testStream(40);
        RunLog log, voice;
        e.setReader(timedReader(810, big, small, 0, log, voice));
        e.setFrameLocked(true);
        e.setMusicLoadDelay(0, 0);
        e.holdMusic(true);
        rb::State st;
        st.add(e.rollbackPiece());
        rb::Snapshot before;
        st.save(before, 0);
        CHECK(e.playStream(810, 0x400, 0, 1) != 0);
        e.advanceFrame(5, false);   // unheard: nothing queued for the next tests to mix
        rb::Snapshot playing;
        st.save(playing, 0);
        CHECK(st.load(before));    // a rollback to before it started: the game starts it again
        CHECK(e.playStream(810, 0x400, 0, 1) != 0);
        CHECK(st.load(playing));   // a restored state naming it
        CHECK(st.load(playing));
        e.advanceFrame(5, false);
        CHECK(log.snapshot().empty());
        CHECK(e.holdMusic(false) == 1);
        settleStreams(e, 3000);
        CHECK(e.streamsLoaded());
        uint32_t sectors = 0;
        for (const LoadRun &r : log.snapshot())
            sectors += r.sectors;
        CHECK(log.snapshot().size() == 3 && sectors == 1500);
        e.stopAll();
        e.setMusicLoadDelay(kDefaultMusicFrames, kDefaultMusicMs);
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // Held music already waited: released, it loads with no stage on screen and no frames run, as on a page that stays on the copy's
    // stream and never draws the stage (the page build's music otherwise waits for both, or for its delay)
    TEST(sound_engine_released_music_waits_for_no_stage_or_frames)
    {
        auto &e = wotm::snd::Engine::get();
        const std::vector<uint8_t> big = testStream(1500), small = testStream(40);
        RunLog log, voice;
        const auto read = timedReader(820, big, small, 0, log, voice);
        e.setReader([&read](uint32_t lsn, uint32_t sectors, uint8_t *dst) {
            if (lsn == 820 && sectors == 1)
                std::this_thread::sleep_for(std::chrono::milliseconds(150));   // a header that was a download: the music's waits apply
            return read(lsn, sectors, dst);
        });
        e.setFrameLocked(true);
        e.setMusicLoadDelay(30, 20000);
        e.holdMusic(true);
        CHECK(e.playStream(820, 0x400, 0, 1) != 0);
        CHECK(e.holdMusic(false) == 1);
        settleStreams(e, 3000);
        CHECK(e.streamsLoaded() && log.snapshot().size() == 3);
        e.stopAll();
        e.setMusicLoadDelay(kDefaultMusicFrames, kDefaultMusicMs);
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // The held music of a round that is over: another track took its place before the release, so nothing plays it and its load leaves
    // the queue unread; a rollback back into that round plays it again, and then it loads
    TEST(sound_engine_released_music_nothing_plays_is_not_read_until_a_rollback_plays_it)
    {
        auto &e = wotm::snd::Engine::get();
        const std::vector<uint8_t> oldTrack = testStream(1500), newTrack = testStream(1500);
        DiscLog log;
        e.setReader(discReader({{840, &oldTrack}, {2840, &newTrack}}, log));
        e.setFrameLocked(true);
        e.setMusicLoadDelay(0, 0);
        e.holdMusic(true);
        rb::State st;
        st.add(e.rollbackPiece());
        CHECK(e.playStream(840, 0x400, 0, 1) != 0);
        e.advanceFrame(5, false);   // unheard: nothing queued for the next tests to mix
        rb::Snapshot oldRound;
        st.save(oldRound, 0);
        e.stopAll();   // the round is over
        CHECK(e.playStream(2840, 0x400, 0, 1) != 0);
        CHECK(e.holdMusic(false) == 1);   // only the new round's music loads
        settleStreams(e, 3000);
        CHECK(e.streamsLoaded() && sectorsOf(log, 840) == 0 && sectorsOf(log, 2840) == 1500);
        CHECK(st.load(oldRound));   // a rollback back into the old round
        settleStreams(e, 3000);
        CHECK(e.streamsLoaded() && sectorsOf(log, 840) == 1500 && sectorsOf(log, 2840) == 1500);
        e.stopAll();
        // the game starting that track again after the release loads it too
        e.setReader(discReader({{850, &oldTrack}, {2850, &newTrack}}, log));
        e.holdMusic(true);
        CHECK(e.playStream(850, 0x400, 0, 1) != 0);
        e.stopAll();
        CHECK(e.playStream(2850, 0x400, 0, 1) != 0);
        CHECK(e.holdMusic(false) == 1);
        e.stopAll();
        CHECK(e.playStream(850, 0x400, 0, 1) != 0);
        settleStreams(e, 3000);
        CHECK(e.streamsLoaded() && sectorsOf(log, 850) == 1500 && sectorsOf(log, 2850) == 1500);
        e.stopAll();
        // a parked load whose samples nothing holds (no sound, no snapshot) makes room like a finished one: the loads after it are not
        // all kept, so the first of five short streams is read again when it plays again
        const std::vector<uint8_t> shortOne = testStream();
        e.setReader(discReader({{860, &oldTrack}, {6000, &newTrack}, {2860, &shortOne}, {2865, &shortOne}, {2870, &shortOne},
                                {2875, &shortOne}, {2880, &shortOne}}, log));
        e.holdMusic(true);
        CHECK(e.playStream(860, 0x400, 0, 1) != 0);
        e.stopAll();
        CHECK(e.playStream(6000, 0x400, 0, 1) != 0);
        CHECK(e.holdMusic(false) == 1);
        e.waitStreams();
        e.stopAll();
        for (uint32_t lsn = 2860; lsn <= 2880; lsn += 5)
        {
            CHECK(e.playStream(lsn, 0x400, 0, 1) != 0);
            e.waitStreams();
            e.stopAll();
        }
        CHECK(sectorsOf(log, 2860) == 3);
        CHECK(e.playStream(2860, 0x400, 0, 1) != 0);
        e.waitStreams();
        CHECK(sectorsOf(log, 2860) == 6 && sectorsOf(log, 860) == 0);
        e.stopAll();
        e.setMusicLoadDelay(kDefaultMusicFrames, kDefaultMusicMs);
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // Music whose samples come late starts from silence over a short fade, not with a click: output gain only, outside the sound state
    TEST(sound_engine_late_music_fades_in)
    {
        auto &e = wotm::snd::Engine::get();
        const std::vector<uint8_t> big = testStream(1500);
        DiscLog log;
        e.setReader(discReader({{740, &big, 200}}, log));
        e.setFrameLocked(true);
        e.setMusicLoadDelay(30, 2500);
        CHECK(e.playStream(740, 0x400, 0, 1) != 0);
        std::vector<int16_t> left;
        auto frame = [&] {
            e.advanceFrame(1);
            std::vector<int16_t> buf(2 * 800);
            e.mix(buf.data(), 800);
            for (int i = 0; i < 800; ++i)
                left.push_back(buf[size_t(2 * i)]);
        };
        for (int f = 0; f < 5; ++f)
            frame();
        CHECK(std::all_of(left.begin(), left.end(), [](int16_t s) { return s == 0; }));   // silent while the samples are not in
        for (int f = 0; f < 40; ++f)
            frame();
        for (int i = 0; i < 400 && !e.streamsLoaded(); ++i)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            frame();
        }
        CHECK(e.streamsLoaded() && sectorsOf(log, 740) == 1500);
        for (int f = 0; f < 8; ++f)
            frame();
        size_t first = 0;
        while (first < left.size() && left[first] == 0)
            ++first;
        CHECK(first + 4000 < left.size());
        auto peak = [&](size_t from, size_t n) {
            int p = 0;
            for (size_t i = from; i < from + n && i < left.size(); ++i)
                p = std::max(p, std::abs(int(left[i])));
            return p;
        };
        const int start = peak(first, 48), later = peak(first + 3000, 800);
        CHECK(later > 200);
        CHECK(start * 4 < later);   // the first millisecond is a fraction of what the track reaches
        e.setMusicLoadDelay(kDefaultMusicFrames, kDefaultMusicMs);
        e.stopAll();
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    TEST(sound_engine_waitStreams_does_not_wait_for_frames_and_an_unlocked_engine_loads_music_after_a_delay)
    {
        auto &e = wotm::snd::Engine::get();
        const std::vector<uint8_t> big = testStream(1500);
        DiscLog log;
        e.setReader(discReader({{710, &big, 200}, {2711, &big, 200}}, log));
        e.setFrameLocked(true);
        e.setMusicLoadDelay(30, 2500);
        CHECK(e.playStream(710, 0x400, 0, 1) != 0);
        e.waitStreams();   // returns although no frame has run
        CHECK(e.streamsLoaded() && sectorsOf(log, 710) == 1500);
        e.stopAll();
        e.setFrameLocked(false);
        // not frame locked (single player: no frames are counted): the music loads after a delay from its start (another stream: a finished load is shared)
        e.setMusicLoadDelay(30, 400);
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(e.playStream(2711, 0x400, 0, 1) != 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        CHECK(!e.streamsLoaded());
        for (int i = 0; i < 400 && !e.streamsLoaded(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(e.streamsLoaded() && sectorsOf(log, 2711) == 1500);
        CHECK(std::chrono::steady_clock::now() - t0 >= std::chrono::milliseconds(400));
        e.setMusicLoadDelay(kDefaultMusicFrames, kDefaultMusicMs);
        e.stopAll();
        e.setReader(nullptr);
    }

    // A stream's samples are shared by the snapshots (one blob), and its voice comes back pointing at them: the replay after a restore
    // gives the same samples, and a stream started after the snapshot is gone
    TEST(sound_engine_snapshot_replays_a_stream)
    {
        auto &e = wotm::snd::Engine::get();
        const std::vector<uint8_t> file = testStream();
        e.setReader([&](uint32_t lsn, uint32_t sectors, uint8_t *dst) {
            if (lsn != 500 || sectors * 2048u > file.size())
                return false;
            std::memcpy(dst, file.data(), sectors * 2048u);
            return true;
        });
        e.setFrameLocked(true);
        const uint32_t music = e.playStream(500, 0x400, 0, 1);
        CHECK(music != 0);
        e.waitStreams();
        auto frames = [&](int n, std::vector<int16_t> &out) {
            for (int f = 0; f < n; ++f)
            {
                e.advanceFrame(1);
                std::vector<int16_t> buf(2 * 800);
                e.mix(buf.data(), 800);
                out.insert(out.end(), buf.begin(), buf.end());
            }
        };
        std::vector<int16_t> warm, out1, out2;
        frames(2, warm);
        rb::State st;
        st.add(e.rollbackPiece());
        rb::Snapshot before;
        st.save(before, 0);
        CHECK(before.blobs.size() == 1);
        const uint32_t second = e.playStream(500, 0x200, 90, 1);
        e.waitStreams();
        frames(4, out1);
        CHECK(e.playing(second));
        CHECK(st.load(before));
        CHECK(e.playing(music) && !e.playing(second));
        frames(4, out2);
        CHECK(out1 != out2);   // the second stream was in the first run only
        CHECK(st.load(before));
        std::vector<int16_t> out3, out4;
        frames(4, out3);
        CHECK(st.load(before));
        frames(4, out4);
        CHECK(out3 == out4 && std::any_of(out3.begin(), out3.end(), [](int16_t s) { return s != 0; }));
        e.stopAll();
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // A frame no one hears (a rollback's redone frame, a drop-in catch-up, the headless copy) advances the engine without mixing its
    // samples. From the same snapshot the same script (bank sounds with envelopes, one that ends inside the unheard frames, a pause, a
    // stream without an envelope) reaches the same engine state frame by frame whether its frames are heard, unheard, unheard but mixed
    // anyway (setMixUnheard, WOTM_SIMAB=snd's old arm), unheard and advanced sample by sample (setUnheardBySample, WOTM_SIMAB=sndstep's
    // old arm), unheard then heard, or unheard, restored to an unheard frame and heard from there; an unheard frame queues nothing to hear; and heard frames after unheard ones sound exactly as in the run heard throughout.
    // The snapshot is taken in the middle of a tick's stretch (an odd render before the frame lock), so every frame's stretches are
    // partial at both ends
    TEST(sound_engine_unheard_frames_reach_the_same_state)
    {
        auto &e = wotm::snd::Engine::get();
        static std::vector<uint8_t> disc;
        disc = testSoundBank();
        disc.resize((disc.size() + 2047) / 2048 * 2048);
        const std::vector<uint8_t> stream = testStream();
        e.setReader([&](uint32_t lsn, uint32_t sectors, uint8_t *dst) {
            const std::vector<uint8_t> &src = lsn == 700 ? disc : stream;
            if ((lsn != 700 && lsn != 500) || size_t(sectors) * 2048 > src.size())
                return false;
            std::memcpy(dst, src.data(), size_t(sectors) * 2048);
            return true;
        });
        const uint32_t bank = e.loadBank(700, 0);
        CHECK(bank != 0);
        {
            std::vector<int16_t> odd(2 * 137);
            e.mix(odd.data(), 137);   // not frame-locked yet: the engine renders 137 samples, and stops mid-stretch
        }
        e.setFrameLocked(true);
        rb::State st;
        st.add(e.rollbackPiece());
        rb::Snapshot start;
        st.save(start, 0);
        struct Run
        {
            std::vector<rb::Snapshot> states;
            std::vector<std::vector<int16_t>> pcm;
            int oneShotEnded = -1;   // the first frame the one-shot sound no longer plays
        };
        constexpr int kFrames = 120, kSwitch = 40, kSaveAt = 20, kRestoreAt = 30;
        // frames before `heardFrom` are not heard; `mixUnheard` mixes them all the same; `restore`: at kRestoreAt the engine goes back to
        // its state after frame kSaveAt - 1 and runs from kSaveAt again (the frames run before the restore are not recorded)
        auto run = [&](int heardFrom, bool mixUnheard, bool restore, bool bySample = false) {
            CHECK(st.load(start));
            e.setMixUnheard(mixUnheard);
            e.setUnheardBySample(bySample);
            Run out;
            rb::Snapshot saved;
            uint32_t oneShot = 0, looping = 0, paused = 0;
            for (int f = 0, restored = 0; f < kFrames; ++f)
            {
                if (restore && !restored && f == kRestoreAt)
                {
                    CHECK(st.load(saved));
                    restored = 1;
                    f = kSaveAt;
                    out.states.resize(size_t(kSaveAt));
                    out.pcm.resize(size_t(kSaveAt));
                }
                if (f == 0)
                    CHECK((oneShot = e.play(bank, 0, 0x400, 0, 0, 0)) != 0);
                if (f == 1)
                {
                    CHECK(e.playStream(500, 0x300, 20, 1) != 0);
                    e.waitStreams();
                }
                if (f == 3)
                    CHECK((looping = e.play(bank, 1, 0x300, 40, 0, 0)) != 0);
                if (f == 7)
                    CHECK((paused = e.play(bank, 1, 0x380, -30, 0, 50)) != 0);
                if (f == 10)
                    e.pause(paused, true);
                if (f == 15)
                    e.pause(paused, false);
                if (f == 20)
                    e.setVolPan(looping, 0x200, 45);
                if (f == 60)
                    e.stop(looping);
                const bool heard = restore ? (restored != 0) : f >= heardFrom;
                const unsigned fields = 1 + f % 2;
                e.advanceFrame(fields, heard);
                std::vector<int16_t> buf(size_t(2) * 800 * fields);
                e.mix(buf.data(), 800 * fields);
                out.pcm.push_back(std::move(buf));
                out.states.emplace_back();
                st.save(out.states.back(), uint32_t(f));
                if (restore && !restored && f == kSaveAt - 1)
                    st.save(saved, uint32_t(f));
                if (out.oneShotEnded < 0 && !e.playing(oneShot))
                    out.oneShotEnded = f;
            }
            e.setMixUnheard(false);
            e.setUnheardBySample(false);
            e.stopAll();
            return out;
        };
        const Run heard = run(0, false, false), unheard = run(kFrames, false, false), mixedUnheard = run(kFrames, true, false),
                  late = run(kSwitch, false, false), restoredRun = run(0, false, true), bySample = run(kFrames, false, false, true);
        const auto silent = [](const std::vector<int16_t> &b) { return std::all_of(b.begin(), b.end(), [](int16_t s) { return s == 0; }); };
        int stateDiffers = 0, queued = 0, lateDiffers = 0, restoredDiffers = 0, heardSamples = 0;
        for (size_t f = 0; f < heard.states.size(); ++f)
        {
            stateDiffers += (st.compare(heard.states[f], unheard.states[f]).equal && st.compare(heard.states[f], mixedUnheard.states[f]).equal &&
                             st.compare(heard.states[f], bySample.states[f]).equal &&
                             st.compare(heard.states[f], late.states[f]).equal && st.compare(heard.states[f], restoredRun.states[f]).equal)
                                ? 0
                                : 1;
            queued += (silent(unheard.pcm[f]) && silent(mixedUnheard.pcm[f]) && (int(f) >= kSwitch || silent(late.pcm[f])) &&
                       (int(f) >= kSaveAt || silent(restoredRun.pcm[f])))
                          ? 0
                          : 1;
            lateDiffers += (int(f) < kSwitch || late.pcm[f] == heard.pcm[f]) ? 0 : 1;
            restoredDiffers += (int(f) < kSaveAt || restoredRun.pcm[f] == heard.pcm[f]) ? 0 : 1;
            heardSamples += silent(heard.pcm[f]) ? 0 : 1;
        }
        CHECK(restoredRun.states.size() == heard.states.size());
        CHECK(stateDiffers == 0);
        CHECK(queued == 0);
        CHECK(lateDiffers == 0);
        CHECK(restoredDiffers == 0);
        CHECK(heardSamples > 100);   // the heard run is not silence
        // the one-shot ends inside the unheard frames, at the same frame either way
        CHECK(heard.oneShotEnded > 0 && heard.oneShotEnded < kSwitch && unheard.oneShotEnded == heard.oneShotEnded);
        e.unloadBank(bank);
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // The envelope run many samples at once (Adsr::runMany, which jumps over the samples where only its counter moves) leaves the state
    // and the stop that one sample at a time (Adsr::run) does: every phase's rates, exponential or linear, rising or falling, from
    // levels around the thresholds (0x6000, the targets) and counters near the overflow, for stretches of 1 to 900 samples
    TEST(sound_envelope_many_samples_at_once_match_one_at_a_time)
    {
        using wotm::snd::Adsr;
        uint32_t rng = 12345u;
        const auto next = [&rng]() { rng = rng * 1103515245u + 12345u; return rng >> 8; };
        int cases = 0, differ = 0;
        for (int c = 0; c < 20000; ++c)
        {
            Adsr a;
            a.reg = next() ^ (next() << 16);
            switch (next() % 5)
            {
            case 0: a.attack(); break;
            case 1: a.attack(); a.phase = Adsr::Decay; a.update(); break;
            case 2: a.attack(); a.phase = Adsr::Sustain; a.update(); break;
            case 3: a.attack(); a.release(); break;
            default: a.stop(); break;
            }
            const int32_t levels[] = {0, 1, 0x5fff, 0x6000, 0x6001, 0x7ffe, 0x7fff, a.target - 1, a.target, a.target + 1};
            a.level = std::clamp<int32_t>(next() % 2 ? levels[next() % 10] : int32_t(next() % 0x8000), 0, 0x7fff);
            a.counter = next() % 2 ? 0x800000u - 1u - next() % 64u : next() % 0x800000u;
            const unsigned n = 1 + next() % 900;
            Adsr one = a;
            unsigned ranOne = n;
            for (unsigned i = 0; i < n; ++i)
            {
                if (one.phase == Adsr::Stopped) { ranOne = i + 1; break; }
                one.run();
                if (one.phase == Adsr::Stopped) { ranOne = i + 1; break; }
            }
            Adsr many = a;
            const unsigned ranMany = many.runMany(n);
            ++cases;
            differ += (ranMany == ranOne && std::memcmp(&one, &many, sizeof one) == 0) ? 0 : 1;
        }
        CHECK(cases == 20000);
        CHECK(differ == 0);
    }

    // A voice's unheard samples in stretches (wotm::snd::advanceUnheard) leave the voice and its block history ring byte for byte where
    // the same samples one at a time (VoiceState::run<false>) leave them: random ADPCM data (1 to 40 blocks, end, end and repeat, loop
    // start flags, flags honored or not, a stream's samples still arriving), pitch 0 to 0xffff with the edges of the stretch arithmetic,
    // the envelope on or off in every phase near its thresholds and counter overflow, a pitch counter out of range as a bad restore could
    // bring, and between chunks of 1 to 2000 samples what a tick does: a pitch change, key off, key on, a pause
    TEST(sound_voice_unheard_stretches_match_one_sample_at_a_time)
    {
        using namespace wotm::snd;
        uint64_t state = 0x9E3779B97F4A7C15ull;
        const auto next = [&state]() {
            state ^= state << 13;
            state ^= state >> 7;
            state ^= state << 17;
            return uint32_t(state >> 16);
        };
        const auto pick = [&next](uint32_t n) { return next() % n; };
        struct Voice
        {
            VoiceState v;
            std::vector<BlockHistory> hist;
            BlockHistory *ring() { return hist.empty() ? nullptr : hist.data(); }
        };
        const auto same = [](const Voice &a, const Voice &b) {
            return std::memcmp(&a.v, &b.v, sizeof a.v) == 0 && a.hist.size() == b.hist.size() &&
                   (a.hist.empty() || std::memcmp(a.hist.data(), b.hist.data(), a.hist.size() * sizeof(BlockHistory)) == 0);
        };
        const auto randomPitch = [&]() -> u16 {
            static const u16 special[] = {0, 1, 2, 0x7ff, 0x800, 0x1000, 0x1001, 0x2000, 0x2fff, 0x3000, 0x3ffe, 0x3fff, 0x4000, 0xffff};
            return pick(3) == 0 ? special[pick(sizeof special / sizeof special[0])] : u16(next());
        };
        const auto randomEnvelope = [&](Adsr &a) {
            a.reg = next() ^ (next() << 16);
            switch (pick(6))
            {
            case 0: a.attack(); break;
            case 1: a.attack(); a.phase = Adsr::Decay; a.update(); break;
            case 2: a.attack(); a.phase = Adsr::Sustain; a.update(); break;
            case 3: a.attack(); a.release(); break;
            case 4: a.stop(); break;
            default: a.attack(); break;
            }
            if (pick(2))
            {
                const s32 levels[] = {0, 1, 0x5fff, 0x6000, 0x6001, 0x7ffe, 0x7fff, a.target - 1, a.target, a.target + 1};
                a.level = std::clamp<s32>(pick(2) ? levels[pick(10)] : s32(pick(0x8000)), 0, 0x7fff);
                a.counter = pick(2) ? 0x800000u - 1u - pick(64) : pick(0x800000);
            }
        };
        long chunks = 0, differ = 0, deaths = 0;
        std::vector<u8> data;
        for (int c = 0; c < 30000; ++c)
        {
            const unsigned blocks = 1 + pick(40);
            data.assign(blocks * 16u, 0);
            for (unsigned b = 0; b < blocks; ++b)
            {
                u8 *p = data.data() + b * 16u;
                p[0] = u8(pick(5) << 4 | pick(13));
                const uint32_t f = pick(10);
                p[1] = f < 6 ? 0 : f == 6 ? 4 : f == 7 ? 1 : f == 8 ? 3 : u8(pick(8));
                for (int i = 2; i < 16; ++i)
                    p[i] = u8(next());
            }
            if (pick(2))
                data[(blocks - 1) * 16u + 1] |= pick(2) ? 1 : 3;   // an end, or an end and a repeat, on the last block
            const u32 avail = pick(4) == 0 ? u32(pick(blocks * 16u + 1)) : ~0u;   // a stream still arriving
            Voice a;
            a.v.src.size = blocks * 16u;
            a.v.src.honorFlags = pick(5) ? 1 : 0;
            a.v.used = 1;
            a.v.envelope = pick(4) ? 1 : 0;
            a.v.pitch = randomPitch();
            if (pick(2))
                a.hist.assign(kHistoryBlocks, BlockHistory{});
            randomEnvelope(a.v.adsr);
            a.v.keyOn(data.data(), avail, a.ring());
            if (pick(3) == 0)
                randomEnvelope(a.v.adsr);   // a phase, level or counter that keyOn would not leave
            if (pick(8) == 0)
                a.v.counter = pick(0x10000);   // out of range: both paths must step one sample at a time
            if (pick(20) == 0)
                a.v.paused = 1;
            Voice b = a;
            const unsigned nChunks = 1 + pick(12);
            for (unsigned k = 0; k < nChunks; ++k)
            {
                const unsigned n = pick(4) == 0 ? 1 + pick(8) : 1 + pick(pick(5) == 0 ? 2000 : 200);
                const bool wasDead = a.v.dead;
                s32 l = 0, r = 0;
                for (unsigned i = 0; i < n && !a.v.dead && !a.v.paused; ++i)
                    a.v.run<false>(l, r, data.data(), avail, a.ring(), 0, 0);
                advanceUnheard(b.v, n, data.data(), avail, b.ring());
                ++chunks;
                deaths += (!wasDead && a.v.dead) ? 1 : 0;
                if (!same(a, b))
                {
                    ++differ;
                    break;
                }
                switch (pick(8))
                {
                case 0: a.v.pitch = b.v.pitch = randomPitch(); break;
                case 1: a.v.keyOff(); b.v.keyOff(); break;
                case 2:
                    a.v.keyOn(data.data(), avail, a.ring());
                    b.v.keyOn(data.data(), avail, b.ring());
                    break;
                case 3: a.v.paused = b.v.paused = u8(!a.v.paused); break;
                default: break;
                }
            }
        }
        CHECK(chunks > 150000);
        CHECK(deaths > 1000);   // the voices' ends and envelope stops are reached, not only long sustains
        CHECK(differ == 0);
    }

    // A two-channel .VPK whose last turn is partial (every one on the disc): the left channel's last piece is padded to a whole turn on
    // the disc and the right channel's comes after the padding. Both channels load whole
    TEST(sound_engine_stream_loads_both_channels_of_a_partial_last_turn)
    {
        auto &e = wotm::snd::Engine::get();
        const uint32_t start = 0x800, pair = 0x40, inter = pair / 2, perCh = inter + 16;
        std::vector<uint8_t> file(2048 * 2, 0);
        std::memcpy(file.data(), " KPV", 4);
        const uint32_t fields[5] = {perCh, start, pair, 24000, 2};
        std::memcpy(file.data() + 4, fields, sizeof fields);
        std::vector<uint8_t> left(perCh), right(perCh);
        for (uint32_t i = 0; i < perCh; ++i)
            left[i] = uint8_t(0x10 + i), right[i] = uint8_t(0x80 + i);
        for (uint32_t o = 0; o < perCh; o += inter)   // turn k: left at k * pair, right at k * pair + inter
        {
            const uint32_t n = std::min(inter, perCh - o), at = start + (o / inter) * pair;
            std::memcpy(file.data() + at, left.data() + o, n);
            std::memcpy(file.data() + at + inter, right.data() + o, n);
        }
        e.setReader([&](uint32_t lsn, uint32_t sectors, uint8_t *dst) {
            if (lsn < 700 || (lsn - 700 + sectors) * 2048u > file.size())
                return false;
            std::memcpy(dst, file.data() + (lsn - 700) * 2048u, sectors * 2048u);
            return true;
        });
        e.setFrameLocked(true);
        const uint32_t music = e.playStream(700, 0x400, 0, 1);
        CHECK(music != 0);
        e.waitStreams();
        rb::State st;
        st.add(e.rollbackPiece());
        rb::Snapshot snap;
        st.save(snap, 0);
        CHECK(snap.blobs.size() == 2);
        CHECK(snap.blobs.size() == 2 && *snap.blobs[0] == left && *snap.blobs[1] == right);
        e.stopAll();
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // A stream's samples arrive after it started (the browser downloads them): the sound plays silence until they are in, and ends on
    // the same frame as one whose samples were there from the start (the game polls playing(): its state does not depend on the download)
    TEST(sound_engine_stream_starts_before_its_data_arrives)
    {
        auto &e = wotm::snd::Engine::get();
        const std::vector<uint8_t> file = testStream();
        std::atomic<bool> gate{true};
        e.setReader([&](uint32_t lsn, uint32_t sectors, uint8_t *dst) {
            if ((lsn != 500 && lsn != 501) || sectors * 2048u > file.size())
                return false;
            if (sectors > 1)
                while (!gate.load())
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
            std::memcpy(dst, file.data(), sectors * 2048u);
            return true;
        });
        e.setFrameLocked(true);
        auto frames = [&](int n, std::vector<int16_t> &out) {
            for (int f = 0; f < n; ++f)
            {
                e.advanceFrame(1);
                std::vector<int16_t> buf(2 * 800);
                e.mix(buf.data(), 800);
                out.insert(out.end(), buf.begin(), buf.end());
            }
        };
        auto loud = [](const std::vector<int16_t> &v) { return std::any_of(v.begin(), v.end(), [](int16_t s) { return s != 0; }); };
        auto framesToEnd = [&](uint32_t h, int already) {
            int n = already;
            std::vector<int16_t> drop(2 * 800);
            while (e.playing(h) && n < 1000)
            {
                e.advanceFrame(1);
                e.mix(drop.data(), 800);   // drained: what a frame queued does not reach a later test
                ++n;
            }
            return n;
        };
        const uint32_t eager = e.playStream(500, 0x400, 0, 1);
        CHECK(eager != 0);
        e.waitStreams();
        std::vector<int16_t> first;
        frames(2, first);
        CHECK(loud(first));
        const int eagerEnd = framesToEnd(eager, 2);
        CHECK(eagerEnd > 2 && eagerEnd < 1000);

        gate = false;
        const uint32_t late = e.playStream(501, 0x400, 0, 1);
        CHECK(late != 0 && e.playing(late));
        std::vector<int16_t> quiet, heard;
        frames(2, quiet);
        CHECK(!loud(quiet));
        gate = true;
        e.waitStreams();
        frames(2, heard);
        CHECK(loud(heard));
        CHECK(framesToEnd(late, 4) == eagerEnd);
        e.stopAll();
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // The engine's saved state is the same whether the stream's samples had arrived or not (the synctest compares a frame with its replay
    // byte for byte, and a snapshot goes to a drop-in's joiner): the frames replayed after a restore with the samples in match the
    // original frames that ran without them
    TEST(sound_engine_stream_snapshot_is_the_same_however_much_arrived)
    {
        auto &e = wotm::snd::Engine::get();
        const std::vector<uint8_t> file = testStream();
        std::atomic<bool> gate{false};
        e.setReader([&](uint32_t lsn, uint32_t sectors, uint8_t *dst) {
            if (lsn != 502 || sectors * 2048u > file.size())
                return false;
            if (sectors > 1)
                while (!gate.load())
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
            std::memcpy(dst, file.data(), sectors * 2048u);
            return true;
        });
        e.setFrameLocked(true);
        auto frames = [&](int n, std::vector<int16_t> &out) {
            for (int f = 0; f < n; ++f)
            {
                e.advanceFrame(1);
                std::vector<int16_t> buf(2 * 800);
                e.mix(buf.data(), 800);
                out.insert(out.end(), buf.begin(), buf.end());
            }
        };
        auto loud = [](const std::vector<int16_t> &v) { return std::any_of(v.begin(), v.end(), [](int16_t s) { return s != 0; }); };
        const uint32_t music = e.playStream(502, 0x400, 0, 1);
        CHECK(music != 0);
        std::vector<int16_t> quiet, heard;
        frames(2, quiet);
        rb::State st;
        st.add(e.rollbackPiece());
        rb::Snapshot early, without, with;
        st.save(early, 0);
        frames(3, quiet);
        st.save(without, 0);
        CHECK(!loud(quiet));
        CHECK(st.load(early));
        gate = true;
        e.waitStreams();
        frames(3, heard);
        st.save(with, 0);
        CHECK(loud(heard));
        CHECK(st.compare(without, with).equal);
        e.stopAll();
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // A restored stream voice plays on with the samples it had decoded, even when the engine no longer has that voice's recent
    // history (the sound was stopped in between: the history is made again from the stream's start)
    TEST(sound_engine_restored_stream_voice_without_its_recent_history)
    {
        auto &e = wotm::snd::Engine::get();
        const std::vector<uint8_t> file = testStream();
        e.setReader([&](uint32_t lsn, uint32_t sectors, uint8_t *dst) {
            if (lsn != 503 || sectors * 2048u > file.size())
                return false;
            std::memcpy(dst, file.data(), sectors * 2048u);
            return true;
        });
        e.setFrameLocked(true);
        auto frames = [&](int n, std::vector<int16_t> &out) {
            for (int f = 0; f < n; ++f)
            {
                e.advanceFrame(1);
                std::vector<int16_t> buf(2 * 800);
                e.mix(buf.data(), 800);
                out.insert(out.end(), buf.begin(), buf.end());
            }
        };
        const uint32_t music = e.playStream(503, 0x400, 0, 1);
        CHECK(music != 0);
        e.waitStreams();
        std::vector<int16_t> warm, out1, out2;
        frames(3, warm);
        rb::State st;
        st.add(e.rollbackPiece());
        rb::Snapshot before;
        st.save(before, 0);
        frames(4, out1);
        e.stopAll();
        CHECK(st.load(before));
        frames(4, out2);
        CHECK(out1 == out2 && std::any_of(out1.begin(), out1.end(), [](int16_t s) { return s != 0; }));
        e.stopAll();
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // A stream started again while its samples still load (a frame run again by a rollback) shares the samples being loaded: the two
    // sounds' entries in a snapshot are one buffer, so snapshots compare equal whatever has arrived in between
    TEST(sound_engine_stream_started_again_shares_the_samples_it_loads)
    {
        auto &e = wotm::snd::Engine::get();
        const std::vector<uint8_t> file = testStream();
        std::atomic<bool> gate{false};
        e.setReader([&](uint32_t lsn, uint32_t sectors, uint8_t *dst) {
            if (lsn != 504 || sectors * 2048u > file.size())
                return false;
            if (sectors > 1)
                while (!gate.load())
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
            std::memcpy(dst, file.data(), sectors * 2048u);
            return true;
        });
        e.setFrameLocked(true);
        const uint32_t first = e.playStream(504, 0x400, 0, 1);
        const uint32_t second = e.playStream(504, 0x400, 0, 1);
        CHECK(first != 0 && second != 0 && first != second);
        rb::State st;
        st.add(e.rollbackPiece());
        rb::Snapshot both;
        st.save(both, 0);
        CHECK(both.blobs.size() == 2 && both.blobs[0] && both.blobs[0] == both.blobs[1]);
        gate = true;
        e.waitStreams();
        e.stopAll();
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // a snapshot as a drop-in's joiner decodes it: the streams its engine reads itself come with no samples (wotm::dropin::decode)
    rb::Snapshot withoutRemadeBlobs(rb::Snapshot s)
    {
        for (size_t i = 0; i < s.blobs.size() && i < s.remade.size(); ++i)
            if (s.remade[i])
                s.blobs[i] = nullptr;
        return s;
    }

    // the engine's loads of streams it no longer plays make room for these (kStreamLoads of them, each loaded), as on a joiner that never
    // read the stream of the state it restores
    void loadOtherStreams(wotm::snd::Engine &e, uint32_t firstLsn)
    {
        for (uint32_t lsn = firstLsn; lsn < firstLsn + 4; ++lsn)
        {
            e.playStream(lsn, 0x400, 0, 1);
            e.waitStreams();
        }
        e.stopAll();
    }

    // a drop-in state names a stream by its place on the disc (its samples never travel): the joiner's engine starts its own load of it
    // from the values the state carries (no header read on the game's thread, which in a browser may wait on a download), plays it
    // silent and in step with the donor's until the samples are in, and keeps that one load through its rollbacks and a second restore
    TEST(sound_engine_restores_a_named_stream_from_its_own_load)
    {
        auto &e = wotm::snd::Engine::get();
        const std::vector<uint8_t> file = testStream(6);
        std::atomic<bool> gate{true};
        std::atomic<int> headers{0}, loadsOf520{0};
        e.setReader([&](uint32_t lsn, uint32_t sectors, uint8_t *dst) {
            if (lsn < 520 || lsn > 524 || sectors * 2048u > file.size())
                return false;
            if (sectors == 1)
                ++headers;
            else
            {
                while (!gate.load())
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                if (lsn == 520)
                    ++loadsOf520;
            }
            std::memcpy(dst, file.data(), sectors * 2048u);
            return true;
        });
        e.setFrameLocked(true);
        auto frames = [&](int n, std::vector<int16_t> &out) {
            for (int f = 0; f < n; ++f)
            {
                e.advanceFrame(1);
                std::vector<int16_t> buf(2 * 800);
                e.mix(buf.data(), 800);
                out.insert(out.end(), buf.begin(), buf.end());
            }
        };
        auto loud = [](const std::vector<int16_t> &v) { return std::any_of(v.begin(), v.end(), [](int16_t s) { return s != 0; }); };
        const uint32_t music = e.playStream(520, 0x400, 0, 1);
        CHECK(music != 0);
        e.waitStreams();
        std::vector<int16_t> warm;
        frames(2, warm);
        rb::State st;
        st.add(e.rollbackPiece());
        rb::Snapshot donor;
        st.save(donor, 0);
        CHECK(donor.blobs.size() == 1u && donor.remade == std::vector<uint8_t>({1}));
        loadOtherStreams(e, 521);
        const rb::Snapshot named = withoutRemadeBlobs(donor);
        gate = false;   // the joiner's download of it does not come yet
        const int headersBefore = headers, loadsBefore = loadsOf520;
        CHECK(st.load(named) && e.playing(music));
        CHECK(headers == headersBefore);   // nothing read on this thread
        std::vector<int16_t> quiet;
        frames(4, quiet);
        CHECK(!loud(quiet));
        rb::Snapshot joiner, early;
        st.save(joiner, 0);
        CHECK(joiner.blobs.size() == 1u && joiner.blobs[0]);   // its own load's buffer
        const rb::Blob own = joiner.blobs[0];
        // a rollback, and the named state restored again, while the load waits: the same load
        CHECK(st.load(named));
        st.save(early, 0);
        CHECK(early.blobs[0] == own);
        frames(2, quiet);
        CHECK(st.load(joiner));
        st.save(early, 0);
        CHECK(early.blobs[0] == own);
        gate = true;
        e.waitStreams();
        CHECK(loadsOf520 == loadsBefore + 1);   // one load of it in all
        // in step: the joiner's 4 silent frames left the state the donor's 4 heard frames leave
        CHECK(st.load(donor));
        std::vector<int16_t> heard;
        frames(4, heard);
        rb::Snapshot donorAfter;
        st.save(donorAfter, 0);
        CHECK(loud(heard) && st.compare(joiner, donorAfter).equal);
        // and once in, it is heard
        CHECK(st.load(named));
        std::vector<int16_t> late;
        frames(2, late);
        CHECK(loud(late));
        e.stopAll();
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // a joiner's restored state names music it has no load of yet: that new load waits for the release too, and nothing is read before
    TEST(sound_engine_held_music_holds_a_named_load_from_a_restored_state)
    {
        auto &e = wotm::snd::Engine::get();
        const std::vector<uint8_t> big = testStream(1500);
        const std::vector<uint8_t> small = testStream();
        RunLog log, voice;
        e.setReader(timedReader(770, big, small, 0, log, voice));
        auto runs = [&] { return log.snapshot().size(); };
        e.setFrameLocked(true);
        const uint32_t music = e.playStream(770, 0x400, 0, 1);
        CHECK(music != 0);
        e.waitStreams();
        rb::State st;
        st.add(e.rollbackPiece());
        rb::Snapshot donor;
        st.save(donor, 0);
        loadOtherStreams(e, 770 + kVoiceAt);   // this PC's loads of that place are gone: a restore makes a new one
        const rb::Snapshot named = withoutRemadeBlobs(donor);
        e.holdMusic(true);
        const size_t before = runs();
        CHECK(st.load(named) && e.playing(music));
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        CHECK(runs() == before && !e.streamsLoaded());
        CHECK(e.holdMusic(false) == 1);
        for (int i = 0; i < 200 && !e.streamsLoaded(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(runs() == before + 3 && e.streamsLoaded());
        e.stopAll();
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // A release with nothing held changes nothing: music that was never held keeps its waits (here, its 30 frames) and its queue place
    TEST(sound_engine_release_with_nothing_held_leaves_music_waiting)
    {
        auto &e = wotm::snd::Engine::get();
        const std::vector<uint8_t> track = testStream(1500);
        DiscLog log;
        e.setReader(discReader({{880, &track, 150}}, log));   // a download: the music's waits apply
        e.setFrameLocked(true);
        e.setMusicLoadDelay(30, 20000);
        CHECK(e.playStream(880, 0x400, 0, 1) != 0);
        CHECK(e.holdMusic(false) == 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(!e.streamsLoaded() && sectorsOf(log, 880) == 0);
        for (int f = 0; f < 31; ++f)   // its frames run (heard, and mixed so nothing is left for the next tests): it loads, whole and once
        {
            e.advanceFrame(1);
            std::vector<int16_t> buf(2 * 800);
            e.mix(buf.data(), 800);
        }
        settleStreams(e, 3000);
        CHECK(e.streamsLoaded() && sectorsOf(log, 880) == 1500);
        e.stopAll();
        e.setMusicLoadDelay(kDefaultMusicFrames, kDefaultMusicMs);
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // A parked load that a snapshot still holds (the fight's first frame, kept all fight) stays, but the finished loads after it still
    // make room: the first of more than kStreamLoads short streams is read again when it plays again
    TEST(sound_engine_parked_load_a_snapshot_holds_does_not_keep_later_loads)
    {
        auto &e = wotm::snd::Engine::get();
        const std::vector<uint8_t> track = testStream(1500), shortOne = testStream();
        DiscLog log;
        e.setReader(discReader({{870, &track}, {6100, &track}, {2900, &shortOne}, {2905, &shortOne}, {2910, &shortOne},
                                {2915, &shortOne}, {2920, &shortOne}, {2925, &shortOne}}, log));
        e.setFrameLocked(true);
        e.setMusicLoadDelay(0, 0);
        e.holdMusic(true);
        rb::State st;
        st.add(e.rollbackPiece());
        CHECK(e.playStream(870, 0x400, 0, 1) != 0);
        rb::Snapshot firstFrame;   // holds the parked load's samples all along
        st.save(firstFrame, 0);
        e.stopAll();
        CHECK(e.playStream(6100, 0x400, 0, 1) != 0);
        CHECK(e.holdMusic(false) == 1);
        e.waitStreams();
        e.stopAll();
        for (uint32_t lsn = 2900; lsn <= 2925; lsn += 5)
        {
            CHECK(e.playStream(lsn, 0x400, 0, 1) != 0);
            e.waitStreams();
            e.stopAll();
        }
        CHECK(sectorsOf(log, 2900) == 3);
        CHECK(e.playStream(2900, 0x400, 0, 1) != 0);
        e.waitStreams();
        CHECK(sectorsOf(log, 2900) == 6 && sectorsOf(log, 870) == 0);
        e.stopAll();
        CHECK(st.load(firstFrame));   // the parked load is still there for it: read now, once
        settleStreams(e, 3000);
        CHECK(e.streamsLoaded() && sectorsOf(log, 870) == 1500);
        e.stopAll();
        e.setMusicLoadDelay(kDefaultMusicFrames, kDefaultMusicMs);
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // A state that names a parked load's stream without its samples (another player's) gets that load back, not a second one, and the
    // game starting the stream after that shares it
    TEST(sound_engine_named_stream_of_a_parked_load_takes_that_load)
    {
        auto &e = wotm::snd::Engine::get();
        const std::vector<uint8_t> track = testStream(1500);
        DiscLog log;
        e.setReader(discReader({{890, &track}, {6200, &track}}, log));
        e.setFrameLocked(true);
        e.setMusicLoadDelay(0, 0);
        e.holdMusic(true);
        rb::State st;
        st.add(e.rollbackPiece());
        const uint32_t music = e.playStream(890, 0x400, 0, 1);
        CHECK(music != 0);
        rb::Snapshot playing;
        st.save(playing, 0);
        const rb::Snapshot named = withoutRemadeBlobs(playing);
        playing = rb::Snapshot{};
        e.stopAll();
        CHECK(e.playStream(6200, 0x400, 0, 1) != 0);
        CHECK(e.holdMusic(false) == 1);
        e.waitStreams();
        CHECK(sectorsOf(log, 890) == 0);
        CHECK(st.load(named) && e.playing(music));
        settleStreams(e, 3000);
        CHECK(e.streamsLoaded() && sectorsOf(log, 890) == 1500);
        e.stopAll();
        CHECK(e.playStream(890, 0x400, 0, 1) != 0);
        settleStreams(e, 3000);
        CHECK(e.streamsLoaded() && sectorsOf(log, 890) == 1500);
        e.stopAll();
        e.setMusicLoadDelay(kDefaultMusicFrames, kDefaultMusicMs);
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // a restored state's stream names come from another player's machine: one out of the range a header may give (a channel turn of
    // 0 or not of whole blocks, more than 64 MB) is refused, and so are new loads asking for more than 128 MB in all, before any is made
    TEST(sound_engine_refuses_named_streams_out_of_range_or_too_big_in_all)
    {
        auto &e = wotm::snd::Engine::get();
        const std::vector<uint8_t> file = testStream(6);
        e.setReader([&](uint32_t lsn, uint32_t sectors, uint8_t *dst) {
            if (lsn < 540 || lsn > 546 || sectors * 2048u > file.size())
                return false;
            std::memcpy(dst, file.data(), sectors * 2048u);
            return true;
        });
        e.setFrameLocked(true);
        for (uint32_t lsn = 540; lsn < 543; ++lsn)
            CHECK(e.playStream(lsn, 0x400, 0, 1) != 0);
        e.waitStreams();
        rb::State st;
        st.add(e.rollbackPiece());
        rb::Snapshot saved;
        st.save(saved, 0);
        CHECK(saved.blobs.size() == 3u);
        loadOtherStreams(e, 543);
        const rb::Snapshot named = withoutRemadeBlobs(saved);
        // the 3 mono streams' names are the piece's last bytes: per stream, its StreamName (lsn, start, perCh, inter, nch) and a blob index
        const auto withField = [&](int stream, int field, uint32_t v) {
            rb::Snapshot s = named;
            const size_t at = s.bytes.size() - size_t(3 - stream) * 24u + size_t(field) * 4u;
            std::memcpy(s.bytes.data() + at, &v, 4);
            return s;
        };
        CHECK(st.load(named));   // as it is
        for (const uint32_t inter : {0u, 0xFFFFFFF0u})
            CHECK(!st.load(withField(0, 3, inter)));
        CHECK(!st.load(withField(1, 2, (64u << 20) + 1)));   // a channel past 64 MB
        CHECK(!st.load(withField(2, 1, (64u << 20) + 2048)));   // samples past the file's first 64 MB
        rb::Snapshot big = named;   // 3 streams of 60 MB each: each in range, 180 MB in all
        for (int k = 0; k < 3; ++k)
        {
            const uint32_t perCh = 60u << 20;
            std::memcpy(big.bytes.data() + big.bytes.size() - size_t(3 - k) * 24u + 8u, &perCh, 4);
        }
        CHECK(!st.load(big));
        e.waitStreams();   // the loads the first restore began read `file`: they end before it goes
        e.stopAll();
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // ...and a name that came with its samples is checked too (it would be saved again, for the next joiner): one out of range, or not
    // of its samples' size, is refused. A stereo stream comes with the samples of both channels or of neither
    TEST(sound_engine_refuses_a_named_stream_with_samples_out_of_range_or_half_given)
    {
        auto &e = wotm::snd::Engine::get();
        const std::vector<uint8_t> mono = testStream(6);
        const uint32_t start = 0x800, pair = 0x40, inter = pair / 2, perCh = 4 * inter;
        std::vector<uint8_t> stereo(2048 * 2, 0);
        std::memcpy(stereo.data(), " KPV", 4);
        const uint32_t fields[5] = {perCh, start, pair, 24000, 2};
        std::memcpy(stereo.data() + 4, fields, sizeof fields);
        DiscLog log;
        e.setReader(discReader({{550, &mono}, {2551, &stereo}}, log));
        e.setFrameLocked(true);
        CHECK(e.playStream(550, 0x400, 0, 1) != 0);
        e.waitStreams();
        rb::State st;
        st.add(e.rollbackPiece());
        rb::Snapshot saved;
        st.save(saved, 0);
        CHECK(saved.blobs.size() == 1u && saved.blobs[0]);
        // the mono stream's name is the piece's last bytes but its blob index: lsn, start, perCh, inter, nch
        const auto withField = [&](int field, uint32_t v) {
            rb::Snapshot s = saved;
            std::memcpy(s.bytes.data() + s.bytes.size() - 24u + size_t(field) * 4u, &v, 4);
            return s;
        };
        CHECK(st.load(saved));
        CHECK(!st.load(withField(3, 0)));      // a channel turn of 0, its samples given
        CHECK(!st.load(withField(2, 4000)));   // a size that is not its samples'
        CHECK(!st.load(withField(0, 0xFFFFFFFFu)));   // a place whose sectors run past 32 bits, its samples given (saved again for the next joiner)
        e.stopAll();
        CHECK(e.playStream(2551, 0x400, 0, 1) != 0);
        e.waitStreams();
        CHECK(sectorsOf(log, 2551) == 1);   // its samples, the sector after its header: read whole
        rb::Snapshot two;
        st.save(two, 0);
        CHECK(two.blobs.size() == 2u && two.remade == std::vector<uint8_t>({1, 1}));
        CHECK(st.load(two) && st.load(withoutRemadeBlobs(two)));
        rb::Snapshot half = two;   // the left channel's samples, the right one's for this PC to load
        half.blobs[1] = nullptr;
        CHECK(!st.load(half));
        e.waitStreams();
        e.stopAll();
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // a load is one stream's only when all five values of its place match (lsn, start, perCh, inter, nch): a restored state's name of the
    // same lsn and sizes but another start (another player's machine) gets a load of its own, and a stream this PC starts later does not
    // share that one
    TEST(sound_engine_shares_a_load_only_for_the_same_place_in_all_its_values)
    {
        auto &e = wotm::snd::Engine::get();
        const std::vector<uint8_t> file = testStream(6);
        e.setReader([&](uint32_t lsn, uint32_t sectors, uint8_t *dst) {
            if (lsn < 580 || lsn > 584 || sectors * 2048u > file.size())
                return false;
            std::memcpy(dst, file.data(), sectors * 2048u);
            return true;
        });
        e.setFrameLocked(true);
        CHECK(e.playStream(580, 0x400, 0, 1) != 0);
        e.waitStreams();
        rb::State st;
        st.add(e.rollbackPiece());
        rb::Snapshot saved;
        st.save(saved, 0);
        loadOtherStreams(e, 581);
        rb::Snapshot named = withoutRemadeBlobs(saved);
        const uint32_t start = 0x30 + 2048;   // the header's start is 0x30: the same lsn and sizes, another place
        std::memcpy(named.bytes.data() + named.bytes.size() - 24u + 4u, &start, 4);
        CHECK(st.load(named));
        rb::Snapshot elsewhere;
        st.save(elsewhere, 0);
        CHECK(elsewhere.blobs.size() == 1u && elsewhere.blobs[0]);
        e.waitStreams();
        e.stopAll();
        CHECK(e.playStream(580, 0x400, 0, 1) != 0);   // the header's own place
        rb::Snapshot own;
        st.save(own, 0);
        CHECK(own.blobs.size() == 1u && own.blobs[0] && own.blobs[0].get() != elsewhere.blobs[0].get());
        e.waitStreams();
        e.stopAll();
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // the new loads of a restored state are held to kMaxNamedLoadBytes by what the loader will read from the disc, not by the samples they
    // keep (a stereo stream of 128 bytes a channel whose turns are 32 MB reads 32 MB), and a place whose last sector is past 32 bits of
    // sectors is refused
    TEST(sound_engine_holds_named_loads_to_what_they_read_and_refuses_a_place_past_the_disc)
    {
        auto &e = wotm::snd::Engine::get();
        const std::vector<uint8_t> mono = testStream(6);
        const uint32_t start = 0x800, pair = 0x40, perCh = 4 * (pair / 2);
        std::vector<uint8_t> stereo(2048 * 2, 0);
        std::memcpy(stereo.data(), " KPV", 4);
        const uint32_t fields[5] = {perCh, start, pair, 24000, 2};
        std::memcpy(stereo.data() + 4, fields, sizeof fields);
        e.setReader([&](uint32_t lsn, uint32_t sectors, uint8_t *dst) {
            const std::vector<uint8_t> &f = lsn >= 590 && lsn < 595 ? stereo : mono;
            if (lsn < 590 || lsn > 600 || sectors * 2048u > f.size())
                return false;
            std::memcpy(dst, f.data(), sectors * 2048u);
            return true;
        });
        e.setFrameLocked(true);
        for (uint32_t lsn = 590; lsn < 595; ++lsn)
            CHECK(e.playStream(lsn, 0x400, 0, 1) != 0);
        e.waitStreams();
        rb::State st;
        st.add(e.rollbackPiece());
        rb::Snapshot saved;
        st.save(saved, 0);
        CHECK(saved.blobs.size() == 10u);
        loadOtherStreams(e, 596);
        const rb::Snapshot named = withoutRemadeBlobs(saved);
        CHECK(st.load(named));   // as they are: a few KB each
        e.waitStreams();
        loadOtherStreams(e, 596);
        // each stereo stream's name and its two blob indices are the piece's last 5 * 28 bytes: lsn, start, perCh, inter, nch
        rb::Snapshot wide = named;   // turns of 32 MB: each reads 32 MB for 256 bytes of samples, 160 MB in all
        const uint32_t inter = 32u << 20;
        for (int k = 0; k < 5; ++k)
            std::memcpy(wide.bytes.data() + wide.bytes.size() - size_t(5 - k) * 28u + 12u, &inter, 4);
        CHECK(!st.load(wide));
        rb::Snapshot far = named;   // the first stream's lsn where its sectors run past 32 bits
        const uint32_t lsn = 0xFFFFFFFFu;   // its one sector (byte 0x800 on) is lsn + 1: past 32 bits
        std::memcpy(far.bytes.data() + far.bytes.size() - 5u * 28u, &lsn, 4);
        CHECK(!st.load(far));
        e.waitStreams();
        e.stopAll();
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // a joiner whose read of a named stream fails (a disc chunk that never comes) plays it silent to the same end as the donor's
    TEST(sound_engine_named_stream_whose_read_fails_ends_as_the_donors_does)
    {
        auto &e = wotm::snd::Engine::get();
        const std::vector<uint8_t> file = testStream(6);
        std::atomic<bool> fail{false};
        e.setReader([&](uint32_t lsn, uint32_t sectors, uint8_t *dst) {
            if (lsn < 530 || lsn > 534 || sectors * 2048u > file.size() || (fail && lsn == 530 && sectors > 1))
                return false;
            std::memcpy(dst, file.data(), sectors * 2048u);
            return true;
        });
        e.setFrameLocked(true);
        const auto framesToEnd = [&](uint32_t h) {
            int n = 0;
            std::vector<int16_t> drop(2 * 800);
            while (e.playing(h) && n < 1000)
            {
                e.advanceFrame(1);
                e.mix(drop.data(), 800);
                ++n;
            }
            return n;
        };
        const uint32_t music = e.playStream(530, 0x400, 0, 1);
        CHECK(music != 0);
        e.waitStreams();
        rb::State st;
        st.add(e.rollbackPiece());
        rb::Snapshot donor;
        st.save(donor, 0);
        const int donorEnd = framesToEnd(music);
        CHECK(donorEnd > 0 && donorEnd < 1000);
        loadOtherStreams(e, 531);
        fail = true;
        CHECK(st.load(withoutRemadeBlobs(donor)) && e.playing(music));
        e.waitStreams();   // the load gives up
        CHECK(framesToEnd(music) == donorEnd);
        e.stopAll();
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // The values the mixer uses as positions, lengths or indexes (a snapshot can come from another player's machine, for a drop-in)
    TEST(sound_engine_ranges_of_a_restored_state)
    {
        wotm::snd::AdpcmPos a;
        a.size = 160, a.pos = 160, a.loop = 32;
        CHECK(wotm::snd::readerInRange(a, 160) && !wotm::snd::readerInRange(a, 159));
        a.pos = 161;
        CHECK(!wotm::snd::readerInRange(a, 1000));
        a.pos = 0, a.loop = 161;
        CHECK(!wotm::snd::readerInRange(a, 1000));
        CHECK(wotm::snd::groupInRange(0) && wotm::snd::groupInRange(31) && !wotm::snd::groupInRange(32) && !wotm::snd::groupInRange(-1));
        CHECK(wotm::snd::nextGrainInRange(false, 0, 3) && wotm::snd::nextGrainInRange(false, 2, 3) && !wotm::snd::nextGrainInRange(false, 3, 3));
        CHECK(!wotm::snd::nextGrainInRange(false, -1, 3) && wotm::snd::nextGrainInRange(true, 77, 3));   // a finished one plays no grain
        // a position near the end of u32 (where pos + 16 wraps) reads nothing, with or without samples
        const uint8_t one[16] = {};
        wotm::snd::AdpcmPos far;
        far.size = 16, far.pos = UINT32_MAX - 15;
        int16_t out[28];
        CHECK(!far.block(one, out) && far.ended);
        wotm::snd::AdpcmPos none;
        none.pos = UINT32_MAX - 15;
        CHECK(!none.block(nullptr, out) && none.ended);
    }

    // The game unloads and loads sound banks while a prediction is outstanding, and the rollback goes back past that: the engine's state
    // comes back with the banks of that frame (the one the game unloaded is back, with its sounds playing), and the game's loads and
    // plays run again to the same handles and the same samples
    TEST(sound_engine_snapshot_comes_back_across_a_bank_change)
    {
        auto &e = wotm::snd::Engine::get();
        useTestBankDisc(e);
        e.setFrameLocked(true);
        const uint32_t bank = e.loadBank(700, 0);
        CHECK(bank != 0);
        auto frame = [&](std::vector<int16_t> &out) {
            e.advanceFrame(1);
            std::vector<int16_t> buf(2 * 800);
            e.mix(buf.data(), 800);
            out.insert(out.end(), buf.begin(), buf.end());
        };
        const uint32_t first = e.play(bank, 0, 0x400, 0, 0, 0), looping = e.play(bank, 1, 0x400, 30, 0, 0);
        std::vector<int16_t> warm;
        for (int f = 0; f < 3; ++f)
            frame(warm);
        rb::State st;
        st.add(e.rollbackPiece());
        rb::Snapshot before, after, again;
        st.save(before, 0);
        uint32_t next = 0;
        auto run = [&](std::vector<uint32_t> &events, std::vector<int16_t> &samples) {
            for (int f = 0; f < 24; ++f)
            {
                if (f == 4)
                    e.unloadBank(bank);
                if (f == 6)
                    events.push_back(next = e.loadBank(700, 0));
                if (f == 8)
                    events.push_back(e.play(next, 1, 0x300, -1, 0, 0));
                frame(samples);
                events.push_back(e.tickCount());
                events.push_back(e.playing(first) ? 1u : 0u);
                events.push_back(e.playing(looping) ? 1u : 0u);
            }
        };
        std::vector<uint32_t> ev1, ev2;
        std::vector<int16_t> out1, out2;
        run(ev1, out1);
        st.save(after, 24);
        CHECK(next != 0 && next != bank && e.bank(bank) == nullptr && !e.playing(looping));
        CHECK(st.load(before));
        CHECK(e.bank(bank) != nullptr && e.bank(next) == nullptr && e.playing(first) && e.playing(looping));
        run(ev2, out2);
        st.save(again, 24);
        CHECK(ev1 == ev2);
        CHECK(out1 == out2);
        CHECK(st.compare(after, again).equal);
        CHECK(std::any_of(out1.begin(), out1.end(), [](int16_t s) { return s != 0; }));
        e.stopAll();
        e.unloadBank(next);
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // A snapshot that needs a bank the engine let go of long ago (it keeps the banks the game unloaded for kRetireFrames frames) is
    // refused, and the engine stays exactly as it was; so does one that breaks off midway
    TEST(sound_engine_snapshot_of_a_forgotten_bank_is_refused_and_changes_nothing)
    {
        auto &e = wotm::snd::Engine::get();
        useTestBankDisc(e);
        e.setFrameLocked(true);
        const uint32_t bank = e.loadBank(700, 0);
        e.play(bank, 1, 0x400, 0, 0, 0);
        rb::State st;
        st.add(e.rollbackPiece());
        rb::Snapshot old, now, after;
        st.save(old, 0);
        e.unloadBank(bank);
        for (uint32_t f = 0; f <= wotm::snd::kRetireFrames; ++f)
            e.advanceFrame(1);
        const uint32_t other = e.loadBank(700, 0);
        const uint32_t later = e.play(other, 0, 0x400, 0, 0, 0);
        st.save(now, 0);
        CHECK(!st.load(old));
        st.save(after, 0);
        CHECK(st.compare(now, after).equal && e.playing(later));
        rb::Snapshot cut = now;
        e.play(other, 1, 0x300, 90, 0, 0);
        rb::Snapshot changed;
        st.save(changed, 0);
        cut.bytes.resize(cut.bytes.size() - 6);
        cut.ends.back() -= 6;
        CHECK(!st.load(cut));
        st.save(after, 0);
        CHECK(st.compare(changed, after).equal);
        e.stopAll();
        e.unloadBank(other);
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // A bank the port loads for itself (loadBankData: the pause panel's, the narrator's cry) is not the game's: it doesn't take the game's
    // bank handles, and a restore leaves it loaded
    TEST(sound_engine_snapshot_leaves_the_ports_own_banks_loaded)
    {
        auto &e = wotm::snd::Engine::get();
        useTestBankDisc(e);
        e.setFrameLocked(true);
        const uint32_t g0 = e.loadBank(700, 0);
        rb::State st;
        st.add(e.rollbackPiece());
        rb::Snapshot before;
        st.save(before, 0);
        const uint32_t own = e.loadBankData(testSoundBank());
        const uint32_t g1 = e.loadBank(700, 0);
        CHECK(own != 0 && own != g0 && own != g1 && g1 == g0 + 1);
        CHECK(st.load(before));
        CHECK(e.bank(own) != nullptr && e.bank(g0) != nullptr && e.bank(g1) == nullptr);
        e.stopAll();
        e.unloadBank(own);
        e.unloadBank(g0);
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // A custom monster's own bank (loadModBank) is loaded by the port and kept, like its own banks, but the game plays it: its sounds are
    // the game's (snapshot, handles, random numbers), so a rollback replays them with the same handles the game stored
    TEST(sound_engine_mod_bank_sounds_are_the_games)
    {
        auto &e = wotm::snd::Engine::get();
        useTestBankDisc(e);
        e.setFrameLocked(true);
        const uint32_t mod = e.loadModBank(testSoundBank());
        CHECK(mod != 0 && e.bank(mod) != nullptr);
        rb::State st;
        st.add(e.rollbackPiece());
        rb::Snapshot before;
        st.save(before, 0);
        const uint32_t first = e.play(mod, 1, 0x400, 0, 0, 0);
        e.advanceFrame(1);
        CHECK(first != 0 && st.load(before));
        CHECK(e.bank(mod) != nullptr);   // a restore leaves it loaded
        const uint32_t again = e.play(mod, 1, 0x400, 0, 0, 0);
        CHECK(again == first);           // the game's handle sequence, restored with the snapshot
        e.advanceFrame(1);
        rb::Snapshot playing;   // a snapshot with a voice of the mod bank in it loads back
        st.save(playing, 1);
        e.play(mod, 2, 0x400, 0, 0, 0);
        CHECK(st.load(playing));
        // its RAND_PLAY and PLAY_CYCLE rows are the game's too: a replay after a restore picks the same tones
        int same = 0;
        for (int n = 1; n <= 6; ++n)   // several save points: one of them holds a RAND_PLAY row other than its start
        {
            for (int i = 0; i < n; ++i) e.play(mod, 0, 0x400, 0, 0, 0), e.advanceFrame(1);
            rb::Snapshot mid, once, twice;
            st.save(mid, 2);
            for (int i = 0; i < 4; ++i) e.play(mod, 0, 0x400, 0, 0, 0), e.advanceFrame(1);
            st.save(once, 3);
            CHECK(st.load(mid));
            for (int i = 0; i < 4; ++i) e.play(mod, 0, 0x400, 0, 0, 0), e.advanceFrame(1);
            st.save(twice, 3);
            same += st.compare(once, twice).equal ? 1 : 0;
        }
        CHECK(same == 6);
        e.stopAll();
        e.unloadBank(mod);
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // Mod banks have their own kModBanks slots and handles (kModBankBase + slot), so their handles depend only on the order they load in
    // (Registry::ownBanks, the same on every PC), never on the port's own banks a PC loaded before (the pause panel's, the narrator's)
    TEST(sound_engine_mod_bank_handles_follow_their_load_order_only)
    {
        auto &e = wotm::snd::Engine::get();
        useTestBankDisc(e);
        const uint32_t port = e.loadBankData(testSoundBank());   // a PC that opened the pause panel first
        std::vector<uint32_t> mods;
        for (int i = 0; i < wotm::snd::kModBanks; ++i)
            mods.push_back(e.loadModBank(testSoundBank()));
        for (int i = 0; i < wotm::snd::kModBanks; ++i)
            CHECK(mods[size_t(i)] == wotm::snd::kModBankBase + uint32_t(i) && e.bank(mods[size_t(i)]) != nullptr);
        CHECK(e.loadModBank(testSoundBank()) == 0u);   // a 7th has no room
        const uint32_t port2 = e.loadBankData(testSoundBank());   // the port's own still load beside them
        CHECK(port != 0 && port2 != 0 && e.bank(port) != nullptr && e.bank(port2) != nullptr);
        for (uint32_t h : mods)
            e.unloadBank(h);
        e.unloadBank(port);
        e.unloadBank(port2);
        CHECK(e.loadModBank(testSoundBank()) == wotm::snd::kModBankBase);   // a freed slot is taken again
        e.unloadBank(wotm::snd::kModBankBase);
        e.setReader(nullptr);
    }

    // The game's bank handles keep counting up with every load; a bank it keeps for the whole session (the menu's) must not block the
    // loads that come after 32 others, and a rollback still brings back a bank whose table slot was taken over
    TEST(sound_engine_loads_banks_past_a_bank_that_stays_loaded)
    {
        auto &e = wotm::snd::Engine::get();
        useTestBankDisc(e);
        e.setFrameLocked(true);
        const uint32_t keep = e.loadBank(700, 0);
        rb::State st;
        st.add(e.rollbackPiece());
        int failed = 0;
        uint32_t last = 0;
        for (int i = 0; i < 70; ++i)
        {
            const uint32_t b = e.loadBank(700, 0);
            failed += b == 0 || e.play(b, 1, 0x400, 0, 0, 0) == 0 ? 1 : 0;
            e.advanceFrame(1);
            if (i == 68)
            {
                rb::Snapshot before;
                st.save(before, 0);
                e.unloadBank(b);
                CHECK(e.bank(b) == nullptr);
                CHECK(st.load(before) && e.bank(b) != nullptr);
            }
            e.unloadBank(b);
            last = b;
        }
        CHECK(failed == 0 && last > keep + 64 && e.bank(keep) != nullptr);
        e.stopAll();
        e.unloadBank(keep);
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // The engine's tables have a fixed size (its state is plain data): sounds that find them full are not started (play gives 0), and
    // the same calls after a restore give the same answers
    TEST(sound_engine_full_tables_refuse_new_sounds_the_same_way_every_time)
    {
        auto &e = wotm::snd::Engine::get();
        useTestBankDisc(e);
        e.setFrameLocked(true);
        const uint32_t bank = e.loadBank(700, 0);
        rb::State st;
        st.add(e.rollbackPiece());
        rb::Snapshot before;
        st.save(before, 0);
        auto fill = [&] {
            std::vector<uint32_t> handles;
            for (int i = 0; i < 1000; ++i)
                handles.push_back(e.play(bank, 1 + i % 2, 0x400, 0, 0, 0));
            return handles;
        };
        const std::vector<uint32_t> h1 = fill();
        e.advanceFrame(1);
        CHECK(std::count(h1.begin(), h1.end(), 0u) > 0 && std::count(h1.begin(), h1.end(), 0u) < 1000);
        CHECK(st.load(before));
        CHECK(fill() == h1);
        e.stopAll();
        e.unloadBank(bank);
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // A snapshot can come from another player's machine (a drop-in), so a restore refuses what the engine can't run, and changes nothing
    TEST(sound_engine_refuses_snapshots_it_cannot_run)
    {
        namespace snd = wotm::snd;
        auto &e = snd::Engine::get();
        useTestBankDisc(e);
        e.setFrameLocked(true);
        const uint32_t bank = e.loadBank(700, 0);
        e.play(bank, 1, 0x400, 0, 0, 0);   // a looping sound: its voice is still there
        e.advanceFrame(1);
        rb::State st;
        st.add(e.rollbackPiece());
        rb::Snapshot good, now, after;
        st.save(good, 0);
        e.unloadBank(bank);   // kept by the engine: the good snapshot can still come back
        st.save(now, 0);
        const size_t state = snd::kStateHeaderBytes;
        size_t slot = 0, voice = 0;
        while (slot < snd::kGameBanks && std::memcmp(&good.bytes[state + offsetof(snd::EngineState, bankHandle) + 4 * slot], &bank, 4) != 0)
            ++slot;
        while (voice < snd::kMaxVoices && !good.bytes[state + offsetof(snd::EngineState, voices) + sizeof(snd::VoiceState) * voice + offsetof(snd::VoiceState, used)])
            ++voice;
        CHECK(slot < snd::kGameBanks && voice < snd::kMaxVoices);
        const size_t voiceAt = state + offsetof(snd::EngineState, voices) + sizeof(snd::VoiceState) * voice;
        auto refused = [&](const rb::Snapshot &s) {   // refused, and the engine is exactly as it was
            const bool no = !st.load(s);
            st.save(after, 0);
            return no && st.compare(now, after).equal;
        };
        rb::Snapshot s = good;
        s.bytes[0] ^= 1;   // not this engine's state
        CHECK(refused(s));
        s = good;
        s.bytes[4] ^= 1;   // a state of another size
        CHECK(refused(s));
        s = good;   // the same bank in two table slots
        std::memcpy(&s.bytes[state + offsetof(snd::EngineState, bankHandle) + 4 * ((slot + 1) % snd::kGameBanks)],
                    &s.bytes[state + offsetof(snd::EngineState, bankHandle) + 4 * slot], 4);
        CHECK(refused(s));
        s = good;   // an envelope shift the mixer would shift a 32-bit value by (past its width)
        s.bytes[voiceAt + offsetof(snd::VoiceState, adsr) + offsetof(snd::Adsr, shift)] = 200;
        CHECK(refused(s));
        s = good;   // a read position past the bank's samples
        const uint32_t far = 0x00ffffff;
        std::memcpy(&s.bytes[voiceAt + offsetof(snd::VoiceState, src) + offsetof(snd::AdpcmPos, pos)], &far, 4);
        CHECK(refused(s));
        CHECK(st.load(good) && e.bank(bank) != nullptr);   // the real one still comes back
        e.stopAll();
        e.unloadBank(bank);
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // The port's own sounds (the pause panel's, the narrator's cry) play in the same engine, but the game must not feel them: the handles
    // it gets, the random draws of its sounds (when they end) and the free SRAM it reads are the same with or without them
    TEST(sound_engine_ports_own_sounds_do_not_change_what_the_game_sees)
    {
        auto &e = wotm::snd::Engine::get();
        useTestBankDisc(e);
        e.setFrameLocked(true);
        const uint32_t bank = e.loadBank(700, 0);
        const int32_t sram = e.sramFree();
        const uint32_t own = e.loadBankData(testSoundBank());
        CHECK(e.sramFree() == sram);
        rb::State st;
        st.add(e.rollbackPiece());
        rb::Snapshot before;
        st.save(before, 0);
        auto game = [&](bool withOwn) {
            std::vector<uint32_t> seen;
            if (withOwn)
                e.play(own, 0, 0x400, 0, 0, 0);
            const uint32_t a = e.play(bank, 0, 0x400, 0, 0, 0), b = e.play(bank, 2, 0x400, 0, 0, 0);
            seen.push_back(a);
            seen.push_back(b);
            for (int f = 0; f < 90; ++f)
            {
                e.advanceFrame(1);
                seen.push_back(e.playing(a) ? 1u : 0u);
                seen.push_back(e.playing(b) ? 1u : 0u);
            }
            return seen;
        };
        const std::vector<uint32_t> plain = game(false);
        CHECK(st.load(before));
        CHECK(game(true) == plain);
        e.stopAll();
        e.unloadBank(own);
        e.unloadBank(bank);
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // This PC's volume and the playback mode: a restore brings back the game's state, then the voices are set to this PC's volume now
    TEST(sound_engine_restore_applies_this_pcs_volume)
    {
        auto &e = wotm::snd::Engine::get();
        useTestBankDisc(e);
        e.setFrameLocked(true);
        const uint32_t bank = e.loadBank(700, 0);
        e.setPlayerVolume(0, 50);
        e.play(bank, 1, 0x400, 30, 0, 0);
        e.advanceFrame(1);
        rb::State st;
        st.add(e.rollbackPiece());
        rb::Snapshot s50;
        st.save(s50, 0);
        auto loudness = [&](int percent) {
            e.setPlayerVolume(0, percent);
            CHECK(st.load(s50));
            std::vector<int16_t> drain(2 * 48000);   // what earlier frames queued
            e.mix(drain.data(), 48000);
            e.advanceFrame(1);
            std::vector<int16_t> buf(2 * 800);
            e.mix(buf.data(), 800);
            double sum = 0;
            for (int16_t v : buf)
                sum += double(v) * v;
            return std::sqrt(sum);
        };
        const double quiet = loudness(50), loud = loudness(100);
        CHECK(quiet > 0 && loud > 2 * quiet);
        e.setMono(true);
        rb::Snapshot mono;
        st.save(mono, 0);
        e.setMono(false);
        CHECK(e.makeVolume(127, 0, 127, 90, 127, 0).left != e.makeVolume(127, 0, 127, 90, 127, 0).right);
        CHECK(st.load(mono) && e.makeVolume(127, 0, 127, 90, 127, 0).left == e.makeVolume(127, 0, 127, 90, 127, 0).right);
        e.setPlayerVolume(0, 100);
        e.stopAll();
        e.unloadBank(bank);
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // The engine keeps an unloaded bank for frames the game played, not for frames a rollback ran again: a deep synctest redoes many
    TEST(sound_engine_keeps_unloaded_banks_through_redone_frames)
    {
        auto &e = wotm::snd::Engine::get();
        useTestBankDisc(e);
        e.setFrameLocked(true);
        const uint32_t bank = e.loadBank(700, 0);
        rb::State st;
        st.add(e.rollbackPiece());
        rb::Snapshot s;
        st.save(s, 0);
        e.unloadBank(bank);
        for (uint32_t f = 0; f < 2 * wotm::snd::kRetireFrames; ++f)
            e.advanceFrame(1, false);
        CHECK(st.load(s) && e.bank(bank) != nullptr);
        e.unloadBank(bank);
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // An engine that is not locked to the game frame mixes for its output on a thread of its own: the sound's time and what the output
    // holds do not depend on how often the game thread gets round to a frame (a stalled frame must not run the output dry)
    TEST(sound_engine_output_thread_keeps_the_sink_fed_while_the_game_thread_is_idle)
    {
        auto &e = wotm::snd::Engine::get();
        useTestBankDisc(e);
        e.setFrameLocked(false);
        const uint32_t bank = e.loadBank(700, 0);
        e.play(bank, 1, 0x400, 0, 0, 0);
        std::atomic<size_t> frames{0}, queued{0};
        std::atomic<bool> drained{false};
        e.setSink([&](const int16_t *, size_t n) { frames += n; queued += n; }, [&] { return queued.load(); }, [] { return false; }, [] {});
        e.startOutputThread(4800);
        const auto t0 = std::chrono::steady_clock::now();
        std::this_thread::sleep_for(std::chrono::milliseconds(300));   // the game thread does nothing at all
        CHECK(frames.load() >= 4800 - 400);   // the head start
        queued = 0;                           // the output plays what it holds
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(queued.load() >= 4800 - 400);   // and is filled up again, without a call from the game thread
        e.stopOutputThread();
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        const size_t after = frames.load();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        CHECK(frames.load() == after);        // stopped means stopped
        CHECK(frames.load() <= size_t(seconds * 48000) + 3 * 4800);   // by the time that went by plus a head start for each fill: the thread does not run ahead without limit
        e.setSink(nullptr, nullptr, nullptr, nullptr);
        e.stopAll();
        e.unloadBank(bank);
        e.setReader(nullptr);
    }

    // A snapshot is the game's state only: the port's own sounds are not in it (a peer without that bank must be able to restore it, and
    // two players' snapshots of the same game are the same bytes), and a restore leaves them playing
    TEST(sound_engine_snapshot_leaves_out_the_ports_own_sounds)
    {
        auto &e = wotm::snd::Engine::get();
        useTestBankDisc(e);
        e.setFrameLocked(true);
        const uint32_t bank = e.loadBank(700, 0);
        e.play(bank, 1, 0x400, 0, 0, 0);
        const uint32_t own = e.loadBankData(testSoundBank());
        rb::State st;
        st.add(e.rollbackPiece());
        rb::Snapshot plain, with;
        e.advanceFrame(1);
        st.save(plain, 0);
        const uint32_t ours = e.play(own, 1, 0x400, 0, 0, 0);
        CHECK(ours != 0);
        st.save(with, 0);
        CHECK(st.compare(plain, with).equal);   // the same bytes with and without the port's sound playing
        e.advanceFrame(1);
        CHECK(st.load(plain));
        CHECK(e.playing(ours));                  // restoring the game does not stop the port's sound
        e.stopAll();
        e.unloadBank(own);
        e.unloadBank(bank);
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // This PC's volume is not game state: two players with other volume settings save the same bytes
    TEST(sound_engine_snapshot_is_the_same_bytes_at_any_volume)
    {
        auto &e = wotm::snd::Engine::get();
        useTestBankDisc(e);
        e.setFrameLocked(true);
        const uint32_t bank = e.loadBank(700, 0);
        e.play(bank, 1, 0x400, 30, 0, 0);
        e.advanceFrame(1);
        rb::State st;
        st.add(e.rollbackPiece());
        rb::Snapshot a, b;
        e.setPlayerVolume(0, 100);
        st.save(a, 0);
        e.setPlayerVolume(0, 30);
        st.save(b, 0);
        CHECK(st.compare(a, b).equal);
        e.setPlayerVolume(0, 100);
        e.stopAll();
        e.unloadBank(bank);
        e.setFrameLocked(false);
        e.setReader(nullptr);
    }

    // The browser's ring: the game thread never writes over frames the worklet has not read (a worklet that stopped reading, a hidden
    // tab, must not get torn frames when it comes back)
    TEST(web_ring_never_writes_over_frames_that_were_not_read)
    {
        namespace web = wotm::snd::web;
        auto ring = std::make_unique<web::Ring>();
        std::vector<int16_t> in(2 * (web::kRingFrames + 500));
        for (size_t i = 0; i < in.size(); ++i)
            in[i] = int16_t(i % 30000);
        ring->push(in.data(), web::kRingFrames + 500);   // 500 frames more than fit
        CHECK(ring->written.load() == web::kRingFrames);   // the rest was dropped
        CHECK(ring->queued() == web::kRingFrames);
        CHECK(std::equal(ring->pcm, ring->pcm + 2 * web::kRingFrames, in.begin()));   // what was not read is intact
        ring->read.store(1000);   // the worklet read 1000 frames
        ring->push(in.data(), 1500);   // room for 1000
        CHECK(ring->written.load() == web::kRingFrames + 1000);
        CHECK(ring->queued() == web::kRingFrames);
    }

    // A sink that can't play (the browser's worklet did not start): the engine goes to the fallback once, and its output thread ends
    TEST(sound_engine_output_thread_ends_when_the_sink_fails)
    {
        auto &e = wotm::snd::Engine::get();
        e.setFrameLocked(false);
        std::atomic<int> fallbacks{0};
        e.setSink([](const int16_t *, size_t) {}, [] { return size_t(0); }, [] { return true; }, [&] { ++fallbacks; });
        e.startOutputThread(4800);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        CHECK(fallbacks.load() == 1);
        CHECK(!e.outputThreadRunning());
        e.stopOutputThread();
        e.setSink(nullptr, nullptr, nullptr, nullptr);
    }

    // A frame run again by a rollback advances the engine but queues nothing to hear
    TEST(sound_engine_silent_frames_advance_but_queue_nothing)
    {
        auto &e = wotm::snd::Engine::get();
        e.setFrameLocked(true);
        const uint32_t bank = e.loadBankData(testSoundBank());
        e.play(bank, 1, 0x400, 0, 0, 0);
        const uint32_t tick = e.tickCount();
        std::vector<int16_t> drain(2 * 48000);   // what earlier frames queued
        e.mix(drain.data(), 48000);
        e.advanceFrame(1, false);
        CHECK(e.tickCount() > tick);
        std::vector<int16_t> buf(2 * 800, 7);
        e.mix(buf.data(), 800);
        CHECK(std::all_of(buf.begin(), buf.end(), [](int16_t s) { return s == 0; }));
        e.stopAll();
        e.unloadBank(bank);
        e.setFrameLocked(false);
    }

    // A game bank is found by the sector it was loaded from (a thin spectator plays the copy's sounds by bank sector, its handles differ)
    TEST(sound_engine_finds_a_game_bank_by_its_sector)
    {
        auto &e = wotm::snd::Engine::get();
        useTestBankDisc(e);
        const uint32_t bank = e.loadBank(700, 0);
        CHECK(bank != 0 && e.bankByLsn(700) == bank && e.bankLsn(bank) == 700u);
        CHECK(e.bankByLsn(701) == 0u && e.bankLsn(bank + 1) == 0u);
        const uint32_t h = e.play(bank, 1, 0x400, 0, 0, 0);   // and a sound's pause as the engine has it
        CHECK(h != 0 && !e.paused(h));
        e.pause(h, true);
        CHECK(e.paused(h) && !e.paused(h + 1));
        e.stopAll();
        e.unloadBank(bank);
        CHECK(e.bankByLsn(700) == 0u && e.bankLsn(bank) == 0u);
        e.setReader(nullptr);
    }

    // ---- thin spectators' sound (wotm_soundstream.hpp): what the copy's game has playing, and a thin spectator's engine brought to it
    namespace soundstream_test
    {
        // an engine that writes down what it is asked
        struct Engine
        {
            std::vector<std::string> calls;
            std::map<uint32_t, uint32_t> banks;   // by sector
            uint32_t next = 100;
            void say(const char *f, long a = 0, long b = 0, long c = 0, long d = 0, long e = 0, long g = 0)
            {
                char s[96];
                std::snprintf(s, sizeof s, f, a, b, c, d, e, g);
                calls.push_back(s);
            }
            uint32_t bankByLsn(uint32_t lsn) const { return banks.count(lsn) ? banks.at(lsn) : 0u; }
            uint32_t loadBank(uint32_t lsn, uint32_t) { return say("load %ld", lsn), banks[lsn] = 0x10000 + lsn; }
            uint32_t play(uint32_t bank, int sound, int32_t vol, int32_t pan, int32_t pm, int32_t pb)
            {
                return say("play %#lx %ld %ld %ld %ld %ld", bank, sound, vol, pan, pm, pb), ++next;
            }
            uint32_t playStream(uint32_t lsn, int32_t vol, int32_t pan, int group) { return say("stream %ld %ld %ld %ld", lsn, vol, pan, group), ++next; }
            void stop(uint32_t h) { say("stop %ld", h); }
            void pause(uint32_t h, bool p) { say("pause %ld %ld", h, p); }
            void setParams(uint32_t h, uint32_t mask, int32_t vol, int32_t pan, int32_t pm, int32_t pb) { say("params %ld %#lx %ld %ld %ld %ld", h, mask, vol, pan, pm, pb); }
            void setMasterVolume(int group, int32_t vol) { say("master %ld %ld", group, vol); }
            void pauseGroups(uint32_t mask, bool p) { say("groups %#lx %ld", mask, p); }
            void setMono(bool m) { say("mono %ld", m); }
        };
    }

    // The copy keeps what its game has playing from the game's calls: started, changed, paused, stopped, ended. Values are kept as the
    // engine applies them: "unchanged" keeps the one before, a negative volume is on 0..127, a reset pan is the bank's (a sound) or the
    // middle (a stream); a group's pause is each sound's as the engine has it
    TEST(soundstream_tracker_keeps_what_the_game_has_playing)
    {
        namespace ss = wotm::soundstream;
        namespace snd = wotm::snd;
        ss::Tracker t;
        t.play(5, 700, 3, 0x400, 30, 0, 0);
        t.play(0, 700, 4, 0x400, 0, 0, 0);   // a sound that did not start
        t.stream(6, 9000, 0x300, -1, 1);
        t.volPan(5, 0x200, 45);
        t.params(5, 0x10, 1, 2, 3, 77);   // pitch bend only
        t.volPan(5, snd::kVolumeDontChange, snd::kPanDontChange);
        t.pause(6, true);
        t.master(1, 0x100), t.mono(true);
        const ss::State &s = t.state();
        CHECK(s.live.size() == 2u && s.live[0].handle == 5 && s.live[0].kind == 1 && s.live[0].lsn == 700 && s.live[0].sound == 3);
        CHECK(s.live[0].vol == 0x200 && s.live[0].pan == 45 && s.live[0].pm == 0 && s.live[0].pb == 77 && !s.live[0].paused);
        CHECK(s.live[1].kind == 2 && s.live[1].lsn == 9000 && s.live[1].sound == 1 && s.live[1].paused);
        CHECK(s.master[1] == 0x100 && s.master[0] == -1 && s.mono);
        t.volPan(5, -127, snd::kPanReset), t.volPan(6, -64, snd::kPanReset);
        CHECK(t.state().live[0].vol == 1024 && t.state().live[0].pan == snd::kPanReset);
        CHECK(t.state().live[1].vol == 516 && t.state().live[1].pan == 0);
        t.play(9, 700, 2, snd::kVolumeDontChange, snd::kPanDontChange, 0, 0);
        CHECK(t.state().live[2].vol == 0x400 && t.state().live[2].pan == snd::kPanReset);
        t.refreshPaused([](uint32_t h) { return h == 5; });   // a group paused sound 5 and continued sound 6
        CHECK(t.state().live[0].paused && !t.state().live[1].paused && !t.state().live[2].paused);
        t.prune([](uint32_t h) { return h != 5 && h != 9; });   // sounds that ended by themselves
        CHECK(t.state().live.size() == 1u && t.state().live[0].handle == 6);
        t.play(7, 700, 1, 0x400, 0, 0, 0);
        t.stopAllStreams();
        CHECK(t.state().live.size() == 1u && t.state().live[0].handle == 7);
        t.stop(7);
        t.play(8, 700, 1, 0x400, 0, 0, 0), t.stopAll();
        CHECK(t.state().live.empty());
    }

    // A thin spectator's engine follows the copy's sounds frame by frame: what appears starts (its bank loaded by sector when missing),
    // what changes is set, what goes stops; a frame like the one before asks nothing
    TEST(soundstream_follower_brings_an_engine_to_the_copys_sounds)
    {
        namespace ss = wotm::soundstream;
        soundstream_test::Engine e;
        e.banks[700] = 0x10003;
        ss::Follower f;
        ss::State s;
        s.live.push_back({5, 1, 700, 3, 0x400, 30, 0, 0, false});
        s.live.push_back({6, 2, 9000, 1, 0x300, -1, 0, 0, true});
        s.live.push_back({9, 1, 800, 2, 0x400, 0, 0, 0, false});
        s.master[1] = 0x100;
        f.follow(e, s);
        CHECK((e.calls == std::vector<std::string>{"master 1 256", "play 0x10003 3 1024 30 0 0", "stream 9000 768 -1 1", "pause 102 1",
                                                   "load 800", "play 0x10320 2 1024 0 0 0"}));
        e.calls.clear();
        f.follow(e, s);
        CHECK(e.calls.empty() && f.playing() == 3u);
        s.live[0].vol = 0x200, s.live[1].paused = false;
        s.live.erase(s.live.begin() + 2);
        s.mono = true;
        f.follow(e, s);
        CHECK((e.calls == std::vector<std::string>{"mono 1", "params 101 0x1d 512 30 0 0", "pause 102 0", "stop 103"}));
        e.calls.clear();
        s.live[1] = {6, 1, 700, 4, 0x400, 0, 0, 0, false};   // the copy's handle 6 is now another sound
        f.follow(e, s);
        CHECK((e.calls == std::vector<std::string>{"stop 102", "play 0x10003 4 1024 0 0 0"}));
        e.calls.clear();
        s.live.clear();
        f.follow(e, s);
        CHECK((e.calls == std::vector<std::string>{"stop 101", "stop 104"}) && f.playing() == 0u);
    }

    // a sound the engine had no room for starts the next frame; a bank or a stream that did not load is asked again kRetryFrames later
    TEST(soundstream_follower_asks_again_for_what_did_not_start)
    {
        namespace ss = wotm::soundstream;
        struct Refusing : soundstream_test::Engine
        {
            bool full = true, loads = false, streams = false;
            uint32_t loadBank(uint32_t lsn, uint32_t o) { return loads ? Engine::loadBank(lsn, o) : (say("load %ld", lsn), 0u); }
            uint32_t play(uint32_t bank, int sound, int32_t vol, int32_t pan, int32_t pm, int32_t pb)
            {
                return full ? (say("full"), 0u) : Engine::play(bank, sound, vol, pan, pm, pb);
            }
            uint32_t playStream(uint32_t lsn, int32_t vol, int32_t pan, int group)
            {
                return streams ? Engine::playStream(lsn, vol, pan, group) : (say("stream %ld refused", lsn), 0u);
            }
        } e;
        e.banks[700] = 0x10003;
        ss::Follower f;
        ss::State s;
        s.live.push_back({5, 1, 700, 3, 0x400, 0, 0, 0, false});
        s.live.push_back({6, 1, 800, 1, 0x400, 0, 0, 0, false});
        s.live.push_back({7, 2, 9000, 1, 0x400, 0, 0, 0, false});
        f.follow(e, s);
        CHECK((e.calls == std::vector<std::string>{"full", "load 800", "stream 9000 refused"}));
        e.calls.clear(), e.full = false, e.loads = true, e.streams = true;
        f.follow(e, s);   // the full engine asked again at once; the bank and the stream not yet
        CHECK((e.calls == std::vector<std::string>{"play 0x10003 3 1024 0 0 0"}));
        for (unsigned i = 2; i < ss::Follower::kRetryFrames; ++i)
            f.follow(e, s);
        e.calls.clear();
        f.follow(e, s);
        CHECK((e.calls == std::vector<std::string>{"load 800", "play 0x10320 1 1024 0 0 0", "stream 9000 1024 0 1"}) && f.playing() == 3u);
    }

    // A sound heard by one listener, as the game mixes it with a single player (calcDualMonoMixVolPan): the volume falls off linearly
    // between the near and far distance (calculateRangedVolume, by mathfManhatDist: largest + 11/32 middle + 1/4 smallest component), and
    // the pan is the angle from the monster's heading, clockwise in degrees (calculatePanAngle: ahead is 360, right 90, behind 180, left 270)
    TEST(soundstream_places_a_sound_as_the_game_does_for_one_listener)
    {
        namespace ss = wotm::soundstream;
        const float o[3] = {0, 0, 0};
        auto at = [](float x, float y, float z) { return std::array<float, 3>{x, y, z}; };
        CHECK(ss::rangedVolume(o, at(100, 0, 0).data(), 200, 1000) == 0x400);
        CHECK(ss::rangedVolume(o, at(1200, 0, 0).data(), 200, 1000) == 0);
        CHECK(ss::rangedVolume(o, at(600, 0, 0).data(), 200, 1000) == 512);
        CHECK(ss::rangedVolume(o, at(300, -400, 0).data(), 200, 1000) == 636);   // 400 + 300 * 11/32 = 503.125
        CHECK(ss::rangedVolume(o, at(0, 0, -800).data(), 200, 1000) == 256);
        CHECK(ss::panAngle(0.f, o, o) == 0);
        CHECK(ss::panAngle(0.f, o, at(0, 100, 0).data()) == 360);
        CHECK(ss::panAngle(0.f, o, at(100, 0, 0).data()) == 90);
        CHECK(ss::panAngle(0.f, o, at(0, -100, 0).data()) == 180);
        CHECK(ss::panAngle(0.f, o, at(-100, 0, 0).data()) == 270);
        CHECK(ss::panAngle(0.f, o, at(100, 100, 0).data()) == 45);
        CHECK(ss::panAngle(1.5707964f, o, at(100, 0, 0).data()) == 0);     // turned right: the sound on the right is ahead
        CHECK(ss::panAngle(-1.5707964f, o, at(100, 0, 0).data()) == 180);  // turned left: behind
        CHECK(ss::panAngle(0.f, at(1000, 1000, 0).data(), at(1100, 1000, 0).data()) == 90);   // from where the monster stands
    }

    // Each placed sound of the copy is mixed again for one seat's listener: the volume by the distance from its ears, the pan by its
    // monster's heading. A sound the game did not place (music, the HUD's) keeps the copy's values; the placement is the copy's own and
    // never goes in a frame
    TEST(soundstream_mixes_placed_sounds_for_a_seat)
    {
        namespace ss = wotm::soundstream;
        ss::Tracker t;
        t.play(5, 700, 3, 0x400, 999, 0, 0);
        t.play(6, 700, 4, 0x300, 0, 0, 0);
        t.stream(7, 9000, 0x200, 0, 1);
        ss::Place p;
        p.on = true, p.pos[0] = 600, p.minDist = 200, p.maxDist = 1000;
        t.place(5, p);
        t.place(8, p);   // no such sound: nothing
        ss::Listener l;   // at the origin, looking along +y
        l.ok = true;
        ss::State s = ss::placedFor(t.state(), l);
        CHECK(s.live.size() == 3u && s.live[0].vol == 512 && s.live[0].pan == 90);
        CHECK(s.live[1].vol == 0x300 && s.live[1].pan == 0 && s.live[2].vol == 0x200);
        l.ears[0] = 600, l.at[0] = 600, l.at[1] = -100;   // ears on the sound, the monster in front of it
        s = ss::placedFor(t.state(), l);
        CHECK(s.live[0].vol == 0x400 && s.live[0].pan == 360);
        // a sound at the listener's monster (its own: a roar, a step) is in the middle, as the game has it (it places the sound where the
        // monster is, and the frame then moves the monster a few units before its listener is read)
        l.at[0] = 600 + ss::kOnListener - 1, l.at[1] = 1;
        CHECK(ss::placedFor(t.state(), l).live[0].pan == 0);
        l.at[0] = 600 + ss::kOnListener + 1, l.at[1] = 0;   // just past it, on its left
        CHECK(ss::placedFor(t.state(), l).live[0].pan == 270);
        wotm::scenestream::Out with, without;
        with(t.state());
        ss::Tracker plain;
        plain.play(5, 700, 3, 0x400, 999, 0, 0), plain.play(6, 700, 4, 0x300, 0, 0, 0), plain.stream(7, 9000, 0x200, 0, 1);
        without(plain.state());
        CHECK(with.take() == without.take());
        t.play(5, 700, 3, 0x400, 999, 0, 0);   // the handle started again: not placed until the game places it
        CHECK(ss::placedFor(t.state(), l).live.back().vol == 0x400);
    }

    // ---- a thin frame's area of interest (wotm_aoi.hpp): what lies past a radius around the seat's camera stays out of its frame
    namespace aoi_test
    {
        struct M4
        {
            float m[4][4];
        };
        struct Item
        {
            M4 m{};
            uint32_t cs = 0;
            int tag = 0;
        };
        struct Sprite
        {
            float pos[3] = {};
            float size = 0.f;
        };
        struct Shadow
        {
            float origin[3] = {};
            float extent = 0.f;
            uint32_t shadowCs = 0;
            std::vector<Item> casters;
        };
        struct System
        {
            uint32_t base = 0;
            int n = 0;
        };
        struct Frame
        {
            std::vector<Item> items, sky, hud;
            std::vector<Sprite> sprites;
            std::vector<Shadow> shadows;
            std::vector<System> fx;
        };
        inline Item item(float x, float y, float z, uint32_t cs, int tag)
        {
            Item i;
            i.m.m[3][0] = x, i.m.m[3][1] = y, i.m.m[3][2] = z, i.m.m[3][3] = 1.f, i.cs = cs, i.tag = tag;
            return i;
        }
    }

    // The area is a sphere around the camera; WOTM_THIN_AOI gives its radius in world units (none, 0 or junk: no area, everything goes)
    TEST(aoi_area_is_a_sphere_around_the_camera)
    {
        namespace aoi = wotm::aoi;
        const float cam[3] = {1000, 0, 50};
        const aoi::Area a = aoi::around(cam, 1500.f);
        const float in[3] = {2000, 1000, 50}, out[3] = {2500, 0, 60}, nan[3] = {NAN, 0, 0};
        CHECK(a.on && a.contains(cam) && a.contains(in) && !a.contains(out));
        CHECK(a.contains(nan));   // a position that is no number says nothing: kept
        CHECK(!aoi::around(cam, 0.f).on && aoi::around(cam, 0.f).contains(out));
        CHECK(aoi::radiusFrom(nullptr) == 0.f && aoi::radiusFrom("") == 0.f && aoi::radiusFrom("abc") == 0.f && aoi::radiusFrom("-5") == 0.f);
        CHECK(aoi::radiusFrom("1500") == 1500.f && aoi::radiusFrom("2500.5") == 2500.5f);
    }

    // WOTM_THIN_AOI_BIGMAP's radius holds only while the big-map gate is on, and replaces WOTM_THIN_AOI's there; any other fight keeps
    // WOTM_THIN_AOI's (none when unset)
    TEST(aoi_bigmap_radius_holds_only_on_a_big_map)
    {
        namespace aoi = wotm::aoi;
        CHECK(aoi::radiusFor(0.f, 1500.f, true) == 1500.f);
        CHECK(aoi::radiusFor(0.f, 1500.f, false) == 0.f);   // a stock city in the same world: no area
        CHECK(aoi::radiusFor(2500.f, 1500.f, true) == 1500.f && aoi::radiusFor(2500.f, 1500.f, false) == 2500.f);
        CHECK(aoi::radiusFor(2500.f, 0.f, true) == 2500.f);  // no big-map radius: WOTM_THIN_AOI's everywhere
        CHECK(aoi::radiusFor(0.f, 0.f, true) == 0.f);
    }

    // A frame cut to its area: the world's moving things (draw items of an object, _cs), sprites, shadows (their casters with them) and
    // particle systems with no particle inside go; the stage itself (items of no object), the sky and the HUD always stay
    TEST(aoi_cuts_a_frame_to_its_area)
    {
        namespace aoi = wotm::aoi;
        aoi_test::Frame f;
        f.items = {aoi_test::item(0, 0, 0, 0x100, 1), aoi_test::item(3000, 0, 0, 0x200, 2), aoi_test::item(5000, 0, 0, 0, 3),
                   aoi_test::item(0, 900, 0, 0x300, 4)};
        f.sky = {aoi_test::item(9000, 0, 0, 0x400, 5)};
        f.hud = {aoi_test::item(9000, 0, 0, 0x500, 6)};
        f.sprites.resize(3);
        f.sprites[1].pos[0] = 2000;
        f.sprites[2].pos[2] = -900;
        f.shadows.resize(2);
        f.shadows[0].origin[1] = 4000, f.shadows[0].casters = {aoi_test::item(0, 0, 0, 0x100, 7)};
        f.fx = {{0x10, 3}, {0x20, 2}, {0x30, 0}};
        const float cam[3] = {0, 0, 0};
        // particle positions by system: 0x10 has one inside, 0x20 none, 0x30 no particles at all
        auto inside = [](const aoi_test::System &s, const aoi::Area &a) {
            const float far[3] = {4000, 0, 0}, near[3] = {100, 0, 0};
            return s.base == 0x10 ? a.contains(far) || a.contains(near) : s.base == 0x20 ? a.contains(far) : false;
        };
        const aoi::Dropped d = aoi::cut(f, aoi::around(cam, 1000.f), inside);
        std::vector<int> tags;
        for (const aoi_test::Item &i : f.items)
            tags.push_back(i.tag);
        CHECK((tags == std::vector<int>{1, 3, 4}) && f.sky.size() == 1u && f.hud.size() == 1u);
        CHECK(f.sprites.size() == 2u && f.sprites[1].pos[2] == -900.f);
        CHECK(f.shadows.size() == 1u && f.shadows[0].origin[1] == 0.f);
        CHECK(f.fx.size() == 1u && f.fx[0].base == 0x10);
        CHECK(d.items == 1u && d.sprites == 1u && d.shadows == 1u && d.fx == 2u);
        aoi_test::Frame g = f;
        const aoi::Dropped none = aoi::cut(g, aoi::around(cam, 0.f), inside);   // no area: nothing goes
        CHECK(g.items.size() == 3u && g.fx.size() == 1u && none.items + none.sprites + none.shadows + none.fx == 0u);
    }

    // A particle system is inside when any of its particles is: positions are read from the particle RAM, 16 bytes each (x, y, z, w)
    TEST(aoi_reads_particle_positions_from_the_particle_ram)
    {
        namespace aoi = wotm::aoi;
        std::vector<uint8_t> ram(0x2000);
        auto put = [&](uint32_t at, float x, float y, float z) {
            const float v[4] = {x, y, z, 1.f};
            std::memcpy(ram.data() + at, v, sizeof v);
        };
        put(0x1000, 5000, 0, 0), put(0x1010, 5000, 10, 0), put(0x1020, 10, 10, 0);
        const float cam[3] = {0, 0, 0};
        const aoi::Area a = aoi::around(cam, 1000.f);
        CHECK(aoi::anyParticleInside(a, ram.data(), ram.size(), 0x1000, 3));
        CHECK(!aoi::anyParticleInside(a, ram.data(), ram.size(), 0x1000, 2));
        CHECK(!aoi::anyParticleInside(a, ram.data(), ram.size(), 0x1000, 0));
        CHECK(aoi::anyParticleInside(a, ram.data(), ram.size(), 0x1FF8, 4));   // positions past the RAM: kept, nothing to judge by
        CHECK(aoi::anyParticleInside(a, ram.data(), ram.size(), 0x1000, -1) == false);
        CHECK(aoi::anyParticleInside(a, ram.data(), ram.size(), 0, 2));   // no positions (a null pointer): kept, nothing to judge by
    }

    // The seat's own monster always stays in its frame (a throw can put it past the radius from its chase camera); sprites and shadows
    // count by their size; a camera that is no number makes no area
    TEST(aoi_keeps_the_seats_own_monster_and_counts_extents)
    {
        namespace aoi = wotm::aoi;
        aoi_test::Frame f;
        f.items = {aoi_test::item(3000, 0, 0, 0x100, 1), aoi_test::item(3000, 0, 0, 0x200, 2)};
        f.sprites.resize(2);
        f.sprites[0].pos[0] = 1100, f.sprites[0].size = 300;   // its edge at 950: inside
        f.sprites[1].pos[0] = 1300, f.sprites[1].size = 300;
        f.shadows.resize(3);
        f.shadows[0].origin[0] = 1200, f.shadows[0].extent = 250;
        f.shadows[1].origin[0] = 1300, f.shadows[1].extent = 250;
        f.shadows[2].origin[0] = 4000, f.shadows[2].shadowCs = 0x100;   // the seat's monster's shadow
        const float cam[3] = {0, 0, 0};
        auto none = [](const aoi_test::System &, const aoi::Area &) { return true; };
        aoi::cut(f, aoi::around(cam, 1000.f), none, 0x100u);
        CHECK(f.items.size() == 1u && f.items[0].tag == 1);
        CHECK(f.sprites.size() == 1u && f.sprites[0].pos[0] == 1100.f);
        CHECK(f.shadows.size() == 2u && f.shadows[0].origin[0] == 1200.f && f.shadows[1].shadowCs == 0x100u);
        const float nan3[3] = {NAN, 0, 0};
        CHECK(!aoi::around(nan3, 1000.f).on);
    }

    // The copy pairs a sound call with the placement the game computed just before it (calcDualMonoMixVolPan, then snd_Play* or
    // snd_SetSoundParams with the volume and pan it returned): one placement serves every call that passes it on as it is, within the frame
    TEST(soundstream_pairs_calls_with_the_placement_before_them)
    {
        namespace ss = wotm::soundstream;
        ss::Place p, got;
        p.on = true, p.pos[1] = 50, p.minDist = 700, p.maxDist = 1500;
        ss::LastPlace last;
        CHECK(!last.take(0x400, 90, got));
        last.computed(p, 0x300, 90);
        CHECK(last.take(0x300, 90, got) && got.pos[1] == 50 && got.maxDist == 1500);
        CHECK(last.take(0x300, 90, got));   // a second sound from the same placement
        CHECK(!last.take(0x300, 0, got) && !last.take(0x2FF, 90, got));   // another pan or volume: not this placement's
        last.computed(p, 0, 0);   // out of earshot: volume 0 tells nothing about where a call's sound is
        CHECK(!last.take(0, 0, got));
        last.computed(p, 0x300, 90);
        last.newFrame();
        CHECK(!last.take(0x300, 90, got));
    }

    // A call that sets a sound's volume or pan places it when it passes on the placement computed before it, and unplaces it otherwise:
    // the game fades a placed sound by setting a scaled volume each frame, which only the copy's own mix keeps
    TEST(soundstream_a_call_off_the_placement_unplaces_the_sound)
    {
        namespace ss = wotm::soundstream;
        ss::Place p;
        p.on = true, p.pos[0] = 600, p.minDist = 200, p.maxDist = 1000;
        ss::LastPlace last;
        ss::Tracker t;
        t.play(5, 700, 3, 0x300, 90, 0, 0);
        last.computed(p, 0x300, 90);
        t.placeBy(5, 0x300, 90, last);
        CHECK(t.state().live[0].place.on && t.state().live[0].place.pos[0] == 600.f);
        t.volPan(5, 0x200, 90);
        t.placeBy(5, 0x200, 90, last);   // faded: three quarters of what was placed
        CHECK(!t.state().live[0].place.on);
        ss::Listener l;
        l.ok = true;
        CHECK(ss::placedFor(t.state(), l).live[0].vol == 0x200);   // the copy's value
        t.placeBy(5, 0x300, 90, last);   // the call off the placement also ended it: only a new placement places again
        CHECK(!t.state().live[0].place.on);
        last.computed(p, 0x300, 90);
        t.placeBy(5, 0x300, 90, last);
        CHECK(t.state().live[0].place.on);
    }

    // A placement serves only the calls right after it: the first call that does not pass it on ends it, so a sound the game plays later
    // in the frame with the same values (a HUD chime at full volume, in the middle) is not taken for the monster's
    TEST(soundstream_a_placement_ends_at_the_first_call_off_it)
    {
        namespace ss = wotm::soundstream;
        ss::Place p, got;
        p.on = true, p.pos[0] = 600, p.minDist = 200, p.maxDist = 1000;
        ss::LastPlace last;
        last.computed(p, 0x400, 0);   // a monster's own sound, at its camera: full, in the middle
        CHECK(last.take(0x400, 0, got) && last.take(0x400, 0, got));   // its stomp plays two sounds
        CHECK(!last.take(0x300, 45, got));   // another sound
        CHECK(!last.take(0x400, 0, got));   // a HUD chime later: no placement
    }

    // Placing again never sends a value a thin client refuses: near equal to far, positions or a heading that are no number, a heading of
    // several turns; and a listener that is no listener (no camera, no monster) keeps the copy's mix
    TEST(soundstream_placing_again_stays_in_range)
    {
        namespace ss = wotm::soundstream;
        const float o[3] = {0, 0, 0}, at500[3] = {500, 0, 0}, nan3[3] = {NAN, 0, 0};
        CHECK(ss::rangedVolume(o, at500, 500, 500) == 0);
        CHECK(ss::rangedVolume(o, at500, 600, 600) == 0x400);
        CHECK(ss::rangedVolume(o, nan3, 200, 1000) == 0);
        CHECK(ss::panAngle(4.f * 3.14159265f + 1.5707964f, o, at500) == 0);   // two turns and a quarter: the sound on the right is ahead
        CHECK(ss::panAngle(-4.f * 3.14159265f, o, at500) == 90);
        CHECK(ss::panAngle(NAN, o, at500) == 0 && ss::panAngle(0.f, o, nan3) == 0);
        ss::Tracker t;
        t.play(5, 700, 3, 0x300, 90, 0, 0);
        ss::Place p;
        p.on = true, p.pos[0] = NAN, p.minDist = 200, p.maxDist = 1000;
        t.place(5, p);
        ss::Listener l;
        l.ok = true;
        ss::State s = ss::placedFor(t.state(), l);
        CHECK(s.live[0].vol >= 0 && s.live[0].vol <= 0x400 && s.live[0].pan >= 0 && s.live[0].pan <= 360);
        p.pos[0] = 600;
        t.place(5, p);
        l.ok = false;   // no camera or no monster for the seat
        CHECK(ss::placedFor(t.state(), l).live[0].vol == 0x300 && ss::placedFor(t.state(), l).live[0].pan == 90);
    }

    // what the copy has playing goes in a thin frame and comes back the same; a sound that is neither a bank's sound nor a stream, a
    // stream outside the groups, or a value out of range is no state
    TEST(soundstream_state_comes_back_the_same)
    {
        namespace ss = wotm::soundstream;
        ss::State s;
        s.live.push_back({5, 1, 700, 3, 0x400, 30, -7, 9, true});
        s.master[3] = 0x200, s.mono = true;
        wotm::scenestream::Out out;
        out(static_cast<const ss::State &>(s));
        const std::vector<uint8_t> bytes = out.take();
        ss::State back;
        wotm::scenestream::In in(bytes);
        in(back);
        CHECK(in.done() && back == s);
        auto refused = [](ss::Live l) {
            ss::State bad;
            bad.live.push_back(l);
            wotm::scenestream::Out o;
            o(static_cast<const ss::State &>(bad));
            const std::vector<uint8_t> b = o.take();
            ss::State no;
            wotm::scenestream::In i(b);
            i(no);
            return !i.ok();
        };
        CHECK(refused({5, 3, 700, 3, 0x400, 0, 0, 0, false}));          // neither
        CHECK(refused({5, 2, 9000, 32, 0x400, 0, 0, 0, false}));        // a stream's group past the groups
        CHECK(refused({5, 2, 9000, -1, 0x400, 0, 0, 0, false}));
        CHECK(refused({5, 1, 700, 3, 0x7FFFFFFF, 0, 0, 0, false}));     // a volume no game call leaves
        CHECK(refused({5, 1, 700, 3, 0x400, 0, 0, -0x10000, false}));
        CHECK(!refused({5, 2, 9000, 31, 0x400, -1, 0, 0, false}));
    }

    // The window at start (#6): the largest size of the frame's aspect that fits in 90% of the monitor, whatever the render resolution
    TEST(window_fits_the_monitor_not_the_render_resolution)
    {
        namespace wf = wotm::windowfit;
        int w = 0, h = 0;
        wf::size(16.f / 9.f, 2560, 1440, w, h);
        CHECK(w == 2304 && h == 1296);
        wf::size(16.f / 9.f, 1920, 1200, w, h);   // 16:10 monitor: the width limits
        CHECK(w == 1728 && h == 972);
        wf::size(4.f / 3.f, 1920, 1080, w, h);    // 4:3 frame: the height limits
        CHECK(w == 1296 && h == 972);
        wf::size(16.f / 9.f, 0, 0, w, h);         // no monitor information: 1280x720
        CHECK(w == 1280 && h == 720);
        wf::size(16.f / 9.f, 2560, 1440, w, h, 360);   // a cap on the height (checks: WOTM_WINDOW)
        CHECK(w == 640 && h == 360);
    }

    // Network match, one view per player (#18): in PAUSE ALL the game runs only view 0, so the frame has no snapshot of the local view;
    // the present keeps drawing the one from before the pause behind the menu, and goes back to live drawing when the pause ends
    TEST(pause_view_draws_the_local_view_held_from_before_the_pause)
    {
        namespace pv = wotm::pauseview;
        struct Snap { int frame; };
        pv::Held<Snap> held;
        const auto before = std::make_shared<Snap>(Snap{1});
        CHECK(pv::pick<Snap>(held, true, false, before) == before.get());   // online, unpaused: the live local view
        CHECK(pv::pick<Snap>(held, true, true, nullptr) == before.get());   // online, paused: the one held from before the pause
        CHECK(pv::pick<Snap>(held, true, true, nullptr) == before.get());   // for the whole pause
        const auto after = std::make_shared<Snap>(Snap{2});
        CHECK(pv::pick<Snap>(held, true, false, after) == after.get());     // the pause ends: live again
        CHECK(held.snap == after);                                          // the pause's snapshot is gone
        CHECK(pv::pick<Snap>(held, true, false, nullptr) == nullptr);       // unpaused frame without the local view: view 0, as before
        CHECK(pv::pick<Snap>(held, true, true, nullptr) == nullptr);        // and a pause with nothing held falls back to view 0
    }

    // Offline (single player, split screen) nothing changes: the present draws view 0 and its split views, paused or not
    TEST(pause_view_leaves_offline_drawing_alone)
    {
        namespace pv = wotm::pauseview;
        struct Snap { int frame; };
        pv::Held<Snap> held;
        const auto split = std::make_shared<Snap>(Snap{1});
        CHECK(pv::pick<Snap>(held, false, false, nullptr) == nullptr);      // single player
        CHECK(pv::pick<Snap>(held, false, false, split) == nullptr);        // split screen: its views are drawn as split views
        CHECK(pv::pick<Snap>(held, false, true, split) == nullptr);         // paused offline
        CHECK(!held.snap);
    }


    // Personal pause online (#16): Start opens this PC's menu instead of reaching the match, and while it is open (and until every
    // button is released after it closes) this PC sends neutral input, so the others keep playing and its monster stands still.
    // Buttons are active low (0xFFFF = nothing pressed).
    TEST(personal_pause_opens_on_start_and_sends_neutral_input)
    {
        namespace pp = wotm::personalpause;
        constexpr uint16_t none = 0xFFFF, start = 0xFFFF & ~pp::kStart, cross = 0xFFFF & ~0x4000;
        pp::Menu m;
        pp::Out o = pp::step(m, cross, true);
        CHECK(!o.neutral && !o.start && !m.open());                  // closed: the input goes to the match
        o = pp::step(m, start, false);
        CHECK(!o.neutral && !m.open());                              // not allowed (game dialog, shared pause): Start reaches the game
        o = pp::step(m, none, true);
        o = pp::step(m, start, true);
        CHECK(o.neutral && !o.start && m.open());                    // Start opens the menu, the match never sees it
        o = pp::step(m, cross, true);
        CHECK(o.neutral && m.open());                                // open: neutral whatever is pressed
        pp::close(m);
        o = pp::step(m, cross, true);
        CHECK(o.neutral && !m.open());                               // closed, X still held: neutral until released
        o = pp::step(m, none, true);
        CHECK(!o.neutral && !o.start);
        o = pp::step(m, cross, true);
        CHECK(!o.neutral);                                           // back to the match
    }

    // A Start held from before (or the one that opened the menu) never reopens it: only a new press does
    TEST(personal_pause_needs_a_new_start_press)
    {
        namespace pp = wotm::personalpause;
        constexpr uint16_t none = 0xFFFF, start = 0xFFFF & ~pp::kStart;
        pp::Menu m;
        pp::step(m, start, true);
        CHECK(m.open());
        pp::close(m);
        CHECK(pp::step(m, start, true).neutral && !m.open());        // still held: no reopen
        CHECK(!pp::step(m, none, true).neutral);
        pp::step(m, start, true);
        CHECK(m.open());
    }

    // PAUSE MATCH FOR EVERYONE: once every button is released, one frame with Start goes to the match (the game's shared pause, with
    // QUIT), then the input is the player's again
    TEST(personal_pause_can_pause_the_match_for_everyone)
    {
        namespace pp = wotm::personalpause;
        constexpr uint16_t none = 0xFFFF, start = 0xFFFF & ~pp::kStart, cross = 0xFFFF & ~0x4000;
        pp::Menu m;
        pp::step(m, start, true);
        pp::pauseEveryone(m);
        pp::Out o = pp::step(m, cross, true);
        CHECK(o.neutral && !o.start && !m.open());                   // X that chose it still held
        o = pp::step(m, none, true);
        CHECK(o.neutral && o.start);                                 // one frame of Start alone
        o = pp::step(m, none, true);
        CHECK(!o.neutral && !o.start);
    }

    // The list also follows this PC's sampled pad (where scripted input, PS2X_PAD, arrives; the devices are read apart): up and down
    // move, X acts, triangle and O go back
    TEST(personal_pause_list_follows_the_sampled_pad)
    {
        namespace pp = wotm::personalpause;
        const pp::ListKeys idle = pp::listKeys(0xFFFF);
        CHECK(!idle.up && !idle.down && !idle.ok && !idle.back);
        CHECK(pp::listKeys(0xFFFF & ~0x0010).up && pp::listKeys(0xFFFF & ~0x0040).down);
        CHECK(pp::listKeys(0xFFFF & ~0x4000).ok);
        CHECK(pp::listKeys(0xFFFF & ~0x1000).back && pp::listKeys(0xFFFF & ~0x2000).back);
        const pp::ListKeys start = pp::listKeys(0xFFFF & ~pp::kStart);   // Start has its own edge (it closes the menu)
        CHECK(!start.up && !start.down && !start.ok && !start.back);
    }

    // Start (the keyboard's Enter is Start) on RECOMPILED OPTIONS opens the panel, as Enter confirms in every other menu; on the other
    // rows it closes the pause, as Start closes a pause (so Start, Start still opens and closes it from CONTINUE)
    TEST(pause_start_opens_recompiled_options_and_closes_elsewhere)
    {
        namespace pp = wotm::personalpause;
        CHECK(pp::startOnRow(pp::Row::Options) == pp::StartDoes::Confirm);
        CHECK(pp::startOnRow(pp::Row::Continue) == pp::StartDoes::Close);
        CHECK(pp::startOnRow(pp::Row::Other) == pp::StartDoes::Close);   // PAUSE MATCH FOR EVERYONE, RESTART, QUIT: never by Start
    }

    // the left stick moves the list too (a gamepad's, and the keyboard's arrows, which drive the stick): past 60% of its travel
    TEST(personal_pause_list_follows_the_sampled_stick)
    {
        namespace pp = wotm::personalpause;
        CHECK(pp::listKeys(0xFFFF, 0x00).up && !pp::listKeys(0xFFFF, 0x00).down);
        CHECK(pp::listKeys(0xFFFF, 0xFF).down && !pp::listKeys(0xFFFF, 0xFF).up);
        const pp::ListKeys centered = pp::listKeys(0xFFFF, 0x80), slight = pp::listKeys(0xFFFF, 0x60);
        CHECK(!centered.up && !centered.down && !slight.up && !slight.down);
    }

    // A game dialog appearing while the menu is open (the match ends, someone else pauses for everyone) closes it: the game's own
    // screen needs this player's input
    TEST(personal_pause_closes_when_the_game_takes_over)
    {
        namespace pp = wotm::personalpause;
        constexpr uint16_t none = 0xFFFF, start = 0xFFFF & ~pp::kStart;
        pp::Menu m;
        pp::step(m, start, true);
        pp::step(m, none, true);
        CHECK(m.open());
        const pp::Out o = pp::step(m, none, false);
        CHECK(!m.open() && !o.neutral);
    }

    // Hide HUD and Wins counter (FEATURES tab). HIDE HUD only clears what the scene draws, so it is per PC. The WINS counter cuts the
    // game's own text calls, so a network match keeps it on (kNetKeys) and a stored OFF stays offline. HIDE HUD is off by default, the
    // WINS counter on (the game's own)
    TEST(hide_hud_and_wins_counter_are_per_pc_drawing_options)
    {
        namespace st = wotm::settings;
        CHECK(std::string(st::kEnv[st::HideHud]) == "WOTM_HIDEHUD" && st::kDefault[st::HideHud] == 0);
        CHECK(std::string(st::kEnv[st::VersusWins]) == "WOTM_VERSUSWINS" && st::kDefault[st::VersusWins] == 1);
        for (int k = 0; k < st::kKeys; ++k)
            CHECK(st::g_val[k].load() == st::kDefault[k]);
        int v = -1;
        CHECK(st::parse(st::HideHud, "1", v) && v == 1);
        CHECK(st::parse(st::VersusWins, "0", v) && v == 0);
        st::g_val[st::HideHud].store(1);
        st::g_val[st::VersusWins].store(0);
        st::g_netProfile.store(true);
        CHECK(!st::forced(st::HideHud) && st::on(st::HideHud));
        CHECK(st::forced(st::VersusWins) && st::on(st::VersusWins));
        st::g_netProfile.store(false);
        CHECK(!st::on(st::VersusWins));
        st::g_netProfile.store(true);
        st::g_netProfile.store(false);
        st::g_val[st::HideHud].store(st::kDefault[st::HideHud]);
        st::g_val[st::VersusWins].store(st::kDefault[st::VersusWins]);
    }
    // L3 + forward runs (CONTROLS tab, per player, gamepad maps): on by default, in the text of settings.ini as PAD_L3_DASH (PAD2_.. for
    // players 2 to 4). It changes what the game's dash check returns, so a network match never uses it, whatever each PC stored
    TEST(l3_dash_is_per_player_saved_and_off_in_network_matches)
    {
        namespace st = wotm::settings;
        for (int p = 0; p < st::kPadPlayers; ++p)
            CHECK(st::l3Dash(p));
        CHECK(!st::l3Dash(-1) && !st::l3Dash(st::kPadPlayers));
        st::setL3Dash(1, false);
        CHECK(st::l3Dash(0) && !st::l3Dash(1) && st::l3Dash(2) && st::l3Dash(3));
        const std::string text = st::iniText();
        CHECK(text.find("PAD_L3_DASH=1\n") != std::string::npos);
        CHECK(text.find("PAD2_L3_DASH=0\n") != std::string::npos);
        CHECK(text.find("PAD4_L3_DASH=1\n") != std::string::npos);
        st::g_netProfile.store(true);
        CHECK(!st::l3Dash(0) && !st::l3Dash(2));
        st::g_netProfile.store(false);
        CHECK(st::l3Dash(0));
        st::setL3Dash(1, true);
    }
    // The per-monster bookkeeping of a fight (wotm_fightbook.hpp): respawns left, kills and deaths of each monster slot. Last Monster
    // Standing keeps it and other modes (the world mode) can use the same one
    TEST(fightbook_counts_respawns_kills_and_deaths_per_slot)
    {
        wotm::fightbook::Book b;
        b.reset(2, 6);
        CHECK(b.slots() == 6);
        CHECK(b.respawnsLeft(0) == 2 && b.respawnsLeft(5) == 2 && b.respawnsLeft(6) == 0 && b.respawnsLeft(-1) == 0);
        CHECK(b.spendRespawn(0) && b.respawnsLeft(0) == 1);
        CHECK(b.spendRespawn(0) && !b.spendRespawn(0) && b.respawnsLeft(0) == 0);
        b.clearRespawns(5);
        CHECK(b.respawnsLeft(5) == 0 && b.respawnsLeft(4) == 2 && b.respawnsLeft(1) == 2);
        b.clearRespawns(-1);
        b.recordDeath(1, 0);   // slot 1 was brought down by slot 0
        b.recordDeath(1, 4);
        b.recordDeath(2, -1);  // no killer (the army, a fall)
        b.recordDeath(3, 3);   // a monster taking itself out is a death, not a kill
        CHECK(b.kills(0) == 1 && b.kills(4) == 1 && b.kills(3) == 0);
        CHECK(b.deaths(1) == 2 && b.deaths(2) == 1 && b.deaths(3) == 1 && b.deaths(0) == 0);
        b.recordDeath(9, 0);   // out of range: ignored
        b.recordDeath(2, 9);
        CHECK(b.kills(0) == 1 && b.deaths(2) == 2);
        b.reset(0, 4);
        CHECK(b.kills(0) == 0 && b.deaths(1) == 0 && b.respawnsLeft(0) == 0 && b.slots() == 4);
        b.reset(1, 99);   // more slots than the book holds: clamped
        CHECK(b.slots() == wotm::fightbook::kMaxSlots);
    }
    // Arcade CPUs (ARCADE CPUS on the FEATURES tab): the most CPUs in an arcade fight, 1 to 7, default 3 (the run uses the smaller of it
    // and 8 minus the players)
    TEST(arcade_cpus_setting_is_1_to_7_and_per_pc)
    {
        namespace st = wotm::settings;
        CHECK(std::string(st::kEnv[st::ArcadeCpus]) == "WOTM_ARCADE_CPUS" && st::kDefault[st::ArcadeCpus] == 3);
        for (int k = 0; k < st::kKeys; ++k)
            CHECK(st::g_val[k].load() == st::kDefault[k]);
        int v = -1;
        CHECK(st::parse(st::ArcadeCpus, "5", v) && v == 5);
        CHECK(st::parse(st::ArcadeCpus, "99", v) && v == 7);
        CHECK(!st::parse(st::ArcadeCpus, "0", v) && !st::parse(st::ArcadeCpus, "x", v));
        st::g_netProfile.store(true);
        CHECK(!st::forced(st::ArcadeCpus));
        st::g_netProfile.store(false);
    }
    // Last Monster Standing respawns (LMS RESPAWNS on the FEATURES tab): 0 to 9 for every monster, default 0. Only the offline menu path
    // arms the mode, so the network profile leaves it alone
    TEST(lms_respawns_setting_is_0_to_9_and_per_pc)
    {
        namespace st = wotm::settings;
        CHECK(std::string(st::kEnv[st::LmsRespawns]) == "WOTM_LMS_RESPAWNS" && st::kDefault[st::LmsRespawns] == 0);
        for (int k = 0; k < st::kKeys; ++k)
            CHECK(st::g_val[k].load() == st::kDefault[k]);
        int v = -1;
        CHECK(st::parse(st::LmsRespawns, "4", v) && v == 4);
        CHECK(st::parse(st::LmsRespawns, "42", v) && v == 9);
        CHECK(st::parse(st::LmsRespawns, "-3", v) && v == 0);
        st::g_netProfile.store(true);
        CHECK(!st::forced(st::LmsRespawns));
        st::g_netProfile.store(false);
    }
    // Lock-on (FEATURES tab): 0 the game's L1 + R1, 1 TAP (one press locks, another releases), 2 HOLD (locked while R1 is held); D-PAD
    // TARGET SWITCH on by default. Both change game state (the lock), so the network profile keeps lock-on at 0 and a stored HOLD stays offline
    TEST(lock_on_setting_has_off_tap_and_hold_and_dpad_target_switch)
    {
        namespace st = wotm::settings;
        int v = -1;
        CHECK(st::parse(st::LockToggle, "0", v) && v == 0);
        CHECK(st::parse(st::LockToggle, "1", v) && v == 1);
        CHECK(st::parse(st::LockToggle, "2", v) && v == 2);
        CHECK(st::parse(st::LockToggle, "tap", v) && v == 1);
        CHECK(st::parse(st::LockToggle, "on", v) && v == 1);
        CHECK(st::parse(st::LockToggle, "hold", v) && v == 2);
        CHECK(st::parse(st::LockToggle, "9", v) && v == 2);
        CHECK(st::parse(st::LockToggle, "-3", v) && v == 0);
        CHECK(std::string(st::kEnv[st::DpadTarget]) == "WOTM_DPADTARGET");
        CHECK(st::kDefault[st::DpadTarget] == 1);
        CHECK(st::parse(st::DpadTarget, "0", v) && v == 0);
        CHECK(st::parse(st::DpadTarget, "1", v) && v == 1);
        for (int k = 0; k < st::kKeys; ++k)
            CHECK(st::g_val[k].load() == st::kDefault[k]);
        st::g_val[st::LockToggle].store(2);
        st::g_netProfile.store(true);
        CHECK(st::get(st::LockToggle) == 0 && !st::on(st::LockToggle));
        st::g_netProfile.store(false);
        CHECK(st::get(st::LockToggle) == 2);
        st::g_val[st::LockToggle].store(st::kDefault[st::LockToggle]);
    }
    // Network match profile (wotm_settings.hpp): settings that change game state the same way for everyone take the fixed profile on
    // every PC, the player's own values are kept and come back outside network play; video settings stay free. The camera settings stay
    // the player's own: they travel with that player's input (wotm_camsettings.hpp)
    TEST(netplay_profile_forces_gameplay_settings_only)
    {
        namespace st = wotm::settings;
        st::g_val[st::Camera].store(1);
        st::g_val[st::CamSens].store(9);
        st::g_val[st::CamInvertY].store(1);
        st::g_val[st::CamRecenter].store(0);
        st::g_val[st::LockToggle].store(1);
        st::g_val[st::CloseCam].store(0);
        st::g_val[st::RenderScale].store(150);
        st::g_netProfile.store(false);
        CHECK(st::get(st::Camera) == 1 && st::get(st::CamSens) == 9 && st::get(st::LockToggle) == 1);
        CHECK(!st::forced(st::LockToggle));
        st::g_netProfile.store(true);
        CHECK(st::get(st::LockToggle) == 0);
        CHECK(st::get(st::CloseCam) == 1);
        CHECK(st::forced(st::LockToggle) && st::forced(st::CloseCam));
        CHECK(st::get(st::Camera) == 1 && st::get(st::CamSens) == 9 && st::get(st::CamInvertY) == 1 && st::get(st::CamRecenter) == 0);
        CHECK(!st::forced(st::Camera) && !st::forced(st::CamSens) && !st::forced(st::CamInvertY) && !st::forced(st::CamRecenter));
        CHECK(st::get(st::RenderScale) == 150 && !st::forced(st::RenderScale));
        CHECK(st::g_val[st::LockToggle].load() == 1 && st::g_val[st::CloseCam].load() == 0);   // the player's values are still stored
        st::g_netProfile.store(false);
        CHECK(st::get(st::LockToggle) == 1 && st::get(st::CloseCam) == 0);
    }

    // A player's camera settings packed into their per-frame input (wotm_camsettings.hpp): every PC turns that player's camera with them
    TEST(camsettings_pack_roundtrip)
    {
        namespace cs = wotm::camsettings;
        for (int sens = 1; sens <= 10; ++sens)
            for (int flags = 0; flags < 8; ++flags)
            {
                const cs::Settings in{(flags & 1) != 0, (flags & 2) != 0, (flags & 4) != 0, sens};
                const uint16_t packed = cs::pack(in);
                CHECK((packed & 1u) != 0u && (packed & 0xFF00u) == 0u);
                cs::Settings out{};
                CHECK(cs::unpack(packed, out));
                CHECK(out.modern == in.modern && out.recenter == in.recenter && out.invertY == in.invertY && out.sens == sens);
            }
        cs::Settings none{true, true, true, 7};
        CHECK(!cs::unpack(0, none));   // not present: an input recorded before the settings travelled
        cs::Settings out{};
        CHECK(cs::unpack(cs::pack({false, false, false, 0}), out) && out.sens == 1);
        CHECK(cs::unpack(cs::pack({false, false, false, 11}), out) && out.sens == 10);
        CHECK(cs::unpack(0x00F1u, out) && out.sens == 10);   // a value outside 1..10 from the wire is clamped too
    }

    // The settings that turn a player's camera: the ones in that player's input when it carries them, this PC's otherwise (an input
    // recorded before the settings travelled, or the offline path without a timeline)
    TEST(camsettings_resolve_prefers_the_players_own)
    {
        namespace cs = wotm::camsettings;
        const cs::Settings local{true, false, false, 5}, theirs{true, true, true, 9};
        const cs::Settings a = cs::resolve(cs::pack(theirs), local);
        CHECK(a.modern && a.recenter && a.invertY && a.sens == 9);
        const cs::Settings b = cs::resolve(0, local);
        CHECK(b.modern && !b.recenter && !b.invertY && b.sens == 5);
        const cs::Settings c = cs::resolve(cs::pack({false, false, false, 2}), local);   // a classic-camera player stays classic
        CHECK(!c.modern && c.sens == 2);
    }

    // Input recordings (WOTM_INPUTREC/WOTM_INPUTPLAY, wotm_inputfile.hpp). A file without the header holds 16-byte records
    // {u32 index, u32 controller, buttons, rx, ry, lx, ly, 2 bytes of padding}: no mouse, no camera settings (the replaying PC's apply)
    TEST(inputfile_reads_headerless_records)
    {
        std::vector<uint8_t> bytes;
        auto put32 = [&](uint32_t v) { for (int i = 0; i < 4; ++i) bytes.push_back(uint8_t(v >> (8 * i))); };
        put32(7), put32(2), bytes.insert(bytes.end(), {0xFE, 0xBF, 0x10, 0x20, 0x30, 0x40, 0xAA, 0xBB});
        put32(8), put32(3), bytes.insert(bytes.end(), {0xFF, 0xFF, 0x80, 0x80, 0x80, 0x80, 0x00, 0x00});
        bytes.insert(bytes.end(), {1, 2, 3});   // a truncated last record (the game was closed mid-write) is ignored
        std::vector<wotm_net::InputRecord> recs;
        std::string err;
        int mods = 0;
        CHECK(wotm_net::readInputRecords(bytes, recs, mods, err) && err.empty());
        CHECK(mods == -1);   // no modifiers recorded: the replaying PC's apply
        CHECK(recs.size() == 2u);
        CHECK(recs[0].index == 7u && recs[0].controller == 2u && recs[0].state.buttons == 0xBFFEu);
        CHECK(recs[0].state.rx == 0x10u && recs[0].state.ry == 0x20u && recs[0].state.lx == 0x30u && recs[0].state.ly == 0x40u);
        CHECK(recs[0].state.mouseX == 0 && recs[0].state.mouseY == 0 && recs[0].state.cam == 0u);
        CHECK(recs[1].index == 8u && recs[1].controller == 3u && recs[1].state == wotm_net::PadState{});
    }

    TEST(inputfile_roundtrips_versioned_records)
    {
        wotm_net::InputRecord a{12, 0, {}}, b{12, 5, {}};
        a.state.buttons = 0x1234u, a.state.rx = 1, a.state.ry = 2, a.state.lx = 3, a.state.ly = 4;
        a.state.mouseX = -32768, a.state.mouseY = 32767, a.state.cam = 0x00A7u;
        // the header carries the fight's gameplay modifiers, so the replay plays them back
        std::vector<uint8_t> bytes = wotm_net::encodeInputHeader(wotm::modifiers::Jump | wotm::modifiers::Turbo);
        CHECK(bytes.size() == 9u && std::memcmp(bytes.data(), "WOTMINP\x03\x05", 9) == 0);
        for (const auto &r : {a, b})
        {
            const std::vector<uint8_t> rec = wotm_net::encodeInputRecord(r);
            CHECK(rec.size() == 20u);
            bytes.insert(bytes.end(), rec.begin(), rec.end());
        }
        std::vector<wotm_net::InputRecord> recs;
        std::string err;
        int mods = -1;
        CHECK(wotm_net::readInputRecords(bytes, recs, mods, err));
        CHECK(mods == (wotm::modifiers::Jump | wotm::modifiers::Turbo));
        CHECK(recs.size() == 2u && recs[0].index == 12u && recs[0].controller == 0u && recs[0].state == a.state);
        CHECK(recs[1].controller == 5u && recs[1].state == b.state);
        bytes.push_back(9);   // truncated tail
        CHECK(wotm_net::readInputRecords(bytes, recs, mods, err) && recs.size() == 2u);
        CHECK(wotm_net::readInputRecords(wotm_net::encodeInputHeader(0), recs, mods, err) && mods == 0 && recs.empty());
    }

    // Version 2 (no modifiers byte) still loads: same records, modifiers not recorded
    TEST(inputfile_reads_version_2_without_modifiers)
    {
        std::vector<uint8_t> bytes = {'W', 'O', 'T', 'M', 'I', 'N', 'P', 2};
        const std::vector<uint8_t> rec = wotm_net::encodeInputRecord({3, 1, {}});
        bytes.insert(bytes.end(), rec.begin(), rec.end());
        std::vector<wotm_net::InputRecord> recs;
        std::string err;
        int mods = 0;
        CHECK(wotm_net::readInputRecords(bytes, recs, mods, err) && mods == -1);
        CHECK(recs.size() == 1u && recs[0].index == 3u && recs[0].controller == 1u);
    }

    TEST(inputfile_rejects_unknown_version)
    {
        std::vector<uint8_t> bytes = wotm_net::encodeInputHeader(0);
        bytes[7] = 4;
        bytes.resize(bytes.size() + 20u, 0);
        std::vector<wotm_net::InputRecord> recs{wotm_net::InputRecord{}};
        std::string err;
        int mods = 0;
        CHECK(!wotm_net::readInputRecords(bytes, recs, mods, err));
        CHECK(recs.empty() && err.find("version 4") != std::string::npos);
    }

    // Digest of the enabled mods (wotm_mods.hpp), which goes into the network match's settings hash: the same set of files gives the
    // same value in any creation order; changing the content or a name, or adding a mod, changes it; a disabled folder ('_') doesn't count
    TEST(mod_digest_covers_active_mods_only)
    {
        namespace fs = std::filesystem;
        const fs::path root = fs::temp_directory_path() / "wotm_modtest";
        auto put = [](const fs::path &p, const std::string &s) {
            fs::create_directories(p.parent_path());
            std::ofstream(p, std::ios::binary) << s;
        };
        fs::remove_all(root);
        const fs::path a = root / "a" / "mods", b = root / "b" / "mods";
        CHECK(wotm::mods::digest(a) == 0);   // no folder: no mods
        put(a / "skin" / "MON" / "LIZARD1.TEX", "tex");
        put(a / "skin" / "MON" / "LIZARD1.NGP", "ngp");
        put(b / "skin" / "MON" / "LIZARD1.NGP", "ngp");
        put(b / "skin" / "MON" / "LIZARD1.TEX", "tex");
        const uint64_t base = wotm::mods::digest(a);
        CHECK(base != 0);
        CHECK(wotm::mods::digest(b) == base);
        put(b / "_off" / "MON" / "MONKEY1.TEX", "x");
        CHECK(wotm::mods::digest(b) == base);
        put(b / "skin" / "MON" / "LIZARD1.TEX", "teX");
        CHECK(wotm::mods::digest(b) != base);
        put(b / "skin" / "MON" / "LIZARD1.TEX", "tex");
        CHECK(wotm::mods::digest(b) == base);
        put(b / "extra" / "MON" / "MONKEY1.TEX", "x");
        CHECK(wotm::mods::digest(b) != base);
        fs::remove_all(b / "extra");
        fs::rename(b / "skin" / "MON" / "LIZARD1.NGP", b / "skin" / "MON" / "LIZARD2.NGP");
        CHECK(wotm::mods::digest(b) != base);
        fs::remove_all(root);
    }

    // PNG textures only change pixels, so they stay out of the digest (a page may start a fight before they arrive); every other
    // file, a .png that is not named as a texture or sits in a folder the registry reads another way included, still counts
    TEST(mod_digest_leaves_out_png_textures_only)
    {
        namespace fs = std::filesystem;
        const fs::path root = fs::temp_directory_path() / "wotm_modtexdigest", a = root / "mods";
        auto put = [](const fs::path &p, const std::string &s) {
            fs::create_directories(p.parent_path());
            std::ofstream(p, std::ios::binary) << s;
        };
        fs::remove_all(root);
        put(a / "logo" / "MON" / "LIZARD1.TEX", "tex");
        const uint64_t base = wotm::mods::digest(a);
        for (const char *texture : {"SHELL/shell_t0140.png", "SHELL/SHELL_RTX_T0012.PNG", "MON/lizard0_t0004_sempaleta.png", "top_t7.png"}) {
            put(a / "logo" / texture, "pixels");
            CHECK(wotm::mods::digest(a) == base);
            put(a / "logo" / texture, "other pixels");   // its contents don't count either
            CHECK(wotm::mods::digest(a) == base);
            fs::remove(a / "logo" / texture);
        }
        for (const char *counts : {"goliathprime.png", "SHELL/shell_t0140.txt", "SHELL/shell_t.png", "monsters/goliath/x_t0001.png",
                                   "skins/green/lizard1_t0004.png", "stages/park/x_t0001.png", "levels/x_t0001.png", "props/TREE/x_t0001.png"}) {
            put(a / "logo" / counts, "bytes");
            CHECK(wotm::mods::digest(a) != base);
            fs::remove(a / "logo" / counts);
            CHECK(wotm::mods::digest(a) == base);
        }
        fs::remove_all(root);
    }

    // The registry's fake sectors go to the files the game can ask for: a PNG texture gets none (the texture index finds it by
    // name), so a texture that arrives late or changes size moves no other file's sectors
    TEST(mod_registry_gives_png_textures_no_fake_sectors)
    {
        namespace fs = std::filesystem;
        const fs::path root = fs::temp_directory_path() / "wotm_modtexlsn";
        auto put = [](const fs::path &p, const std::string &s) {
            fs::create_directories(p.parent_path());
            std::ofstream(p, std::ios::binary) << s;
        };
        fs::remove_all(root);
        put(root / "with" / "m" / "AAA" / "a_t0001.png", std::string(5000, 'p'));
        put(root / "with" / "m" / "MON" / "LIZARD1.TEX", "tex");
        put(root / "without" / "m" / "MON" / "LIZARD1.TEX", "tex");
        wotm::mods::Registry with, without;
        StderrCapture err;
        with.scan(root / "with");
        without.scan(root / "without");
        const wotm::mods::File *f = with.find("MON/LIZARD1.TEX"), *g = without.find("MON/LIZARD1.TEX");
        CHECK(f && g && f->lsn == g->lsn);
        CHECK(!with.find("AAA/A_T0001.PNG"));   // not a disc file the game can ask for
        CHECK(with.textures().size() == 1 && with.textures().count("AAA/A_T0001.PNG") == 1);
        CHECK(without.textures().empty());
        fs::remove_all(root);
    }

    // Every file in mods/web_after_first_frame.txt, which an online match in the browser may start without, is one the mods digest
    // leaves out: adding it to a mods folder keeps the digest
    TEST(mod_files_after_first_frame_stay_out_of_the_digest)
    {
        namespace fs = std::filesystem;
        const fs::path mods = fs::temp_directory_path() / "wotm_modafter";
        fs::remove_all(mods);
        fs::create_directories(mods / "recompiled_logo");
        { std::ofstream(mods / "recompiled_logo" / "x.json") << "x"; }
        const uint64_t before = wotm::mods::digest(mods);
        int listed = 0;
        std::istringstream in(kWebAfterFirstFrame);
        for (std::string line; std::getline(in, line);) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty() || line[0] == '#') continue;
            ++listed;
            const fs::path f = mods / fs::path(line);
            fs::create_directories(f.parent_path());
            { std::ofstream(f) << "png"; }
            if (wotm::mods::digest(mods) != before) std::printf("    in the digest: %s\n", line.c_str());
            CHECK(wotm::mods::digest(mods) == before);
        }
        CHECK(listed > 0);
        fs::remove_all(mods);
    }

    // A PNG texture in mods/ at the start is found through the index, though the registry keeps it apart from the disc files
    TEST(mod_texture_at_start_is_found_by_the_index)
    {
        namespace fs = std::filesystem;
        const fs::path mods = fs::temp_directory_path() / "wotm_modtexstart";
        fs::remove_all(mods);
        fs::create_directories(mods / "recompiled_logo" / "SHELL");
        { std::ofstream(mods / "recompiled_logo" / "SHELL" / "shell_t0140.png") << "png"; }
        wotm::mods::Registry reg;
        StderrCapture err;
        reg.scan(mods);
        wotm::texmods::Index ix(reg);
        const wotm::texmods::Png *p = ix.find("SHELL", false, 140);
        CHECK(p && p->mod == "recompiled_logo" && p->rel == "SHELL/SHELL_T0140.PNG");
        CHECK(!ix.find("SHELL", false, 141));
        fs::remove_all(mods);
    }

    // The browser's disc range reads (wotm_webdisc.cpp): which 1 MiB chunks a read needs, clamped to the file, and the copy out of them
    TEST(disc_chunks_cover_a_read_and_clamp_at_the_end)
    {
        namespace dc = wotm::discchunks;
        const dc::Span one = dc::span(10, 20, 1000, 100);
        CHECK(one.first == 0 && one.count == 1 && one.len == 20);
        const dc::Span two = dc::span(90, 20, 1000, 100);
        CHECK(two.first == 0 && two.count == 2 && two.len == 20);
        const dc::Span tail = dc::span(990, 50, 1000, 100);   // past the end: only the 10 bytes there are
        CHECK(tail.first == 9 && tail.count == 1 && tail.len == 10);
        CHECK(dc::span(1000, 5, 1000, 100).len == 0 && dc::span(1000, 5, 1000, 100).count == 0);
        CHECK(dc::span(0, 0, 1000, 100).count == 0);
        // chunk i holds bytes [i*100, i*100+100); the last one is short (bytes 200..249)
        std::vector<std::vector<uint8_t>> chunks(3);
        for (int i = 0; i < 3; ++i)
            for (int b = 0; b < (i == 2 ? 50 : 100); ++b)
                chunks[static_cast<size_t>(i)].push_back(static_cast<uint8_t>(i * 100 + b));
        uint8_t out[120] = {};
        const dc::Span s = dc::span(95, 120, 250, 100);
        CHECK(s.len == 120);
        dc::copyOut(out, 95, s.len, 100, [&](uint64_t i) -> const std::vector<uint8_t> & { return chunks[i]; });
        bool same = true;
        for (int k = 0; k < 120; ++k)
            same = same && out[k] == static_cast<uint8_t>(95 + k);
        CHECK(same);
    }

    // WOTM_DISC_SIZES from the page: "name:bytes,..." gives each disc file's size; a missing or malformed one refuses the whole text
    TEST(disc_sizes_parse_each_file)
    {
        namespace dc = wotm::discchunks;
        const char *names[] = {"SCUS_971.97", "game.iso"};
        uint64_t sizes[2] = {};
        CHECK(dc::parseSizes("game.iso:1258815488,SCUS_971.97:7414808", names, 2, sizes));
        CHECK(sizes[0] == 7414808u && sizes[1] == 1258815488ull);
        CHECK(!dc::parseSizes("SCUS_971.97:7414808", names, 2, sizes));        // game.iso missing
        CHECK(!dc::parseSizes("SCUS_971.97:x,game.iso:5", names, 2, sizes));   // not a number
        CHECK(!dc::parseSizes("", names, 2, sizes));
    }

    // The browser's save folder in memory (wotm_websave.cpp): the page packs OPFS's files as [u32 path length][path][u32 size][bytes]
    TEST(save_mirror_unpacks_the_page_files)
    {
        namespace sm = wotm::savemirror;
        const auto put32 = [](std::vector<uint8_t> &v, uint32_t n) { for (int i = 0; i < 4; ++i) v.push_back(static_cast<uint8_t>(n >> (8 * i))); };
        std::vector<uint8_t> pack;
        put32(pack, 8), pack.insert(pack.end(), {'s', 'a', 'v', 'e', '.', 'j', 's', 'o'}), put32(pack, 2), pack.insert(pack.end(), {'{', '}'});
        put32(pack, 7), pack.insert(pack.end(), {'m', 'c', '0', '/', 'a', 'b', 'c'}), put32(pack, 0);
        std::vector<sm::File> files;
        CHECK(sm::unpack(pack.data(), pack.size(), files));
        CHECK(files.size() == 2 && files[0].path == "save.jso" && files[0].bytes == std::vector<uint8_t>({'{', '}'}));
        CHECK(files[1].path == "mc0/abc" && files[1].bytes.empty());
        CHECK(sm::unpack(nullptr, 0, files) && files.empty());
        CHECK(!sm::unpack(pack.data(), pack.size() - 1, files));   // cut short
        std::vector<uint8_t> escape;
        put32(escape, 5), escape.insert(escape.end(), {'.', '.', '/', 'e', 'x'}), put32(escape, 0);
        CHECK(!sm::unpack(escape.data(), escape.size(), files));   // a path leaving the folder
    }

    // ...and what to write back: a file new or changed since the last look (by content hash), and one that's gone
    TEST(save_mirror_diff_finds_changed_and_removed_files)
    {
        namespace sm = wotm::savemirror;
        const std::vector<uint8_t> a{1, 2, 3}, b{1, 2, 4};
        CHECK(sm::hash(a) != sm::hash(b) && sm::hash(a) == sm::hash(std::vector<uint8_t>{1, 2, 3}));
        const sm::Snapshot before{{"save.json", sm::hash(a)}, {"mc0/x", sm::hash(a)}, {"settings.ini", sm::hash(a)}};
        const sm::Snapshot after{{"save.json", sm::hash(b)}, {"settings.ini", sm::hash(a)}, {"mods/m/stages/s/stage.json", sm::hash(a)}};
        const sm::Changes c = sm::diff(before, after);
        CHECK(c.changed == std::vector<std::string>({"mods/m/stages/s/stage.json", "save.json"}));
        CHECK(c.removed == std::vector<std::string>({"mc0/x"}));
        CHECK(sm::diff(after, after).changed.empty() && sm::diff(after, after).removed.empty());
    }

    // The digest's value is fixed by its definition (each file's path inside the mods folder, then its contents), whatever form the
    // folder is given in: the browser passes the relative "mods", natives an absolute path, and both must agree for cross-play
    TEST(mod_digest_value_is_paths_inside_the_folder_and_contents)
    {
        namespace fs = std::filesystem;
        const fs::path root = fs::temp_directory_path() / "wotm_modvalue";
        fs::remove_all(root);
        fs::create_directories(root / "mods" / "skin" / "MON");
        std::ofstream(root / "mods" / "skin" / "MON" / "LIZARD1.TEX", std::ios::binary) << "tex";
        std::ofstream(root / "mods" / "skin" / "MON" / "LIZARD1.NGP", std::ios::binary) << "ngp";
        constexpr uint64_t kWant = 0xb2a1725a117d59b1ull;   // FNV-1a of "skin/MON/LIZARD1.NGP\0ngp\0skin/MON/LIZARD1.TEX\0tex\0"
        CHECK(wotm::mods::digest(root / "mods") == kWant);
        const fs::path cwd = fs::current_path();
        fs::current_path(root);
        CHECK(wotm::mods::digest("mods") == kWant);
        CHECK(wotm::mods::digest("./mods") == kWant);
        fs::current_path(cwd);
        fs::remove_all(root);
    }
}

namespace
{
    namespace dm = wotm::detmath;

    uint32_t bitsOf(float f)
    {
        uint32_t u;
        std::memcpy(&u, &f, 4);
        return u;
    }
    float floatOf(uint32_t u)
    {
        float f;
        std::memcpy(&f, &u, 4);
        return f;
    }
    // distance in representable floats (same sign only, which is all the accuracy checks below need)
    uint32_t ulps(float a, float b)
    {
        const uint32_t x = bitsOf(a) & 0x7FFFFFFFu, y = bitsOf(b) & 0x7FFFFFFFu;
        return (bitsOf(a) >> 31) != (bitsOf(b) >> 31) ? (x + y) : (x > y ? x - y : y - x);
    }
    // fixed inputs for the accuracy and determinism checks: a small LCG, so every machine sees the same list
    std::vector<float> sweep(int n, float lo, float hi)
    {
        std::vector<float> v;
        uint32_t s = 12345u;
        for (int i = 0; i < n; ++i)
        {
            s = s * 1664525u + 1013904223u;
            v.push_back(lo + (hi - lo) * float(s >> 8) / float(1u << 24));
        }
        return v;
    }
}

TEST(detmath_sin_cos_equal_retail_bit_for_bit)
{
    int bad = 0;
    for (const wotm::TrigGolden &g : wotm::kTrigGoldens)
        bad += bitsOf(dm::sinf(floatOf(g.x))) != g.sin || bitsOf(dm::cosf(floatOf(g.x))) != g.cos;
    CHECK(bad == 0);
}

TEST(detmath_sin_cos_within_one_ulp)
{
    uint32_t worst = 0;
    for (float x : sweep(20000, -1000.f, 1000.f))
    {
        worst = std::max(worst, ulps(dm::sinf(x), float(std::sin(double(x)))));
        worst = std::max(worst, ulps(dm::cosf(x), float(std::cos(double(x)))));
    }
    CHECK(worst <= 1);
}

TEST(detmath_atan2_special_cases)
{
    const float pi = floatOf(0x40490FDBu), halfPi = floatOf(0x3FC90FDBu);
    CHECK(bitsOf(dm::atan2f(0.f, 1.f)) == 0u);
    CHECK(bitsOf(dm::atan2f(-0.f, 1.f)) == 0x80000000u);
    CHECK(dm::atan2f(0.f, -1.f) == pi);
    CHECK(dm::atan2f(-0.f, -1.f) == -pi);
    CHECK(dm::atan2f(1.f, 0.f) == halfPi);
    CHECK(dm::atan2f(-1.f, 0.f) == -halfPi);
    CHECK(dm::atan2f(5.f, -0.f) == halfPi);
}

TEST(detmath_atan2_within_one_ulp)
{
    const std::vector<float> ys = sweep(20000, -500.f, 500.f), xs = sweep(20001, -500.f, 500.f);
    uint32_t worst = 0;
    for (size_t i = 0; i < ys.size(); ++i)
        worst = std::max(worst, ulps(dm::atan2f(ys[i], xs[i + 1]), float(std::atan2(double(ys[i]), double(xs[i + 1])))));
    CHECK(worst <= 1);
}

// The point of wotm_detmath.hpp: the same bits on every compiler and CPU. The expected digest was measured on the Mac (clang,
// arm64); Windows (MSVC, x64) must print the same, or its build computes the camera differently and a network match desyncs.
TEST(detmath_same_bits_on_every_machine)
{
    uint64_t h = 1469598103934665603ull;   // FNV-1a over the result bits
    auto mix = [&h](float f) {
        const uint32_t u = bitsOf(f);
        for (int k = 0; k < 4; ++k)
            h = (h ^ ((u >> (8 * k)) & 0xFFu)) * 1099511628211ull;
    };
    const std::vector<float> a = sweep(50000, -20000.f, 20000.f), b = sweep(50001, -3.f, 3.f);
    for (size_t i = 0; i < a.size(); ++i)
    {
        mix(dm::sinf(a[i]));
        mix(dm::cosf(a[i]));
        mix(dm::atan2f(a[i], b[i + 1]));
        mix(dm::atan2f(b[i], b[i + 1]));
    }
    CHECK(digestIs("detmath", h, 0xa6c8104174bda8ccull));
}

// The double versions (the level patch turns stage objects with them, and the result reaches guest RAM): within 1 ulp of the
// system libm, the special cases of fdlibm, and the same bits on every machine
namespace
{
    uint64_t bitsOfD(double d)
    {
        uint64_t u;
        std::memcpy(&u, &d, 8);
        return u;
    }
    uint64_t ulpsD(double a, double b)
    {
        const uint64_t x = bitsOfD(a) & 0x7FFFFFFFFFFFFFFFull, y = bitsOfD(b) & 0x7FFFFFFFFFFFFFFFull;
        return (bitsOfD(a) >> 63) != (bitsOfD(b) >> 63) ? (x + y) : (x > y ? x - y : y - x);
    }
    std::vector<double> sweepD(int n, double lo, double hi)
    {
        std::vector<double> v;
        uint64_t s = 12345u;
        for (int i = 0; i < n; ++i)
        {
            s = s * 6364136223846793005ull + 1442695040888963407ull;
            v.push_back(lo + (hi - lo) * double(s >> 11) / double(1ull << 53));
        }
        return v;
    }
}

TEST(detmath_double_sin_cos_within_one_ulp)
{
    uint64_t worst = 0;
    for (double x : sweepD(20000, -100000.0, 100000.0))
    {
        worst = std::max(worst, ulpsD(dm::sin(x), std::sin(x)));
        worst = std::max(worst, ulpsD(dm::cos(x), std::cos(x)));
    }
    for (double deg = -720.0; deg <= 720.0; deg += 0.25)   // the level patch's use: degrees * pi / 180
    {
        const double x = deg * 3.14159265358979323846 / 180.0;
        worst = std::max(worst, ulpsD(dm::sin(x), std::sin(x)));
        worst = std::max(worst, ulpsD(dm::cos(x), std::cos(x)));
    }
    CHECK(worst <= 1);
    CHECK(dm::sin(0.0) == 0.0 && dm::cos(0.0) == 1.0 && bitsOfD(dm::sin(-0.0)) == 0x8000000000000000ull);
    CHECK(std::isnan(dm::sin(std::numeric_limits<double>::infinity())) && std::isnan(dm::cos(std::nan(""))));
    CHECK(std::fabs(dm::sin(1e9)) <= 1.0 && std::fabs(dm::cos(1e12)) <= 1.0);   // past the reduction's range: still a sine
}

TEST(detmath_double_atan2_within_one_ulp)
{
    const std::vector<double> ys = sweepD(20000, -500.0, 500.0), xs = sweepD(20001, -500.0, 500.0);
    uint64_t worst = 0;
    for (size_t i = 0; i < ys.size(); ++i)
        worst = std::max(worst, ulpsD(dm::atan2(ys[i], xs[i + 1]), std::atan2(ys[i], xs[i + 1])));
    CHECK(worst <= 1);
    const double pi = 3.14159265358979323846, halfPi = pi / 2;
    CHECK(bitsOfD(dm::atan2(0.0, 1.0)) == 0u && bitsOfD(dm::atan2(-0.0, 1.0)) == 0x8000000000000000ull);
    CHECK(dm::atan2(0.0, -1.0) == pi && dm::atan2(-0.0, -1.0) == -pi);
    CHECK(dm::atan2(1.0, 0.0) == halfPi && dm::atan2(-1.0, 0.0) == -halfPi && dm::atan2(5.0, -0.0) == halfPi);
    CHECK(dm::atan2(1.0, 1.0) == pi / 4 && dm::atan2(0.0, 0.0) == 0.0);
}

TEST(detmath_double_same_bits_on_every_machine)
{
    uint64_t h = 1469598103934665603ull;
    auto mix = [&h](double d) {
        const uint64_t u = bitsOfD(d);
        for (int k = 0; k < 8; ++k)
            h = (h ^ ((u >> (8 * k)) & 0xFFu)) * 1099511628211ull;
    };
    const std::vector<double> a = sweepD(50000, -20000.0, 20000.0), b = sweepD(50001, -3.0, 3.0);
    for (size_t i = 0; i < a.size(); ++i)
    {
        mix(dm::sin(a[i]));
        mix(dm::cos(a[i]));
        mix(dm::atan2(a[i], b[i + 1]));
        mix(dm::atan2(b[i], b[i + 1]));
    }
    CHECK(digestIs("detmath double", h, 0x181e86dba2b7b628ull));
}

// The composite dust texture's CPU math (wotm_dust.hpp) on fixed inputs shaped like a stage's (three lights, a view facing +z, the
// packet's table of 4 sub-images x 4 mirrorings): the sprite list stays within the microprogram's 199, the alpha comes only from
// half of pass 1's G (at most 127), and the texture's bits are the same on every machine (the SSE4.1 raster and the scalar one agree).
// The GPU path (WOTM_GPUDUST) is checked against this raster in the game, with WOTM_DUSTCHECK.
// the sprite loop runs the packet's count of steps (the game's: 70 normals x 4 cells) at most kMaxLoop: a thin frame's particle bytes
// are not the game's, and a huge count where no sprite ever shows (here every alpha below 1) ends as fast as the game's
TEST(dust_sprites_bound_the_packets_count)
{
    namespace dust = wotm::dust;
    dust::Inputs in{};
    in.P[7] = -1000.f;   // every sprite's depth, and so its alpha, below 1: none is emitted, the count alone ends the loop
    in.nloop = 50000000u;
    in.seed = 12345u;
    std::vector<dust::Sprite> spr;
    int bg[3] = {};
    const auto t0 = std::chrono::steady_clock::now();
    dust::sprites(in, spr, bg);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    CHECK(spr.empty() && ms < 200.0);
    CHECK(dust::kMaxLoop >= 280u);
}

TEST(dust_texture_same_bits_on_every_machine)
{
    namespace dust = wotm::dust;
    dust::Inputs in{};
    const float P[8] = {4.f, 4.f, 500.f, 0.3f, 106.f, 1.20755f, -1000.f, 72.f};
    const float L[3][4] = {{0.6f, 0.f, 0.8f, 0.f}, {-0.3f, 0.8f, 0.5f, 0.f}, {0.f, -0.5f, 0.86f, 0.f}};
    const float C[5][3] = {{40.f, 35.f, 30.f}, {20.f, 20.f, 25.f}, {10.f, 12.f, 8.f}, {0.f, 0.f, 0.f}, {25.f, 22.f, 20.f}};
    std::memcpy(in.P, P, sizeof P);
    std::memcpy(in.L, L, sizeof L);
    std::memcpy(in.C, C, sizeof C);
    in.ctx[0][0] = 1.f; in.ctx[1][1] = 1.f; in.ctx[2][2] = 1.f; in.ctx[2][3] = 1.f;
    in.ctx[5][0] = 500.f; in.ctx[5][1] = 500.f; in.ctx[6][0] = 0.1f; in.ctx[6][1] = -0.05f;
    in.nloop = 280;
    in.seed = 0x1234567u;
    for (int k = 0; k < 16; ++k) {   // a 16-texel quadrant of the 32x32 source, in 1/16 texel, mirrored in u and v by k / 4
        int16_t u0 = int16_t((k & 1) * 256), v0 = int16_t(((k >> 1) & 1) * 256), u1 = int16_t(u0 + 256), v1 = int16_t(v0 + 256);
        if (k & 4) std::swap(u0, u1);
        if (k & 8) std::swap(v0, v1);
        in.uvtab[k][0] = u0; in.uvtab[k][1] = v0; in.uvtab[k][2] = u1; in.uvtab[k][3] = v1;
    }
    std::vector<uint32_t> px1(32 * 32), px2(32 * 32);   // a soft blob (raw GS alpha up to 0x80) and a tinted one
    for (int y = 0; y < 32; ++y)
        for (int x = 0; x < 32; ++x) {
            const float d = std::sqrt(float((x - 16) * (x - 16) + (y - 16) * (y - 16))) / 16.f, f = std::max(0.f, 1.f - d);
            const uint32_t g = uint32_t(255.f * f), a = uint32_t(128.f * f);
            px1[size_t(y * 32 + x)] = (uint32_t(x * 8) & 255) | (g << 8) | ((uint32_t(y * 8) & 255) << 16) | (a << 24);
            px2[size_t(y * 32 + x)] = (200u - uint32_t(x * 3)) | ((150u + uint32_t(y)) << 8) | ((uint32_t(x + y) * 4u & 255u) << 16) | (a << 24);
        }
    std::vector<dust::Sprite> spr;
    int bg[3] = {0, 0, 0};
    dust::sprites(in, spr, bg);
    CHECK(!spr.empty() && spr.size() <= 199);
    std::vector<uint32_t> px;
    dust::raster(spr, bg, int(in.P[4]), dust::Source{px1.data(), 32, 32}, dust::Source{px2.data(), 32, 32}, px);
    CHECK(px.size() == size_t(dust::kSide * dust::kSide));
    uint32_t amax = 0;
    for (const uint32_t p : px) amax = std::max(amax, p >> 24);
    CHECK(amax > 0 && amax <= 127);
    uint64_t h = 1469598103934665603ull;   // FNV-1a over the sprite count, the background and the texture
    auto mix = [&h](uint32_t u) {
        for (int k = 0; k < 4; ++k)
            h = (h ^ ((u >> (8 * k)) & 0xFFu)) * 1099511628211ull;
    };
    mix(uint32_t(spr.size()));
    for (const int c : bg) mix(uint32_t(c));
    for (const uint32_t p : px) mix(p);
    CHECK(digestIs("dust", h, 0x2eec5750c0f832dcull));
}

// WOTM_FRAMESHOTS: the listed fight frames (g_frame) are each taken once, the first time the presented frame reaches them; a frame the
// presentation skips is taken at the next one it presents (the caller logs which frame it got)
TEST(frameshots_take_each_listed_frame_once)
{
    wotm::FrameShots none(nullptr), empty("");
    CHECK(!none.any() && !empty.any());
    CHECK(none.take(0) == wotm::FrameShots::kNone);
    wotm::FrameShots s("300,600,900x");   // what doesn't parse ends the list
    CHECK(s.any());
    CHECK(s.take(298) == wotm::FrameShots::kNone);
    CHECK(s.take(300) == 300);
    CHECK(s.take(300) == wotm::FrameShots::kNone);   // once
    CHECK(s.take(604) == 600);                        // 600 skipped: taken at 604
    CHECK(s.take(900) == 900);
    CHECK(s.take(900) == wotm::FrameShots::kNone);
    CHECK(s.take(0) == wotm::FrameShots::kNone);      // the next round's frames start over: nothing left
    wotm::FrameShots twoLate("10,20");
    CHECK(twoLate.take(25) == 10);   // two listed frames passed at once: one a call, in order
    CHECK(twoLate.take(26) == 20);
}

// A run of GPU mesh draws binds only what changes from one draw to the next: the program, vertex array and texture once, the MVP and
// the palette when their values change (GL keeps a program's uniforms), the culling at the edges of the runs. After another GL user
// (fresh) the bindings are made again, the uniforms are not.
TEST(gpumesh_binder_issues_only_the_calls_that_change)
{
    namespace gm = wotm::gpumesh;
    struct Gl {
        std::vector<std::string> calls;
        void useProgram(unsigned p) { calls.push_back("program " + std::to_string(p)); }
        void bindVertexArray(unsigned v) { calls.push_back("vao " + std::to_string(v)); }
        void activeTexture0() { calls.push_back("unit0"); }
        void bindTexture(unsigned t) { calls.push_back("tex " + std::to_string(t)); }
        void cull(bool on) { calls.push_back(on ? "cull on" : "cull off"); }
        void mvp(const float *m) { calls.push_back("mvp " + std::to_string(int(m[0]))); }
        void uniforms(const float *u) { calls.push_back("U " + std::to_string(int(u[0]))); }
        void palette(const float *p) { calls.push_back("pal " + std::to_string(int(p[0]))); }
        void draw(long first, uint32_t n) { calls.push_back("draw " + std::to_string(first) + "+" + std::to_string(n)); }
    } gl;
    float mvpA[16] = {1}, mvpB[16] = {2}, u1[4] = {11}, u2[4] = {12}, u3[4] = {13};
    std::vector<float> palA(size_t(gm::kPalVec4s) * 4, 0.f), palA2 = palA, palB = palA;
    palA[0] = palA2[0] = 7.f;
    palB[0] = 8.f;
    gm::Binder binder;
    auto rec = [](unsigned tex, const float *mvp, const float *u, const std::vector<float> *pal, long off, std::vector<gm::Run> runs) {
        gm::DrawRec r;
        r.prog = 5; r.vao = 9; r.tex = tex; r.mvp = mvp; r.u = u; r.pal = pal ? pal->data() : nullptr; r.off = off; r.runs = std::move(runs);
        return r;
    };
    using V = std::vector<std::string>;
    binder.draw(gl, rec(3, mvpA, u1, &palA, 100, {{0, 6, true}, {6, 3, false}}), true);
    CHECK(gl.calls == V({"program 5", "vao 9", "unit0", "tex 3", "mvp 1", "U 11", "pal 7", "cull on", "draw 100+6", "cull off", "draw 106+3"}));
    gl.calls.clear();
    binder.draw(gl, rec(3, mvpA, u2, &palA2, 200, {{0, 3, false}}), false);   // the same palette's values in another copy
    CHECK(gl.calls == V({"U 12", "draw 200+3"}));
    gl.calls.clear();
    binder.draw(gl, rec(4, mvpB, u3, &palB, 300, {{0, 3, true}}), false);
    CHECK(gl.calls == V({"tex 4", "mvp 2", "U 13", "pal 8", "cull on", "draw 300+3"}));
    gl.calls.clear();
    binder.draw(gl, rec(4, mvpB, u1, nullptr, 400, {{0, 3, true}}), true);   // after another GL user: bindings again, the culling assumed off
    CHECK(gl.calls == V({"program 5", "vao 9", "unit0", "tex 4", "U 11", "cull on", "draw 400+3"}));
}

// Across a flush's queue, a state change that keeps the bindings (blending, depth mask) breaks neither a run of GPU mesh draws nor the
// stream's own bindings; any other state change breaks both, and each kind of draw breaks the other's
TEST(gpumesh_flush_bindings_survive_blend_changes)
{
    wotm::gpumesh::FlushBindings b;
    CHECK(b.meshDraw());    // the first mesh draw binds
    CHECK(!b.meshDraw());   // the next one in the run doesn't
    b.state(true);          // a blend change
    CHECK(!b.meshDraw());
    b.state(false);         // a change that may bind something else (a uniform's program, a texture)
    CHECK(b.meshDraw());
    CHECK(b.ownDraw());     // after a mesh draw the stream binds its own again
    CHECK(!b.ownDraw());
    b.state(true);
    CHECK(!b.ownDraw());
    b.state(false);
    CHECK(b.ownDraw());
    CHECK(b.meshDraw());    // after a stream draw a mesh draw binds again
}

// The shadow silhouette's key quantizes what goes into it (positions in 1/4 unit, rotations in 1/1024): the last bits that change from
// one view's walk to the next leave it alone, a move the silhouette can show changes it (Scene::shadowKey)
TEST(shadow_key_ignores_last_bits_and_sees_real_moves)
{
    namespace sk = wotm::shadowkey;
    float m[4][4] = {{0.6f, 0.8f, 0.f, 0.f}, {-0.8f, 0.6f, 0.f, 0.f}, {0.f, 0.f, 1.f, 0.f}, {1234.3f, -567.5f, 89.f, 1.f}};
    auto keyOf = [](const float (&mm)[4][4]) { sk::Hash h; h.matrix(mm); return h.value(); };
    const uint64_t k = keyOf(m);
    float lastBits[4][4];
    std::memcpy(lastBits, m, sizeof m);
    lastBits[0][0] = std::nextafter(lastBits[0][0], 1.f);
    lastBits[3][0] = std::nextafter(lastBits[3][0], 2000.f);
    CHECK(keyOf(lastBits) == k);
    float moved[4][4];
    std::memcpy(moved, m, sizeof m);
    moved[3][1] += 0.5f;   // half a unit: two quarters
    CHECK(keyOf(moved) != k);
    float turned[4][4];
    std::memcpy(turned, m, sizeof m);
    turned[1][0] += 3.f / 1024.f;
    CHECK(keyOf(turned) != k);
    float broken[4][4];
    std::memcpy(broken, m, sizeof m);
    broken[2][2] = std::nanf("");
    CHECK(keyOf(broken) != k && keyOf(broken) == keyOf(broken));   // a NaN keys alike every time, apart from any number
    sk::Hash a, b;   // the order of the values counts
    a.mix(1); a.mix(2);
    b.mix(2); b.mix(1);
    CHECK(a.value() != b.value());
}

// The key's rounding doesn't follow the floating-point rounding mode: a mode something else on the thread changed keys
// the same values alike
TEST(shadow_key_rounds_alike_in_every_rounding_mode)
{
    namespace sk = wotm::shadowkey;
    // halves round up; the largest float under a half, and floats past 2^23 (all integers, odd ones included), stay exact
    volatile float in[] = {2.3f, -2.3f, 2.7f, -2.7f, 0.2f, -0.2f, 0.5f, -0.5f, 1.5f, -1.5f, 0.49999997f, 8388608.0f, 8388609.0f,
                           -8388609.0f, 16777215.0f};   // volatile: no rounding folded at compile time
    const int64_t want[] = {2, -2, 3, -3, 0, 0, 1, 0, 2, -1, 0, 8388608, 8388609, -8388609, 16777215};
    const int saved = std::fegetround();
    for (const int mode : {FE_TONEAREST, FE_UPWARD, FE_DOWNWARD, FE_TOWARDZERO})
    {
        std::fesetround(mode);
        for (size_t i = 0; i < std::size(want); ++i)
            CHECK(sk::quant(in[i], 1.f) == want[i]);
    }
    std::fesetround(saved);
}

// The GPU mesh path keeps a slot's triangles in object space, in the order the CPU path emits them (Scene::emitVerts), with the
// faces that cull and those that don't in separate runs, so the GPU culls exactly the sections the VU1 culls
TEST(gpumesh_pack_keeps_the_slot_triangles_in_order_with_cull_runs)
{
    namespace gm = wotm::gpumesh;
    struct V {   // the fields of wotm::Vtx the packing reads
        float x, y, z, u, v;
        uint8_t r, g, b, a;
        float w;
        uint8_t cx, cy, cz, slot, cull;
        int8_t nx, ny, nz;
        uint8_t fge;
    };
    auto tri = [](float base, uint8_t slot, uint8_t cull) {
        std::vector<V> t;
        for (int c = 0; c < 3; ++c)
            t.push_back(V{base + c, base + 10 * c, -base, 0.25f * c, 0.5f, uint8_t(c), 0x80, 0x40, 0x7F, 0.75f, 4, 8, 12, slot, cull,
                          int8_t(-c), 127, int8_t(c), uint8_t(c & 1)});
        return t;
    };
    std::vector<V> tris;
    for (const auto &[base, slot, cull] : std::vector<std::tuple<float, uint8_t, uint8_t>>{{1, 0, 1}, {2, 1, 1}, {3, 0, 1}, {4, 0, 0}, {5, 0, 1}})
        for (const V &v : tri(base, slot, cull)) tris.push_back(v);
    std::vector<gm::MVtx> out;
    std::vector<gm::Run> runs;
    gm::pack(tris, 0, true, out, runs);   // slot 0 of a multi-slot mesh: triangles 1, 3, 4 and 5
    CHECK(out.size() == 12);
    CHECK(runs.size() == 3);
    CHECK(runs.size() == 3 && runs[0].start == 0 && runs[0].n == 6 && runs[0].cull);
    CHECK(runs.size() == 3 && runs[1].start == 6 && runs[1].n == 3 && !runs[1].cull);
    CHECK(runs.size() == 3 && runs[2].start == 9 && runs[2].n == 3 && runs[2].cull);
    CHECK(out.size() == 12 && out[3].x == 3.f && out[4].y == 13.f && out[5].z == -3.f && out[9].x == 5.f);
    const gm::MVtx &m = out[1];
    CHECK(m.u == 0.25f && m.v == 0.5f && m.w == 0.75f);
    CHECK(m.r == 1 && m.g == 0x80 && m.b == 0x40 && m.a == 0x7F);
    CHECK(m.nx == -1 && m.ny == 127 && m.nz == 1 && m.fge == 1);
    CHECK(m.cx == 4 && m.cy == 8 && m.cz == 12);
    gm::pack(tris, 1, false, out, runs);   // a single-slot mesh: every triangle, whatever its slot byte
    CHECK(out.size() == 15 && runs.size() == 3);
}

// The GPU meshes' arena hands out ranges until it is full, then starts over at most once every kResetSpacing lists: content that
// does not fit at all (a stage with more unique vertices than the arena) would otherwise refill it on every frame, and between
// resets the pieces that do not fit stay on the CPU path
TEST(gpumesh_arena_allocates_and_resets_at_most_once_per_spacing)
{
    namespace gm = wotm::gpumesh;
    gm::Arena a;
    a.cap = 100;
    CHECK(a.alloc(60, 0) == 0);
    CHECK(a.alloc(30, 0) == 60);
    CHECK(a.used == 90 && !a.wantReset);
    CHECK(a.alloc(20, 1) < 0);   // does not fit: a reset is asked for (the first one is always allowed)
    CHECK(a.wantReset && a.used == 90);
    a.reset(2);
    CHECK(a.used == 0 && !a.wantReset && a.resets == 1);
    CHECK(a.alloc(100, 2) == 0);
    CHECK(a.alloc(1, 3) < 0);   // full again right after the reset: no second reset until the spacing has passed
    CHECK(!a.wantReset);
    CHECK(a.alloc(1, 2 + gm::Arena::kResetSpacing - 1) < 0 && !a.wantReset);
    CHECK(a.alloc(1, 2 + gm::Arena::kResetSpacing) < 0 && a.wantReset);
    CHECK(a.alloc(0, 5) == 100);   // an empty piece always fits
}

// The mesh vertex shader translated for WebGL2: the ES version line and precisions, no desktop version line
TEST(gpumesh_vertex_shader_translates_to_es)
{
    const std::string es = wotm_glsl::forTarget(wotm::gpumesh::vertexShader(), true);
    CHECK(es.rfind("#version 300 es\nprecision highp float;\n", 0) == 0);
    CHECK(es.find("#version 330") == std::string::npos);
    CHECK(es.find("uniform vec4 U[29]; uniform vec4 Pal[128];") != std::string::npos);
}

// The mesh and the silhouette vertex shaders skin with the one palette-skinning snippet, so a vertex lands in the same place in both
TEST(gpumesh_both_vertex_shaders_skin_with_the_shared_snippet)
{
    namespace gm = wotm::gpumesh;
    for (const std::string src : {std::string(gm::vertexShader()), std::string(gm::silhouetteVertexShader())})
    {
        CHECK(src.find(WOTM_GPUMESH_SKIN) != std::string::npos);
        CHECK(src.find("vec3 bxf(") == src.rfind("vec3 bxf("));   // declared once
        CHECK(src.find("skin() : mPos") != std::string::npos);   // and called
        const std::string es = wotm_glsl::forTarget(src.c_str(), true);   // the page's WebGL2 form
        CHECK(es.rfind("#version 300 es\n", 0) == 0 && es.find(WOTM_GPUMESH_SKIN) != std::string::npos);
    }
}

// The translated game's VU0 macro ops use raw SSE intrinsics (PS2Recomp's vu_translation_helpers.cpp): VMINI/VMAX as _mm_min_ps
// and _mm_max_ps, VFTOI as _mm_cvttps_epi32 after scaling, VITOF as _mm_cvtepi32_ps. x86 runs them natively, the browser through
// Emscripten's SSE emulation and ARM through sse2neon, included the way ps2_runtime_macros.h includes them. Their edges (+-0, NaN,
// infinities, values out of int range) must give the same bits everywhere, or the PCs desync. The expected digests are x86's.
TEST(vu_simd_edges_same_bits_on_every_machine)
{
    const uint32_t edges[] = {
        0x00000000u, 0x80000000u, 0x00000001u, 0x80000001u, 0x00800000u, 0x80800000u, 0x3F800000u, 0xBF800000u, 0x3FC00000u,
        0xBFC00000u, 0x3F000000u, 0xC0200000u, 0x4EFFFFFFu, 0x4F000000u, 0xCF000000u, 0xCF000001u, 0x4F32D05Eu, 0xCF32D05Eu,
        0x477FFF80u, 0x7F7FFFFFu, 0xFF7FFFFFu, 0x7F800000u, 0xFF800000u, 0x7FC00000u, 0xFFC00000u, 0x7F800001u, 0x7FFFFFFFu,
        0xFFFFFFFFu, 0x0000FFFFu, 0x12345678u, 0xDEADBEEFu, 0x46FFFE00u};
    const size_t n = sizeof(edges) / sizeof(edges[0]);
    auto load = [](uint32_t a, uint32_t b, uint32_t c, uint32_t d) { return _mm_castsi128_ps(_mm_set_epi32(int(d), int(c), int(b), int(a))); };
    auto mix = [](uint64_t &h, __m128 v) {   // FNV-1a over the result bits
        alignas(16) uint32_t u[4];
        _mm_store_si128(reinterpret_cast<__m128i *>(u), _mm_castps_si128(v));
        for (uint32_t w : u)
            for (int k = 0; k < 4; ++k)
                h = (h ^ ((w >> (8 * k)) & 0xFFu)) * 1099511628211ull;
    };
    uint64_t hMin = 1469598103934665603ull, hMax = hMin, hFtoi = hMin, hItof = hMin;
    for (size_t i = 0; i < n; ++i)   // every pair, in both operand orders
        for (size_t j = 0; j < n; j += 2)
        {
            const __m128 a = load(edges[i], edges[i], edges[j], edges[j + 1]);
            const __m128 b = load(edges[j], edges[j + 1], edges[i], edges[i]);
            mix(hMin, _mm_min_ps(a, b));
            mix(hMax, _mm_max_ps(a, b));
        }
    const float ftoiScales[] = {1.f, 16.f, 4096.f, 32768.f}, itofScales[] = {1.f, 1.f / 16.f, 1.f / 4096.f, 1.f / 32768.f};
    for (size_t i = 0; i < n; i += 4)
    {
        const __m128 v = load(edges[i], edges[i + 1], edges[i + 2], edges[i + 3]);
        for (float s : ftoiScales)
            mix(hFtoi, _mm_castsi128_ps(_mm_cvttps_epi32(_mm_mul_ps(v, _mm_set1_ps(s)))));
        for (float s : itofScales)
            mix(hItof, _mm_mul_ps(_mm_cvtepi32_ps(_mm_castps_si128(v)), _mm_set1_ps(s)));
    }
    CHECK(digestIs("VMINI", hMin, 0xea74e6914d9010abull));
    CHECK(digestIs("VMAX", hMax, 0xf14e6293080b6b4full));
    CHECK(digestIs("VFTOI", hFtoi, 0xed114ca969162d63ull));
    CHECK(digestIs("VITOF", hItof, 0xeb6bcbf76bcf5095ull));
}

// The orbit (and the F5 free camera) write these axes into the game camera's matrix, which then decides culling, LOD and
// particles: they must come from wotm::detmath, not the system libm, or Windows and the Mac drift apart (stage 2, frame 1003).
TEST(freecam_axes_use_deterministic_trig)
{
    int bad = 0;
    const std::vector<float> hs = sweep(5000, -7.f, 7.f), ps = sweep(5001, -1.5f, 1.5f);
    for (size_t i = 0; i < hs.size(); ++i)
    {
        WotmFreeCamPose p;
        p.heading = hs[i];
        p.pitch = ps[i + 1];
        float r[3], f[3], u[3];
        wotmFreeCamAxes(p, r, f, u);
        const float sh = dm::sinf(p.heading), ch = dm::cosf(p.heading), sp = dm::sinf(p.pitch), cp = dm::cosf(p.pitch);
        const float want[9] = {ch, -sh, 0.f, cp * sh, cp * ch, sp, -sp * sh, -sp * ch, cp};
        const float got[9] = {r[0], r[1], r[2], f[0], f[1], f[2], u[0], u[1], u[2]};
        for (int k = 0; k < 9; ++k)
            bad += bitsOf(got[k]) != bitsOf(want[k]);
    }
    CHECK(bad == 0);
}

TEST(tint_identity_and_hue)
{
    using wotm::tint::shift;
    std::vector<uint32_t> px = {0xFF0000FFu, 0x80FF0000u, 0x00808080u, 0xC0123456u};   // A B G R per byte, little endian: R | G<<8 | B<<16 | A<<24
    std::vector<uint32_t> same = px;
    shift(same, 0.f, 0.f, 0.f);
    CHECK(same == px);   // all zero is the identity, bit for bit
    std::vector<uint32_t> hue = {0xFF0000FFu};   // pure red, alpha 255
    shift(hue, 120.f, 0.f, 0.f);
    CHECK(hue[0] == 0xFF00FF00u);   // pure green, alpha kept
    std::vector<uint32_t> back = {0xFF0000FFu};
    shift(back, -240.f, 0.f, 0.f);
    CHECK(back[0] == 0xFF00FF00u);   // wraps
    std::vector<uint32_t> gray = {0x80FF0000u};   // pure blue, alpha 0x80
    shift(gray, 0.f, -100.f, 0.f);
    CHECK(gray[0] == 0x80FFFFFFu);   // saturation gone: white at the same value, alpha kept
    std::vector<uint32_t> bright = {0xFF0000C0u};
    shift(bright, 0.f, 0.f, 100.f);
    CHECK(bright[0] == 0xFF0000FFu);   // clamps at 255
    std::vector<uint32_t> dark = {0xFF0000C0u};
    shift(dark, 0.f, 0.f, -50.f);
    CHECK(dark[0] == 0xFF000060u);
    std::vector<uint32_t> turn = px;
    shift(turn, 360.f, 0.f, 0.f);
    CHECK(turn == px);   // a full turn goes through HSV and back, bit for bit
    std::vector<uint32_t> grn = {0xFF00FF80u};   // R 0x80, G 0xFF, B 0: hue 90 (green max), s 1, v 1
    shift(grn, 120.f, 0.f, 0.f);
    CHECK(grn[0] == 0xFFFF8000u);   // hue 210: R 0, G 0x80, B 0xFF
}

TEST(creator_id_from_name)
{
    using wotm::creator::idFromName;
    CHECK(idFromName("TOGERA 2") == "togera_2");
    CHECK(idFromName("  Green!! Togera  ") == "green_togera");
    CHECK(idFromName("") == "skin");
    CHECK(idFromName("---") == "skin");
    CHECK(idFromName(std::string(40, 'A')).size() == 32);
    CHECK(idFromName(std::string(31, 'a') + " bcd") == std::string(31, 'a'));
    CHECK(idFromName("2 Fast") == "skin_2_fast");   // a leading digit would read as a disc costume number in WOTM_MATCH and the lobby
    CHECK(idFromName("9" + std::string(40, 'a')).size() == 32);
}

TEST(creator_env_parse)
{
    using wotm::creator::Script;
    using wotm::creator::parseScript;
    Script s;
    std::string err;
    CHECK(parseScript("togera:1:green:120", s, err) && s.monster == 3 && s.costume == 1 && s.id == "green" && s.hue == 120.f && s.sat == 0.f && s.bright == 0.f);
    CHECK(parseScript("ultra-v:3:x", s, err) && s.monster == 4 && s.hue == 0.f);
    CHECK(parseScript("congar:0:blue:-90:50:-20", s, err) && s.sat == 50.f && s.bright == -20.f);
    CHECK(!parseScript("bogus:1:x", s, err) && err.find("monster") != std::string::npos);
    CHECK(!parseScript("togera:9:x", s, err) && err.find("costume") != std::string::npos);
    CHECK(!parseScript("togera:1", s, err));
    CHECK(!parseScript("togera:1:Bad Id", s, err) && err.find("id") != std::string::npos);
    CHECK(!parseScript("togera:1:2fast", s, err) && err.find("digit") != std::string::npos);
    CHECK(!parseScript("togera:1:x:nan", s, err) && err.find("number") != std::string::npos);
}

TEST(creator_texture_groups)
{
    using wotm::creator::TexKey;
    using wotm::creator::groupTextures;
    const auto g = groupTextures({TexKey{4, false}, TexKey{11, true}, TexKey{4, false}, TexKey{4, true}});
    CHECK(g.size() == 3);
    CHECK(g.size() == 3 && g[0] == std::vector<int>({0, 2}) && g[1] == std::vector<int>({1}) && g[2] == std::vector<int>({3}));
    CHECK(groupTextures({}).empty());
}

TEST(creator_skin_json_and_png_names)
{
    const std::string text = wotm::creator::skinJson("togera", "green", "GREEN TOGERA", 1);
    wotm::json::Value v;
    CHECK(wotm::json::parse(text, v) && v.get("monster")->s == "togera" && v.get("id")->s == "green" && v.get("name")->s == "GREEN TOGERA");
    CHECK(v.get("base")->asInt(-1) == 1 && v.get("ai")->asBool(true) == false);
    CHECK(wotm::creator::pngName(4, false) == "t0004.png");
    CHECK(wotm::creator::pngName(11, true) == "rtx_t0011.png");
}

TEST(creator_raw_alpha_round_trip)
{
    // A hiAlpha texture's PNG gets the disc's raw alpha (applyRawAlpha). Small mirrors of the formulas involved:
    // what the preview shows, the fixA lambda in Model::decodeOrig (wotm_model.hpp); what the fight reads, texmods::loadPng with
    // rawAlpha and hiAlpha (wotm_texmods.hpp: the PNG's alpha as is); what the model path reads, texmods::loadPng without rawAlpha
    // (min(255, 2a)).
    auto fixA = [](uint32_t r) { return r >= 128 ? 255u : r * 2; };
    auto fightRead = [](uint32_t a) { return a; };
    auto modelRead = [](uint32_t a) { return std::min(255u, a * 2); };
    std::vector<uint32_t> px;
    std::vector<uint8_t> raw;
    for (uint32_t r = 0; r < 256; ++r) {
        px.push_back(fixA(r) << 24 | 0x00123456u);   // the preview's pixel (tint::shift leaves alpha alone)
        raw.push_back(uint8_t(r));
    }
    CHECK(wotm::creator::applyRawAlpha(px, raw));
    bool fight = true, model = true, rgb = true;
    for (uint32_t r = 0; r < 256; ++r) {
        const uint32_t a = px[r] >> 24;
        fight &= fightRead(a) == r;          // the GS alpha the disc texture had
        model &= modelRead(a) == fixA(r);    // the selection and the preview draw what they drew before the save
        rgb &= (px[r] & 0x00FFFFFFu) == 0x00123456u;
    }
    CHECK(fight);
    CHECK(model);
    CHECK(rgb);
    std::vector<uint8_t> shortRaw(3, 0x40);
    CHECK(!wotm::creator::applyRawAlpha(px, shortRaw) && (px[200] >> 24) == 200u);   // size mismatch: untouched
}

// The creator saves into mods/Creator: a skin of the same monster and id that another mod already registered would win again at
// the next boot (the later mod in alphabetical order), so the creator asks who owns the id before writing anything
TEST(mods_skin_owner)
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "wotm_test_skinowner";
    fs::remove_all(root);
    fs::create_directories(root / "Other" / "skins" / "green");
    { std::ofstream o(root / "Other" / "skins" / "green" / "skin.json"); o << wotm::creator::skinJson("togera", "green", "GREEN", 1); }
    wotm::mods::Registry reg;
    StderrCapture err;
    reg.scan(root);
    CHECK(err.take() == "[mods] skin togera/green (\"GREEN\", Other) = costume 4 (LIZARD4); base 1, 0 png\n");
    CHECK(reg.skinOwner(3, "green") == "Other");   // Togera's green belongs to Other
    CHECK(reg.skinOwner(3, "blue").empty());       // no such skin
    CHECK(reg.skinOwner(1, "green").empty());      // the same id on another monster is another skin
    fs::remove_all(root);
}

// The mods folder when WOTM_MODS is not set: mods/ next to the ELF, else the repo's; in the browser, mods/ in the game's working
// folder (/save, the browser's private file system), so what the player makes or imports survives a reload
TEST(mods_default_dir)
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "wotm_test_modsdir";
    fs::remove_all(root);
    fs::create_directories(root / "game");
    fs::create_directories(root / "repo" / "mods");
    const std::string repo = (root / "repo").string();
#ifdef __EMSCRIPTEN__
    CHECK(wotm::mods::defaultDir(root / "game", repo.c_str()) == fs::path("mods"));
#else
    CHECK(wotm::mods::defaultDir(root / "game", repo.c_str()) == root / "repo" / "mods");   // none next to the ELF: the repo's
    CHECK(wotm::mods::defaultDir(root / "game", nullptr) == root / "game" / "mods");        // no repo either: next to the ELF
    fs::create_directories(root / "game" / "mods");
    CHECK(wotm::mods::defaultDir(root / "game", repo.c_str()) == root / "game" / "mods");   // next to the ELF wins
#endif
    fs::remove_all(root);
}

TEST(mods_add_skin_after_scan)
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "wotm_test_addskin";
    fs::remove_all(root);
    fs::create_directories(root / "Creator" / "skins" / "green");
    {
        std::ofstream o(root / "Creator" / "skins" / "green" / "skin.json");
        o << wotm::creator::skinJson("togera", "green", "GREEN TOGERA", 1);
        std::ofstream p(root / "Creator" / "skins" / "green" / "t0004.png");
        p << "not a real png";
    }
    wotm::mods::Registry reg;   // a fresh one, not get(): the singleton stays untouched
    StderrCapture err;
    reg.scan(root / "nothing_here");   // ready, empty
    CHECK(reg.ready() && reg.skins().empty());
    std::string why;
    const wotm::mods::Skin *k = reg.addSkin(root / "Creator" / "skins" / "green", why);
    CHECK(k && k->monster == 3 && k->id == "green" && k->index == 4 && k->base == 1 && k->mod == "Creator");
    CHECK(reg.skinByIndex(3, 4) == k);
    CHECK(reg.aliasOf("MON/LIZARD4.NGP") == "MON/LIZARD1.NGP");
    CHECK(reg.skinPngs().size() == 1 && reg.skinPngs()[0].stem == "LIZARD4");
    const wotm::mods::Skin *again = reg.addSkin(root / "Creator" / "skins" / "green", why);   // overwrite: same index
    CHECK(again && again->index == 4 && reg.skins().size() == 1 && reg.skinPngs().size() == 1);
    CHECK(again == k);   // overwritten in place
    // the same folder written another way is still an overwrite; the same monster/id from another folder is refused
    CHECK(reg.addSkin(root / "Creator" / "skins" / "." / "green" / "", why) == k && reg.skins().size() == 1);
    fs::create_directories(root / "Other" / "skins" / "green");
    { std::ofstream o(root / "Other" / "skins" / "green" / "skin.json"); o << wotm::creator::skinJson("togera", "green", "X", 0); }
    CHECK(!reg.addSkin(root / "Other" / "skins" / "green", why) && why.find("Creator") != std::string::npos && reg.skins().size() == 1);
    // a second skin of the same monster takes the next index; the first one stays
    fs::create_directories(root / "Creator" / "skins" / "blue");
    { std::ofstream o(root / "Creator" / "skins" / "blue" / "skin.json"); o << wotm::creator::skinJson("togera", "blue", "BLUE", 2); }
    const wotm::mods::Skin *blue = reg.addSkin(root / "Creator" / "skins" / "blue", why);
    CHECK(blue && blue->index == 5 && reg.skinByIndex(3, 4) && reg.skinByIndex(3, 4)->id == "green");
    CHECK(reg.aliasOf("MON/LIZARD5.TEX") == "MON/LIZARD2.TEX" && reg.aliasOf("MON/LIZARD4.TEX") == "MON/LIZARD1.TEX");
    fs::create_directories(root / "Creator" / "skins" / "bad");
    CHECK(!reg.addSkin(root / "Creator" / "skins" / "bad", why) && why.find("skin.json") != std::string::npos);
    // one line per skin registered (green three times: added, overwritten, the same folder written another way); refusals only
    // come back in `why`
    const std::string green = "[mods] skin togera/green (\"GREEN TOGERA\", Creator) = costume 4 (LIZARD4); base 1, 1 png\n";
    CHECK(err.take() == green + green + green + "[mods] skin togera/blue (\"BLUE\", Creator) = costume 5 (LIZARD5); base 2, 0 png\n");
    fs::remove_all(root);
}

// A custom's "files" folder (monster.json "files": true or a folder name) becomes its default costume, an implicit skin of its own
// (4 and up); a .CHR in it is served as RST/C_<ID>.CHR and its .AICs as RST/C_<ID><difficulty>.AIC
TEST(mods_custom_own_files)
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "wotm_test_ownfiles";
    auto put = [](const fs::path &p, const std::string &s) {
        fs::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary) << s;
    };
    fs::remove_all(root);
    put(root / "M" / "monsters" / "tchr" / "monster.json", R"({"id": "tchr", "base": "togera", "costume": 1, "files": true, "specialRoar": true})");
    put(root / "M" / "monsters" / "tchr" / "files" / "MINE_S.BNK", "bank");
    put(root / "M" / "monsters" / "tchr" / "files" / "GENAMB_S.BNK", "common bank");
    put(root / "M" / "monsters" / "tchr" / "files" / "ASSBOSS.CHR", "chr");
    put(root / "M" / "monsters" / "tchr" / "files" / "brain.aic", "aic any");
    put(root / "M" / "monsters" / "tchr" / "files" / "brain2.aic", "aic hard");
    put(root / "M" / "monsters" / "plain" / "monster.json", R"({"id": "plain", "base": "congar", "costume": 2})");
    put(root / "M" / "monsters" / "lost" / "monster.json", R"({"id": "lost", "base": "togera", "costume": 3, "files": "nowhere"})");
    put(root / "M" / "skins" / "green" / "skin.json", R"({"monster": "tchr", "id": "green"})");
    wotm::mods::Registry reg;
    StderrCapture err;
    reg.scan(root);
    const std::string log = err.take();

    const wotm::mods::Custom *cu = reg.custom("tchr");
    CHECK(cu && cu->diskCostume == 1 && cu->costume >= 4 && !cu->files.empty());
    const wotm::mods::Skin *own = cu ? reg.skinByIndex(cu->type, cu->costume) : nullptr;
    CHECK(own && own->own && own->custom == "tchr" && own->base == 1);
    CHECK(reg.aliasOf("MON/LIZARD" + std::to_string(cu ? cu->costume : 0) + ".NGP") == "MON/LIZARD1.NGP");
    // its skins take the disc costume as base, and its costume list is the default then the skins (the own one is not listed twice)
    const wotm::mods::Skin *green = reg.skin(3, "tchr/green");
    CHECK(green && green->base == 1 && !green->own);
    CHECK(cu && green && reg.customCostumes(*cu) == std::vector<int>({cu->costume, green->index}));
    // a skin added after boot (the creator) also takes the disc costume as base: by then the custom's costume is its own files' (4 and
    // up), which is no base
    put(root / "M" / "skins" / "blue" / "skin.json", R"({"monster": "tchr", "id": "blue"})");
    std::string why;
    const wotm::mods::Skin *blue = reg.addSkin(root / "M" / "skins" / "blue", why);
    CHECK(blue && blue->base == 1 && blue->custom == "tchr");
    err.take();
    // own reset files: .AIC with a digit for its difficulty, without one for the others
    CHECK(cu && cu->ownChr && cu->ownAic && cu->resetStem == "C_TCHR");
    const wotm::mods::File *chr = reg.find("RST/C_TCHR.CHR");
    CHECK(chr && chr->host.filename() == "ASSBOSS.CHR" && chr->mod == "M");
    const wotm::mods::File *a0 = reg.find("RST/C_TCHR0.AIC"), *a1 = reg.find("RST/C_TCHR1.AIC"), *a2 = reg.find("RST/C_TCHR2.AIC");
    CHECK(a0 && a1 && a2 && a0->host.filename() == "brain.aic" && a1->host.filename() == "brain.aic" && a2->host.filename() == "brain2.aic");
    // a .BNK is its own sound bank, one named GENAM* its own common bank; "specialRoar" read
    CHECK(cu && cu->bank.filename() == "MINE_S.BNK" && cu->ambientBank.filename() == "GENAMB_S.BNK" && cu->specialRoar);
    CHECK(log.find("[mods] monster tchr: .CHR ASSBOSS.CHR, .AIC 0 brain.aic, .AIC 1 brain.aic, .AIC 2 brain2.aic, sound bank MINE_S.BNK, "
                   "common bank GENAMB_S.BNK (RST/C_TCHR)") != std::string::npos);
    // no "files": the disc costume, no reset files
    const wotm::mods::Custom *plain = reg.custom("plain");
    CHECK(plain && plain->costume == 2 && plain->files.empty() && !plain->ownChr && !plain->ownAic && plain->bank.empty() && !plain->specialRoar && !reg.find("RST/C_PLAIN.CHR"));
    // "files" naming a missing folder: logged, the disc costume
    const wotm::mods::Custom *lost = reg.custom("lost");
    CHECK(lost && lost->costume == 3 && lost->files.empty());
    CHECK(log.find("[mods] monster M/monsters/lost: \"files\" folder not found; using disc costume 3") != std::string::npos);
    fs::remove_all(root);
}

// The game's reset file names a custom's own .CHR and .AIC replace (charreset/AiReset build them from MonsterLongNames)
// A custom's own sound bank: gSoundBanks[slot] holds its handle during one of its sound calls; a game monster of the same type called
// inside that swap sees the game's bank again; every swap puts back what it found
TEST(snd_own_bank_swaps_nest_and_restore)
{
    namespace sn = wotm::snd;
    CHECK(sn::monsterBankSlot(3) == 2 && sn::monsterBankSlot(11) == 10);   // LIZARD_S, ALIEN_S: gSoundBanks[type - 1]
    CHECK(sn::monsterBankSlot(6) == -1 && sn::monsterBankSlot(12) == -1 && sn::monsterBankSlot(0) == -1);
    CHECK(sn::monsterBankSlot(13) == 22 && sn::monsterBankSlot(14) == 24 && sn::monsterBankSlot(15) == 24);   // BANK_MECH, BANK_FINAL
    std::vector<uint8_t> ram(0x1000u, 0u);
    constexpr uint32_t kTable = 0x100u;
    auto rd32v = [](const std::vector<uint8_t> &r, uint32_t a) { uint32_t v; std::memcpy(&v, r.data() + a, 4); return v; };
    auto wr32v = [](std::vector<uint8_t> &r, uint32_t a, uint32_t v) { std::memcpy(r.data() + a, &v, 4); };
    wr32v(ram, kTable + 4 * 2, 0x10005u);   // the game's LIZARD_S
    sn::BankSwaps sw;
    sn::BankSwaps::Swap custom, game, none;
    CHECK(!sw.swap(ram.data(), kTable, 2, 0u, none));   // a game monster outside any swap: nothing to do
    CHECK(sw.swap(ram.data(), kTable, 2, 0x10001u, custom) && rd32v(ram, kTable + 8) == 0x10001u);
    CHECK(sw.swap(ram.data(), kTable, 2, 0u, game) && rd32v(ram, kTable + 8) == 0x10005u);   // inside it: the game's again
    sw.unswap(ram.data(), kTable, game);
    CHECK(rd32v(ram, kTable + 8) == 0x10001u);
    sw.unswap(ram.data(), kTable, custom);
    CHECK(rd32v(ram, kTable + 8) == 0x10005u);
    CHECK(!sw.swap(ram.data(), kTable, 2, 0u, none));   // depth back to 0
    sw.unswap(ram.data(), kTable, none);                // an empty swap puts back nothing
    CHECK(rd32v(ram, kTable + 8) == 0x10005u);
}

// The customs' own banks in the order the engine loads them (which gives their handles): by custom id, its bank then its common bank,
// at most kMaxOwnBanks; two PCs with the same mods (written to disk in any order) get the same list. The 7th and on are refused at scan.
TEST(mods_custom_own_banks_order_and_cap)
{
    namespace fs = std::filesystem;
    auto make = [](const fs::path &root, bool reverse) {
        fs::remove_all(root);
        std::vector<std::string> ids = {"a1", "b2", "c3", "d4"};
        if (reverse)
            std::reverse(ids.begin(), ids.end());
        for (const std::string &id : ids)
        {
            const fs::path d = root / "M" / "monsters" / id;
            fs::create_directories(d / "files");
            std::ofstream(d / "monster.json") << R"({"id": ")" + id + R"(", "base": "togera", "files": true})";
            std::ofstream(d / "files" / "OWN_S.BNK") << "bank";
            std::ofstream(d / "files" / "GENAMB_S.BNK") << "common";
        }
    };
    const fs::path pc1 = fs::temp_directory_path() / "wotm_test_banks1", pc2 = fs::temp_directory_path() / "wotm_test_banks2";
    make(pc1, false);
    make(pc2, true);
    wotm::mods::Registry r1, r2;
    StderrCapture err;
    r1.scan(pc1);
    const std::string log = err.take();
    r2.scan(pc2);
    err.take();
    auto list = [](const wotm::mods::Registry &r) {
        std::vector<std::string> v;
        for (const wotm::mods::OwnBank &b : r.ownBanks())
            v.push_back(b.custom->id + (b.kind == wotm::mods::OwnBank::Common ? "/common" : "/bank"));
        return v;
    };
    const std::vector<std::string> want = {"a1/bank", "a1/common", "b2/bank", "b2/common", "c3/bank", "c3/common"};
    CHECK(int(want.size()) == wotm::mods::kMaxOwnBanks);
    CHECK(list(r1) == want && list(r2) == want);
    const wotm::mods::Custom *d4 = r1.custom("d4");
    CHECK(d4 && d4->bank.empty() && d4->ambientBank.empty());
    CHECK(log.find("[mods] monster d4: sound bank OWN_S.BNK refused: room for 6 custom sound banks (c3 took the last)") != std::string::npos);
    CHECK(log.find("[mods] monster d4: common bank GENAMB_S.BNK refused: room for 6 custom sound banks (c3 took the last)") != std::string::npos);
    fs::remove_all(pc1);
    fs::remove_all(pc2);
}

// Robo-47's special on another body needs its parts copied into the custom's own .NGP (tools/ngpgraft.py: the missile 4005 -> 0x4105,
// the shock dome 0x11FF -> 0x127F); with them the special is taken, without them refused with a pointer to the tool. A .BNK named after
// Robo-47 (ROBOT_S.BNK) is the special's own bank.
TEST(mods_custom_special_with_grafted_parts)
{
    namespace fs = std::filesystem;
    CHECK(wotm::mods::specialParts(2) == std::vector<uint32_t>({4005 + 0x100, 0x11FF + 0x80}) && wotm::mods::specialParts(1).empty());
    // a monster .NGP image prelinked at 0xA00000: 1 root, a GROUP (id `top`) with one GROUP child per id
    auto ngpWith = [](uint32_t top, const std::vector<uint32_t> &kids) {
        std::vector<uint8_t> d(0x40 + 0x20 * kids.size(), 0);
        auto w32 = [&](uint32_t off, uint32_t v) { std::memcpy(d.data() + off, &v, 4); };
        w32(0, 1);
        w32(4, 0xA00010);
        w32(0x10, top << 18 | 1);
        w32(0x18, uint32_t(kids.size()));
        for (size_t k = 0; k < kids.size(); ++k)
        {
            w32(0x30 + 4 * uint32_t(k), 0xA00040 + 0x20 * uint32_t(k));
            w32(0x40 + 0x20 * uint32_t(k), kids[k] << 18 | 1);
        }
        return std::string(d.begin(), d.end());
    };
    const fs::path root = fs::temp_directory_path() / "wotm_test_grafted";
    auto put = [](const fs::path &p, const std::string &s) {
        fs::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary) << s;
    };
    fs::remove_all(root);
    put(root / "M" / "monsters" / "rob" / "monster.json", R"({"id": "rob", "base": "togera", "files": true, "special": "robo-47"})");
    put(root / "M" / "monsters" / "rob" / "files" / "LIZARD0.NGP", ngpWith(0x60, {4005 + 0x100, 0x11FF + 0x80}));
    put(root / "M" / "monsters" / "rob" / "files" / "LIZARD0.PTR", std::string(16, '\0'));
    put(root / "M" / "monsters" / "rob" / "files" / "ROBOT_S.BNK", "bank");
    put(root / "M" / "monsters" / "half" / "monster.json", R"({"id": "half", "base": "togera", "files": true, "special": "robo-47"})");
    put(root / "M" / "monsters" / "half" / "files" / "LIZARD0.NGP", ngpWith(0x60, {4005 + 0x100}));
    put(root / "M" / "monsters" / "half" / "files" / "LIZARD0.PTR", std::string(16, '\0'));
    put(root / "M" / "monsters" / "bare" / "monster.json", R"({"id": "bare", "base": "togera", "special": "robo-47"})");
    wotm::mods::Registry reg;
    StderrCapture err;
    reg.scan(root);
    const std::string log = err.take();
    const wotm::mods::Custom *rob = reg.custom("rob"), *half = reg.custom("half"), *bare = reg.custom("bare");
    CHECK(rob && rob->special == 2 && rob->specialBank.filename() == "ROBOT_S.BNK" && rob->bank.empty());
    CHECK(log.find("[mods] monster M/monsters/rob: robo-47's special with the parts in its own files") != std::string::npos);
    CHECK(half && half->special == 0 && bare && bare->special == 0);
    CHECK(log.find("[mods] monster M/monsters/half: robo-47's special uses the missile and the shock dome (weapon 4005 and SpecFxAnim "
                   "0x11FF, from ROBOT), which only its own model has (copy them into its own files: tools/ngpgraft.py); the type's stays")
          != std::string::npos);
    // a crafted .NGP whose GROUP lists itself as each of its children: each node is visited once (no fan-out^4 walk at boot). 24
    // children keep a regression to 24^4 visits, a failed check in milliseconds rather than a hang.
    {
        constexpr uint32_t kKids = 24, kNode = 0x8;
        std::vector<uint8_t> d(kNode + 0x20 + 4 * kKids, 0);   // the node, then its child pointers at node + 0x20
        auto w32 = [&](uint32_t off, uint32_t v) {
            CHECK(off + 4 <= d.size());
            if (off + 4 <= d.size())
                std::memcpy(d.data() + off, &v, 4);
        };
        w32(0, 1);
        w32(4, 0xA00000 + kNode);
        w32(kNode, 0x60u << 18 | 1);
        w32(kNode + 8, kKids);
        for (uint32_t k = 0; k < kKids; ++k)
            w32(kNode + 0x20 + 4 * k, 0xA00000 + kNode);
        put(root / "loop.NGP", std::string(d.begin(), d.end()));
        const auto t0 = std::chrono::steady_clock::now();
        const std::vector<uint32_t> ids = wotm::mods::ngpNodeIds(root / "loop.NGP");
        CHECK(ids == std::vector<uint32_t>({0x60}));
        CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(1));
    }
    std::vector<int> kinds;
    for (const wotm::mods::OwnBank &b : reg.ownBanks())
        if (b.custom == rob) kinds.push_back(int(b.kind));
    CHECK(kinds == std::vector<int>({int(wotm::mods::OwnBank::Special)}));
    fs::remove_all(root);
}

// monster.json's move rules: "special" (another type's special; refused when it needs a model only its owner's .NGP has), "rootTurn",
// "fallBlend", "landOnTouch"
// The fight hooks skip the costume lookup unless some custom uses its own files for something (usesOwnFiles); each of those things
// alone must open that gate, or a mod with only it does nothing in the fight
// monster.json's "costumeName" and "logo", skin.json's "narrator": the custom a costume belongs to (its own files' or a skin of it),
// the narration chain (skin, then custom, before the type's) and a save row's title cased like the game's names
// "fireColor"/"shotColor": a particle system created by a monster with a color is tagged with its preset and the color; the drawing
// recolors it while fx[i] still holds that preset. The recolor keeps brightness and alpha, and white stays white.
TEST(firecolor_tags_and_recolor)
{
    namespace fc = wotm::firecolor;
    CHECK(fc::togeraFire(8) && fc::togeraFire(51) && fc::togeraFire(148) && !fc::togeraFire(9) && !fc::togeraFire(0));
    const uint32_t t = fc::tag(51, 0x3A8BFFu);
    CHECK(fc::tintOf(t, 51) == (0x01000000u | 0x3A8BFFu));
    CHECK(fc::tintOf(t, 52) == 0u && fc::tintOf(0u, 51) == 0u);   // another preset in that slot now: no color
    CHECK(fc::tag(51, 0u) == 0u);
    // colors as the drawing holds them: 0xAABBGGRR
    const uint32_t green = 0x8000C800u;   // r 0, g 200, b 0, alpha 0x80
    const uint32_t blue = fc::recolor(green, 0x010000FFu);
    CHECK((blue >> 24) == 0x80u && (blue & 255) == 0u && ((blue >> 8) & 255) == 0u && ((blue >> 16) & 255) == 200u);
    CHECK(fc::recolor(0xFFFFFFFFu, 0x010000FFu) == 0xFFFFFFFFu);   // the white core stays white
    CHECK(fc::recolor(green, 0u) == green);                         // no tint
    CHECK(fc::recolor(0x40000000u, 0x01FF0000u) == 0x40000000u);   // black stays black
    // "#RRGGBB" in monster.json/skin.json
    CHECK(fc::parse("#3A8BFF") == (0x01000000u | 0x3A8BFFu) && fc::parse("3a8bff") == (0x01000000u | 0x3A8BFFu));
    CHECK(fc::parse("#12345") == 0u && fc::parse("#GG0000") == 0u && fc::parse("") == 0u);
}

// "fireColor"/"shotColor" in monster.json and skin.json: a skin's own wins, else its custom's (colorOf); an invalid one is logged
TEST(mods_fire_and_shot_colors)
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "wotm_test_colors";
    auto put = [](const fs::path &p, const std::string &s) {
        fs::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary) << s;
    };
    fs::remove_all(root);
    put(root / "M" / "monsters" / "god" / "monster.json",
        R"({"id": "god", "base": "togera", "files": true, "fireColor": "#3A8BFF", "shotColor": "#FFD23A"})");
    put(root / "M" / "monsters" / "god" / "files" / "keep.txt", "");
    put(root / "M" / "monsters" / "bad" / "monster.json", R"({"id": "bad", "base": "congar", "fireColor": "blue"})");
    put(root / "M" / "skins" / "g2000" / "skin.json", R"({"monster": "god", "id": "g2000", "fireColor": "#FF7A1E"})");
    put(root / "M" / "skins" / "g1954" / "skin.json", R"({"monster": "god", "id": "g1954"})");
    wotm::mods::Registry reg;
    StderrCapture err;
    reg.scan(root);
    const std::string log = err.take();
    const wotm::mods::Custom *god = reg.custom("god"), *bad = reg.custom("bad");
    CHECK(god && god->fireColor == (0x01000000u | 0x3A8BFFu) && god->shotColor == (0x01000000u | 0xFFD23Au));
    CHECK(bad && bad->fireColor == 0u && log.find("[mods] monster M/monsters/bad: \"fireColor\" blue is not #RRGGBB") != std::string::npos);
    const wotm::mods::Skin *g2000 = reg.skin(3, "god/g2000"), *g1954 = reg.skin(3, "god/g1954");
    CHECK(g2000 && g1954 && god);
    CHECK(reg.colorOf(3, g2000->index, &wotm::mods::Skin::fireColor, &wotm::mods::Custom::fireColor) == (0x01000000u | 0xFF7A1Eu));
    CHECK(reg.colorOf(3, g1954->index, &wotm::mods::Skin::fireColor, &wotm::mods::Custom::fireColor) == (0x01000000u | 0x3A8BFFu));
    CHECK(reg.colorOf(3, g2000->index, &wotm::mods::Skin::shotColor, &wotm::mods::Custom::shotColor) == (0x01000000u | 0xFFD23Au));
    CHECK(reg.colorOf(3, god->costume, &wotm::mods::Skin::fireColor, &wotm::mods::Custom::fireColor) == (0x01000000u | 0x3A8BFFu));
    CHECK(reg.colorOf(3, 1, &wotm::mods::Skin::fireColor, &wotm::mods::Custom::fireColor) == 0u);   // a disc costume
    fs::remove_all(root);
}

// A path a mod names in its JSON ("logo", "portrait") stays inside that mod's folder: looked up in the monster's folder, then the mod
// root; '../', an absolute path or a link out of the mod finds nothing, with a log line from the scan
// The containment test itself is lexical (no file system lookups: canonical and relative paths come out empty in the browser's OPFS
// folder, commit 7950ee80), and insideMod works on a relative mod folder (the browser's "mods/<mod>")
TEST(mods_paths_inside_lexically)
{
    namespace fs = std::filesystem;
    using wotm::mods::lexicallyInside;
    CHECK(lexicallyInside("mods/M", "mods/M/monsters/x/logo.png"));
    CHECK(lexicallyInside("mods/M", "mods/M/monsters/x/../../shared/top.png"));
    CHECK(lexicallyInside("/save/mods/M", "/save/mods/M/logo.png"));
    CHECK(!lexicallyInside("mods/M", "mods/M/../Other/theirs.png"));
    CHECK(!lexicallyInside("mods/M", "mods/M/monsters/x/../../../../outside.png"));
    CHECK(!lexicallyInside("mods/M", "mods/MM/logo.png"));   // a sibling whose name starts the same
    CHECK(!lexicallyInside("mods/M", "/etc/passwd") && !lexicallyInside("mods/M", "mods/M"));
    const fs::path cwd = fs::current_path(), root = fs::temp_directory_path() / "wotm_test_lexinside";
    fs::remove_all(root);
    fs::create_directories(root / "mods" / "M" / "monsters" / "x");
    std::ofstream(root / "mods" / "M" / "monsters" / "x" / "logo.png") << "png";
    fs::current_path(root);
    const fs::path got = wotm::mods::insideMod("mods/M", "mods/M/monsters/x", "logo.png");
    const fs::path refused = wotm::mods::insideMod("mods/M", "mods/M/monsters/x", "../../../../etc/passwd");
    fs::current_path(cwd);
    CHECK(got == fs::path("mods/M/monsters/x/logo.png") && refused.empty());
    fs::remove_all(root);
}

TEST(mods_paths_stay_inside_the_mod)
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "wotm_test_inside";
    auto put = [](const fs::path &p, const std::string &s) {
        fs::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary) << s;
    };
    fs::remove_all(root);
    const fs::path mod = root / "mods" / "M", mon = mod / "monsters" / "x";
    put(mon / "logo.png", "png");
    put(mod / "shared" / "top.png", "png");
    put(root / "mods" / "Other" / "theirs.png", "png");
    put(root / "outside.png", "png");
    using wotm::mods::insideMod;
    CHECK(insideMod(mod, mon, "logo.png") == mon / "logo.png");
    CHECK(insideMod(mod, mon, "shared/top.png") == mod / "shared" / "top.png");   // the mod root, after the monster's folder
    CHECK(insideMod(mod, mon, "../x/logo.png") == mon / "logo.png");             // '..' that stays inside is fine
    CHECK(insideMod(mod, mon, "../../../Other/theirs.png").empty());              // another mod's
    CHECK(insideMod(mod, mon, "../../../../outside.png").empty());
    CHECK(insideMod(mod, mon, (root / "outside.png").string()).empty());          // absolute
    CHECK(insideMod(mod, mon, "missing.png").empty() && insideMod(mod, mon, "").empty());
    std::error_code ec;
    fs::create_symlink(root / "outside.png", mon / "link.png", ec);
    if (!ec)   // a link out of the mod (where the file system has links)
        CHECK(insideMod(mod, mon, "link.png").empty());
    put(mon / "monster.json", R"({"id": "x", "base": "togera", "logo": "../../../../outside.png", "narrator": "../../x", "portrait": ")" +
                                  (root / "outside.png").generic_string() + R"(", "portraitTex": 6})");
    put(mod / "skins" / "s" / "skin.json", R"({"monster": "togera", "id": "s", "narrator": "..\\..\\y"})");   // narrator names: plain names only
    wotm::mods::Registry reg;
    StderrCapture err;
    reg.scan(root / "mods");
    const std::string log = err.take();
    const wotm::mods::Custom *x = reg.custom("x");
    CHECK(x && x->logo.empty() && x->portrait.empty() && x->narrator.empty());
    const wotm::mods::Skin *sk = reg.skin(3, "togera/s");
    CHECK(sk && sk->narrator.empty());
    CHECK(log.find("[mods] monster M/monsters/x: \"narrator\" ../../x may only use letters, digits, _ and -") != std::string::npos);
    CHECK(log.find("[mods] skin M/skins/s: \"narrator\" ..\\..\\y may only use letters, digits, _ and -") != std::string::npos);
    CHECK(log.find("[mods] monster M/monsters/x: \"logo\" ../../../../outside.png not found in the mod") != std::string::npos);
    CHECK(log.find("[mods] monster M/monsters/x: \"portrait\" " + (root / "outside.png").generic_string() + " not found in the mod") !=
          std::string::npos);
    fs::remove_all(root);
}

TEST(mods_custom_names_logo_narrator)
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "wotm_test_customnames";
    auto put = [](const fs::path &p, const std::string &s) {
        fs::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary) << s;
    };
    fs::remove_all(root);
    put(root / "M" / "monsters" / "god" / "monster.json",
        R"({"id": "god", "name": "GODZILLA 90S", "base": "togera", "files": true, "costumeName": "Godzilla 90s", "logo": "logo.png", "narrator": "godzilla"})");
    put(root / "M" / "monsters" / "god" / "files" / "keep.txt", "");
    put(root / "M" / "monsters" / "god" / "logo.png", "png");
    put(root / "M" / "monsters" / "nologo" / "monster.json", R"({"id": "nologo", "base": "congar", "logo": "missing.png"})");
    put(root / "M" / "skins" / "g1954" / "skin.json", R"({"monster": "god", "id": "g1954", "narrator": "Godzilla1954"})");
    put(root / "M" / "skins" / "plain" / "skin.json", R"({"monster": "togera", "id": "plain"})");
    wotm::mods::Registry reg;
    StderrCapture err;
    reg.scan(root);
    const std::string log = err.take();
    const wotm::mods::Custom *god = reg.custom("god"), *nologo = reg.custom("nologo");
    CHECK(god && god->costumeName == "Godzilla 90s" && god->logo.filename() == "logo.png");
    CHECK(nologo && nologo->logo.empty() && log.find("[mods] monster M/monsters/nologo: \"logo\" missing.png not found") != std::string::npos);
    const wotm::mods::Skin *g1954 = reg.skin(3, "god/g1954"), *plain = reg.skin(3, "togera/plain");
    CHECK(g1954 && g1954->narrator == "godzilla1954" && plain && plain->narrator.empty());
    CHECK(god && reg.customOfCostume(3, god->costume) == god);   // its own files' costume
    CHECK(g1954 && reg.customOfCostume(3, g1954->index) == god);   // a skin of it
    CHECK(plain && !reg.customOfCostume(3, plain->index) && !reg.customOfCostume(3, 1));   // a game monster's
    CHECK(wotm::mods::narratorChain(g1954, god) == std::vector<std::string>({"godzilla1954", "godzilla"}));
    CHECK(wotm::mods::narratorChain(nullptr, god) == std::vector<std::string>({"godzilla"}));
    CHECK(wotm::mods::narratorChain(plain, nullptr).empty());
    CHECK(wotm::mods::titleCase("GODZILLA 90S") == "Godzilla 90s" && wotm::mods::titleCase("goliath prime") == "Goliath Prime");
    fs::remove_all(root);
}

TEST(mods_custom_uses_own_files)
{
    using wotm::mods::Custom;
    CHECK(!wotm::mods::usesOwnFiles(Custom{}));
    auto with = [](auto set) { Custom c; set(c); return wotm::mods::usesOwnFiles(c); };
    CHECK(with([](Custom &c) { c.rootTurn[160] = {0.f, 90.f}; }));
    CHECK(with([](Custom &c) { c.fallBlend = 0; }));
    CHECK(with([](Custom &c) { c.landOnTouch = true; }));
    CHECK(with([](Custom &c) { c.special = 1; }));
    CHECK(with([](Custom &c) { c.specialRoar = true; }));
    CHECK(with([](Custom &c) { c.ownChr = true; }));
    CHECK(with([](Custom &c) { c.ownAic = true; }));
    CHECK(with([](Custom &c) { c.bank = "A_S.BNK"; }));
    CHECK(with([](Custom &c) { c.ambientBank = "GENAMB_S.BNK"; }));
    CHECK(with([](Custom &c) { c.specialBank = "ROBOT_S.BNK"; }));
    CHECK(with([](Custom &c) { c.kind = "mecha"; }));
}

// monster.json's "kind": "mecha" (the shield and laser, wotm_custom.inc) needs Jelly's base and its own files (MECHA.NGP from
// tools/mechamon.py has the shield and laser instances); any other kind, or a mecha without them, is refused with a line
TEST(mods_custom_kind_mecha)
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "wotm_test_customkind";
    auto put = [](const fs::path &p, const std::string &s) {
        fs::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary) << s;
    };
    fs::remove_all(root);
    put(root / "M" / "monsters" / "mecha" / "monster.json", R"({"id": "mecha", "base": "jelly", "files": true, "kind": "Mecha"})");
    put(root / "M" / "monsters" / "mecha" / "files" / "MECHA.NGP", "");
    put(root / "M" / "monsters" / "tmech" / "monster.json", R"({"id": "tmech", "base": "togera", "files": true, "kind": "mecha"})");
    put(root / "M" / "monsters" / "tmech" / "files" / "LIZARD0.NGP", "");
    put(root / "M" / "monsters" / "nof" / "monster.json", R"({"id": "nof", "base": "jelly", "kind": "mecha"})");
    put(root / "M" / "monsters" / "robo" / "monster.json", R"({"id": "robo", "base": "jelly", "files": true, "kind": "robot"})");
    put(root / "M" / "monsters" / "robo" / "files" / "ROBO.NGP", "");
    wotm::mods::Registry reg;
    StderrCapture err;
    reg.scan(root);
    const std::string log = err.take();
    const wotm::mods::Custom *mecha = reg.custom("mecha"), *tmech = reg.custom("tmech"), *nof = reg.custom("nof"), *robo = reg.custom("robo");
    CHECK(mecha && mecha->kind == "mecha" && wotm::mods::usesOwnFiles(*mecha));
    CHECK(tmech && tmech->kind.empty() && log.find("[mods] monster M/monsters/tmech: \"kind\" mecha needs \"base\": \"jelly\" and its own files") != std::string::npos);
    CHECK(nof && nof->kind.empty() && log.find("[mods] monster M/monsters/nof: \"kind\" mecha needs") != std::string::npos);
    CHECK(robo && robo->kind.empty() && log.find("[mods] monster M/monsters/robo: \"kind\" robot is not a kind (only \"mecha\")") != std::string::npos);
    fs::remove_all(root);
}

// The Mecha's guest block: between split4's ViewDefs and modes4's font text in the top-of-RAM page, above the stage map reserve (the
// static_asserts in wotm_mecha.hpp hold the same), one stride per Mecha and the scratch after them
TEST(mecha_guest_block)
{
    namespace mc = wotm::mecha;
    namespace gm = wotm::guestmem;
    CHECK(mc::kBlock == gm::kLayoutTop - 0xD00 && mc::kBlockEnd == gm::kLayoutTop - 0x900);
    CHECK(mc::kBlock >= gm::kQuadViewDefsEnd && mc::kBlockEnd <= gm::kFontText);
    CHECK(mc::kBlock >= wotm::stagemap::kReserve + wotm::stagemap::kReserveSize);
    CHECK(mc::handle(0, 0) == mc::kBlock && mc::handle(1, 5) == mc::kBlock + mc::kStride + 0x50);
    CHECK(mc::blend(0, 1) == mc::kBlock + 0x60 + 0x68 && mc::hurt(1) == mc::kBlock + mc::kStride + 0x130);
    CHECK(mc::sound(0) + 0xC == mc::kBlock + mc::kStride && mc::kScratch == mc::kBlock + 2 * mc::kStride);
    CHECK(mc::kScratch + mc::kScratchSize == mc::kBlockEnd);
}

// One Mecha's shield through a shot: it starts raising (the glow loop 30 frames later); a shot drops it for 240 frames (full damage,
// no laser), then it raises again; the laser's sounds start and stop with the special's state
TEST(mecha_shield_cycle)
{
    namespace mc = wotm::mecha;
    mc::Mecha s{};
    mc::start(s, 0x1000, 0x2000);
    CHECK(s.m == 0x1000 && s.ep == 0x2000 && !s.down && mc::damageScale(s) == 0.25f && mc::canFire(s));
    mc::Step st{};
    for (int i = 0; i < 29; ++i)
    {
        st = mc::step(s, false);
        CHECK(!st.glow);
    }
    st = mc::step(s, false);
    CHECK(st.glow && !st.ready);
    st = mc::step(s, true);
    CHECK(st.ready && !st.stopLaser);
    s.fired = true;
    st = mc::step(s, true);
    CHECK(!st.ready && !st.shieldDown);
    st = mc::step(s, false);
    CHECK(st.stopLaser && st.shieldDown && s.down && !s.fired && mc::damageScale(s) == 1.f && !mc::canFire(s));
    int up = -1, glow = -1;
    for (int i = 1; i <= 300 && glow < 0; ++i)
    {
        st = mc::step(s, false);
        if (st.shieldUp) up = i;
        if (st.glow) glow = i;
    }
    CHECK(up == int(mc::kShieldDownFrames) && glow == up + int(mc::kShieldRaiseFrames) && !s.down && mc::canFire(s));
    mc::step(s, true);   // a burst cut short (no frame fired) stops the sound but keeps the shield up
    st = mc::step(s, false);
    CHECK(st.stopLaser && !st.shieldDown && !s.down);
}

// The turret: straight ahead is 0.5/0.5; a quarter turn to the right of the body 0.75 in yaw; 45 degrees down 0.75 in pitch; each frame
// goes 60% of the way; outside the laser it returns to the front by 15% a frame and snaps there when close
TEST(mecha_turret)
{
    namespace mc = wotm::mecha;
    float yaw = 0.f, pitch = 0.f;
    const float ahead[3] = {0.f, 1.f, 0.f}, right[3] = {1.f, 0.f, 0.f};
    const float s2 = std::sqrt(0.5f), down[3] = {0.f, s2, -s2};
    mc::turretTarget(ahead, 0.f, yaw, pitch);
    CHECK(std::fabs(yaw - 0.5f) < 1e-6f && std::fabs(pitch - 0.5f) < 1e-6f);
    mc::turretTarget(right, 0.f, yaw, pitch);
    CHECK(std::fabs(yaw - 0.75f) < 1e-6f);
    mc::turretTarget(right, 1.5707964f, yaw, pitch);   // the body already faces +x
    CHECK(std::fabs(yaw - 0.5f) < 1e-6f);
    mc::turretTarget(down, 0.f, yaw, pitch);
    CHECK(std::fabs(pitch - 0.75f) < 1e-5f);
    mc::Mecha s{};
    s.yaw = s.pitch = 0.5f;
    mc::turretToward(s, 1.f, 0.f);
    CHECK(std::fabs(s.yaw - 0.8f) < 1e-6f && std::fabs(s.pitch - 0.2f) < 1e-6f);
    CHECK(mc::turretRelax(s) && std::fabs(s.yaw - (0.8f - 0.3f * 0.15f)) < 1e-6f);
    int n = 0;
    while (mc::turretRelax(s) && n < 1000)
        ++n;
    CHECK(n < 1000 && s.yaw == 0.5f && s.pitch == 0.5f && !mc::turretRelax(s));
}

// A player's aim during the laser (the turret camera): the angle helpers, the stick and mouse steps with that player's sensitivity
// and invert, the heading wrapped and the pitch held between its limits; leaving the special's state ends the aim
TEST(mecha_aim)
{
    namespace mc = wotm::mecha;
    CHECK(std::fabs(mc::wrapPi(3.f * mc::kPi / 2.f) + mc::kPi / 2.f) < 1e-5f && mc::wrapPi(0.5f) == 0.5f);
    float h = 0.f, p = 0.f;
    const float up45[3] = {0.f, -1.f, 1.f};   // toward -y, 45 degrees up
    mc::headingPitch(up45, h, p);
    CHECK(std::fabs(std::fabs(h) - mc::kPi) < 1e-5f && std::fabs(p - mc::kPi / 4.f) < 1e-5f);
    mc::Mecha s{};
    const float fwd[3] = {1.f, 0.f, 0.f};   // the game camera looks toward +x
    mc::aimStart(s, fwd);
    CHECK(s.aiming && std::fabs(s.aimHead - 1.5707964f) < 1e-5f && std::fabs(s.aimPitch + 0.1f) < 1e-6f);
    mc::aimStick(s, 1.f, 1.f, 1.f, -1.f);   // sensitivity 5 (1x), inverted: stick up looks down
    CHECK(std::fabs(s.aimHead - (1.5707964f + mc::kAimYawRate)) < 1e-5f && std::fabs(s.aimPitch - (-0.1f - mc::kAimPitchRate)) < 1e-6f);
    mc::aimMouse(s, 100.f, -100.f, 1.f, 1.f);   // right and up
    CHECK(std::fabs(s.aimHead - (1.5707964f + mc::kAimYawRate + 0.25f)) < 1e-5f && std::fabs(s.aimPitch - (-0.1f - mc::kAimPitchRate + 0.25f)) < 1e-5f);
    for (int i = 0; i < 400; ++i)
        mc::aimStick(s, 1.f, -1.f, 2.f, 2.f);
    CHECK(s.aimPitch == mc::kAimPitchMin && s.aimHead <= mc::kPi && s.aimHead >= -mc::kPi);
    for (int i = 0; i < 400; ++i)
        mc::aimMouse(s, 0.f, -1000.f, 2.f, 2.f);
    CHECK(s.aimPitch == mc::kAimPitchMax);
    mc::step(s, true);
    CHECK(s.aiming);
    mc::step(s, false);
    CHECK(!s.aiming);
}

// The turret camera: it eases in over 12 frames and out again (smoothstep weight, reticle in its last 40%); its eye sits above the
// mouth on the aim's side of the body, the gun's radius eased by 10% a frame; the beam's direction is the aim's
TEST(mecha_turret_camera)
{
    namespace mc = wotm::mecha;
    mc::Mecha s{};
    CHECK(mc::camWeight(s) == 0.f && mc::reticle(s) == 0.f);
    for (int i = 0; i < 12; ++i)
        mc::camStep(s, true);
    CHECK(std::fabs(s.camW - 1.f) < 1e-5f && std::fabs(mc::camWeight(s) - 1.f) < 1e-5f && std::fabs(mc::reticle(s) - 1.f) < 1e-4f);
    mc::camStep(s, true);
    CHECK(s.camW == 1.f);
    for (int i = 0; i < 6; ++i)
        mc::camStep(s, false);
    CHECK(std::fabs(mc::camWeight(s) - 0.5f) < 1e-4f && mc::reticle(s) == 0.f);
    const float body[3] = {100.f, 200.f, 0.f}, mouth[3] = {100.f, 260.f, 300.f};
    mc::gunRadius(s, body, mouth);
    CHECK(std::fabs(s.gunR - 60.f) < 1e-4f);   // the first frame takes it whole
    const float mouth2[3] = {100.f, 360.f, 300.f};
    mc::gunRadius(s, body, mouth2);
    CHECK(std::fabs(s.gunR - 70.f) < 1e-3f);   // then 10% of the way
    s.aimHead = 0.f;   // toward +y
    s.aimPitch = 0.f;
    float eye[3], dir[3];
    mc::laserEye(s, body, mouth, eye);
    CHECK(std::fabs(eye[0] - 100.f) < 1e-3f && std::fabs(eye[1] - 270.f) < 1e-3f && std::fabs(eye[2] - (300.f + mc::kCamUp)) < 1e-3f);
    s.aimHead = 1.5707964f;
    s.aimPitch = -0.5f;
    mc::aimDir(s, dir);
    CHECK(std::fabs(dir[0] - std::cos(0.5f)) < 1e-5f && std::fabs(dir[1]) < 1e-5f && std::fabs(dir[2] + std::sin(0.5f)) < 1e-5f);
}

TEST(mods_custom_move_rules)
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "wotm_test_moverules";
    auto put = [](const fs::path &p, const std::string &s) {
        fs::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary) << s;
    };
    fs::remove_all(root);
    put(root / "M" / "monsters" / "roar" / "monster.json",
        R"({"id": "roar", "base": "togera", "special": "congar", "fallBlend": 6, "landOnTouch": true,
            "rootTurn": {"160": [0, 45, 90], "300": [0, 1], "7": [5]}})");
    put(root / "M" / "monsters" / "bugs" / "monster.json", R"({"id": "bugs", "base": "togera", "special": "preytor"})");
    put(root / "M" / "monsters" / "same" / "monster.json", R"({"id": "same", "base": "congar", "special": "congar", "fallBlend": 500})");
    put(root / "M" / "monsters" / "what" / "monster.json", R"({"id": "what", "base": "togera", "special": "godzilla"})");
    wotm::mods::Registry reg;
    StderrCapture err;
    reg.scan(root);
    const std::string log = err.take();
    const wotm::mods::Custom *roar = reg.custom("roar"), *bugs = reg.custom("bugs"), *same = reg.custom("same"), *what = reg.custom("what");
    CHECK(roar && roar->special == 1 && roar->fallBlend == 6 && roar->landOnTouch);
    CHECK(roar && roar->rootTurn.size() == 1 && roar->rootTurn.count(160) && roar->rootTurn.at(160) == std::vector<float>({0.f, 45.f, 90.f}));
    CHECK(log.find("[mods] monster M/monsters/roar: \"rootTurn\" 300 ignored (an animation 1..299 with at least 2 frames)") != std::string::npos);
    CHECK(log.find("[mods] monster M/monsters/roar: \"rootTurn\" 7 ignored") != std::string::npos);
    CHECK(bugs && bugs->special == 0);   // Preytor's bugs are models of MANTIS's .NGP
    CHECK(log.find("[mods] monster M/monsters/bugs: preytor's special uses the bugs (HomingBug, from MANTIS), which only its own model has; "
                   "the type's stays") != std::string::npos);
    CHECK(same && same->special == 0 && same->fallBlend == -1 && !same->landOnTouch);   // its own type's: nothing to change; 500 out of range
    CHECK(what && what->special == 0 && log.find("\"special\" godzilla is not a monster") != std::string::npos);
    fs::remove_all(root);
}

// "rootTurn": the monster turns by the curve's change between the animation's percent now and on the previous frame; a restart starts
// again from the first frame, a stop forgets the animation; the memory is one fixed row per slot (it goes in every rollback snapshot)
TEST(custom_moves_root_turn)
{
    namespace cm = wotm::custommoves;
    const std::vector<float> curve = {0.f, 30.f, 90.f};   // 0..90 degrees over the clip, 30 at its middle
    CHECK(cm::turnAt(curve, 0.f) == 0.f && cm::turnAt(curve, 0.5f) == 30.f && cm::turnAt(curve, 1.f) == 90.f);
    CHECK(cm::turnAt(curve, 0.25f) == 15.f && cm::turnAt(curve, 2.f) == 90.f && cm::turnAt(curve, -1.f) == 0.f);
    cm::TurnRow row{};
    CHECK(cm::turnStep(row, 160, true, 0.25f, curve) == 15.f);   // first frame seen: from the clip's start
    CHECK(cm::turnStep(row, 160, true, 0.5f, curve) == 15.f);
    CHECK(cm::turnStep(row, 160, true, 0.25f, curve) == 15.f);   // went back: restarted, from the start again
    CHECK(cm::turnStep(row, 160, false, 0.f, curve) == 0.f);     // stopped: forgotten
    CHECK(cm::turnStep(row, 160, true, 0.5f, curve) == 30.f);
    for (int id = 1; id <= cm::kTurnAnims; ++id)                 // a full row: one more animation turns nothing
        cm::turnStep(row, 200 + id, true, 0.5f, curve);
    CHECK(cm::turnStep(row, 299, true, 0.5f, curve) == 0.f);
    static_assert(std::is_trivially_copyable_v<cm::Moves> && sizeof(cm::Moves::turn) / sizeof(cm::TurnRow) == wotm::bigfight::kMaxSlots,
                  "a row per past-16 slot, saved as plain bytes");
}

// "fallBlend" fades the jump's rise layer over N frames from the peak (sub 6 and 8); "landOnTouch" hides the landing layer in the air
// (sub 8) and shows it whole on touchdown (sub 9), only while the jump is still the monster's state
TEST(custom_moves_jump_layers)
{
    namespace cm = wotm::custommoves;
    cm::FallFade f{};
    auto step = [&](uint32_t sub, float rise, int fallBlend, bool landOnTouch, bool still) {
        return cm::jumpStep(f, 0x500000u, sub, rise, fallBlend, landOnTouch, still);
    };
    cm::JumpOut o = step(4, 0.8f, 4, false, true);   // rising: the game's weights
    CHECK(!o.setRise && !o.setLand);
    o = step(6, 0.8f, 4, false, true);   // peak: 0.8 fades by a quarter a frame
    CHECK(o.setRise && o.rise == 0.6f && o.fallStarted);
    o = step(6, 0.9f, 4, false, true);   // never above the fade, whatever the game wrote
    CHECK(o.setRise && std::fabs(o.rise - 0.4f) < 1e-6f && !o.fallStarted);
    o = step(8, 0.1f, 4, false, true);   // the game's lower weight stays
    CHECK(!o.setRise);
    o = step(8, 0.9f, 0, true, true);    // fallBlend 0 cuts; landOnTouch hides the landing layer in the air
    CHECK(o.setRise && o.rise == 0.f && o.setLand && o.land == 0.f);
    o = step(9, 0.f, 0, true, true);     // touchdown from the air: shown whole
    CHECK(o.setLand && o.land == 1.f && o.landed);
    o = step(10, 0.f, 0, true, true);    // out of the jump: the row is free again
    CHECK(!o.setRise && !o.setLand && f.state == 0u);
    step(8, 0.f, -1, true, true);
    o = step(9, 0.f, -1, true, false);   // already Run in the same frame: not shown again (it would stay forever)
    CHECK(!o.setLand);
}

TEST(mods_custom_reset_names)
{
    CHECK(wotm::mods::ownAicName("rst/lizard1.aic", "C_TCHR") == "rst/C_TCHR1.aic");
    CHECK(wotm::mods::ownAicName("cen/lizard2.aic", "C_TCHR") == "rst/C_TCHR2.aic");   // adventure: the custom has no per-stage .AIC
    CHECK(wotm::mods::ownAicName("rst/lizard.aic", "C_TCHR").empty());
    CHECK(wotm::mods::ownAicName("rst/lizard7.aic", "C_TCHR").empty());
    CHECK(wotm::mods::ownAicName("x", "C_TCHR").empty());
    CHECK(wotm::mods::costumeOfFile("LIZARD12") == 12 && wotm::mods::costumeOfFile("LIZARD1") == 1);
    CHECK(wotm::mods::costumeOfFile("LIZARD") == -1 && wotm::mods::costumeOfFile("") == -1);
}

// Saved maps (mods/<mod>/stages/<id>/stage.json): listed by Registry::stages(), never in the disc override list; a bad one is
// logged with its reason; the same id in a later mod loses to the first one
const char *const kStageJson =
    R"({"name": "DOWNTOWN MESS", "base": "CENTRAL", "baseHash": "0123456789abcdef", "edits": [{"node": "0x100", "remove": true}, {"node": "0x200", "turn": 90}]})";
// levels/<STAGE>.json are level patches, read by path at the stage's load: never disc files, so they take no fake sector range (the
// ranges are guest state, and the browser's scan finds no files: a native-only entry would shift every range after it)
// A mod's files are found by their path inside the mod, worked out from the names alone (fs::relative looks the files up, and in the
// browser's OPFS folder it gives "": every disc override was dropped there). A linked file inside a mod is skipped with a line, in the
// disc overrides and in a custom stage's folder, as the logo and portrait paths refuse links
TEST(mods_scan_paths_by_name_and_skips_links)
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "wotm_test_scanlinks", outside = fs::temp_directory_path() / "wotm_test_scanlinks_out";
    auto put = [](const fs::path &p, const std::string &s) {
        fs::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary) << s;
    };
    fs::remove_all(root);
    fs::remove_all(outside);
    put(root / "A" / "SHELL" / "shell_t0140.png", "P");
    put(outside / "secret.png", "S");
    put(root / "A" / "stages" / "good1" / "stage.json", R"({"base": "CENTRAL"})");
    put(root / "A" / "stages" / "good1" / "a.png", "A");
    fs::create_symlink(outside / "secret.png", root / "A" / "SHELL" / "shell_t0141.png");
    fs::create_symlink(outside / "secret.png", root / "A" / "stages" / "good1" / "b.png");
    wotm::mods::Registry reg;
    StderrCapture err;
    reg.scan(root);
    const std::string log = err.take();
    CHECK(reg.textures().count("SHELL/SHELL_T0140.PNG") && reg.textures().size() == 1 && reg.count() == 0);
    CHECK(log.find("[mods] A/SHELL/SHELL_T0141.PNG ignored: a link") != std::string::npos);
    CHECK(reg.customStageById("good1") && reg.stagePngs().size() == 1);
    if (reg.stagePngs().size() == 1)
        CHECK(reg.stagePngs()[0].rel == "stages/good1/a.png");
    bool noted = false;
    for (const std::string &l : reg.stageLog())
        noted = noted || (l.find("good1") != std::string::npos && l.find("b.png ignored: a link") != std::string::npos);
    CHECK(noted);
    fs::remove_all(root);
    fs::remove_all(outside);
}

TEST(mods_scan_leaves_level_patches_out)
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "wotm_test_levels";
    auto put = [](const fs::path &p, const std::string &s) {
        fs::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary) << s;
    };
    fs::remove_all(root);
    put(root / "A" / "levels" / "CENTRAL.json", "{\"objects\": []}");
    put(root / "A" / "props" / "BOX" / "prop.json", "{\"format\": 1}");
    put(root / "A" / "MON" / "LIZARD1.TEX", "tex");
    wotm::mods::Registry reg;
    StderrCapture err;
    reg.scan(root);
    err.take();
    CHECK(reg.find("LEVELS/CENTRAL.JSON") == nullptr && reg.find("PROPS/BOX/PROP.JSON") == nullptr && reg.count() == 1);
    const wotm::mods::File *tex = reg.find("MON/LIZARD1.TEX");
    CHECK(tex && tex->lsn == wotm::mods::Registry::kFirstLsn);
    fs::remove_all(root);
}

TEST(mods_scan_stages)
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "wotm_test_stages";
    auto put = [](const fs::path &p, const std::string &s) {
        fs::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary) << s;
    };
    fs::remove_all(root);
    put(root / "A" / "stages" / "m1" / "stage.json", kStageJson);
    put(root / "A" / "stages" / "m1" / "photo.png", "not a real png");
    put(root / "A" / "stages" / "bad" / "stage.json", R"({"name": "X", "base": "CENTRAL", "edits": []})");
    put(root / "A" / "stages" / "9lives" / "stage.json", kStageJson);   // id must start with a letter
    put(root / "A" / "stages" / "abcdefghijklmnopq" / "stage.json", kStageJson);   // 17 chars: too long
    put(root / "B" / "Stages" / "M1" / "stage.json", R"({"name": "LOSER", "base": "CENTRAL", "baseHash": "0123456789abcdef", "edits": []})");
    put(root / "C" / "Stages" / "M2" / "stage.json", kStageJson);   // mixed case: lists as m2
    put(root / "A" / "stages" / "m3" / "stage.json",
        R"({"name": "COPY TOWN", "base": "CENTRAL", "baseHash": "0123456789abcdef", "edits": [{"copy": "0x100", "at": [1, 2, 3]},
            {"node": "0x200", "turn": 90}, {"addpowerup": 1, "from": [0, 0, 0], "at": [1, 1, 1]}, {"copy": "0x100", "at": [4, 5, 6], "turn": 45}]})");
    put(root / "A" / "MON" / "LIZARD1.TEX", "tex");   // a real override, so the file list is not empty
    wotm::mods::Registry reg;
    StderrCapture err;
    reg.scan(root);
    const std::string printed = err.take();
    std::string stageLines;   // the [stages] lines also go to the log, nothing else
    for (const std::string &l : reg.stageLog())
        stageLines += l + "\n";
    CHECK(!stageLines.empty() && printed == stageLines);
    const std::vector<wotm::mods::Stage> st = reg.stages();
    CHECK(st.size() == 3);
    if (st.size() == 3)
    {
        CHECK(st[1].map.id == "m2" && st[1].mod == "C");
        CHECK(st[0].map.id == "m1" && st[0].map.name == "DOWNTOWN MESS" && st[0].map.base == "CENTRAL" && st[0].map.edits.size() == 2);
        CHECK(fs::equivalent(st[0].map.dir, root / "A" / "stages" / "m1") && st[0].mod == "A");
        CHECK(!st[0].photo.empty() && st[0].photo.filename() == "photo.png");
    }
    auto logged = [&](const std::string &a, const std::string &b) {
        for (const std::string &l : reg.stageLog())
            if (l.find(a) != std::string::npos && l.find(b) != std::string::npos) return true;
        return false;
    };
    CHECK(logged("A/stages/bad ignored", "baseHash"));
    CHECK(logged("A/stages/9lives ignored", "start with a letter"));
    CHECK(logged("A/stages/abcdefghijklmnopq ignored", "up to 16"));
    CHECK(logged("map m1: A beats B", ""));
    CHECK(logged("[stages] map m1 (\"DOWNTOWN MESS\", A): base CENTRAL, 2 edits", ""));
    CHECK(logged("[stages] map m3 (\"COPY TOWN\", A): base CENTRAL, 1 edits, 2 copies, 1 new power-up places", ""));
    CHECK(!logged("[stages] map m1 (", "copies"));
    CHECK(reg.files().count("MON/LIZARD1.TEX") == 1);
    bool stagesInFiles = false;
    for (const auto &[rel, f] : reg.files())
        if (rel.rfind("STAGES/", 0) == 0) stagesInFiles = true;
    CHECK(!stagesInFiles);
    fs::remove_all(root);
}

// Strict schema dispatch in mods/<mod>/stages/<id>/stage.json: legacy map-creator maps (baseHash/edits), upstream custom stages
// (id/name/base/narrator/random -> slots 18..23, disc aliases, PTS/RST overrides, PNGs), and refusal of mixed or unknown schemas
TEST(mods_scan_stages_schema_dispatch)
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "wotm_test_stage_dispatch";
    auto put = [](const fs::path &p, const std::string &s) {
        fs::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary) << s;
    };
    fs::remove_all(root);
    // 1. Legacy map-creator map
    put(root / "A" / "stages" / "legmap" / "stage.json", kStageJson);
    // 2. Upstream custom stage with own .SPT, .MRS, texture PNG and photo.png, plus a base-stage mod override that discAlias must ignore
    put(root / "A" / "LVL" / "CENTRAL.NGP", "modded-central");
    put(root / "A" / "stages" / "mycity" / "stage.json",
        R"({"id": "mycity", "name": "MY CITY", "base": "CENTRAL", "narrator": "midtown", "random": false})");
    put(root / "A" / "stages" / "mycity" / "MYCITY.SPT", "spt-data");
    put(root / "A" / "stages" / "mycity" / "MYCITY.MRS", "mrs-data");
    put(root / "A" / "stages" / "mycity" / "mycity_t0001.png", "png");
    put(root / "A" / "stages" / "mycity" / "photo.png", "photo");
    // 3. Mixed schema (both legacy baseHash/edits and upstream id/random): refused
    put(root / "A" / "stages" / "mixed" / "stage.json",
        R"({"id": "mixed", "name": "MIX", "base": "CENTRAL", "baseHash": "0123456789abcdef", "edits": [], "random": true})");
    // 4. Unknown key in custom-stage-like file: refused
    put(root / "A" / "stages" / "unkkey" / "stage.json",
        R"({"id": "unkkey", "base": "CENTRAL", "bogus": 42})");
    // 5. Empty / unknown object with neither legacy keys nor base: refused
    put(root / "A" / "stages" / "empty" / "stage.json", R"({"name": "ONLY NAME"})");
    wotm::mods::Registry reg;
    StderrCapture err;
    reg.scan(root);
    err.take();
    auto logged = [&](const std::string &a, const std::string &b) {
        for (const std::string &l : reg.stageLog())
            if (l.find(a) != std::string::npos && l.find(b) != std::string::npos) return true;
        return false;
    };
    CHECK(reg.stages().size() == 1 && reg.stages()[0].map.id == "legmap");
    CHECK(reg.customStages().size() == 1);
    if (reg.customStages().size() == 1)
    {
        const wotm::mods::CustomStage &cs = reg.customStages()[0];
        CHECK(cs.id == "mycity" && cs.name == "MY CITY" && cs.base && cs.base->level == 1 && cs.slot == 18);
        CHECK(cs.narrator == "midtown" && !cs.random && cs.photo.filename() == "photo.png");
        CHECK(reg.customStageBySlot(18) == &cs && reg.customStageById("MYCITY") == &cs);
    }
    // discAlias: LVL/MYCITY.NGP aliases LVL/CENTRAL.NGP from disc only (served() returns nullptr even though mod A overrides LVL/CENTRAL.NGP)
    CHECK(reg.aliasOf("LVL/MYCITY.NGP") == "LVL/CENTRAL.NGP" && reg.discAlias("LVL/MYCITY.NGP") && reg.served("LVL/MYCITY.NGP") == nullptr);
    CHECK(reg.served("LVL/CENTRAL.NGP") != nullptr);
    // own PTS/MYCITY.SPT and RST/MYCITY.MRS are served from m_files with LSNs assigned
    const wotm::mods::File *spt = reg.served("PTS/MYCITY.SPT"), *mrs = reg.served("RST/MYCITY.MRS");
    CHECK(spt && spt->lsn >= wotm::mods::Registry::kFirstLsn && mrs && mrs->lsn >= wotm::mods::Registry::kFirstLsn);
    CHECK(reg.aliasOf("PTS/MYCITY.PUP") == "PTS/CENTRAL.PUP" && reg.discAlias("PTS/MYCITY.PUP"));
    // photo.png is not in stagePngs; mycity_t0001.png is
    const std::vector<wotm::mods::SkinPng> sp = reg.stagePngs();
    CHECK(sp.size() == 1 && sp[0].stem == "MYCITY" && sp[0].host.filename() == "mycity_t0001.png");
    // strict refusals logged with file name and reason
    CHECK(logged("A/stages/mixed ignored", "mixes legacy map keys"));
    CHECK(logged("A/stages/unkkey ignored", "unknown key \"bogus\""));
    CHECK(logged("A/stages/empty ignored", "neither legacy map keys"));
    fs::remove_all(root);
}

// Custom stage validation: reserved ids, invalid base, duplicate mod override, 6-slot cap (18..23), fixedCap, and wotm_stages::activate/restore
TEST(mods_custom_stages_rules_and_activate)
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "wotm_test_custom_rules";
    auto put = [](const fs::path &p, const std::string &s) {
        fs::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary) << s;
    };
    fs::remove_all(root);
    put(root / "A" / "stages" / "central" / "stage.json", R"({"base": "CENTRAL"})");   // reserved stock stage name
    put(root / "A" / "stages" / "lizard1" / "stage.json", R"({"base": "CENTRAL"})");   // reserved monster file name
    put(root / "A" / "stages" / "badbase" / "stage.json", R"({"base": "TOKYO"})");     // scripted stage not in kStageBases
    put(root / "A" / "stages" / "dup" / "stage.json", R"({"name": "OLD", "base": "CENTRAL"})");
    put(root / "B" / "stages" / "dup" / "stage.json", R"({"name": "NEW", "base": "VEGAS"})");
    for (int i = 1; i <= 6; ++i)   // plus "dup" = 7 total -> 7th exceeds 6-slot cap (18..23)
        put(root / "C" / "stages" / ("s" + std::to_string(i)) / "stage.json", R"({"base": "METRO"})");
    wotm::mods::Registry reg;
    StderrCapture err;
    reg.scan(root);
    err.take();
    auto logged = [&](const std::string &a, const std::string &b) {
        for (const std::string &l : reg.stageLog())
            if (l.find(a) != std::string::npos && l.find(b) != std::string::npos) return true;
        return false;
    };
    CHECK(reg.customStages().size() == 6);
    CHECK(logged("A/stages/central ignored", "stock stage file name"));
    CHECK(logged("A/stages/lizard1 ignored", "monster file name"));
    CHECK(logged("A/stages/badbase ignored", "\"base\" must be"));
    CHECK(logged("custom stage dup: B beats A", ""));
    CHECK(logged("room for 6 custom stages at most", ""));
    const wotm::mods::CustomStage *dup = reg.customStageById("dup");
    CHECK(dup && dup->name == "NEW" && dup->base->level == 2 && dup->slot == 18 && dup->random);
    // fixedCap: PTS 0x4000, RST / .AIC 0xC000, others 0
    CHECK(wotm::mods::fixedCap("PTS/MYCITY.SPT") == 0x4000u);
    CHECK(wotm::mods::fixedCap("RST/MYCITY.MRS") == 0xC000u);
    CHECK(wotm::mods::fixedCap("LVL/CENTRAL.AIC") == 0xC000u);
    CHECK(wotm::mods::fixedCap("LVL/CENTRAL.NGP") == 0u);
    // wotm_stages::activate & restore swap GameLevelNames[base] and m_levelNum and restore byte-for-byte
    std::vector<uint8_t> ram(32u << 20);
    const uint32_t nameOff = (wotm_stages::kNames + 10u * 2u) & 0x1FFFFFFu;
    std::memcpy(ram.data() + nameOff, "vegas\0\0\0\0\0", 10);
    const uint32_t slot = 18;
    std::memcpy(ram.data() + (wotm_stages::kLevelNum & 0x1FFFFFFu), &slot, 4);
    wotm_stages::g_saved[2] = false;
    CHECK(wotm_stages::activate(ram.data(), dup) == dup);
    CHECK(wotm_stages::levelNum(ram.data()) == 2u && std::strcmp(reinterpret_cast<const char *>(ram.data() + nameOff), "dup") == 0);
    CHECK(wotm_stages::g_active == dup);
    wotm_stages::restore(ram.data());
    CHECK(std::strcmp(reinterpret_cast<const char *>(ram.data() + nameOff), "vegas") == 0 && wotm_stages::g_active == nullptr);
    fs::remove_all(root);
}

TEST(mods_custom_stages_deterministic_scan_and_guards)
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "wotm_test_custom_det";
    auto put = [](const fs::path &p, const std::string &s) {
        fs::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary) << s;
    };
    fs::remove_all(root);
    // Duplicate .SPT candidates in one custom stage folder must refuse the stage (prevents online FS-order desync)
    put(root / "A" / "stages" / "dupspt" / "stage.json", R"({"base": "CENTRAL"})");
    put(root / "A" / "stages" / "dupspt" / "dupspt.spt", "SPT1");
    put(root / "A" / "stages" / "dupspt" / "old" / "backup.spt", "SPT2");
    // Duplicate photo.png candidates must also refuse the stage
    put(root / "A" / "stages" / "dupphoto" / "stage.json", R"({"base": "CENTRAL"})");
    put(root / "A" / "stages" / "dupphoto" / "photo.png", "PNG1");
    put(root / "A" / "stages" / "dupphoto" / "sub" / "photo.png", "PNG2");
    // Hostile narrator path traversal must be refused
    put(root / "A" / "stages" / "badnarr" / "stage.json", R"({"base": "CENTRAL", "narrator": "../../evil"})");
    // Valid custom stage: sorted PNGs, valid narrator, and stage folder .SPT replacing a root PTS/<ID>.SPT override
    put(root / "A" / "PTS" / "GOOD1.SPT", "ROOT_SPT");
    put(root / "A" / "stages" / "good1" / "stage.json", R"({"base": "CENTRAL", "narrator": "My_Voice-1", "random": false})");
    put(root / "A" / "stages" / "good1" / "GOOD1.SPT", "STAGE_SPT");
    put(root / "A" / "stages" / "good1" / "z.png", "Z");
    put(root / "A" / "stages" / "good1" / "a.png", "A");
    put(root / "A" / "stages" / "good1" / "sub" / "b.png", "B");

    wotm::mods::Registry reg;
    StderrCapture err;
    reg.scan(root);
    err.take();
    auto logged = [&](const std::string &a, const std::string &b) {
        for (const std::string &l : reg.stageLog())
            if (l.find(a) != std::string::npos && l.find(b) != std::string::npos) return true;
        return false;
    };
    CHECK(!reg.customStageById("dupspt"));
    CHECK(logged("dupspt", "multiple .SPT"));
    CHECK(!reg.customStageById("dupphoto"));
    CHECK(logged("dupphoto", "multiple photo.png"));
    CHECK(!reg.customStageById("badnarr"));
    CHECK(logged("A/stages/badnarr ignored", "narrator"));
    const wotm::mods::CustomStage *good = reg.customStageById("good1");
    CHECK(good && good->narrator == "my_voice-1" && !good->random);
    CHECK(logged("custom stage good1", "replaces"));
    // PNGs collected in deterministic sorted relative-path order: a.png, sub/b.png, z.png
    CHECK(reg.stagePngs().size() == 3);
    if (reg.stagePngs().size() == 3)
    {
        CHECK(reg.stagePngs()[0].rel == "stages/good1/a.png");
        CHECK(reg.stagePngs()[1].rel == "stages/good1/sub/b.png");
        CHECK(reg.stagePngs()[2].rel == "stages/good1/z.png");
    }
    fs::remove_all(root);
}

// The network match's mod digest covers stage.json: a changed byte changes it
TEST(mods_digest_includes_stages)
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "wotm_test_stage_digest";
    auto put = [](const fs::path &p, const std::string &s) {
        fs::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary) << s;
    };
    fs::remove_all(root);
    std::string text = kStageJson;
    put(root / "A" / "stages" / "m1" / "stage.json", text);
    const uint64_t before = wotm::mods::digest(root);
    CHECK(before != 0);
    text[text.find("0x200") + 4] = '4';   // node 0x200 -> 0x204
    put(root / "A" / "stages" / "m1" / "stage.json", text);
    CHECK(wotm::mods::digest(root) != before);
    fs::remove_all(root);
}

TEST(json_numbers_keep_fractions)
{
    wotm::json::Value v;
    CHECK(wotm::json::parse("[1.5, -0.25, 3, 1e3, 2.5E-2, 0.1, 120.0]", v) && v.arr.size() == 7);
    if (v.arr.size() == 7)
    {
        CHECK(v.arr[0].asNum() == 1.5 && v.arr[0].i == 1);   // integer readers still see the truncated value
        CHECK(v.arr[1].asNum() == -0.25 && v.arr[2].asNum() == 3.0 && !v.arr[2].frac);
        CHECK(v.arr[3].asNum() == 1000.0 && v.arr[4].asNum() == 0.025 && v.arr[5].asNum() == 0.1);
        CHECK(v.arr[6].frac && v.arr[6].asNum() == 120.0);
    }
    CHECK(wotm::json::dump(wotm::json::Value::number(0.1)) == "0.1\n");
    CHECK(wotm::json::dump(wotm::json::Value::number(2.0)) == "2.0\n");
    CHECK(wotm::json::dump(wotm::json::Value::number(-1234.5)) == "-1234.5\n");
    // plain decimal while the exponent is small, whole numbers keep ".0" (stage_map.py writes 120.0), -0 stays -0
    CHECK(wotm::json::dump(wotm::json::Value::number(120.0)) == "120.0\n");
    CHECK(wotm::json::dump(wotm::json::Value::number(-40.0)) == "-40.0\n");
    CHECK(wotm::json::dump(wotm::json::Value::number(10.0)) == "10.0\n");
    CHECK(wotm::json::dump(wotm::json::Value::number(1234567.0)) == "1234567.0\n");
    CHECK(wotm::json::dump(wotm::json::Value::number(0.00001)) == "0.00001\n");
    CHECK(wotm::json::dump(wotm::json::Value::number(1e-7)) == "1e-07\n");
    CHECK(wotm::json::dump(wotm::json::Value::number(-0.0)) == "-0.0\n");
    CHECK(wotm::json::parse("-0.0", v) && v.asNum() == 0.0 && std::signbit(v.asNum()));
    CHECK(!wotm::json::parse("1.", v) && !wotm::json::parse("1e", v));
    // an integer past int64 reads as a number with its real value (never a wrapped integer); int64's own limits stay integers
    CHECK(wotm::json::parse("100000000000000000000", v) && v.frac && v.asNum() == 1e20);
    CHECK(wotm::json::parse("-100000000000000000000", v) && v.frac && v.asNum() == -1e20);
    CHECK(wotm::json::parse("9223372036854775807", v) && !v.frac && v.i == INT64_MAX);
    CHECK(wotm::json::parse("-9223372036854775807", v) && !v.frac && v.i == -INT64_MAX);
}

namespace
{
    namespace sm = wotm::stagemap;

    // Synthetic stage image for the stagemap tests: the header (root count + roots) at kBase, nodes 16-aligned after it, and a
    // separate buffer mapped at the reserve. Layouts as include/hieri_types.h.
    struct Img
    {
        std::vector<uint8_t> img, res;
        uint32_t top = sm::kBase + 0x100;
        explicit Img(uint32_t imgSize = 0x8000, uint32_t resSize = 0x400) : img(imgSize), res(resSize) {}

        uint8_t *at(uint32_t a) { return a >= sm::kReserve ? &res[a - sm::kReserve] : &img[a - sm::kBase]; }
        void w32(uint32_t a, uint32_t v) { std::memcpy(at(a), &v, 4); }
        void w16(uint32_t a, uint16_t v) { std::memcpy(at(a), &v, 2); }
        void wf(uint32_t a, float v) { std::memcpy(at(a), &v, 4); }
        uint32_t r32(uint32_t a) { uint32_t v; std::memcpy(&v, at(a), 4); return v; }
        uint16_t r16(uint32_t a) { uint16_t v; std::memcpy(&v, at(a), 2); return v; }
        float rf(uint32_t a) { float v; std::memcpy(&v, at(a), 4); return v; }

        uint32_t alloc(uint32_t size)
        {
            const uint32_t a = top;
            top += (size + 15) & ~15u;
            return a;
        }
        uint32_t node(uint32_t op, uint32_t size, uint32_t id1 = 0)
        {
            const uint32_t a = alloc(size);
            w32(a, id1 << 18 | op);
            return a;
        }
        void kids(uint32_t a, const std::vector<uint32_t> &ks)
        {
            for (size_t i = 0; i < ks.size(); ++i)
                w32(a + 4 * uint32_t(i), ks[i]);
        }
        void sphere(uint32_t a, float x, float y, float z, float r)
        {
            wf(a + 0xC, r * r), wf(a + 0x10, x), wf(a + 0x14, y), wf(a + 0x18, z), wf(a + 0x1C, r);
        }
        uint32_t object(uint32_t id1 = 0, float x = 0, float y = 0, float z = 0, float r = 10)
        {
            const uint32_t a = node(0, 0x20, id1);
            sphere(a, x, y, z, r);
            wf(a + 8, r * r);   // an OBJECT keeps radiusSqrd at +8
            wf(a + 0xC, 0);
            return a;
        }
        // an OBJECT at its full size (0xA0) whose animation channels (+0x30..+0x3C) are all -1: it reads none
        uint32_t stillObject(float x = 0, float y = 0, float z = 0, float r = 10)
        {
            const uint32_t a = node(0, 0xA0);
            sphere(a, x, y, z, r);
            wf(a + 8, r * r);
            wf(a + 0xC, 0);
            for (uint32_t k = 0; k < 7; ++k)
                w16(a + 0x30 + 2 * k, 0xFFFF);
            return a;
        }
        uint32_t polycoll() { return node(42, 0x10); }
        // INTERACTIVE_STATE: child +0xC
        uint32_t istate(uint32_t child, uint32_t id1 = 0)
        {
            const uint32_t a = node(39, 0x10, id1);
            w32(a + 0xC, child);
            return a;
        }
        // PARTICLE_EMITTER (0xB0 bytes, no children)
        uint32_t emitter(uint32_t id1 = 0) { return node(22, 0xB0, id1); }
        // SWITCH: numKids u8 +0xB, child[] +0xC
        uint32_t switchNode(const std::vector<uint32_t> &ks)
        {
            const uint32_t a = node(6, 0xC + 4 * uint32_t(ks.size()));
            *at(a + 0xB) = uint8_t(ks.size());
            kids(a + 0xC, ks);
            return a;
        }
        // actions (ActHead: type u16 at +0)
        uint32_t act(uint16_t type, uint32_t size)
        {
            const uint32_t a = alloc(size);
            w32(a, type);
            return a;
        }
        // ACT_DEBRIS {numChunks +8, chunks[] +0x10 of 0x30}; a chunk's pickup type is bits 5..9 of its u16 at +0xE (kind 1 in
        // bits 0..2, damage 3 in bits 10..15 around it, so the field is read alone)
        uint32_t debris(const std::vector<uint32_t> &pickupTypes)
        {
            const uint32_t a = act(sm::kActDebris, 0x10 + 0x30 * uint32_t(pickupTypes.size()));
            w32(a + 8, uint32_t(pickupTypes.size()));
            for (size_t i = 0; i < pickupTypes.size(); ++i)
                w16(a + 0x10 + 0x30 * uint32_t(i) + 0xE, uint16_t(1 | pickupTypes[i] << 5 | 3u << 10));
            return a;
        }
        uint32_t hat(float r, float x, float y, float z)
        {
            const uint32_t a = act(sm::kActHatPickup, 0x18);
            wf(a + 8, r), wf(a + 0xC, x), wf(a + 0x10, y), wf(a + 0x14, z);
            return a;
        }
        // ACT_DOMINO {state +8, target +0xC}
        uint32_t domino(uint32_t target, uint32_t state)
        {
            const uint32_t a = act(sm::kActDomino, 0x10);
            w32(a + 8, state), w32(a + 0xC, target);
            return a;
        }
        // ACT_GROUP {count +8, acts[] +0xC}
        uint32_t actGroup(const std::vector<uint32_t> &acts)
        {
            const uint32_t a = act(sm::kActGroup, 0xC + 4 * uint32_t(acts.size()));
            w32(a + 8, uint32_t(acts.size()));
            kids(a + 0xC, acts);
            return a;
        }
        // DESTRUCTIBLE: numKids u16 +0xA, states[] +0xC of 12 bytes (child +0, actions +4)
        uint32_t destructible(const std::vector<std::pair<uint32_t, uint32_t>> &states)   // (child, actions)
        {
            const uint32_t d = node(31, 0xC + 12 * uint32_t(states.size()));
            w16(d + 0xA, uint16_t(states.size()));
            for (size_t i = 0; i < states.size(); ++i)
                w32(d + 0xC + 12 * uint32_t(i), states[i].first), w32(d + 0x10 + 12 * uint32_t(i), states[i].second);
            return d;
        }
        uint32_t group(const std::vector<uint32_t> &ks, float x = 0, float y = 0, float z = 0, float r = 20, uint32_t id1 = 0)
        {
            const uint32_t a = node(1, 0x20 + 4 * uint32_t(ks.size()), id1);
            w16(a + 8, uint16_t(ks.size()));
            w16(a + 0xA, 1);
            sphere(a, x, y, z, r);
            kids(a + 0x20, ks);
            return a;
        }
        uint32_t translate(const std::vector<uint32_t> &ks, float x, float y, float z, uint32_t id1 = 0)
        {
            const uint32_t a = node(3, 0x1C + 4 * uint32_t(ks.size()), id1);
            w32(a + 8, uint32_t(ks.size()));
            wf(a + 0x10, x), wf(a + 0x14, y), wf(a + 0x18, z);
            kids(a + 0x1C, ks);
            return a;
        }
        uint32_t rotate(const std::vector<uint32_t> &ks, float deg, float x, float y, float z)
        {
            const uint32_t a = node(4, 0x50 + 4 * uint32_t(ks.size()));
            w32(a + 8, uint32_t(ks.size()));
            const M4 m = rotZ(deg, 1.f, 1.f, 1.f, x, y, z);
            for (int r = 0; r < 4; ++r)
                for (int c = 0; c < 4; ++c)
                    wf(a + 0x10 + 16 * r + 4 * c, m.m[r][c]);
            kids(a + 0x50, ks);
            return a;
        }
        uint32_t holder(uint32_t op, uint32_t countOff, uint32_t kidsOff, const std::vector<uint32_t> &ks)
        {
            const uint32_t a = node(op, kidsOff + 4 * uint32_t(ks.size()));
            w32(a + countOff, uint32_t(ks.size()));
            kids(a + kidsOff, ks);
            return a;
        }
        uint32_t control(uint32_t child1, uint32_t child2)
        {
            const uint32_t a = node(8, 0x20);
            w32(a + 4, child1), w32(a + 8, child2);
            return a;
        }
        uint32_t lod(uint32_t child, float x, float y, float z, float r)
        {
            const uint32_t a = node(2, 0x30);
            w32(a + 4, 1);
            wf(a + 0x10, x), wf(a + 0x14, y), wf(a + 0x18, z), wf(a + 0x1C, r);
            w32(a + 0x28, child);
            return a;
        }
        uint32_t path(float x0, float y0, float z0, float x1, float y1, float z1, const std::vector<uint32_t> &nodes)
        {
            const uint32_t a = alloc(0x24 + 4 * uint32_t(nodes.size()));
            wf(a, x0), wf(a + 4, y0), wf(a + 8, z0), wf(a + 0xC, x1), wf(a + 0x10, y1), wf(a + 0x14, z1);
            w32(a + 0x1C, uint32_t(nodes.size()));
            kids(a + 0x24, nodes);
            return a;
        }
        uint32_t grid(int nc, int nr, float cell, float minx, float miny, float maxx, float maxy)
        {
            const uint32_t a = node(15, 0x20 + 4 * uint32_t(nc * nr));
            w16(a + 4, uint16_t(nc)), w16(a + 6, uint16_t(nr));
            wf(a + 8, cell), wf(a + 0xC, minx), wf(a + 0x10, miny), wf(a + 0x14, maxx), wf(a + 0x18, maxy);
            return a;
        }
        int cols(uint32_t g) { return int(int16_t(r32(g + 4) & 0xFFFF)); }
        int rows(uint32_t g) { return int(int16_t(r32(g + 4) >> 16)); }

        // Cells a path's box covers, written here on its own (floor-inclusive, clamped, row * nCols + col: tools/stage_map.py covered())
        std::vector<int> cover(uint32_t g, uint32_t p)
        {
            const int nc = cols(g), nr = rows(g);
            const double cs = rf(g + 8), mx = rf(g + 0xC), my = rf(g + 0x10);
            auto span = [&](double lo, double hi, double o, int k, int &a, int &b) {
                a = std::max(int(std::floor((lo - o) / cs)), 0);
                b = std::min(int(std::floor((hi - o) / cs)), k - 1);
            };
            int c0, c1, r0, r1;
            span(rf(p), rf(p + 0xC), mx, nc, c0, c1);
            span(rf(p + 4), rf(p + 0x10), my, nr, r0, r1);
            std::vector<int> out;
            for (int r = r0; r <= r1; ++r)
                for (int c = c0; c <= c1; ++c)
                    out.push_back(r * nc + c);
            return out;
        }
        // lists each path in the cells its box covers (list nodes appended after the image's nodes)
        void link(uint32_t g, const std::vector<uint32_t> &paths)
        {
            for (uint32_t p : paths)
                for (int cell : cover(g, p))
                {
                    const uint32_t ln = alloc(8);
                    w32(ln, 0), w32(ln + 4, p);
                    uint32_t slot = g + 0x20 + 4 * uint32_t(cell);
                    while (r32(slot))
                        slot = r32(slot);
                    w32(slot, ln);
                }
        }
        void roots(const std::vector<uint32_t> &rs)
        {
            w32(sm::kBase, uint32_t(rs.size()));
            kids(sm::kBase + 4, rs);
        }
        // (cell, list node) pairs that list path p, in cell order
        std::vector<std::pair<int, uint32_t>> listing(uint32_t g, uint32_t p)
        {
            std::vector<std::pair<int, uint32_t>> out;
            for (int i = 0; i < cols(g) * rows(g); ++i)
                for (uint32_t ln = r32(g + 0x20 + 4 * uint32_t(i)); ln; ln = r32(ln))
                    if (r32(ln + 4) == p)
                        out.push_back({i, ln});
            return out;
        }
        std::vector<int> cellsOf(uint32_t g, uint32_t p)
        {
            std::vector<int> out;
            for (const auto &c : listing(g, p))
                out.push_back(c.first);
            return out;
        }
        // the grid rule: every listed path in exactly the cells its box covers, once per cell, no list node in two cells
        int gridProblems(uint32_t g)
        {
            int bad = 0;
            std::vector<uint32_t> seen, paths;
            for (int i = 0; i < cols(g) * rows(g); ++i)
            {
                std::vector<uint32_t> here;
                for (uint32_t ln = r32(g + 0x20 + 4 * uint32_t(i)); ln; ln = r32(ln))
                {
                    bad += std::find(seen.begin(), seen.end(), ln) != seen.end();
                    seen.push_back(ln);
                    const uint32_t p = r32(ln + 4);
                    bad += std::find(here.begin(), here.end(), p) != here.end();
                    here.push_back(p);
                    if (std::find(paths.begin(), paths.end(), p) == paths.end())
                        paths.push_back(p);
                }
            }
            for (uint32_t p : paths)
                bad += cellsOf(g, p) != cover(g, p);
            return bad;
        }
        sm::Mem mem() { return sm::Mem{{{sm::kBase, img.data(), uint32_t(img.size())}, {sm::kReserve, res.data(), uint32_t(res.size())}}}; }
        sm::Reserve reserve() { return sm::Reserve{sm::kReserve, sm::kReserve + uint32_t(res.size())}; }
    };

    // A 4 x 4 grid of 200-unit cells from (0, 0); piece A (TRANSLATE at 100,100 under a GROUP `mid`), piece B (ROTATE at
    // 500,100, 30 degrees), piece C (TRANSLATE at 700,700), and a ground hull under the world root listed in all 16 cells.
    struct Stage
    {
        Img im;
        uint32_t g, world, mid, tA, gA, objA, pcA, pA, rB, objB, pcB, pB, pcG, pG, tC, pcC, pC;
        Stage()
        {
            objA = im.object(), pcA = im.polycoll();
            gA = im.group({objA, pcA});
            tA = im.translate({gA}, 100, 100, 0, 7);
            im.w32(tA, im.r32(tA) | 3u << 7);   // id2 3 as well: both ids survive edits
            mid = im.group({tA}, 100, 100, 0, 50);
            objB = im.object(), pcB = im.polycoll();
            rB = im.rotate({objB, pcB}, 30, 500, 100, 0);
            pcG = im.polycoll();
            pcC = im.polycoll();
            tC = im.translate({im.object(), pcC}, 700, 700, 0);
            world = im.group({mid, rB, pcG, tC}, 400, 400, 0, 600, 1);
            g = im.grid(4, 4, 200, 0, 0, 800, 800);
            pA = im.path(90, 95, 0, 130, 105, 30, {world, mid, tA, gA, pcA});
            pB = im.path(480, 90, 0, 540, 110, 10, {world, rB, pcB});
            pG = im.path(0, 0, 0, 800, 800, 0, {world, pcG});
            pC = im.path(690, 690, 0, 710, 710, 20, {world, tC, pcC});
            im.link(g, {pA, pB, pG, pC});
            im.roots({world, g});
        }
        uint32_t off(uint32_t a) const { return a - sm::kBase; }
        sm::Result run(std::vector<sm::Edit> edits, sm::Reserve &res)
        {
            sm::Map m;
            m.edits = std::move(edits);
            return sm::apply(im.mem(), uint32_t(im.img.size()), m, res);
        }
        sm::Result run(std::vector<sm::Edit> edits)
        {
            sm::Reserve res = im.reserve();
            return run(std::move(edits), res);
        }
    };

    // The copy tests' stage: a 4 x 4 grid of 200-unit cells from (0, 0).
    //   world (GROUP, id1 1, flags 3) = {mid, tE, oldLast}
    //   piece tD (TRANSLATE 300,300,0) under mid = {i1, i2}: i1 -> d1, state 0 g0 = {sw {obj0, obj1}, pc, em} with actions
    //     a1 = {hat1, dom (-> i2, state 1), domOut (-> iE)}, state 1 obj2 with actions hat1; i2 -> d2 (state 0 an OBJECT)
    //   piece tE (TRANSLATE 700,100,0): iE -> dE, state 0 gE = {OBJECT, pcE}
    //   pickup root proot (GROUP, id1 0) = {holder}, holder = {tP (TRANSLATE 500,500,10) -> gP (GROUP id1 0x12C1) = {swP {OBJECT}}}
    //   paths pD {world, mid, tD, i1, d1, g0, pc} and pE {world, tE, iE, dE, gE, pcE}; roots {world, proot, grid}
    struct CopyStage
    {
        Img im{0x8000, 0x4000};
        uint32_t g, world, mid, oldLast, tD, i1, d1, g0, sw, obj0, obj1, pc, em, a1, hat1, dom, domOut, obj2, i2, d2;
        uint32_t tE, iE, dE, gE, pcE, proot, holder, tP, gP, swP, pD, pE;
        CopyStage()
        {
            pcE = im.polycoll();
            gE = im.group({im.stillObject(), pcE}, 700, 100, 0, 20);
            dE = im.destructible({{gE, 0}});
            iE = im.istate(dE);
            tE = im.translate({iE}, 700, 100, 0);
            d2 = im.destructible({{im.stillObject(), 0}});
            i2 = im.istate(d2);
            hat1 = im.hat(300, 10, 0, 5);
            dom = im.domino(i2, 1);
            domOut = im.domino(iE, 0);
            a1 = im.actGroup({hat1, dom, domOut});
            obj0 = im.stillObject(), obj1 = im.stillObject();
            sw = im.switchNode({obj0, obj1});
            pc = im.polycoll();
            em = im.emitter();
            g0 = im.group({sw, pc, em}, 300, 300, 0, 20);
            obj2 = im.stillObject();
            d1 = im.destructible({{g0, a1}, {obj2, hat1}});
            i1 = im.istate(d1);
            tD = im.translate({i1, i2}, 300, 300, 0);
            mid = im.group({tD}, 300, 300, 0, 100);
            oldLast = im.group({im.stillObject()});
            world = im.group({mid, tE, oldLast}, 400, 400, 0, 600, 1);
            im.w16(world + 0xA, 3);
            swP = im.switchNode({im.stillObject()});
            gP = im.group({swP}, 500, 500, 10, 20, 0x12C1);
            tP = im.translate({gP}, 500, 500, 10);
            holder = im.group({tP});
            proot = im.group({holder});
            g = im.grid(4, 4, 200, 0, 0, 800, 800);
            pD = im.path(290, 290, 0, 320, 310, 40, {world, mid, tD, i1, d1, g0, pc});
            pE = im.path(690, 90, 0, 710, 110, 20, {world, tE, iE, dE, gE, pcE});
            im.link(g, {pD, pE});
            im.roots({world, proot, g});
        }
        uint32_t off(uint32_t a) const { return a - sm::kBase; }
        sm::CopySet copySet(uint32_t node)
        {
            const sm::Mem m = im.mem();
            return sm::copySet(m, sm::parents(m), node);
        }
        sm::Result run(const sm::Map &map, sm::Reserve &res) { return sm::apply(im.mem(), uint32_t(im.img.size()), map, res); }
        sm::Result run(const sm::Map &map)
        {
            sm::Reserve res = im.reserve();
            return run(map, res);
        }
        bool inReserve(uint32_t a) const { return a >= sm::kReserve && a < sm::kReserve + uint32_t(im.res.size()); }
    };

    sm::Copy copyAt(uint32_t node, float x, float y, float z, float turn = 0)
    {
        sm::Copy c;
        c.node = node, c.at[0] = x, c.at[1] = y, c.at[2] = z, c.turn = turn;
        return c;
    }

    // Copy `copy` of node `orig` (`size` bytes) holds the original's bytes, except child slots that held a copied node (`to`
    // maps original -> copy): those hold its copy
    bool copiedBytes(Img &im, uint32_t orig, uint32_t copy, uint32_t size, const std::map<uint32_t, uint32_t> &to)
    {
        const sm::Mem m = im.mem();
        const std::vector<uint32_t> sl = sm::slots(m, orig);
        for (uint32_t i = 0; i < size; i += 4)
        {
            uint32_t want = im.r32(orig + i);
            if (std::find(sl.begin(), sl.end(), orig + i) != sl.end() && to.count(want))
                want = to.at(want);
            if (im.r32(copy + i) != want)
                return false;
        }
        return true;
    }

    // Review focus 1: nothing reachable from a copy's root is one of its source's copied (per-instance) nodes, and every
    // per-instance node reachable from the header roots has exactly one holder slot
    bool copiesStandAlone(Img &im, const sm::Result &r, const std::map<uint32_t, std::vector<uint32_t>> &sets)
    {
        const sm::Mem m = im.mem();
        for (const sm::CopyInfo &c : r.copies)
        {
            const std::vector<uint32_t> &orig = sets.at(c.source);
            for (uint32_t k : sm::subtree(m, c.root))
                if (std::find(orig.begin(), orig.end(), k) != orig.end())
                    return false;
        }
        std::map<uint32_t, int> held;
        const std::map<uint32_t, uint32_t> par = sm::parents(m);
        for (const auto &kv : par)
            for (uint32_t s : sm::slots(m, kv.first))
                if (const uint32_t k = m.u32(s))
                    ++held[k];
        for (const auto &kv : par)
        {
            const uint32_t w = m.u32(kv.first), op = w & 63, id = w >> 18;
            const bool own = op == sm::kOpInteractive || op == sm::kOpDestructible || op == sm::kOpSwitch || op == sm::kOpEmitter ||
                             op == sm::kOpScriptAction || (op == sm::kOpGroup && id >= sm::kPickupFirst && id <= sm::kPickupLast);
            if (own && held[kv.first] != 1)
                return false;
        }
        return true;
    }

    uint32_t aligned(uint32_t n) { return (n + 15) & ~15u; }
    bool has(const std::string &s, const std::string &what) { return s.find(what) != std::string::npos; }

    sm::Edit moveTo(uint32_t node, float x, float y, float z, float turn = 0)
    {
        sm::Edit e;
        e.node = node, e.move = true, e.pos[0] = x, e.pos[1] = y, e.pos[2] = z, e.turn = turn;
        return e;
    }
    sm::Edit turnBy(uint32_t node, float turn)
    {
        sm::Edit e;
        e.node = node, e.turn = turn;
        return e;
    }
    sm::Edit removal(uint32_t node)
    {
        sm::Edit e;
        e.node = node, e.remove = true;
        return e;
    }
    sm::PowerUpEdit powerUp(uint32_t index, std::array<float, 3> from, std::array<float, 3> at)
    {
        sm::PowerUpEdit e;
        e.index = index;
        for (int k = 0; k < 3; ++k)
            e.from[k] = from[size_t(k)], e.at[k] = at[size_t(k)];
        return e;
    }
    bool logHas(const sm::Result &r, const std::string &what)
    {
        for (const std::string &l : r.log)
            if (l.find(what) != std::string::npos)
                return true;
        return false;
    }
    std::string hexOff(uint32_t off)
    {
        char b[16];
        std::snprintf(b, sizeof b, "0x%x", off);
        return b;
    }
}

TEST(stagemap_fnv)
{
    CHECK(sm::fnv1a(nullptr, 0) == 0xCBF29CE484222325ull);
    CHECK(sm::fnv1a(reinterpret_cast<const uint8_t *>("a"), 1) == 0xAF63DC4C8601EC8Cull);
}

TEST(stagemap_parse)
{
    const std::string good = R"({
  "name": "DOWNTOWN MESS",
  "base": "CENTRAL",
  "baseHash": "0123456789abcdef",
  "edits": [
    { "node": "0x61e340", "move": [120.5, -40.0, 0], "turn": 90 },
    { "node": "0x62a1c0", "remove": true },
    { "node": "0x100", "turn": -15.25 }
  ]
})";
    sm::Map m;
    std::string why;
    CHECK(sm::parse(good, m, why));
    CHECK(m.name == "DOWNTOWN MESS" && m.base == "CENTRAL" && m.baseHash == 0x0123456789abcdefull && m.edits.size() == 3);
    if (m.edits.size() == 3)
    {
        const sm::Edit &a = m.edits[0], &b = m.edits[1], &c = m.edits[2];
        CHECK(a.node == 0x61e340 && !a.remove && a.move && a.pos[0] == 120.5f && a.pos[1] == -40.f && a.pos[2] == 0.f && a.turn == 90.f);
        CHECK(b.node == 0x62a1c0 && b.remove && !b.move && b.turn == 0.f);
        CHECK(c.node == 0x100 && !c.remove && !c.move && c.turn == -15.25f);
    }
    auto bad = [](const std::string &edit, const std::string &needle, const char *top = nullptr) {
        const std::string text = top ? std::string(top)
                                     : R"({"name": "X", "base": "CENTRAL", "baseHash": "0123456789abcdef", "edits": [)" + edit + "]}";
        sm::Map out;
        std::string w;
        const bool ok = sm::parse(text, out, w);
        if (ok || w.find(needle) == std::string::npos)
            std::printf("  parse(%s) -> %d \"%s\"\n", text.c_str(), int(ok), w.c_str());
        return !ok && w.find(needle) != std::string::npos;
    };
    CHECK(bad("", "base", R"({"name": "X", "baseHash": "0123456789abcdef", "edits": []})"));
    CHECK(bad("", "baseHash", R"({"name": "X", "base": "CENTRAL", "baseHash": "0123", "edits": []})"));
    CHECK(bad("", "name", R"({"name": "lower case", "base": "CENTRAL", "baseHash": "0123456789abcdef", "edits": []})"));
    CHECK(bad("", "JSON", "{ nope"));
    CHECK(bad(R"({"node": "0xZZ", "remove": true})", "node"));
    CHECK(bad(R"({"node": "0x102", "remove": true})", "node"));   // not a multiple of 4
    CHECK(bad(R"({"node": "0x100", "remove": true, "move": [1, 2, 3]})", "remove"));
    CHECK(bad(R"({"node": "0x100", "remove": false})", "remove"));
    CHECK(bad(R"({"node": "0x100", "spin": 1})", "spin"));
    CHECK(bad(R"({"node": "0x100", "move": ["a", 0, 0]})", "move"));
    CHECK(bad(R"({"node": "0x100", "move": [1, 2]})", "move"));
    // a shared map's coordinates stay inside the world: no huge values that would reach guest RAM as inf (sphere radii squared)
    CHECK(bad(R"({"node": "0x100", "move": [0, 0, 1e20]})", "move"));
    CHECK(bad(R"({"node": "0x100", "move": [-1000001, 0, 0]})", "move"));
    CHECK(bad(R"({"node": "0x100", "move": [0, 100000000000000000000, 0]})", "move"));
    CHECK(bad(R"({"node": "0x100", "turn": "90"})", "turn"));
    CHECK(bad(R"({"node": "0x100"})", "nothing"));
    sm::Map empty;
    CHECK(sm::parse(R"({"name": "A-1 B", "base": "3-MILE", "baseHash": "FFFFFFFFFFFFFFFF", "edits": []})", empty, why) &&
          empty.edits.empty() && empty.baseHash == ~0ull);
}

TEST(stagemap_write_roundtrip)
{
    sm::Map m;
    m.name = "TEST ONE";
    m.base = "CENTRAL";
    m.baseHash = 0x00ab00cd00ef0012ull;
    m.edits.push_back(moveTo(0x61e340, 0.1f, -1234.567f, 1e-5f, 22.5f));
    m.edits.push_back(removal(0x62a1c0));
    m.edits.push_back(turnBy(0x400, -90.f));
    m.edits.push_back(moveTo(0x404, 3.f, -0.f, 120.f));
    m.powerups.push_back(powerUp(4, {777.f, 600.7f, 630.2f}, {-338.684f, 471.567f, 50.6f}));
    m.powerups.push_back(powerUp(0, {-0.f, 1e-5f, 0.1f}, {1234.567f, -0.f, 3.f}));
    sm::Map back;
    std::string why;
    const std::string text = sm::write(m);
    CHECK(sm::parse(text, back, why));
    CHECK(text.find("e-") == std::string::npos && text.find("\"powerup\": 4") != std::string::npos);   // plain decimals
    bool samePups = back.powerups.size() == m.powerups.size();
    for (size_t i = 0; samePups && i < m.powerups.size(); ++i)
    {
        const sm::PowerUpEdit &a = m.powerups[i], &b = back.powerups[i];
        samePups = a.index == b.index;
        for (int k = 0; k < 3; ++k)
            samePups = samePups && bitsOf(a.from[k]) == bitsOf(b.from[k]) && bitsOf(a.at[k]) == bitsOf(b.at[k]);
    }
    CHECK(samePups);
    CHECK(back.name == m.name && back.base == m.base && back.baseHash == m.baseHash && back.edits.size() == m.edits.size());
    bool same = back.edits.size() == m.edits.size();
    for (size_t i = 0; same && i < m.edits.size(); ++i)
    {
        const sm::Edit &a = m.edits[i], &b = back.edits[i];
        same = a.node == b.node && a.remove == b.remove && a.move == b.move && a.turn == b.turn;
        for (int k = 0; k < 3; ++k)
            same = same && (!a.move || bitsOf(a.pos[k]) == bitsOf(b.pos[k]));
    }
    CHECK(same);
}

TEST(stagemap_powerup_parse)
{
    sm::Map m;
    std::string why;
    CHECK(sm::parse(R"({"name": "P", "base": "CENTRAL", "baseHash": "0123456789abcdef", "edits": [
        { "node": "0x100", "remove": true },
        { "powerup": 4, "from": [777, 600.7, 630.2], "at": [-338.5, 471.5, 680] },
        { "node": "0x200", "turn": 90 },
        { "powerup": 15, "from": [947.1, 615.8, 319.1], "at": [947.1, 615.8, 42.1] }
    ]})", m, why));
    CHECK(m.edits.size() == 2 && m.powerups.size() == 2);
    if (m.powerups.size() == 2)
    {
        const sm::PowerUpEdit &a = m.powerups[0], &b = m.powerups[1];
        CHECK(a.index == 4 && a.from[0] == 777.f && a.from[1] == 600.7f && a.from[2] == 630.2f && a.at[0] == -338.5f &&
              a.at[1] == 471.5f && a.at[2] == 680.f);
        CHECK(b.index == 15 && b.at[2] == 42.1f);
    }
    auto bad = [](const std::string &edit, const std::string &needle) {
        const std::string text = R"({"name": "X", "base": "CENTRAL", "baseHash": "0123456789abcdef", "edits": [)" + edit + "]}";
        sm::Map out;
        std::string w;
        const bool ok = sm::parse(text, out, w);
        if (ok || w.find(needle) == std::string::npos)
            std::printf("  parse(%s) -> %d \"%s\"\n", text.c_str(), int(ok), w.c_str());
        return !ok && w.find(needle) != std::string::npos;
    };
    CHECK(bad(R"({"powerup": -1, "from": [0, 0, 0], "at": [1, 1, 1]})", "powerup"));
    CHECK(bad(R"({"powerup": 256, "from": [0, 0, 0], "at": [1, 1, 1]})", "powerup"));
    CHECK(bad(R"({"powerup": 1.5, "from": [0, 0, 0], "at": [1, 1, 1]})", "powerup"));
    CHECK(bad(R"({"powerup": "1", "from": [0, 0, 0], "at": [1, 1, 1]})", "powerup"));
    CHECK(bad(R"({"powerup": 1, "at": [1, 1, 1]})", "from"));
    CHECK(bad(R"({"powerup": 1, "from": [0, 0], "at": [1, 1, 1]})", "from"));
    CHECK(bad(R"({"powerup": 1, "from": [0, 0, 0]})", "at"));
    CHECK(bad(R"({"powerup": 1, "from": [0, 0, 0], "at": [1, "a", 1]})", "at"));
    CHECK(bad(R"({"powerup": 1, "from": [0, 0, 0], "at": [1, 1, 3e9]})", "at"));
    CHECK(bad(R"({"powerup": 1, "from": [0, -2e6, 0], "at": [1, 1, 1]})", "from"));
    CHECK(bad(R"({"powerup": 1, "from": [0, 0, 0], "at": [1, 1, 1], "node": "0x100"})", "node"));
    CHECK(bad(R"({"powerup": 1, "from": [0, 0, 0], "at": [1, 1, 1], "turn": 90})", "turn"));
    CHECK(bad(R"({"powerup": 7, "from": [0, 0, 0], "at": [1, 1, 1]}, {"node": "0x100", "remove": true},
                 {"powerup": 7, "from": [0, 0, 0], "at": [2, 2, 2]})", "edit 3: power-up 7 is edited twice"));
}

// Copies ({"copy": ...}) and power-up places added ({"addpowerup": ...}) share the one "edits" list with the step 1 edits
TEST(stagemap_copy_parse)
{
    sm::Map m;
    std::string why;
    CHECK(sm::parse(R"({"name": "C", "base": "CENTRAL", "baseHash": "0123456789abcdef", "edits": [
        { "copy": "0x2d85a0", "at": [768.1, 499.6, 74.1], "turn": 90 },
        { "node": "0x100", "remove": true },
        { "addpowerup": 4, "from": [1, 2, 3], "at": [4, 5, 6] },
        { "copy": "0x2d85a0", "at": [1, 2, 3] },
        { "powerup": 4, "from": [1, 2, 3], "at": [7, 8, 9] },
        { "addpowerup": 4, "from": [1, 2, 3], "at": [10, 11, 12.5] }
    ]})", m, why));
    if (!why.empty())
        std::printf("  parse -> \"%s\"\n", why.c_str());
    CHECK(m.edits.size() == 1 && m.copies.size() == 2 && m.powerups.size() == 1 && m.addPowerUps.size() == 2);
    if (m.copies.size() == 2)
    {
        const sm::Copy &a = m.copies[0], &b = m.copies[1];
        CHECK(a.node == 0x2d85a0 && a.at[0] == 768.1f && a.at[1] == 499.6f && a.at[2] == 74.1f && a.turn == 90.f);
        CHECK(b.node == 0x2d85a0 && b.at[0] == 1.f && b.at[1] == 2.f && b.at[2] == 3.f && b.turn == 0.f);
    }
    if (m.powerups.size() == 1)
        CHECK(m.powerups[0].index == 4 && m.powerups[0].at[0] == 7.f);
    if (m.addPowerUps.size() == 2)
    {
        const sm::PowerUpEdit &a = m.addPowerUps[0], &b = m.addPowerUps[1];
        CHECK(a.index == 4 && a.from[0] == 1.f && a.from[1] == 2.f && a.from[2] == 3.f && a.at[0] == 4.f && a.at[1] == 5.f &&
              a.at[2] == 6.f);
        CHECK(b.index == 4 && b.at[0] == 10.f && b.at[1] == 11.f && b.at[2] == 12.5f);
    }
    auto bad = [](const std::string &edits, const std::string &needle) {
        const std::string text = R"({"name": "X", "base": "CENTRAL", "baseHash": "0123456789abcdef", "edits": [)" + edits + "]}";
        sm::Map out;
        std::string w;
        const bool ok = sm::parse(text, out, w);
        if (ok || w.find(needle) == std::string::npos)
            std::printf("  parse(%.200s) -> %d \"%s\"\n", text.c_str(), int(ok), w.c_str());
        return !ok && w.find(needle) != std::string::npos;
    };
    const std::string first = R"({"node": "0x100", "remove": true}, )";   // so the bad edit is edit 2
    CHECK(bad(first + R"({"copy": "0xZZ", "at": [1, 2, 3]})", "edit 2: \"copy\""));
    CHECK(bad(first + R"({"copy": "0x102", "at": [1, 2, 3]})", "edit 2: \"copy\""));       // not a multiple of 4
    CHECK(bad(first + R"({"copy": "0x1600000", "at": [1, 2, 3]})", "edit 2: \"copy\""));   // kMaxNode
    CHECK(bad(first + R"({"copy": 256, "at": [1, 2, 3]})", "edit 2: \"copy\""));
    CHECK(bad(first + R"({"copy": "0x100"})", "edit 2: \"at\""));
    CHECK(bad(first + R"({"copy": "0x100", "at": [1, 2]})", "edit 2: \"at\""));
    CHECK(bad(first + R"({"copy": "0x100", "at": [500, 500, 1e30]})", "edit 2: \"at\""));   // outside the world
    CHECK(bad(first + R"({"copy": "0x100", "at": [1, 2, 3], "turn": "90"})", "edit 2: \"turn\""));
    CHECK(bad(first + R"({"copy": "0x100", "at": [1, 2, 3], "move": [1, 2, 3]})", "edit 2: unknown key \"move\""));
    CHECK(bad(first + R"({"addpowerup": -1, "from": [0, 0, 0], "at": [1, 1, 1]})", "edit 2: \"addpowerup\""));
    CHECK(bad(first + R"({"addpowerup": 256, "from": [0, 0, 0], "at": [1, 1, 1]})", "edit 2: \"addpowerup\""));
    CHECK(bad(first + R"({"addpowerup": 1, "at": [1, 1, 1]})", "edit 2: \"from\""));
    CHECK(bad(first + R"({"addpowerup": 1, "from": [0, 0, 0], "at": [1, 1, 1], "turn": 9})", "edit 2: unknown key \"turn\""));
    CHECK(bad(first + R"({"copy": "0x100", "addpowerup": 1, "at": [1, 2, 3]})", "edit 2: unknown key \"addpowerup\""));   // one kind per entry
    CHECK(bad(first + R"({"copy": "0x100", "at": [1, 2, 3], "turn": 1e39})", "edit 2: \"turn\""));   // past float: not finite
    CHECK(bad(first + R"({"addpowerup": 1.5, "from": [0, 0, 0], "at": [1, 1, 1]})", "edit 2: \"addpowerup\""));
    std::string many;
    for (int i = 0; i < 4097; ++i)
        many += std::string(i ? ", " : "") + (i % 2 ? R"({"copy": "0x100", "at": [1, 2, 3]})" : R"({"addpowerup": 1, "from": [0, 0, 0], "at": [1, 1, 1]})");
    CHECK(bad(many, "at most 4096"));
}

TEST(stagemap_copy_write_roundtrip)
{
    sm::Map m;
    m.name = "COPIES";
    m.base = "METRO";
    m.baseHash = 0x1122334455667788ull;
    sm::Copy c1, c2;
    c1.node = 0x2d85a0, c1.at[0] = 768.1f, c1.at[1] = -0.f, c1.at[2] = 1e-5f, c1.turn = 22.5f;
    c2.node = 0x404, c2.at[0] = 0.1f, c2.at[1] = -1234.567f, c2.at[2] = 3.f;
    // added before the step 1 edits: write() still puts them in its own order
    m.addPowerUps.push_back(powerUp(2, {1.f, 2.f, 3.f}, {-0.f, 600.7f, 1e-5f}));
    m.addPowerUps.push_back(powerUp(2, {1.f, 2.f, 3.f}, {4.f, 5.f, 6.f}));
    m.copies.push_back(c1);
    m.copies.push_back(c2);
    m.powerups.push_back(powerUp(2, {1.f, 2.f, 3.f}, {7.f, 8.f, 9.f}));
    m.edits.push_back(moveTo(0x61e340, 0.1f, -1234.567f, 1e-5f, 22.5f));
    m.edits.push_back(removal(0x62a1c0));
    const std::string text = sm::write(m);
    sm::Map back;
    std::string why;
    CHECK(sm::parse(text, back, why));
    CHECK(sm::write(back) == text);   // byte stable
    CHECK(back.edits.size() == 2 && back.copies.size() == 2 && back.powerups.size() == 1 && back.addPowerUps.size() == 2);
    bool same = back.copies.size() == m.copies.size();
    for (size_t i = 0; same && i < m.copies.size(); ++i)
    {
        const sm::Copy &a = m.copies[i], &b = back.copies[i];
        same = a.node == b.node && bitsOf(a.turn) == bitsOf(b.turn);
        for (int k = 0; k < 3; ++k)
            same = same && bitsOf(a.at[k]) == bitsOf(b.at[k]);
    }
    CHECK(same);
    bool samePups = back.addPowerUps.size() == m.addPowerUps.size() && back.powerups.size() == m.powerups.size() &&
                    back.powerups[0].at[2] == 9.f;
    for (size_t i = 0; samePups && i < m.addPowerUps.size(); ++i)
    {
        const sm::PowerUpEdit &a = m.addPowerUps[i], &b = back.addPowerUps[i];
        samePups = a.index == b.index;
        for (int k = 0; k < 3; ++k)
            samePups = samePups && bitsOf(a.from[k]) == bitsOf(b.from[k]) && bitsOf(a.at[k]) == bitsOf(b.at[k]);
    }
    CHECK(samePups);
    CHECK(back.edits.size() == 2 && back.edits[0].node == 0x61e340 && back.edits[1].remove);
    // order in the text: node edits, copies, power-up moves, power-up additions
    const size_t lastNode = text.rfind("\"node\""), firstCopy = text.find("\"copy\""), lastCopy = text.rfind("\"copy\""),
                 firstPup = text.find("\"powerup\""), lastPup = text.rfind("\"powerup\""), firstAdd = text.find("\"addpowerup\"");
    CHECK(lastNode != std::string::npos && firstCopy != std::string::npos && firstPup != std::string::npos &&
          firstAdd != std::string::npos);
    CHECK(lastNode < firstCopy && lastCopy < firstPup && lastPup < firstAdd);
    CHECK(text.find("e-") == std::string::npos);   // plain decimals
    // turn 0 is left out
    CHECK(text.find("\"turn\": 22.5") != std::string::npos);
    size_t turns = 0;
    for (size_t p = text.find("\"turn\""); p != std::string::npos; p = text.find("\"turn\"", p + 1))
        ++turns;
    CHECK(turns == 2);   // the move's and c1's
}

// Power-up places on a fake PowerUpTool points array (64-byte points, position at +0, type and arg at +0x2C/+0x2D)
TEST(stagemap_powerups_apply)
{
    constexpr uint32_t kPoints = 0x2AF0C0;   // PowerUpTool::instance (points at +0)
    std::vector<uint8_t> buf(sm::kMaxPoints * sm::kPointSize);
    sm::Mem mem;
    mem.r.push_back({kPoints, buf.data(), uint32_t(buf.size())});
    auto put = [&](uint32_t i, float x, float y, float z) {
        mem.wf32(kPoints + sm::kPointSize * i, x), mem.wf32(kPoints + sm::kPointSize * i + 4, y);
        mem.wf32(kPoints + sm::kPointSize * i + 8, z);
        buf[sm::kPointSize * i + 0x2C] = uint8_t(i), buf[sm::kPointSize * i + 0x2D] = 7;
    };
    auto pos = [&](uint32_t i) {
        const uint32_t a = kPoints + sm::kPointSize * i;
        return std::array<float, 3>{mem.f32(a), mem.f32(a + 4), mem.f32(a + 8)};
    };
    for (uint32_t i = 0; i < 4; ++i)
        put(i, 100.f * float(i), -50.f, 40.f + float(i));
    const std::vector<sm::PowerUpEdit> edits = {
        powerUp(1, {100.f, -50.f, 41.f}, {500.f, 600.f, 70.f}),
        powerUp(2, {200.005f, -50.f, 42.f}, {-1.5f, 2.5f, 3.5f}),   // within 0.01 of the disc place
        powerUp(3, {300.f, -50.f, 44.f}, {9.f, 9.f, 9.f}),          // z off by 1: refused
        powerUp(4, {0.f, 0.f, 0.f}, {9.f, 9.f, 9.f}),               // past numPoints (4): refused
        powerUp(1, {100.f, -50.f, 41.f}, {7.f, 7.f, 7.f}),          // index 1 again: refused
    };
    const std::vector<uint8_t> before = buf;
    sm::PowerUpResult r = sm::applyPowerUps(mem, kPoints, 4, edits);
    CHECK(r.moved == 2 && r.refused == 3 && r.log.size() == 3);
    CHECK((pos(1) == std::array<float, 3>{500.f, 600.f, 70.f}) && (pos(2) == std::array<float, 3>{-1.5f, 2.5f, 3.5f}));
    CHECK((pos(0) == std::array<float, 3>{0.f, -50.f, 40.f}) && (pos(3) == std::array<float, 3>{300.f, -50.f, 43.f}));
    CHECK(buf[sm::kPointSize * 1 + 0x2C] == 1 && buf[sm::kPointSize * 1 + 0x2D] == 7);   // type and arg kept
    bool onlyPositions = true;
    for (size_t i = 0; i < buf.size(); ++i)
        onlyPositions = onlyPositions && (buf[i] == before[i] || ((i / sm::kPointSize == 1 || i / sm::kPointSize == 2) && i % sm::kPointSize < 12));
    CHECK(onlyPositions);
    if (r.log.size() == 3)
        CHECK(r.log[0].find("power-up 3: is at 300.0 -50.0 43.0") == 0 && r.log[1].find("power-up 4: the stage has 4") == 0 &&
              r.log[2].find("power-up 1: edited twice") == 0);
    // a second call on the same points (exportPoints again without a new loadPoints): the moved points are at "at", same result
    const std::vector<uint8_t> once = buf;
    r = sm::applyPowerUps(mem, kPoints, 4, edits);
    CHECK(r.moved == 2 && r.refused == 3 && buf == once);
    // after a fresh loadPoints (disc places again) the same edits give the same bytes
    put(1, 100.f, -50.f, 41.f), put(2, 200.f, -50.f, 42.f);
    r = sm::applyPowerUps(mem, kPoints, 4, edits);
    CHECK(r.moved == 2 && buf == once);
    // no edits, or no points: nothing written
    CHECK(sm::applyPowerUps(mem, kPoints, 4, {}).moved == 0 && buf == once);
    r = sm::applyPowerUps(mem, kPoints, 0, edits);
    CHECK(r.moved == 0 && r.refused == 5 && buf == once);
    // a count past PointToolKit::points[256] (a broken numPoints): everything refused, nothing written past the array
    r = sm::applyPowerUps(mem, kPoints, sm::kMaxPoints + 1, {powerUp(1, {500.f, 600.f, 70.f}, {1.f, 2.f, 3.f}),
                                                             powerUp(255, {0.f, 0.f, 0.f}, {1.f, 2.f, 3.f})});
    CHECK(r.moved == 0 && r.refused == 2 && buf == once);
    if (!r.log.empty())
        CHECK(r.log[0].find("the point count 257 is past the 256 points") != std::string::npos);
}

// Power-up places added by a map: copies of stock points appended after them, the whole 64-byte point with its position set
TEST(stagemap_powerups_append)
{
    constexpr uint32_t kPoints = 0x2AF0C0;
    std::vector<uint8_t> buf(sm::kMaxPoints * sm::kPointSize);
    sm::Mem mem;
    mem.r.push_back({kPoints, buf.data(), uint32_t(buf.size())});
    auto put = [&](uint32_t i, uint8_t type) {
        const uint32_t a = kPoints + sm::kPointSize * i;
        mem.wf32(a, 100.f * float(i)), mem.wf32(a + 4, -50.f), mem.wf32(a + 8, 40.f + float(i));
        for (uint32_t k = 12; k < sm::kPointSize; ++k)
            buf[a - kPoints + k] = uint8_t(i * 7 + k);
        buf[a - kPoints + 0x2C] = type, buf[a - kPoints + 0x2D] = uint8_t(type + 10);
    };
    auto pos = [&](uint32_t i) {
        const uint32_t a = kPoints + sm::kPointSize * i;
        return std::array<float, 3>{mem.f32(a), mem.f32(a + 4), mem.f32(a + 8)};
    };
    auto tailOf = [&](uint32_t i, uint32_t src) {   // bytes 12..63 of point i equal those of point src
        return std::equal(buf.begin() + sm::kPointSize * i + 12, buf.begin() + sm::kPointSize * (i + 1),
                          buf.begin() + sm::kPointSize * src + 12);
    };
    auto from = [](uint32_t i) { return std::array<float, 3>{100.f * float(i), -50.f, 40.f + float(i)}; };
    {
        for (uint32_t i = 0; i < 3; ++i)
            put(i, uint8_t(i + 1));
        const std::vector<uint8_t> stock(buf.begin(), buf.begin() + 3 * sm::kPointSize);
        const std::vector<sm::PowerUpEdit> adds = {
            powerUp(1, from(1), {500.f, 600.f, 70.f}),
            powerUp(1, {100.005f, -50.f, 41.f}, {-1.5f, 2.5f, 3.5f}),   // the same index again, within 0.01 of the disc place
            powerUp(0, {0.f, -50.f, 41.f}, {9.f, 9.f, 9.f}),            // z off by 1: refused
            powerUp(2, from(2), {7.f, 8.f, 9.f}),
            powerUp(3, from(3), {9.f, 9.f, 9.f}),                       // past the stock points: refused
        };
        uint32_t count = 0;
        const sm::PowerUpResult r = sm::appendPowerUps(mem, kPoints, 3, adds, count);
        CHECK(count == 6 && r.moved == 3 && r.refused == 2 && r.log.size() == 2);
        CHECK(tailOf(3, 1) && tailOf(4, 1) && tailOf(5, 2) && buf[sm::kPointSize * 5 + 0x2C] == 3);
        CHECK((pos(3) == std::array<float, 3>{500.f, 600.f, 70.f}) && (pos(4) == std::array<float, 3>{-1.5f, 2.5f, 3.5f}) &&
              (pos(5) == std::array<float, 3>{7.f, 8.f, 9.f}));
        CHECK(std::equal(stock.begin(), stock.end(), buf.begin()));   // the stock points are untouched
        CHECK(std::all_of(buf.begin() + 6 * sm::kPointSize, buf.end(), [](uint8_t b) { return b == 0; }));
        if (r.log.size() == 2)
            CHECK(r.log[0].find("added power-up 0: is at 0.0 -50.0 40.0") == 0 &&
                  r.log[1].find("added power-up 3: the stage has 3 power-up places") == 0);
    }
    {
        std::fill(buf.begin(), buf.end(), uint8_t(0));
        for (uint32_t i = 0; i < 255; ++i)
            put(i, 1);
        uint32_t count = 0;
        const sm::PowerUpResult r = sm::appendPowerUps(mem, kPoints, 255, {powerUp(4, from(4), {1.f, 2.f, 3.f}),
                                                                            powerUp(5, from(5), {1.f, 2.f, 3.f})}, count);
        CHECK(count == 256 && r.moved == 1 && r.refused == 1 && tailOf(255, 4));
        CHECK(r.log.size() == 2 && r.log[0].find("added power-up 5: ") == 0 && r.log[0].find("256 points") != std::string::npos);
        CHECK(r.log.size() == 2 && r.log[1].find("the game creates 100 at most") != std::string::npos);
    }
    {
        std::fill(buf.begin(), buf.end(), uint8_t(0));
        for (uint32_t i = 0; i < 98; ++i)
            put(i, 2);
        uint32_t count = 0;
        const sm::PowerUpResult r = sm::appendPowerUps(mem, kPoints, 98, {powerUp(0, from(0), {1.f, 2.f, 3.f}),
                                                                           powerUp(1, from(1), {1.f, 2.f, 3.f}),
                                                                           powerUp(2, from(2), {1.f, 2.f, 3.f})}, count);
        CHECK(count == 101 && r.moved == 3 && r.refused == 0);
        CHECK(r.log.size() == 1 && r.log[0] == "added 3 power-ups (101 places: the game creates 100 at most)");
        // two short of 100 and one added: no note
        uint32_t c2 = 0;
        CHECK(sm::appendPowerUps(mem, kPoints, 98, {powerUp(0, from(0), {1.f, 2.f, 3.f})}, c2).log.empty() && c2 == 99);
    }
    {
        // no additions: nothing written, the count stays; a broken count past 256: everything refused, nothing written
        const std::vector<uint8_t> before = buf;
        uint32_t count = 0;
        CHECK(sm::appendPowerUps(mem, kPoints, 98, {}, count).moved == 0 && count == 98 && buf == before);
        const sm::PowerUpResult r = sm::appendPowerUps(mem, kPoints, sm::kMaxPoints + 1, {powerUp(0, from(0), {1.f, 2.f, 3.f})}, count);
        CHECK(r.moved == 0 && r.refused == 1 && count == sm::kMaxPoints + 1 && buf == before);
    }
    {
        // 0.011 off "from" on one axis: refused (the guard is 0.01), nothing written
        std::fill(buf.begin(), buf.end(), uint8_t(0));
        for (uint32_t i = 0; i < 3; ++i)
            put(i, 1);
        const std::vector<uint8_t> before = buf;
        uint32_t count = 0;
        const sm::PowerUpResult r = sm::appendPowerUps(mem, kPoints, 3, {powerUp(1, {100.f, -50.011f, 41.f}, {1.f, 2.f, 3.f})}, count);
        CHECK(r.moved == 0 && r.refused == 1 && count == 3 && buf == before);
        CHECK(r.log.size() == 1 && r.log[0].find("added power-up 1: is at 100.0 -50.0 41.0") == 0);
    }
    {
        // 99 stock and one added: exactly 100 places, the game creates them all: no note
        std::fill(buf.begin(), buf.end(), uint8_t(0));
        for (uint32_t i = 0; i < 99; ++i)
            put(i, 2);
        uint32_t count = 0;
        const sm::PowerUpResult r = sm::appendPowerUps(mem, kPoints, 99, {powerUp(7, from(7), {1.f, 2.f, 3.f})}, count);
        CHECK(count == 100 && r.moved == 1 && r.refused == 0 && r.log.empty() && tailOf(99, 7));
    }
    {
        // the new point's place is outside the memory given (a Mem of 4 points): refused, nothing written
        std::vector<uint8_t> small(4 * sm::kPointSize);
        sm::Mem m4;
        m4.r.push_back({kPoints, small.data(), uint32_t(small.size())});
        for (uint32_t i = 0; i < 4; ++i)
            m4.wf32(kPoints + sm::kPointSize * i, 100.f * float(i)), m4.wf32(kPoints + sm::kPointSize * i + 4, -50.f),
                m4.wf32(kPoints + sm::kPointSize * i + 8, 40.f + float(i));
        const std::vector<uint8_t> before = small;
        uint32_t count = 0;
        const sm::PowerUpResult r = sm::appendPowerUps(m4, kPoints, 4, {powerUp(1, from(1), {1.f, 2.f, 3.f})}, count);
        CHECK(r.moved == 0 && r.refused == 1 && count == 4 && small == before);
        CHECK(r.log.size() == 1 && r.log[0].find("added power-up 1: its new point (4) is outside memory") == 0);
    }
}

// The exportPoints hook's order in one call: the additions first (their "from" is the disc place), then step 1's moves, which
// only reach the stock points; a second call on points that already hold the additions appends nothing
TEST(stagemap_point_edits_order)
{
    constexpr uint32_t kPoints = 0x2AF0C0;
    std::vector<uint8_t> buf(sm::kMaxPoints * sm::kPointSize);
    sm::Mem mem;
    mem.r.push_back({kPoints, buf.data(), uint32_t(buf.size())});
    auto pos = [&](uint32_t i) {
        const uint32_t a = kPoints + sm::kPointSize * i;
        return std::array<float, 3>{mem.f32(a), mem.f32(a + 4), mem.f32(a + 8)};
    };
    auto load = [&]() {   // loadPoints: 3 stock points at their disc places
        std::fill(buf.begin(), buf.end(), uint8_t(0));
        for (uint32_t i = 0; i < 3; ++i)
        {
            const uint32_t a = kPoints + sm::kPointSize * i;
            mem.wf32(a, 100.f * float(i)), mem.wf32(a + 4, -50.f), mem.wf32(a + 8, 40.f + float(i));
            buf[a - kPoints + 0x2C] = uint8_t(i + 1);
        }
    };
    const std::array<float, 3> disc1{100.f, -50.f, 41.f};
    {
        // (a) a move of index 3 (== the stock count, though an addition makes 4 points): refused, the added point stays
        load();
        uint32_t count = 0;
        const sm::PointEditsResult r = sm::applyPointEdits(mem, kPoints, 3, 3, {powerUp(1, disc1, {5.f, 6.f, 7.f})},
                                                           {powerUp(3, {5.f, 6.f, 7.f}, {9.f, 9.f, 9.f})}, count);
        CHECK(count == 4 && r.added.moved == 1 && r.moved.moved == 0 && r.moved.refused == 1);
        CHECK((pos(3) == std::array<float, 3>{5.f, 6.f, 7.f}));
        CHECK(r.moved.log.size() == 1 && r.moved.log[0].find("power-up 3: the stage has 3 power-up places") == 0);
    }
    {
        // (b) index 1 both added (at its disc place) and moved: the copy keeps the disc place, the original moves
        load();
        uint32_t count = 0;
        const std::vector<sm::PowerUpEdit> adds{powerUp(1, disc1, disc1)}, moves{powerUp(1, disc1, {500.f, 600.f, 70.f})};
        sm::PointEditsResult r = sm::applyPointEdits(mem, kPoints, 3, 3, adds, moves, count);
        CHECK(count == 4 && r.added.moved == 1 && r.added.refused == 0 && r.moved.moved == 1 && r.moved.refused == 0);
        CHECK(pos(3) == disc1 && (pos(1) == std::array<float, 3>{500.f, 600.f, 70.f}) && buf[sm::kPointSize * 3 + 0x2C] == 2);
        // (c) a second exportPoints with no new loadPoints: the points already hold the addition (4 of them, stock 3): nothing
        // appended, the moves still reach the stock points only, the bytes stay
        const std::vector<uint8_t> once = buf;
        count = 0;
        r = sm::applyPointEdits(mem, kPoints, 4, 3, adds, {moves[0], powerUp(3, disc1, {1.f, 1.f, 1.f})}, count);
        CHECK(count == 4 && r.added.moved == 0 && r.added.refused == 0 && r.added.log.empty());
        CHECK(r.moved.moved == 1 && r.moved.refused == 1 && buf == once);
        // a fresh loadPoints (3 points at the disc places again): the same edits give the same bytes
        load();
        r = sm::applyPointEdits(mem, kPoints, 3, 3, adds, moves, count);
        CHECK(count == 4 && buf == once);
    }
}

// The coverage rule on the same cases as tools/stage_map.py selftest: a box past both X edges, a negative start, one fully
// outside, and one ending exactly on a cell line (floor-inclusive takes the next cell).
TEST(stagemap_covered)
{
    const sm::GridDims g{4, 2, 100.f, -100.f, 0.f, 300.f, 200.f};
    auto cells = [&](float x0, float y0, float x1, float y1) {
        const float lo[3] = {x0, y0, 0.f}, hi[3] = {x1, y1, 9.f};
        return sm::covered(g, lo, hi);
    };
    CHECK(cells(-160.f, 110.f, 450.f, 150.f) == std::vector<int>({4, 5, 6, 7}));
    CHECK(cells(-50.f, 10.f, 20.f, 50.f) == std::vector<int>({0, 1}));
    CHECK(cells(-500.f, 10.f, -300.f, 20.f).empty());
    CHECK(cells(0.f, 0.f, 100.f, 100.f) == std::vector<int>({1, 2, 5, 6}));
}

TEST(stagemap_reserve_alloc)
{
    sm::Reserve r{0x1008, 0x1040};
    CHECK(r.alloc(8) == 0x1010 && r.next == 0x1020);
    CHECK(r.alloc(0x11) == 0x1020 && r.next == 0x1040);
    CHECK(r.alloc(1) == 0 && r.next == 0x1040);
}

TEST(stagemap_reserve_layout)
{
    CHECK(sm::kReserve == 0x3BFF000u && sm::kReserveSize == 0x400000u);
    CHECK(sm::kReserve + sm::kReserveSize == 0x4000000u - 0x1000u);   // right under the top-of-RAM slots (wotm_split4.inc: -0x1000)
}

TEST(stagemap_walk)
{
    Img im;
    const uint32_t o1 = im.object(), pc1 = im.polycoll(), shared = im.object();
    const uint32_t g1 = im.group({o1, pc1, shared}), t1 = im.translate({g1}, 50, 50, 0);
    const uint32_t g2 = im.group({im.object(), shared}), t2 = im.translate({g2}, 150, 50, 0);
    const uint32_t ts = im.translate({im.object()}, 1, 1, 1), sc = im.holder(30, 8, 0x2C, {ts});    // under a SCALE
    const uint32_t ta = im.translate({im.object()}, 2, 2, 2), ax = im.holder(17, 4, 0xCC, {ta});    // under an ANIM_XFORM
    const uint32_t tb = im.translate({im.object()}, 3, 3, 3), sb = im.holder(35, 4, 0xC, {tb});     // under a SKEL_BONE
    const uint32_t tc = im.translate({im.object()}, 4, 4, 4), as = im.holder(38, 4, 0x60, {tc});    // under an ANIM_SCALE
    const uint32_t te = im.translate({}, 5, 5, 5);                                                   // no geometry
    const uint32_t world = im.group({t1, t2, sc, ax, sb, as, te}, 0, 0, 0, 1000, 1);
    const uint32_t pedIn = im.translate({im.object()}, 0, 0, 0), ped = im.translate({pedIn}, 9, 9, 9, 3000);
    const uint32_t tt = im.translate({im.object(18)}, 0, 35, 0), templ = im.group({tt});
    const uint32_t pick = im.translate({im.group({im.object(5001)})}, 50, 60, 70), pickups = im.group({pick});
    im.roots({world, ped, templ, pickups});
    const sm::Mem m = im.mem();
    const std::map<uint32_t, uint32_t> par = sm::parents(m);
    for (uint32_t n : {world, t1, g1, o1, pc1, shared, t2, g2, ts, sc, ta, ax, tb, sb, tc, as, te, ped, pedIn, tt, templ, pick, pickups})
        CHECK(par.count(n) == 1);
    auto parent = [&](uint32_t n) { const auto it = par.find(n); return it == par.end() ? 0xFFFFFFFFu : it->second; };
    CHECK(parent(world) == 0 && parent(ped) == 0 && parent(t1) == world && parent(g1) == t1);
    CHECK(parent(shared) == g1);   // reached twice: keeps its first parent
    CHECK(parent(ta) == ax && parent(tb) == sb && parent(tc) == as && parent(ts) == sc && parent(pedIn) == ped);
    CHECK(sm::children(m, ax) == std::vector<uint32_t>({ta}) && sm::children(m, as) == std::vector<uint32_t>({tc}));
    CHECK(sm::isPiece(m, par, t1) && sm::isPiece(m, par, t2) && sm::isPiece(m, par, tb) && sm::isPiece(m, par, pick));
    for (uint32_t n : {ts, ta, tc, te, ped, pedIn, tt, world, g1, o1, templ, pickups})
        CHECK(!sm::isPiece(m, par, n));
    CHECK(!sm::isPiece(m, par, sm::kBase + 0x7F00));   // not reached
}

TEST(stagemap_remove)
{
    {
        Stage s;
        const std::vector<uint8_t> before = s.im.img;
        const sm::Result r = s.run({removal(s.off(s.tA))});
        CHECK(r.applied == 1 && r.refused == 0);
        uint32_t w0;
        std::memcpy(&w0, &before[s.off(s.tA)], 4);
        CHECK(s.im.r32(s.tA) == ((w0 & ~63u) | 9));
        CHECK(s.im.cellsOf(s.g, s.pA).empty());   // its path left the grid (traversal stops at the NULL anyway)
        CHECK(s.im.cellsOf(s.g, s.pB) == std::vector<int>({2}) && s.im.cellsOf(s.g, s.pG).size() == 16 && s.im.gridProblems(s.g) == 0);
        CHECK(s.im.rf(s.pA) == 90.f && s.im.r32(s.pA + 0x24 + 8) == s.tA);   // the path itself is left as it was
    }
    {
        Stage s;
        const std::vector<uint8_t> before = s.im.img, rbefore = s.im.res;
        const sm::Result r = s.run({removal(s.off(s.gA)), removal(0x100000), removal(s.off(s.tA) + 4)});
        CHECK(r.applied == 0 && r.refused == 3 && r.log.size() == 3);
        CHECK(logHas(r, hexOff(s.off(s.gA))) && logHas(r, "0x100000") && logHas(r, "not a piece") && logHas(r, "outside"));
        CHECK(s.im.img == before && s.im.res == rbefore);
    }
    {
        Stage s;
        const sm::Result r = s.run({removal(s.off(s.tA)), moveTo(s.off(s.tA), 1, 2, 3)});
        CHECK(r.applied == 1 && r.refused == 1 && logHas(r, "twice") && logHas(r, hexOff(s.off(s.tA))));
        CHECK(s.im.rf(s.tA + 0x10) == 100.f);
    }
}

TEST(stagemap_move)
{
    {
        Stage s;   // +250 in X: from cell 0 to cell 1, the path's own list node moves
        const sm::Result r = s.run({moveTo(s.off(s.tA), 350, 100, 0)});
        CHECK(r.applied == 1 && r.refused == 0 && r.relinked == 1 && r.fromReserve == 0);
        CHECK(s.im.rf(s.tA + 0x10) == 350.f && s.im.rf(s.tA + 0x14) == 100.f && s.im.rf(s.tA + 0x18) == 0.f);
        CHECK(near(s.im.rf(s.pA), 340.f) && near(s.im.rf(s.pA + 4), 95.f) && near(s.im.rf(s.pA + 0xC), 380.f) &&
              near(s.im.rf(s.pA + 0x10), 105.f) && s.im.rf(s.pA + 0x8) == 0.f && s.im.rf(s.pA + 0x14) == 30.f);
        CHECK(s.im.cellsOf(s.g, s.pA) == std::vector<int>({1}));
        CHECK(s.im.cellsOf(s.g, s.pG).size() == 16 && s.im.cellsOf(s.g, s.pB) == std::vector<int>({2}));
        CHECK(s.im.gridProblems(s.g) == 0);
    }
    {
        Stage s;   // across a cell line: one more list node, from the reserve
        sm::Reserve res = s.im.reserve();
        const uint32_t start = res.next;
        const sm::Result r = s.run({moveTo(s.off(s.tA), 180, 100, 0)}, res);
        CHECK(r.applied == 1 && r.relinked == 2 && r.fromReserve == 1);
        CHECK(s.im.cellsOf(s.g, s.pA) == std::vector<int>({0, 1}) && s.im.gridProblems(s.g) == 0);
        int inReserve = 0;
        for (const auto &c : s.im.listing(s.g, s.pA))
            inReserve += c.second >= start && c.second < res.end;
        CHECK(inReserve == 1 && res.next > start);
    }
    {
        Stage s;   // the same with no room in the reserve: refused, nothing written
        const std::vector<uint8_t> before = s.im.img;
        sm::Reserve none{sm::kReserve, sm::kReserve};
        const sm::Result r = s.run({moveTo(s.off(s.tA), 180, 100, 0)}, none);
        CHECK(r.applied == 0 && r.refused == 1 && logHas(r, "reserve") && logHas(r, hexOff(s.off(s.tA))));
        CHECK(s.im.img == before);
    }
    {
        Stage s;   // past the grid's edges: clamped to the stored min and max
        const sm::Result r = s.run({moveTo(s.off(s.tA), -50, 100, 0), moveTo(s.off(s.rB), 900, 900, 0)});
        CHECK(r.applied == 2 && logHas(r, "edge"));
        CHECK(near(s.im.rf(s.tA + 0x10), 100.f - 90.f) && near(s.im.rf(s.pA), 0.f));                 // box min x was -90 - 50 + 100
        CHECK(near(s.im.rf(s.rB + 0x40), 900.f - 140.f) && near(s.im.rf(s.rB + 0x44), 790.f));       // box max x 940 -> 800, y 910 -> 800
        CHECK(near(s.im.rf(s.pB + 0xC), 800.f) && near(s.im.rf(s.pB + 0x10), 800.f));
        CHECK(s.im.gridProblems(s.g) == 0 && s.im.cellsOf(s.g, s.pB) == std::vector<int>({15}));
    }
    {
        Stage s;   // a ROTATE piece moves through its fourth row; its 3x3 stays
        const float m00 = s.im.rf(s.rB + 0x10), m01 = s.im.rf(s.rB + 0x14);
        const sm::Result r = s.run({moveTo(s.off(s.rB), 500, 300, 5)});
        CHECK(r.applied == 1 && s.im.rf(s.rB + 0x40) == 500.f && s.im.rf(s.rB + 0x44) == 300.f && s.im.rf(s.rB + 0x48) == 5.f);
        CHECK(s.im.rf(s.rB + 0x4C) == 1.f && s.im.rf(s.rB + 0x10) == m00 && s.im.rf(s.rB + 0x14) == m01);
        CHECK(near(s.im.rf(s.pB), 480.f) && near(s.im.rf(s.pB + 4), 290.f) && near(s.im.rf(s.pB + 8), 5.f) && near(s.im.rf(s.pB + 0x14), 15.f));
        CHECK(s.im.cellsOf(s.g, s.pB) == std::vector<int>({6}) && s.im.gridProblems(s.g) == 0);
    }
}

TEST(stagemap_spheres)
{
    {
        Stage s;   // out of `mid`'s sphere: mid grows, center kept; the world root's sphere already covers it
        const sm::Result r = s.run({moveTo(s.off(s.tA), 700, 700, 0)});
        CHECK(r.applied == 1);
        const double want = std::sqrt(600.0 * 600.0 * 2.0) + 20.0;   // |(700,700) - (100,100)| + gA's radius
        const float rad = s.im.rf(s.mid + 0x1C);
        CHECK(double(rad) >= want && near(rad, float(want)) && s.im.rf(s.mid + 0xC) == rad * rad);
        CHECK(s.im.rf(s.mid + 0x10) == 100.f && s.im.rf(s.mid + 0x14) == 100.f && s.im.rf(s.mid + 0x18) == 0.f);
        CHECK(s.im.rf(s.world + 0x1C) == 600.f && s.im.rf(s.world + 0xC) == 360000.f);
    }
    {
        Stage s;   // a move inside the sphere changes nothing
        s.run({moveTo(s.off(s.tA), 110, 100, 0)});
        CHECK(s.im.rf(s.mid + 0x1C) == 50.f && s.im.rf(s.mid + 0xC) == 2500.f);
    }
    {
        Img im;   // a LOD above the piece: its sphere drives LOD switching, so it is logged and left alone
        const uint32_t t = im.translate({im.object()}, 10, 10, 0), l = im.lod(t, 10, 10, 0, 30);
        const uint32_t world = im.group({l}, 0, 0, 0, 5000, 1), g = im.grid(2, 2, 200, 0, 0, 400, 400);
        im.roots({world, g});
        sm::Map m;
        m.edits.push_back(moveTo(t - sm::kBase, 300, 300, 0));
        sm::Reserve res = im.reserve();
        const sm::Result r = sm::apply(im.mem(), uint32_t(im.img.size()), m, res);
        CHECK(r.applied == 1 && im.rf(t + 0x10) == 300.f && im.rf(l + 0x1C) == 30.f && im.rf(l + 0x10) == 10.f);
        CHECK(logHas(r, "LOD") && logHas(r, hexOff(l - sm::kBase)));
    }
}

TEST(stagemap_turn_rotate_piece)
{
    {
        Stage s;   // 30 + 90 degrees, moved: the 3x3 is multiplied by rotZ(90), the fourth row is the new place
        const sm::Result r = s.run({moveTo(s.off(s.rB), 500, 300, 0, 90)});
        CHECK(r.applied == 1);
        const M4 want = rotZ(120.f);
        bool ok = true;
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 4; ++j)
                ok = ok && near(s.im.rf(s.rB + 0x10 + 16 * i + 4 * j), want.m[i][j], 1e-5f);
        CHECK(ok);
        CHECK(s.im.rf(s.rB + 0x40) == 500.f && s.im.rf(s.rB + 0x44) == 300.f && s.im.rf(s.rB + 0x48) == 0.f && s.im.rf(s.rB + 0x4C) == 1.f);
        // box relative to the old place (-20..40, -10..10) turned 90: (-10..10, -20..40)
        CHECK(near(s.im.rf(s.pB), 490.f) && near(s.im.rf(s.pB + 4), 280.f) && near(s.im.rf(s.pB + 0xC), 510.f) && near(s.im.rf(s.pB + 0x10), 340.f));
        CHECK(s.im.cellsOf(s.g, s.pB) == std::vector<int>({6}) && s.im.gridProblems(s.g) == 0);
    }
    {
        Stage s;   // a turn alone keeps the place; 45 degrees is not a right angle
        const sm::Result r = s.run({turnBy(s.off(s.rB), 45)});
        CHECK(r.applied == 1 && s.im.rf(s.rB + 0x40) == 500.f && s.im.rf(s.rB + 0x44) == 100.f);
        CHECK(near(s.im.rf(s.rB + 0x10), std::cos(75.f * 3.14159265f / 180.f), 1e-5f) &&
              near(s.im.rf(s.rB + 0x14), std::sin(75.f * 3.14159265f / 180.f), 1e-5f));
        CHECK(s.im.gridProblems(s.g) == 0);
    }
}

TEST(stagemap_turn_translate_piece)
{
    {
        Stage s;
        s.im.w32(s.tA + 4, 0x1234);   // a GS ctx: the ROTATE keeps it (the renderer swaps ctx at TRANSLATE and ROTATE alike)
        const uint32_t word = s.im.r32(s.tA);
        sm::Reserve res = s.im.reserve();
        const uint32_t start = res.next;
        const sm::Result r = s.run({turnBy(s.off(s.tA), 90)}, res);
        CHECK(r.applied == 1 && r.refused == 0);
        const uint32_t rot = s.im.r32(s.mid + 0x20);   // mid's child slot now holds the ROTATE
        CHECK(rot != s.tA && rot >= start && rot < res.end && rot % 16 == 0);
        CHECK(s.im.r32(rot) == ((word & ~63u) | 4) && s.im.r32(rot + 4) == 0x1234 && s.im.r32(rot + 8) == 1 && s.im.r32(rot + 0xC) == 0);
        CHECK(s.im.r32(rot + 0x50) == s.gA);
        const float want[16] = {0, 1, 0, 0, -1, 0, 0, 0, 0, 0, 1, 0, 100, 100, 0, 1};
        bool ok = true;
        for (int k = 0; k < 16; ++k)
            ok = ok && s.im.rf(rot + 0x10 + 4 * uint32_t(k)) == want[k];
        CHECK(ok);
        CHECK(s.im.r32(s.pA + 0x24 + 8) == rot && s.im.r32(s.pA + 0x24 + 4) == s.mid && s.im.r32(s.pA + 0x24 + 12) == s.gA);
        CHECK((s.im.r32(s.tA) & 63) == 3 && s.im.rf(s.tA + 0x10) == 100.f);   // the TRANSLATE itself is left as it was
        // box (-10..30, -5..5) around (100,100) turned 90: (-5..5, -10..30)
        CHECK(near(s.im.rf(s.pA), 95.f) && near(s.im.rf(s.pA + 4), 90.f) && near(s.im.rf(s.pA + 0xC), 105.f) && near(s.im.rf(s.pA + 0x10), 130.f));
        CHECK(s.im.gridProblems(s.g) == 0);
    }
    {
        Stage s;   // turned and moved
        const sm::Result r = s.run({moveTo(s.off(s.tA), 300, 300, 0, 90)});
        const uint32_t rot = s.im.r32(s.mid + 0x20);
        CHECK(r.applied == 1 && s.im.rf(rot + 0x40) == 300.f && s.im.rf(rot + 0x44) == 300.f);
        CHECK(near(s.im.rf(s.pA), 295.f) && near(s.im.rf(s.pA + 4), 290.f) && near(s.im.rf(s.pA + 0xC), 305.f) && near(s.im.rf(s.pA + 0x10), 330.f));
        CHECK(s.im.cellsOf(s.g, s.pA) == std::vector<int>({5}) && s.im.gridProblems(s.g) == 0);
    }
    {
        Stage s;   // no room for the ROTATE: refused, nothing written
        const std::vector<uint8_t> before = s.im.img;
        sm::Reserve none{sm::kReserve, sm::kReserve};
        const sm::Result r = s.run({turnBy(s.off(s.tA), 90)}, none);
        CHECK(r.applied == 0 && r.refused == 1 && logHas(r, "reserve") && s.im.img == before);
    }
    {
        Img im;   // the parent is a CONTROL and the piece sits in its second slot
        const uint32_t ghost = im.object(), t = im.translate({im.object()}, 50, 50, 0), c = im.control(ghost, t);
        const uint32_t world = im.group({c}, 0, 0, 0, 5000, 1), g = im.grid(2, 2, 200, 0, 0, 400, 400);
        im.roots({world, g});
        sm::Map m;
        m.edits.push_back(turnBy(t - sm::kBase, 180));
        sm::Reserve res = im.reserve();
        const sm::Result r = sm::apply(im.mem(), uint32_t(im.img.size()), m, res);
        const uint32_t rot = im.r32(c + 8);
        CHECK(r.applied == 1 && im.r32(c + 4) == ghost && rot >= sm::kReserve && (im.r32(rot) & 63) == 4);
        CHECK(logHas(r, "CONTROL") && logHas(r, hexOff(c - sm::kBase)));
        CHECK(im.rf(rot + 0x10) == -1.f && im.rf(rot + 0x14) == 0.f && im.rf(rot + 0x24) == -1.f && im.rf(rot + 0x40) == 50.f);
    }
}

TEST(stagemap_remove_frees_grid_nodes)
{
    for (int order = 0; order < 2; ++order)
    {
        Stage s;   // a remove's list node goes to the pool, so a move needing one more cell takes no reserve, whatever the file order
        sm::Reserve res = s.im.reserve();
        const uint32_t start = res.next;
        const sm::Edit rm = removal(s.off(s.rB)), mv = moveTo(s.off(s.tA), 180, 100, 0);
        const sm::Result r = order ? s.run({mv, rm}, res) : s.run({rm, mv}, res);
        CHECK(r.applied == 2 && r.refused == 0 && r.relinked == 2 && r.fromReserve == 0 && res.next == start);
        CHECK(s.im.cellsOf(s.g, s.pA) == std::vector<int>({0, 1}) && s.im.cellsOf(s.g, s.pB).empty() && s.im.gridProblems(s.g) == 0);
    }
    {
        Stage s;   // a move that leaves a cell frees a node for the next move
        sm::Reserve res = s.im.reserve();
        const uint32_t start = res.next;
        const sm::Result r = s.run({moveTo(s.off(s.tA), 180, 100, 0)}, res);
        CHECK(r.applied == 1 && r.fromReserve == 1 && res.next > start);
        const uint32_t after = res.next;
        const sm::Result r2 = s.run({moveTo(s.off(s.tA), 100, 100, 0), moveTo(s.off(s.tC), 590, 700, 0)}, res);
        CHECK(r2.applied == 2 && r2.fromReserve == 0 && res.next == after);   // C now needs cells 14 and 15: A's spare node
        CHECK(s.im.cellsOf(s.g, s.pC) == std::vector<int>({14, 15}) && s.im.gridProblems(s.g) == 0);
    }
}

TEST(stagemap_refusals_write_nothing)
{
    {
        Stage s;   // a TRANSLATE with action data cannot become a ROTATE
        s.im.w32(s.tA + 0xC, 0x1000);
        const std::vector<uint8_t> before = s.im.img, rbefore = s.im.res;
        const sm::Result r = s.run({turnBy(s.off(s.tA), 90)});
        CHECK(r.applied == 0 && r.refused == 1 && logHas(r, "action data") && s.im.img == before && s.im.res == rbefore);
    }
    {
        Stage s;   // room for the ROTATE but not for the extra grid node: nothing written, reserve untouched
        const std::vector<uint8_t> before = s.im.img, rbefore = s.im.res;
        sm::Reserve res{sm::kReserve, sm::kReserve + 0x60};
        const sm::Result r = s.run({moveTo(s.off(s.tA), 198, 100, 0, 90)}, res);
        CHECK(r.applied == 0 && r.refused == 1 && logHas(r, "reserve"));
        CHECK(s.im.img == before && s.im.res == rbefore && res.next == sm::kReserve);
    }
    {
        Img im;   // a piece that also hangs from another node is refused
        const uint32_t t = im.translate({im.object()}, 10, 10, 0), other = im.group({t});
        const uint32_t world = im.group({t, other}, 0, 0, 0, 5000, 1), g = im.grid(2, 2, 200, 0, 0, 400, 400);
        im.roots({world, g});
        const std::vector<uint8_t> before = im.img;
        sm::Map m;
        m.edits.push_back(moveTo(t - sm::kBase, 50, 50, 0));
        sm::Reserve res = im.reserve();
        const sm::Result r = sm::apply(im.mem(), uint32_t(im.img.size()), m, res);
        CHECK(r.refused == 1 && logHas(r, hexOff(other - sm::kBase)) && im.img == before);
    }
}

TEST(stagemap_spheres_of_turned_branches)
{
    Img im;   // a ROTATE piece with two branches off its origin, turned 90 and moved: the GROUP above covers both
    const uint32_t a = im.group({im.object()}, 30, 0, 0, 5), b = im.group({im.object()}, 0, -20, 0, 8);
    const uint32_t r = im.rotate({a, b}, 0, 100, 100, 0), up = im.group({r}, 100, 100, 0, 40);
    const uint32_t world = im.group({up}, 0, 0, 0, 5000, 1), g = im.grid(2, 2, 200, 0, 0, 400, 400);
    im.roots({world, g});
    sm::Map m;
    m.edits.push_back(moveTo(r - sm::kBase, 150, 100, 0, 90));
    sm::Reserve res = im.reserve();
    const sm::Result out = sm::apply(im.mem(), uint32_t(im.img.size()), m, res);
    // a's center (30,0) turns to (0,30), b's (0,-20) to (20,0); at (150,100) they are 58.31 + 5 and 70 + 8 from (100,100)
    const double want = std::max(std::sqrt(50.0 * 50.0 + 30.0 * 30.0) + 5.0, 70.0 + 8.0);
    CHECK(out.applied == 1 && double(im.rf(up + 0x1C)) >= want && near(im.rf(up + 0x1C), float(want)));
    CHECK(im.rf(up + 0x10) == 100.f && im.rf(up + 0xC) == im.rf(up + 0x1C) * im.rf(up + 0x1C));
}

TEST(stagemap_turn_turns_hat_offsets)
{
    // a destructible piece whose states drop rooftop pickups: hat actions (ACT_HATPICKUP, offset at +0xC) reached through an
    // ACT_GROUP, an ACT_TRANSFORM and from two states; a third hat is shared with a destructible outside the piece
    struct Hats
    {
        Img im;
        uint32_t t, t2, g, h1, h2, h3;
        uint32_t act(uint16_t type, uint32_t size) { return im.act(type, size); }
        uint32_t hat(float r, float x, float y, float z) { return im.hat(r, x, y, z); }
        uint32_t destructible(const std::vector<std::pair<uint32_t, uint32_t>> &states) { return im.destructible(states); }
        Hats()
        {
            h1 = hat(400, 10, 0, 5), h2 = hat(300, 3, 4, 0), h3 = hat(200, 7, 0, 0);
            const uint32_t xf = act(sm::kActTransform, 0x50);
            im.w32(xf + 8, h1);
            const uint32_t grp = act(sm::kActGroup, 0x18);
            im.w32(grp + 8, 3), im.w32(grp + 0xC, xf), im.w32(grp + 0x10, h2), im.w32(grp + 0x14, h3);
            const uint32_t d = destructible({{im.object(), grp}, {im.object(), h1}});
            t = im.translate({d, im.polycoll()}, 100, 100, 0);
            t2 = im.translate({destructible({{im.object(), h3}})}, 300, 300, 0);
            const uint32_t world = im.group({t, t2}, 200, 200, 0, 5000, 1);
            g = im.grid(2, 2, 200, 0, 0, 400, 400);
            im.roots({world, g});
        }
        sm::Result run(const sm::Edit &e, sm::Reserve res)
        {
            sm::Map m;
            m.edits.push_back(e);
            return sm::apply(im.mem(), uint32_t(im.img.size()), m, res);
        }
    };
    {
        Hats h;
        CHECK(sm::hatActions(h.im.mem(), h.t) == std::vector<uint32_t>());   // a TRANSLATE is not a destructible
        const sm::Result r = h.run(turnBy(h.t - sm::kBase, 90), h.im.reserve());
        CHECK(r.applied == 1);
        CHECK(h.im.rf(h.h1 + 0xC) == 0.f && h.im.rf(h.h1 + 0x10) == 10.f && h.im.rf(h.h1 + 0x14) == 5.f && h.im.rf(h.h1 + 8) == 400.f);
        CHECK(h.im.rf(h.h2 + 0xC) == -4.f && h.im.rf(h.h2 + 0x10) == 3.f);
        CHECK(h.im.rf(h.h3 + 0xC) == 7.f && h.im.rf(h.h3 + 0x10) == 0.f && logHas(r, hexOff(h.h3 - sm::kBase)));   // shared: as is
    }
    {
        Hats h;   // 45 degrees, moved
        const sm::Result r = h.run(moveTo(h.t - sm::kBase, 150, 120, 0, 45), h.im.reserve());
        CHECK(r.applied == 1 && near(h.im.rf(h.h1 + 0xC), 7.0710678f) && near(h.im.rf(h.h1 + 0x10), 7.0710678f));
    }
    {
        Hats h;   // a move alone leaves the offsets (the destructible's place moves with the piece)
        const sm::Result r = h.run(moveTo(h.t - sm::kBase, 150, 120, 0), h.im.reserve());
        CHECK(r.applied == 1 && h.im.rf(h.h1 + 0xC) == 10.f && h.im.rf(h.h1 + 0x10) == 0.f && h.im.rf(h.h2 + 0xC) == 3.f);
    }
    {
        Hats h;   // a cycle in the action tree (a GROUP holding a TRANSFORM that points back at it) ends: each action once
        const uint32_t grp = h.act(sm::kActGroup, 0x18), xf = h.act(sm::kActTransform, 0x50), hat = h.hat(100, 1, 2, 3);
        h.im.w32(grp + 8, 3), h.im.w32(grp + 0xC, xf), h.im.w32(grp + 0x10, hat), h.im.w32(grp + 0x14, grp);
        h.im.w32(xf + 8, grp);
        const uint32_t d = h.destructible({{h.im.object(), grp}, {h.im.object(), xf}});
        CHECK(sm::hatActions(h.im.mem(), d) == std::vector<uint32_t>({hat}));
    }
    {
        Hats h;   // a refused turn (no room for the ROTATE) writes no offset either
        const std::vector<uint8_t> before = h.im.img;
        const sm::Result r = h.run(turnBy(h.t - sm::kBase, 90), sm::Reserve{sm::kReserve, sm::kReserve});
        CHECK(r.refused == 1 && h.im.img == before);
    }
}

// The edits' writes must give the same bits on every compiler and CPU (they reach guest RAM in a network match): a fixed set of
// edits on a fixed image, hashed. Measured on Windows (MSVC, x64); the Mac (clang, arm64) must print the same.
TEST(stagemap_same_bits_on_every_machine)
{
    Stage s;
    sm::Reserve res = s.im.reserve();
    const sm::Result r = s.run({moveTo(s.off(s.rB), 590.5f, 410.25f, 3.f, 45.f), moveTo(s.off(s.tA), 395.5f, 610.25f, 0.f, 15.f),
                                removal(s.off(s.tC))}, res);
    uint64_t h = sm::fnv1a(s.im.img.data(), s.im.img.size());
    for (uint8_t byte : s.im.res)
        h = (h ^ byte) * 0x100000001B3ull;
    CHECK(r.applied == 3 && s.im.gridProblems(s.g) == 0);
    // 0x035d31e0eff6d986 with the 1 MB reserve at 0x3EFF000; the 4 MB reserve (0x3BFF000) changes only the 5 reserve pointers the
    // edits write (each 0x300000 lower), no float bit
    CHECK(digestIs("stagemap", h, 0x7ebbfd393eca9736ull));
}

// The same for copies: a step 1 move, turned and plain copies of a world piece (one past the grid's edge, so the clamp's bits are
// in it too), a turned copy of a ROTATE piece and a turned pickup copy, image and reserve hashed
TEST(stagemap_copy_same_bits_on_every_machine)
{
    CopyStage s;
    // a ROTATE piece under oldLast; its rows are written as exact constants (cos 0.6, sin 0.8), not from the host's sin/cos
    const uint32_t rB = s.im.rotate({s.im.stillObject()}, 0, 200, 600, 0);
    s.im.wf(rB + 0x10, 0.6f), s.im.wf(rB + 0x14, 0.8f), s.im.wf(rB + 0x20, -0.8f), s.im.wf(rB + 0x24, 0.6f);
    s.im.w32(s.oldLast + 0x20, rB);
    sm::Map map;
    map.edits = {moveTo(s.off(s.tE), 650.5f, 150.25f, 0.f, 30.f)};
    map.copies = {copyAt(s.off(s.tD), 590.5f, 410.25f, 3.f, 45.f), copyAt(s.off(s.tD), 395.5f, 610.25f, 0.f, 15.f),
                  copyAt(s.off(s.tD), 100.f, 700.f, 0.f, 0.f), copyAt(s.off(s.tP), 650.f, 120.f, 10.f, 90.f),
                  copyAt(s.off(s.tD), 797.25f, 795.5f, 0.f, 30.f), copyAt(s.off(rB), 210.5f, 590.25f, 2.f, 22.5f)};
    sm::Reserve res = s.im.reserve();
    const sm::Result r = s.run(map, res);
    uint64_t h = sm::fnv1a(s.im.img.data(), s.im.img.size());
    for (uint8_t byte : s.im.res)
        h = (h ^ byte) * 0x100000001B3ull;
    CHECK(r.applied == 1 && r.copied == 6 && r.copyRefused == 0 && s.im.gridProblems(s.g) == 0);
    CHECK(logHas(r, "copy " + hexOff(s.off(s.tD)) + " (edit 6): kept inside the collision grid's edge, at "));
    // the ROTATE's copy is a ROTATE at its place with turned rows (wotm_stagemap.cpp's ROTATE root branch)
    uint32_t rc = 0;
    for (const sm::CopyInfo &c : r.copies)
        if (c.source == rB)
            rc = c.root;
    CHECK(rc && s.im.r32(rc) == s.im.r32(rB) && s.im.rf(rc + 0x40) == 210.5f && s.im.rf(rc + 0x44) == 590.25f &&
          s.im.rf(rc + 0x48) == 2.f && s.im.rf(rc + 0x10) != 0.6f && s.im.rf(rc + 0x18) == s.im.rf(rB + 0x18));
    // measured on Windows, MSVC x64; the Mac (clang, arm64) must print the same. 0x946f58d8ff7f329e before the ROTATE copy
    CHECK(digestIs("stagemap copy", h, 0xe6ad18f1f1b154feull));
}

// ---- level patches (wotm_levelpatch.hpp): the stagemap tests' synthetic stages, put in a 64 MB guest RAM at kBase
namespace
{
    namespace lp = wotm::levelpatch;

    struct PatchRam
    {
        std::vector<uint8_t> ram;
        explicit PatchRam(const Img &im, uint32_t mb = 64) : ram(size_t(mb) << 20)
        {
            std::memcpy(ram.data() + lp::kBase, im.img.data(), im.img.size());
        }
        uint32_t r32(uint32_t a) const { uint32_t v; std::memcpy(&v, ram.data() + a, 4); return v; }
        float rf(uint32_t a) const { float v; std::memcpy(&v, ram.data() + a, 4); return v; }
        lp::Result run(const std::string &patchJson, const lp::Options &opt = {})
        {
            wotm::json::Value v;
            std::string err;
            CHECK(wotm::json::parse(patchJson, v, &err));
            return lp::apply(ram.data(), v, opt);
        }
        // the image back into an Img, for its grid checks
        void into(Img &im) const { std::memcpy(im.img.data(), ram.data() + lp::kBase, im.img.size()); }
        uint64_t digest(uint32_t arenaTop) const
        {
            uint64_t h = sm::fnv1a(ram.data() + lp::kBase, 0x8000);
            for (uint32_t a = lp::kArena; a < arenaTop; ++a)
                h = (h ^ ram[a]) * 0x100000001B3ull;
            return h;
        }
    };
    bool lpLogHas(const lp::Result &r, const std::string &part)
    {
        return std::any_of(r.log.begin(), r.log.end(), [&](const std::string &l) { return l.find(part) != std::string::npos; });
    }
    std::string hex7(uint32_t a)
    {
        char b[16];
        std::snprintf(b, sizeof b, "0x%07X", a);
        return b;
    }
    // every list node a grid's cells hold: in the image or in the arena
    bool listNodesIn(const PatchRam &p, uint32_t g, uint32_t lo, uint32_t hi, int cells)
    {
        for (int i = 0; i < cells; ++i)
            for (uint32_t ln = p.r32(g + 0x20 + 4 * uint32_t(i)); ln; ln = p.r32(ln))
                if (ln >= lo && ln < hi)
                    return true;
        return false;
    }
}

// No patch, or a patch with nothing in it: not one byte of guest RAM changes (stock stages stay bit for bit what the game loaded)
TEST(levelpatch_empty_patch_writes_nothing)
{
    for (const char *json : {"{}", "{\"objects\": []}", "{\"names\": {\"0xA00100\": \"Hotel\"}, \"objects\": []}"})
    {
        Stage s;
        PatchRam p(s.im);
        const std::vector<uint8_t> before = p.ram;
        const lp::Result r = p.run(json);
        CHECK(r.loaded && r.stats.empty() && r.arenaTop == lp::kArena);
        CHECK(p.ram == before);
    }
    std::vector<uint8_t> blank(64u << 20);   // no stage image at kBase: nothing applies
    wotm::json::Value v;
    CHECK(wotm::json::parse("{\"objects\": []}", v));
    CHECK(!lp::apply(blank.data(), v).loaded);
}

// Move and turn: the TRANSLATE handle goes where "pos" says, a turn makes it a ROTATE in the arena, the collision path's box is
// carried and relisted in the cells it covers now
TEST(levelpatch_move_and_turn)
{
    Stage s;
    PatchRam p(s.im);
    const lp::Result r = p.run("{\"objects\": [{\"handle\": \"" + hex7(s.tC) + "\", \"from\": [700, 700, 0], \"pos\": [300, 500, 0]},"
                               "{\"handle\": \"" + hex7(s.tA) + "\", \"from\": [100, 100, 0], \"pos\": [150, 120, 0], \"heading\": 90}]}");
    CHECK(r.stats.at("moved") == 2 && !r.stats.count("skipped") && r.stats.at("TRANSLATE to ROTATE") == 1);
    CHECK(p.rf(s.tC + 0x10) == 300.f && p.rf(s.tC + 0x14) == 500.f);
    CHECK(p.rf(s.pC) == 290.f && p.rf(s.pC + 4) == 490.f && p.rf(s.pC + 0xC) == 310.f && p.rf(s.pC + 0x10) == 510.f);
    const uint32_t rot = p.r32(s.mid + 0x20) & 0x0FFFFFFFu;   // the GROUP above A now holds the new ROTATE
    CHECK(rot >= lp::kArena && rot < r.arenaTop && (p.r32(rot) & 63) == 4);
    CHECK(p.rf(rot + 0x40) == 150.f && p.rf(rot + 0x44) == 120.f && std::fabs(p.rf(rot + 0x14) - 1.f) < 1e-6f);
    CHECK((p.r32(s.pA + 0x24 + 8) & 0x0FFFFFFFu) == rot);   // the path goes through the ROTATE
    Img after = s.im;
    p.into(after);
    CHECK(after.gridProblems(s.g) == 0);
}

// An entry whose "from" is not where the handle is (a patch for another .NGP) is skipped whole, with a line
TEST(levelpatch_wrong_from_is_skipped)
{
    Stage s;
    PatchRam p(s.im);
    const std::vector<uint8_t> before = p.ram;
    const lp::Result r = p.run("{\"objects\": [{\"handle\": \"" + hex7(s.tC) + "\", \"from\": [10, 700, 0], \"pos\": [300, 500, 0]},"
                               "{\"handle\": \"0xA00004\", \"from\": [0, 0, 0], \"delete\": true}]}");
    CHECK(r.stats.at("skipped") == 2 && p.ram == before);
    char tc[16];
    std::snprintf(tc, sizeof tc, "%07x", s.tC);
    CHECK(lpLogHas(r, std::string("entry 0 skipped: handle ") + tc + " is at (700.0 700.0 0.0), not at \"from\""));
    CHECK(lpLogHas(r, "entry 1 skipped: handle 0a00004 is not a TRANSLATE/ROTATE of the stage"));
}

// Delete: the handle becomes a NULL node and its collision paths leave every cell
TEST(levelpatch_delete)
{
    Stage s;
    PatchRam p(s.im);
    const lp::Result r = p.run("{\"objects\": [{\"handle\": \"" + hex7(s.tC) + "\", \"from\": [700, 700, 0], \"delete\": true}]}");
    CHECK(r.stats.at("deleted") == 1 && r.stats.at("paths removed") == 1);
    CHECK((p.r32(s.tC) & 63) == 9);
    Img after = s.im;
    p.into(after);
    CHECK(after.cellsOf(s.g, s.pC).empty());
}

// A deep copy of a building with destructibles: a GROUP in the arena holds the original and its copies, each copy has its own
// destructible and collision path, and the grid rule holds
TEST(levelpatch_copy_and_hp)
{
    CopyStage s;
    PatchRam p(s.im);
    const lp::Result r = p.run("{\"objects\": [{\"handle\": \"" + hex7(s.tD) + "\", \"from\": [300, 300, 0], \"hp\": 400,"
                               "\"copies\": [{\"pos\": [100, 700, 0], \"heading\": 45}, {\"pos\": [600, 650, 0], \"hp\": 20}]}]}");
    CHECK(r.stats.at("copies") == 2 && r.stats.at("paths added") == 2 && !r.stats.count("skipped"));
    CHECK(r.wraps.size() == 1 && r.wraps[0] >= lp::kArena && p.r32(r.wraps[0] + 0x20) == s.tD);
    CHECK((p.r32(r.wraps[0] + 8) & 0xFFFF) == 3);   // the original and two copies
    CHECK(p.r32(s.mid + 0x20) == r.wraps[0]);
    CHECK((p.r32(s.d1 + 4) & 0xFFFF) == 0 && (p.r32(s.d1 + 4) >> 16) == 400);   // class 0, 400 hit points
    CHECK(r.hpNodes.size() >= 3);
    CHECK(lpLogHas(r, "interactives: "));
    // the stage's one pickup (gP) stays one: copying a building adds none
    CHECK(lpLogHas(r, "pickups: 1 before the patch, 1 after (each takes one of the game's 1024 scene objects at load)") && r.pickupsAdded == 0);
}

// CsPool's free scene objects: the inactive list's nodes (CsNode: cs@0, next@4, prev@8) from its head's next round to the head, whose
// cs is 0. A pointer is read with its segment bits off and never folded into RAM: one whose node would not fit in RAM ends the count,
// and a loop that never comes back stops it at kCsPool
TEST(levelpatch_scene_objects_free)
{
    std::vector<uint8_t> ram(0x10000, 0);
    const uint32_t head = 0x100, mask = 0xFFFF;
    auto put = [&](uint32_t a, uint32_t v) { std::memcpy(ram.data() + a, &v, 4); };
    put(head + 4, head);   // empty: the head points at itself
    CHECK(lp::csFree(ram.data(), mask, head) == 0);
    put(head + 4, 0x200), put(0x200, 0x9000), put(0x204, 0x210), put(0x210, 0x90B0), put(0x214, 0x220), put(0x220, 0x9160), put(0x224, head);
    CHECK(lp::csFree(ram.data(), mask, head) == 3);
    put(0x224, 0x20000000u | head);   // the uncached segment's address of the head is the head
    CHECK(lp::csFree(ram.data(), mask, head) == 3);
    put(0x224, 0x200);   // a loop that never reaches the head
    CHECK(lp::csFree(ram.data(), mask, head) == lp::kCsPool);
    put(0x5678, 0x9210), put(0x567C, 0x200);   // what a pointer past the RAM would fold onto: a node that looks whole
    put(0x224, 0x12345678u);
    CHECK(lp::csFree(ram.data(), mask, head) == 3);
    put(0x224, mask - 6u);   // a node whose next would lie past the end
    CHECK(lp::csFree(ram.data(), mask, head) == 3);
    CHECK(lp::csFree(ram.data(), mask, 0x12340100u) == 0 && lp::csFree(ram.data(), mask, mask - 3u) == 0);   // a head out of RAM
}

// The fight's monsters at its first frame: an empty seat (0 in TheGame's monster table) is no monster,
// and of those that exist, the ones whose Monster::m_cs (+0xC) is 0 got no scene object; a pointer past the RAM is no monster
TEST(levelpatch_scene_object_monsters)
{
    std::vector<uint8_t> ram(0x10000, 0);
    const uint32_t mask = 0xFFFF;
    auto put = [&](uint32_t a, uint32_t v) { std::memcpy(ram.data() + a, &v, 4); };
    put(0x100 + 0xC, 0x9000);   // a monster with its _cs
    // 0x200: a monster without one
    lp::FightMonsters f = lp::csMonsters(ram.data(), mask, {0x100, 0, 0x200, 0x20000100u, 0, 0x12345678u, mask - 0xE});
    CHECK(f.monsters == 3 && f.without == 1);
    f = lp::csMonsters(ram.data(), mask, {0, 0, 0});
    CHECK(f.monsters == 0 && f.without == 0);
}

// The warning for a map that leaves a fight too few of the game's scene objects: the words tools/lvl.py cs_room_warning prints
TEST(levelpatch_scene_object_warning)
{
    // a stage's reserve: its measured peak rounded up to 50, never past what the stock stage leaves free
    CHECK(lp::csFightReserve({"X", 700, 587}) == 600 && lp::csFightReserve({"X", 581, 516}) == 550);
    CHECK(lp::csFightReserve({"X", 837, 3}) == 50 && lp::csFightReserve({"X", 600, 590}) == 600 && lp::csFightReserve({"X", 600, 600}) == 600);
    CHECK(lp::stageScene("CENTRAL") && lp::csFightReserve(*lp::stageScene("CENTRAL")) == 600 && !lp::stageScene("MYSTAGE"));
    for (const lp::StageScene &s : lp::kStageScene)   // every stock stage, as measured, is silent
        CHECK(lp::csRoomWarning(s.stage, "m", s.free, 16, 0, 0).empty());
    CHECK(lp::csRoomWarning("CENTRAL", "m", 600, 30, 0, 89).empty());
    CHECK(lp::csRoomWarning("CENTRAL", "m", 550, 16, 0, 40) ==
          "CENTRAL (m): with its 16 monsters this map leaves 550 of the game's 1024 scene objects for the fight, and a fight on CENTRAL "
          "takes up to 600 for debris, thrown cars, weapons and pickups. The patch adds 40 pickups (cars, tanks, crates...), one scene "
          "object each: remove about 50 of them.");
    CHECK(lp::csRoomWarning("VEGAS", "m", 490, 16, 0, 0) ==
          "VEGAS (m): with its 16 monsters this map leaves 490 of the game's 1024 scene objects for the fight, and a fight on VEGAS "
          "takes up to 500 for debris, thrown cars, weapons and pickups. The patch adds no pickup: remove about 10 objects that move or "
          "break.");
    // lvl.py's estimate can fall below 0: "none", and the shortfall is in what to remove
    CHECK(lp::csRoomWarning("CENTRAL", "m", -100, 30, 0, 682) ==
          "CENTRAL (m): with its 30 monsters this map leaves none of the game's 1024 scene objects for the fight, and a fight on CENTRAL "
          "takes up to 600 for debris, thrown cars, weapons and pickups. The patch adds 682 pickups (cars, tanks, crates...), one scene "
          "object each: remove about 700 of them.");
    // monsters with none: the harder line first, each one counted at kCsPerMonster (7.6) rounded up
    CHECK(lp::csRoomWarning("CENTRAL", "bigmap_dense", 0, 30, 2, 682) ==
          "CENTRAL (bigmap_dense): 2 of its 30 monsters got none of the game's 1024 scene objects, so they are not drawn and nothing "
          "hits them. 0 are left for the fight, and a fight on CENTRAL takes up to 600 for debris, thrown cars, weapons and pickups. The "
          "patch adds 682 pickups (cars, tanks, crates...), one scene object each: remove about 616 of them.");
    CHECK(lp::csRoomWarning("CENTRAL", "m", 0, 30, 1, 5) ==
          "CENTRAL (m): 1 of its 30 monsters got none of the game's 1024 scene objects, so it is not drawn and nothing hits it. 0 are "
          "left for the fight, and a fight on CENTRAL takes up to 600 for debris, thrown cars, weapons and pickups. The patch adds 5 "
          "pickups (cars, tanks, crates...), one scene object each: remove about 608 of them.");
    // a stage with no measurement (a custom one): only monsters with none are named
    CHECK(lp::csRoomWarning("MYSTAGE", "m", 3, 30, 0, 900).empty() && lp::csRoomWarning("MYSTAGE", "m", -10, 30, 0, 100).empty());
    CHECK(lp::csRoomWarning("MYSTAGE", "m", 0, 30, 1, 900) ==
          "MYSTAGE (m): 1 of its 30 monsters got none of the game's 1024 scene objects, so it is not drawn and nothing hits it. The "
          "patch adds 900 pickups (cars, tanks, crates...), one scene object each: remove about 8 of them.");
}

// "grid" grows the collision grid into the arena and lists every path again; a grid that does not hold the disc's is refused
TEST(levelpatch_grid)
{
    {
        Stage s;
        PatchRam p(s.im);
        const lp::Result r = p.run("{\"grid\": {\"min\": [-400, -400], \"max\": [1200, 1200]}}");
        CHECK(r.stats.at("grid cells") == 81 && lpLogHas(r, "grid: 9 x 9 cells (was 4 x 4)"));
        const uint32_t g = p.r32(lp::kBase + 8) & 0x0FFFFFFFu;   // the second root
        CHECK(g >= lp::kArena && (p.r32(g + 4) & 0xFFFF) == 9 && p.rf(g + 0xC) == -400.f);
        CHECK(!listNodesIn(p, g, lp::kArena + 0x1000000u, 0xFFFFFFFFu, 81));
    }
    {
        Stage s;
        PatchRam p(s.im);
        const std::vector<uint8_t> before = p.ram;
        const lp::Result r = p.run("{\"grid\": {\"min\": [100, 0], \"max\": [800, 800]}}");
        CHECK(lpLogHas(r, "grid skipped: \"grid\" (100 0)-(800 800) does not hold the stage's (0 0)-(800 800)") && p.ram == before);
    }
}

// The net cuts: a vehicle link that runs through a moved building's box is removed both ways
// "peds": the stage's pedestrian net replaced by segments, the disc's groups (root TRANSLATEs of id 0xBB8, count in bits 7..14) moved,
// recounted or deleted, new groups hung from the world GROUP; a group needs a node with a link near it
namespace
{
    // a stage (the move tests' one) with one pedestrian group at (150, 150, 0) of 30, and a pedestrian net of one segment
    struct PedStage
    {
        Stage s;
        uint32_t grp = 0;
        static constexpr uint32_t kNet = 0x400000;
        explicit PedStage(bool net = true)
        {
            const uint32_t nul = s.im.node(9, 0x10);
            grp = s.im.translate({nul}, 150, 150, 0, 0xBB8);
            s.im.w32(grp, s.im.r32(grp) | 30u << 7);
            s.im.roots({s.world, s.g, grp});
            (void)net;
        }
        void putNet(PatchRam &p, const std::vector<std::array<float, 3>> &pts) const
        {
            const uint16_t n = uint16_t(pts.size());
            std::memcpy(&p.ram[kNet], &n, 2);
            for (uint16_t i = 0; i < n; ++i)
            {
                const uint32_t a = kNet + 0x10 + 0x30 * i;
                std::memcpy(&p.ram[a], pts[i].data(), 12);
                p.ram[a + 0x11] = 1;
                const uint16_t other = uint16_t(i ^ 1);
                std::memcpy(&p.ram[a + 0x12], &other, 2);
                p.ram[a + 0x14] = 4;
            }
        }
        lp::Options opt() const { lp::Options o; o.nets.ped = kNet; return o; }
    };
    uint16_t netCount(const PatchRam &p) { uint16_t n; std::memcpy(&n, &p.ram[PedStage::kNet], 2); return n; }
}

TEST(levelpatch_peds_groups)
{
    PedStage ps;
    PatchRam p(ps.s.im);
    ps.putNet(p, {{{100, 100, 0}}, {{300, 100, 0}}});
    const lp::Result r = p.run("{\"objects\": [], \"peds\": {\"groups\": ["
                               "{\"handle\": \"" + hex7(ps.grp) + "\", \"from\": [150, 150, 0], \"pos\": [200, 120, 0], \"count\": 40},"
                               "{\"pos\": [250, 110, 0], \"count\": 12}, {\"pos\": [0, 0, 0], \"count\": 300}]}}", ps.opt());
    CHECK(r.stats.at("ped groups changed") == 1 && r.stats.at("ped groups added") == 1 && r.stats.at("skipped") == 1);
    CHECK(p.rf(ps.grp + 0x10) == 200.f && ((p.r32(ps.grp) >> 7) & 0xFF) == 40);
    CHECK(lpLogHas(r, "pedestrian group 2 skipped: count 300 is not 1..255"));
    // the new group hangs from a GROUP in the world GROUP's first slot, with the old child beside it
    const uint32_t wrap = p.r32(ps.s.world + 0x20) & 0x0FFFFFFFu;
    CHECK(wrap >= lp::kArena && (p.r32(wrap) & 63) == 1 && (p.r32(wrap + 8) & 0xFFFF) == 2 && p.r32(wrap + 0x20) == ps.s.mid);
    const uint32_t t = p.r32(wrap + 0x24);
    CHECK((p.r32(t) >> 18) == 0xBB8 && ((p.r32(t) >> 7) & 0xFF) == 12 && p.rf(t + 0x10) == 250.f);
    CHECK(lpLogHas(r, "pedestrians: group ") && lpLogHas(r, " walks 0-1 (200 long)"));
}

TEST(levelpatch_peds_segments_off_and_no_net)
{
    {
        PedStage ps;
        PatchRam p(ps.s.im);
        ps.putNet(p, {{{100, 100, 0}}, {{300, 100, 0}}});
        const lp::Result r = p.run("{\"peds\": {\"segments\": [{\"a\": [0, 0, 0], \"b\": [0, 400, 0], \"width\": 6},"
                                   "{\"a\": [500, 0, 0], \"b\": [500, 400, 0]}], \"off\": true}}", ps.opt());
        CHECK(r.stats.at("ped segments") == 2 && r.stats.at("ped groups off") == 1 && netCount(p) == 4);
        CHECK((p.r32(ps.grp) >> 18) == 0);   // a plain TRANSLATE now: no PedGroup
        CHECK(p.ram[PedStage::kNet + 0x10 + 0x14] == 6 && p.ram[PedStage::kNet + 0x40 + 0x30 + 0x14] == 4);
    }
    {
        PedStage ps;
        PatchRam p(ps.s.im);
        const lp::Result r = p.run("{\"peds\": {\"groups\": [{\"pos\": [10, 10, 0]}]}}", ps.opt());
        CHECK(lpLogHas(r, "pedestrian group 0 skipped: the stage has no pedestrian net"));
    }
}

TEST(levelpatch_peds_delete_limit_and_default_net)
{
    // default ped net (-100, 0, 250)-(100, 0, 250) counts as no pedestrian net
    {
        PedStage ps;
        PatchRam p(ps.s.im);
        ps.putNet(p, {{{-100, 0, 250}}, {{100, 0, 250}}});
        const lp::Result r = p.run("{\"peds\": {\"groups\": [{\"pos\": [0, 0, 250]}]}}", ps.opt());
        CHECK(lpLogHas(r, "pedestrian group 0 skipped: the stage has no pedestrian net"));
    }
    // delete a disk group, reject wrong from, enforce 20-group cap, report unused segments
    {
        PedStage ps;
        PatchRam p(ps.s.im);
        ps.putNet(p, {{{100, 100, 0}}, {{300, 100, 0}}, {{500, 100, 0}}, {{700, 100, 0}}});
        std::string gs = "{\"handle\": \"" + hex7(ps.grp) + "\", \"from\": [999, 0, 0], \"delete\": true},"
                         "{\"handle\": \"" + hex7(ps.grp) + "\", \"from\": [150, 150, 0], \"delete\": true}";
        for (int i = 0; i < 21; ++i)
            gs += ",{\"pos\": [150, 100, 0], \"count\": 10}";
        const lp::Result r = p.run("{\"peds\": {\"groups\": [" + gs + "]}}", ps.opt());
        CHECK(r.stats.at("ped groups deleted") == 1 && r.stats.at("ped groups added") == 20 && r.stats.at("skipped") == 2);
        CHECK((p.r32(ps.grp) >> 18) == 0);
        CHECK(lpLogHas(r, "not at \"from\""));
        CHECK(lpLogHas(r, "20 groups at most"));
        CHECK(lpLogHas(r, "pedestrians: nobody walks 2-3"));
    }
}

// "props": prelinked mini .NGP + .PTR + prop.json placed in the arena, with collision leaves, destructible states/debris/smoke,
// own textures (CT32 packet + VRAM bin + texInfo), and sky dome / clouds replacement
namespace
{
    struct PropMem
    {
        std::map<std::string, std::map<std::string, std::vector<uint8_t>>> files;
        static std::string up(std::string s)
        {
            for (char &c : s) c = char(std::toupper(static_cast<unsigned char>(c)));
            return s;
        }
        void put(const std::string &model, const std::string &file, const std::vector<uint8_t> &data)
        {
            files[up(model)][up(file)] = data;
        }
        void putText(const std::string &model, const std::string &file, const std::string &text)
        {
            put(model, file, std::vector<uint8_t>(text.begin(), text.end()));
        }
        lp::PropReadFn reader() const
        {
            return [this](const std::string &model, const std::string &file, std::vector<uint8_t> &out) {
                const auto mi = files.find(up(model));
                if (mi == files.end()) return false;
                const auto fi = mi->second.find(up(file));
                if (fi == mi->second.end()) return false;
                out = fi->second;
                return true;
            };
        }
    };

    // Builds a minimal prelinked mini .NGP + .PTR at kBase with an OBJECT (0xA0 bytes), optional COLL_VOL hull, optional second state,
    // optional ActDebris, and optional CT32 own-texture packet
    struct MiniProp
    {
        std::vector<uint8_t> ngp;
        std::array<std::vector<uint32_t>, 3> ptr;
        uint32_t root = 0, obj = 0, state1 = 0, act0 = 0, ownPkt = 0;

        uint32_t alloc(uint32_t sz, uint32_t align = 16)
        {
            const uint32_t off = uint32_t((ngp.size() + align - 1) & ~(align - 1));
            ngp.resize(off + sz, 0);
            return off;
        }
        void w16(uint32_t off, uint16_t v) { std::memcpy(&ngp[off], &v, 2); }
        void w32(uint32_t off, uint32_t v) { std::memcpy(&ngp[off], &v, 4); }
        void wf32(uint32_t off, float v) { std::memcpy(&ngp[off], &v, 4); }
        void ptrAt(uint32_t off, uint32_t targetOff) { w32(off, lp::kBase + targetOff); ptr[0].push_back(off); }

        uint32_t addBoxVol(float hx, float hy, float hz)
        {
            const uint32_t v = alloc(0x80, 16);
            w32(v, 10);       // COLL_VOL
            w16(v + 4, 6);    // 6 planes
            const float pl[6][4] = {{1, 0, 0, hx}, {-1, 0, 0, hx}, {0, 1, 0, hy}, {0, -1, 0, hy}, {0, 0, 1, hz}, {0, 0, -1, hz}};
            for (int i = 0; i < 6; ++i)
                for (int j = 0; j < 4; ++j) wf32(v + 0x20 + 16 * i + 4 * j, pl[i][j]);
            return v;
        }
        uint32_t addObject(uint16_t slot, bool stageCtx)
        {
            const uint32_t o = alloc(0xA0, 16);
            w32(o, 0);                            // OBJECT
            w32(o + 0xC, 0x00120000u);            // numVerts = 18 in bits 16..28
            w16(o + 0x50, slot);                  // texId slot 0
            w16(o + 0x5A, 1);                     // 1 texture
            ptr[1].push_back(o + 0x50);
            if (stageCtx)
            {
                w32(o + 0x70, slot);
                ptr[2].push_back(o + 0x70);
            }
            return o;
        }
        uint32_t addGroup(const std::vector<uint32_t> &kids, uint16_t flags = 3)
        {
            const uint32_t g = alloc(0x20 + 4 * uint32_t(kids.size()), 16);
            w32(g, 1);
            w16(g + 8, uint16_t(kids.size()));
            w16(g + 0xA, flags);
            for (size_t i = 0; i < kids.size(); ++i) ptrAt(g + 0x20 + 4 * uint32_t(i), kids[i]);
            return g;
        }
        uint32_t addOwnPacket(uint32_t w, uint32_t h)
        {
            const uint32_t pk = alloc(0x80 + 4 * w * h, 0x80);
            uint32_t lw = 0, lh = 0;
            while ((1u << lw) < w) ++lw;
            while ((1u << lh) < h) ++lh;
            w32(pk + 0xC, (lw << 8) | (lh << 12));   // PSM = 0 (CT32), TW, TH
            return pk;
        }
        std::vector<uint8_t> ptrBytes() const
        {
            std::vector<uint8_t> out;
            auto put32 = [&](uint32_t v) {
                const size_t s = out.size();
                out.resize(s + 4);
                std::memcpy(&out[s], &v, 4);
            };
            for (int k = 0; k < 3; ++k)
            {
                put32(uint32_t(ptr[k].size()));
                for (uint32_t o : ptr[k]) put32(o);
            }
            return out;
        }
        void finishHeader(uint32_t rootOff)
        {
            root = rootOff;
            w32(0, 1);
            w32(4, lp::kBase + rootOff);
        }
        static MiniProp makeBox(uint16_t slot, bool stageCtx, bool destructible = false, bool withOwn = false)
        {
            MiniProp m;
            m.alloc(0x10, 16);   // header
            if (withOwn) m.ownPkt = m.addOwnPacket(16, 16);
            m.obj = m.addObject(slot, stageCtx);
            const uint32_t vol = m.addBoxVol(20, 20, 40);
            const uint32_t cg = m.addGroup({vol}, 0x0102);
            const uint32_t r0 = m.addGroup({m.obj, cg}, 3);
            if (destructible)
            {
                const uint32_t o1 = m.addObject(slot, stageCtx);
                const uint32_t v1 = m.addBoxVol(10, 10, 10);
                const uint32_t cg1 = m.addGroup({v1}, 0x0102);
                m.state1 = m.addGroup({o1, cg1}, 3);
                m.act0 = m.alloc(0x20, 16);
                m.w32(m.act0, 0xDEAD0001u);
            }
            m.finishHeader(r0);
            return m;
        }
    };

    // A stage with one textured stage OBJECT (texId 7, recognizable 0x30 gsTexCtx) and a sky GROUP (id 2) with 2 domes and a cloud layer
    struct PropStage
    {
        Stage s;
        uint32_t texObj = 0, dome0 = 0, dome1 = 0, cloudObj = 0;
        std::array<uint8_t, 0x30> stageCtx{};

        PropStage()
        {
            texObj = s.im.node(0, 0xA0);   // OBJECT with 1 texture (texId 7)
            s.im.w16(texObj + 0x50, 7);
            s.im.w16(texObj + 0x5A, 1);
            for (uint32_t i = 0; i < 0x30; ++i)
            {
                stageCtx[i] = uint8_t(0xA0 + i);
                s.im.img[texObj - lp::kBase + 0x70 + i] = stageCtx[i];
            }
            dome0 = s.im.node(0, 0x60);
            s.im.w32(dome0, (123u << 6) | 0u);
            s.im.w32(dome0 + 0xC, 0x80050105u);   // flags outside bits 16..28 should copy; numVerts bits 16..28 should NOT copy
            s.im.w32(dome0 + 0x2C, 0x455AC000u);  // fogBurnThru 3500.f
            dome1 = s.im.node(0, 0x60);
            cloudObj = s.im.node(0, 0x60);
            s.im.w32(cloudObj, (456u << 6) | 0u);
            s.im.w32(cloudObj + 0xC, 0x40070203u);
            s.im.w32(cloudObj + 0x2C, 0x44FA0000u);
            const uint32_t ax = s.im.node(17, 0xD0);   // ANIM_XFORM -> cloudObj
            s.im.w32(ax + 4, 1);
            s.im.w32(ax + 0xCC, cloudObj);
            const uint32_t ci = s.im.node(25, 0x30);   // CHAR_INSTANCE -> ax
            s.im.w32(ci + 0x28, 1);
            s.im.w32(ci + 0x2C, ax);
            const uint32_t sky = s.im.group({dome0, dome1, ci}, 0, 0, 0, 1000, 2);
            const uint32_t extra = s.im.group({texObj}, 0, 0, 0, 1000);
            s.im.roots({s.world, s.g, sky, extra});
        }
        lp::Options opt(const PropMem &pm, uint32_t texInfoAddr = 0) const
        {
            lp::Options o;
            o.props.stage = "CENTRAL";
            o.props.modName = "testmod";
            o.props.readFile = pm.reader();
            o.props.texIds = {7, 12};
            o.props.bins[0] = {4, 1024};      // 16x16 CT32 needs 1024 bytes -> bin 0
            o.props.bins[1] = {2, 65536};     // 128x128 CT32
            o.props.nextOwnTex = 50;
            o.props.texInfoAddr = texInfoAddr;
            return o;
        }
    };
}

TEST(levelpatch_props_static)
{
    PropStage ps;
    PatchRam p(ps.s.im);
    // vehicle link crossing (300, 400): the placed prop's footprint must cut it
    const uint32_t net = 0x400000;
    auto nodeAt = [&](uint32_t i, float x, float y, uint16_t other) {
        const uint32_t n = net + 0x10 + 0x30 * i;
        std::memcpy(&p.ram[n], &x, 4), std::memcpy(&p.ram[n + 4], &y, 4);
        p.ram[n + 0x11] = 1;
        std::memcpy(&p.ram[n + 0x12], &other, 2);
        p.ram[n + 0x14] = 1;
    };
    p.ram[net] = 2;
    nodeAt(0, 250, 400, 1), nodeAt(1, 350, 400, 0);

    const MiniProp mp = MiniProp::makeBox(0, true);
    PropMem pm;
    pm.put("CRATE", "CRATE.NGP", mp.ngp);
    pm.put("CRATE", "CRATE.PTR", mp.ptrBytes());
    pm.putText("CRATE", "prop.json",
               "{\"format\": 1, \"model\": \"CRATE\", \"stage\": \"CENTRAL\", \"textures\": [{\"slot\": 0, \"texId\": 7}]}");
    lp::Options opt = ps.opt(pm);
    opt.nets.fodder = net;
    const lp::Result r = p.run(
        "{\"props\": [{\"model\": \"crate\", \"pos\": [300, 400, 0]},"
        "{\"model\": \"CRATE\", \"pos\": [500, 400, 10], \"heading\": 90, \"pitch\": 10, \"roll\": -5}]}", opt);
    CHECK(r.stats.at("prop models") == 1 && r.stats.at("props") == 2 && r.stats.at("prop paths") == 2);
    CHECK(lpLogHas(r, "props: the stage's .TEX has 2 textures"));
    CHECK(lpLogHas(r, "props: CRATE tex7 <- context of OBJECT "));
    CHECK(lpLogHas(r, "vehicles: link 0-1 cut"));
    CHECK(p.ram[net + 0x10 + 0x11] == 0);   // cut by prop 0's footprint
    // world GROUP slot 0 -> wrap GROUP (flags 7, 3 children: old mid + 2 props)
    const uint32_t wrap = p.r32(ps.s.world + 0x20) & 0x0FFFFFFFu;
    CHECK(wrap >= lp::kArena && (p.r32(wrap) & 63) == 1 && (p.r32(wrap + 8) & 0xFFFF) == 3 && p.r32(wrap + 0x20) == ps.s.mid);
    const uint32_t t0 = p.r32(wrap + 0x24), t1 = p.r32(wrap + 0x28);
    CHECK((p.r32(t0) & 63) == 3 && p.rf(t0 + 0x10) == 300.f && p.rf(t0 + 0x14) == 400.f);
    CHECK((p.r32(t1) & 63) == 4 && p.rf(t1 + 0x40) == 500.f && p.rf(t1 + 0x44) == 400.f && p.rf(t1 + 0x48) == 10.f);
    // model relocated to 0x80-aligned arena address; OBJECT got texId 7 and stageCtx
    const uint32_t root = p.r32(t0 + 0x1C);
    const uint32_t at = root - mp.root;
    CHECK(at >= lp::kArena && (at % 0x80) == 0);
    const uint32_t obj = at + mp.obj;
    uint16_t tid = 0;
    std::memcpy(&tid, &p.ram[obj + 0x50], 2);
    CHECK(tid == 7);
    CHECK(std::memcmp(&p.ram[obj + 0x70], ps.stageCtx.data(), 0x30) == 0);
    CHECK(r.after.find("0 off") != std::string::npos);
}

TEST(levelpatch_props_destructible_and_smoke)
{
    PropStage ps;
    PatchRam p(ps.s.im);
    const MiniProp mp = MiniProp::makeBox(0, true, true);
    std::string emitHex(0x60 * 2, '0');
    emitHex[0] = '1', emitHex[1] = '6';   // byte 0 = 0x16 = 22 (PART_EMITTER)
    emitHex[8] = 'A', emitHex[9] = 'B';   // marker byte
    PropMem pm;
    pm.put("TOWER", "TOWER.NGP", mp.ngp);
    pm.put("TOWER", "TOWER.PTR", mp.ptrBytes());
    pm.putText("TOWER", "prop.json",
               "{\"format\": 1, \"model\": \"TOWER\", \"stage\": \"CENTRAL\", \"textures\": [{\"slot\": 0, \"texId\": 7}],"
               "\"destructible\": {\"class\": 3, \"states\": [\"" + hex7(lp::kBase + mp.root) + "\", \"" + hex7(lp::kBase + mp.state1) + "\"],"
               "\"actions\": [\"" + hex7(lp::kBase + mp.act0) + "\", null],"
               "\"smoke\": {\"1\": [{\"node\": \"" + emitHex + "\"}]}}}");
    const lp::Result r = p.run(
        "{\"props\": [{\"model\": \"TOWER\", \"pos\": [250, 250, 0]}, {\"model\": \"TOWER\", \"pos\": [450, 250, 0]}]}", ps.opt(pm));
    CHECK(r.stats.at("props") == 2 && r.stats.at("prop paths") == 4 && r.stats.at("smoke emitters") == 2);
    CHECK(lpLogHas(r, "props: TOWER is destructible: 2 states, hit point class 3 (100 hit points)"));
    CHECK(lpLogHas(r, "props: TOWER has smoke: 1 emitters in state 1"));
    CHECK(lpLogHas(r, " of 1024 with the props (2 destructible props, one slot each)"));
    const uint32_t wrap = p.r32(ps.s.world + 0x20) & 0x0FFFFFFFu;
    const uint32_t t0 = p.r32(wrap + 0x24), t1 = p.r32(wrap + 0x28);
    const uint32_t ist0 = p.r32(t0 + 0x1C), ist1 = p.r32(t1 + 0x1C);
    const uint32_t d0 = p.r32(ist0 + 0xC), d1 = p.r32(ist1 + 0xC);
    CHECK((p.r32(ist0) & 63) == 39 && (p.r32(d0) & 63) == 31);
    CHECK((p.r32(d0 + 4) & 0xFFFF) == 3 && ((p.r32(d0 + 8) >> 16) & 0xFFFF) == 2);
    CHECK((p.r32(d0 + 0xC + 8) & 0xFFFF) == 32768 && (p.r32(d0 + 0xC + 12 + 8) & 0xFFFF) == 0);
    // relocated ActDebris on state 0, null on state 1
    const uint32_t actPtr = p.r32(d0 + 0xC + 4);
    CHECK(actPtr >= lp::kArena && p.r32(actPtr) == 0xDEAD0001u && p.r32(d0 + 0xC + 12 + 4) == 0);
    // each instance has its own state 1 GROUP and its own smoke emitter copy
    const uint32_t sr0 = p.r32(d0 + 0xC + 12), sr1 = p.r32(d1 + 0xC + 12);
    CHECK(sr0 != sr1 && (p.r32(sr0 + 8) & 0xFFFF) == 3 && (p.r32(sr1 + 8) & 0xFFFF) == 3);
    const uint32_t em0 = p.r32(sr0 + 0x28), em1 = p.r32(sr1 + 0x28);
    CHECK(em0 != em1 && p.ram[em0] == 22 && p.ram[em0 + 4] == 0xAB && p.ram[em1] == 22);
    CHECK(r.after.find("0 off") != std::string::npos);
}

TEST(levelpatch_props_own_texture)
{
    constexpr uint32_t kTexInfo = 0x50F100;
    const MiniProp mp = MiniProp::makeBox(0, false, false, true);
    PropMem pm;
    pm.put("SIGN", "SIGN.NGP", mp.ngp);
    pm.put("SIGN", "SIGN.PTR", mp.ptrBytes());
    pm.putText("SIGN", "prop.json",
               "{\"format\": 1, \"model\": \"SIGN\", \"stage\": \"CENTRAL\", \"textures\": ["
               "{\"slot\": 0, \"packet\": \"" + hex7(mp.ownPkt) + "\", \"game\": [16, 16], \"png\": \"SIGN_T0.png\"}]}");
    // valid placement: writes packet texId + bin bits, texInfo[50], and Result::ownTex
    {
        PropStage ps;
        PatchRam p(ps.s.im);
        const lp::Result r = p.run("{\"props\": [{\"model\": \"SIGN\", \"pos\": [300, 300, 0]}]}", ps.opt(pm, kTexInfo));
        CHECK(r.stats.at("props") == 1 && r.ownTex.size() == 1);
        CHECK(r.ownTex[0].texId == 50 && r.ownTex[0].model == "SIGN" && r.ownTex[0].png == "SIGN_T0.png" && r.ownTex[0].w == 16);
        CHECK(lpLogHas(r, "props: SIGN SIGN_T0.png: own texture 16x16, bin of 1024 bytes"));
        const uint32_t pk = p.r32(kTexInfo + 16 * 50);
        CHECK(pk >= lp::kArena && (pk % 0x80) == 0);
        CHECK((p.r32(pk + 8) & 0xFFFF) == 50 && (p.r32(pk + 0xC) >> 27) == 0);
        CHECK(p.r32(kTexInfo + 16 * 50 + 4) == (1u << 14));   // tbw=1, bin=0
    }
    // rolled-back model (entry out of grid): texInfo must stay untouched and ownTex empty
    {
        PropStage ps;
        PatchRam p(ps.s.im);
        const lp::Result r = p.run("{\"props\": [{\"model\": \"SIGN\", \"pos\": [9999, 9999, 0]}]}", ps.opt(pm, kTexInfo));
        CHECK(r.stats.at("skipped") == 1 && r.ownTex.empty() && p.r32(kTexInfo + 16 * 50) == 0);
    }
    // image bigger than every bin: refused
    {
        PropStage ps;
        PatchRam p(ps.s.im);
        lp::Options opt = ps.opt(pm, kTexInfo);
        opt.props.bins[0] = {4, 512};
        opt.props.bins[1] = {0, 0};
        const lp::Result r = p.run("{\"props\": [{\"model\": \"SIGN\", \"pos\": [300, 300, 0]}]}", opt);
        CHECK(lpLogHas(r, "is bigger than every texture bin of the stage") && r.ownTex.empty());
    }
}

TEST(levelpatch_props_sky_dome_and_clouds)
{
    PropStage ps;
    PatchRam p(ps.s.im);
    const MiniProp dome = MiniProp::makeBox(0, true);
    const MiniProp clouds = MiniProp::makeBox(0, true);
    PropMem pm;
    pm.put("DOME", "DOME.NGP", dome.ngp);
    pm.put("DOME", "DOME.PTR", dome.ptrBytes());
    pm.putText("DOME", "prop.json",
               "{\"format\": 1, \"model\": \"DOME\", \"stage\": \"CENTRAL\", \"textures\": [{\"slot\": 0, \"texId\": 7}]}");
    pm.put("CLOUDS", "CLOUDS.NGP", clouds.ngp);
    pm.put("CLOUDS", "CLOUDS.PTR", clouds.ptrBytes());
    pm.putText("CLOUDS", "prop.json",
               "{\"format\": 1, \"model\": \"CLOUDS\", \"stage\": \"CENTRAL\", \"textures\": [{\"slot\": 0, \"texId\": 7}]}");
    const lp::Result r = p.run(
        "{\"props\": [{\"model\": \"DOME\", \"sky\": true}, {\"model\": \"CLOUDS\", \"sky\": \"clouds\"},"
        "{\"model\": \"DOME\", \"sky\": \"clouds\"}]}", ps.opt(pm));
    CHECK(r.stats.at("sky domes replaced") == 2 && r.stats.at("sky clouds replaced") == 1 && r.stats.at("skipped") == 1);
    CHECK(lpLogHas(r, "sky: model DOME (1 objects) replaces 2 domes"));
    CHECK(lpLogHas(r, "sky: model CLOUDS (1 objects) replaces 1 cloud layer"));
    CHECK(lpLogHas(r, "sky skipped: model DOME: a model cannot be both the dome and the clouds"));
    // dome prop's OBJECT copied word 0, flags (keeping its own numVerts 18 in bits 16..28), and fogBurnThru from dome0
    const uint32_t skyRoot = p.r32(lp::kBase + 4 + 4 * 2);
    const uint32_t newDome = p.r32(skyRoot + 0x20), emptyDome = p.r32(skyRoot + 0x24);
    CHECK(newDome >= lp::kArena && emptyDome >= lp::kArena && (p.r32(emptyDome) & 63) == 1 && (p.r32(emptyDome + 8) & 0xFFFF) == 0);
    const uint32_t domeObj = p.r32(newDome + 0x20);
    CHECK(p.r32(domeObj) == ((123u << 6) | 0u));
    CHECK(p.r32(domeObj + 0xC) == ((0x80050105u & ~(0x1FFFu << 16)) | 0x00120000u));
    CHECK(p.r32(domeObj + 0x2C) == 0x455AC000u);
}

TEST(levelpatch_props_refusals)
{
    PropStage ps;
    const MiniProp mp = MiniProp::makeBox(0, true);
    PropMem pm;
    pm.put("OTHER", "OTHER.NGP", mp.ngp);
    pm.put("OTHER", "OTHER.PTR", mp.ptrBytes());
    pm.putText("OTHER", "prop.json",
               "{\"format\": 1, \"model\": \"OTHER\", \"stage\": \"BAYTOWN\", \"textures\": [{\"slot\": 0, \"texId\": 7}]}");
    pm.put("BADTEX", "BADTEX.NGP", mp.ngp);
    pm.put("BADTEX", "BADTEX.PTR", mp.ptrBytes());
    pm.putText("BADTEX", "prop.json",
               "{\"format\": 1, \"model\": \"BADTEX\", \"stage\": \"CENTRAL\", \"textures\": [{\"slot\": 0, \"texId\": 12}]}");
    {
        PatchRam p(ps.s.im);
        const std::vector<uint8_t> before = p.ram;
        const lp::Result r = p.run(
            "{\"props\": [42, {\"model\": \"MISSING\", \"pos\": [100, 100, 0]}, {\"model\": \"OTHER\", \"pos\": [100, 100, 0]},"
            "{\"model\": \"BADTEX\", \"pos\": [100, 100, 0]}, {\"model\": \"OTHER\"}]}", ps.opt(pm));
        CHECK(r.stats.at("skipped") == 5 && r.arenaTop == lp::kArena && p.ram == before);
        CHECK(lpLogHas(r, "prop 0 skipped: not an object"));
        CHECK(lpLogHas(r, "prop 4 skipped: without \"pos\" [x, y, z]"));
        CHECK(lpLogHas(r, "model MISSING not in testmod/props"));
        CHECK(lpLogHas(r, "model OTHER is a prop of BAYTOWN, not of CENTRAL"));
        CHECK(lpLogHas(r, "no OBJECT of the stage draws with tex12"));
    }
    // custom stage with baseStage == BAYTOWN accepts OTHER
    {
        PatchRam p(ps.s.im);
        lp::Options opt = ps.opt(pm);
        opt.props.stage = "MYBAY";
        opt.props.baseStage = "BAYTOWN";
        const lp::Result r = p.run("{\"props\": [{\"model\": \"OTHER\", \"pos\": [300, 300, 0]}]}", opt);
        CHECK(r.stats.at("props") == 1);
    }
}

// Malformed prop hierarchies: a cycle must terminate in O(V) with each node visited once, an over-long chain (depth > 16) stops
// cleanly, and a model with more than 1024 collision chains is refused with the arena rolled back
TEST(levelpatch_props_malformed_chains)
{
    // 1. Cyclic prop: g0 -> [g1, vol], g1 -> [g0, g0, vol]; visited set keeps it to 1 path instead of exponential duplication
    {
        PropStage ps;
        PatchRam p(ps.s.im);
        MiniProp m;
        m.alloc(0x10, 16);
        m.obj = m.addObject(0, true);
        const uint32_t vol = m.addBoxVol(20, 20, 40);
        const uint32_t g1 = m.addGroup({vol, vol, vol}, 3);   // children patched into cycle below
        const uint32_t g0 = m.addGroup({m.obj, g1, vol}, 3);
        // g1[0] = g0, g1[1] = g0, g1[2] = vol (already relocated via ptr[0])
        m.w32(g1 + 0x20, lp::kBase + g0);
        m.w32(g1 + 0x24, lp::kBase + g0);
        m.finishHeader(g0);
        PropMem pm;
        pm.put("CYCLIC", "CYCLIC.NGP", m.ngp);
        pm.put("CYCLIC", "CYCLIC.PTR", m.ptrBytes());
        pm.putText("CYCLIC", "prop.json",
                   "{\"format\": 1, \"model\": \"CYCLIC\", \"stage\": \"CENTRAL\", \"textures\": [{\"slot\": 0, \"texId\": 7}]}");
        const lp::Result r = p.run("{\"props\": [{\"model\": \"CYCLIC\", \"pos\": [300, 300, 0]}]}", ps.opt(pm));
        CHECK(r.stats.at("props") == 1 && r.stats.at("prop paths") == 1);
    }
    // 2. Over-long chain (depth 20 > 16): stops cleanly at depth cap without hanging or adding a broken path
    {
        PropStage ps;
        PatchRam p(ps.s.im);
        MiniProp m;
        m.alloc(0x10, 16);
        m.obj = m.addObject(0, true);
        uint32_t cur = m.addBoxVol(20, 20, 40);
        for (int d = 0; d < 20; ++d) cur = m.addGroup({cur}, 3);
        const uint32_t root = m.addGroup({m.obj, cur}, 3);
        m.finishHeader(root);
        PropMem pm;
        pm.put("DEEP", "DEEP.NGP", m.ngp);
        pm.put("DEEP", "DEEP.PTR", m.ptrBytes());
        pm.putText("DEEP", "prop.json",
                   "{\"format\": 1, \"model\": \"DEEP\", \"stage\": \"CENTRAL\", \"textures\": [{\"slot\": 0, \"texId\": 7}]}");
        const lp::Result r = p.run("{\"props\": [{\"model\": \"DEEP\", \"pos\": [300, 300, 0]}]}", ps.opt(pm));
        CHECK(r.stats.at("props") == 1 && !r.stats.count("prop paths"));
    }
    // 3. Over-cap prop (1025 distinct collision leaves > 1024 cap): model refused and arena rolled back
    {
        PropStage ps;
        PatchRam p(ps.s.im);
        MiniProp m;
        m.alloc(0x10, 16);
        m.obj = m.addObject(0, true);
        std::vector<uint32_t> kids{m.obj};
        for (int i = 0; i < 1025; ++i) kids.push_back(m.addBoxVol(5, 5, 5));
        const uint32_t root = m.addGroup(kids, 3);
        m.finishHeader(root);
        PropMem pm;
        pm.put("HUGE", "HUGE.NGP", m.ngp);
        pm.put("HUGE", "HUGE.PTR", m.ptrBytes());
        pm.putText("HUGE", "prop.json",
                   "{\"format\": 1, \"model\": \"HUGE\", \"stage\": \"CENTRAL\", \"textures\": [{\"slot\": 0, \"texId\": 7}]}");
        const lp::Result r = p.run("{\"props\": [{\"model\": \"HUGE\", \"pos\": [300, 300, 0]}]}", ps.opt(pm));
        CHECK(r.stats.at("skipped") == 1 && !r.stats.count("props") && r.arenaTop == lp::kArena);
        CHECK(lpLogHas(r, "more than 1024 collision leaves"));
    }
}

// Runtime texId scans (loadedTexIds / maxLoadedTexId): retail 14-slot fileStatus and 32-slot bigfight FileTable, including size-0 stop
TEST(levelpatch_texid_scans)
{
    auto writeTexFile = [](std::vector<uint8_t> &ram, uint32_t base, const std::vector<uint16_t> &ids, uint16_t garbageAfterZero) {
        auto w16 = [&](uint32_t a, uint16_t v) { std::memcpy(&ram[a], &v, 2); };
        auto w32 = [&](uint32_t a, uint32_t v) { std::memcpy(&ram[a], &v, 4); };
        w32(base + 4, 1);   // packets start at base + 16
        uint32_t off = base + 16;
        for (uint16_t id : ids)
        {
            w32(off, 2u << 2);   // size: 2 qwords = 32 bytes
            w16(off + 8, id);
            off += 32;
        }
        // terminator packet (size == 0) followed by garbage with a high texId that must not be read
        w32(off, 0);
        w16(off + 8, 9);   // last valid header id before breaking on size == 0
        w32(off + 32, 2u << 2);
        w16(off + 32 + 8, garbageAfterZero);
        return off + 64;
    };
    // 1. Retail 14-slot fileStatus
    {
        std::vector<uint8_t> ram(64u << 20);
        auto w32 = [&](uint32_t a, uint32_t v) { std::memcpy(&ram[a], &v, 4); };
        constexpr uint32_t fs = wotm::sym::fileStatus;
        const uint32_t t0 = 0x100000, t1 = writeTexFile(ram, t0, {5, 12, 7}, 950);
        const uint32_t t2 = writeTexFile(ram, t1, {80, 120}, 960);
        const uint32_t r0 = 0x120000, r1 = writeTexFile(ram, r0, {210}, 970);
        ram[fs + 0x38] = 2;   // 2 .TEX files
        w32(fs + 0, t0), w32(fs + 4, t1), w32(fs + 8, t2);
        ram[fs + 0xB0] = 1;   // 1 .RTX file
        w32(fs + 0x78, r0), w32(fs + 0x7C, r1);
        const std::vector<uint32_t> stageIds = lp::loadedTexIds(ram.data());
        CHECK((stageIds == std::vector<uint32_t>{5, 7, 9, 12}));
        CHECK(lp::maxLoadedTexId(ram.data()) == 210);
    }
    // 2. 32-slot bigfight FileTable: slot 15 (past retail's 14-slot cap) holds the highest texId so maxLoadedTexId proves it was scanned
    {
        std::vector<uint8_t> ram(64u << 20);
        auto w32 = [&](uint32_t a, uint32_t v) { std::memcpy(&ram[a], &v, 4); };
        w32(wotm::bigfight::kBase, wotm::bigfight::kMarker);
        const uint32_t texArr = wotm::bigfight::FileTable::arrayAt(wotm::bigfight::Kind::kTex);
        const uint32_t resArr = wotm::bigfight::FileTable::arrayAt(wotm::bigfight::Kind::kRes);
        uint32_t cur = 0x100000;
        for (uint32_t i = 0; i < 16; ++i)
        {
            w32(texArr + 4 * i, cur);
            cur = writeTexFile(ram, cur, {uint16_t(i == 15 ? 410 : 10 + i * 15)}, 990);
        }
        w32(texArr + 4 * 16, cur);
        w32(wotm::bigfight::FileTable::countAt(wotm::bigfight::Kind::kTex), 16);
        const uint32_t r0 = 0x180000, r1 = writeTexFile(ram, r0, {250}, 995);
        w32(resArr, r0), w32(resArr + 4, r1);
        w32(wotm::bigfight::FileTable::countAt(wotm::bigfight::Kind::kRes), 1);
        const std::vector<uint32_t> stageIds = lp::loadedTexIds(ram.data());
        CHECK((stageIds == std::vector<uint32_t>{9, 10}));
        CHECK(lp::maxLoadedTexId(ram.data()) == 410);
    }
}

// With the big-map gate the game reads the moved nets above the 64 MB layout (wotm_bigmap.hpp kFodderNet): the patch cuts them there,
// folding addresses by the RAM it was given (128 MB), not by a 64 MB build's mask
TEST(levelpatch_cuts_the_moved_nets_on_128_mb)
{
    Stage s;
    PatchRam p(s.im, 128);
    const uint32_t net = 0x7E24000;
    auto nodeAt = [&](uint32_t i, float x, float y, uint16_t other) {
        const uint32_t n = net + 0x10 + 0x30 * i;
        std::memcpy(&p.ram[n], &x, 4), std::memcpy(&p.ram[n + 4], &y, 4);
        p.ram[n + 0x11] = 1;
        std::memcpy(&p.ram[n + 0x12], &other, 2);
        p.ram[n + 0x14] = 1;
    };
    p.ram[net] = 2;
    nodeAt(0, 250, 400, 1), nodeAt(1, 350, 400, 0);
    lp::Options opt;
    opt.bigMap = true, opt.ramSize = 128u << 20;
    opt.nets.fodder = net;
    const lp::Result r = p.run("{\"objects\": [{\"handle\": \"" + hex7(s.tC) + "\", \"from\": [700, 700, 0], \"pos\": [300, 400, 0]}]}", opt);
    CHECK(lpLogHas(r, "vehicles: link 0-1 cut"));
    CHECK(p.ram[net + 0x10 + 0x11] == 0 && p.ram[net + 0x40 + 0x11] == 0);
    CHECK(p.ram[(net & 0x3FFFFFFu) + 0x10] == 0);   // nothing written where a 64 MB mask would fold it
}

TEST(levelpatch_cuts_vehicle_links)
{
    Stage s;
    PatchRam p(s.im);
    const uint32_t net = 0x400000;   // a PathNet in the low RAM: u16 count, nodes of 0x30 from +0x10 (pos, type +0x10, links +0x11)
    auto nodeAt = [&](uint32_t i, float x, float y, uint16_t other) {
        const uint32_t n = net + 0x10 + 0x30 * i;
        std::memcpy(&p.ram[n], &x, 4), std::memcpy(&p.ram[n + 4], &y, 4);
        p.ram[n + 0x11] = 1;
        std::memcpy(&p.ram[n + 0x12], &other, 2);
        p.ram[n + 0x14] = 1;   // width 1: a lane of 10 to each side
    };
    p.ram[net] = 3;
    nodeAt(0, 250, 400, 1), nodeAt(1, 350, 400, 0), nodeAt(2, 600, 100, 1);
    lp::Options opt;
    opt.nets.fodder = net;
    const lp::Result r = p.run("{\"objects\": [{\"handle\": \"" + hex7(s.tC) + "\", \"from\": [700, 700, 0], \"pos\": [300, 400, 0]}]}", opt);
    CHECK(lpLogHas(r, "vehicles: link 0-1 cut"));
    CHECK(p.ram[net + 0x10 + 0x11] == 0 && p.ram[net + 0x40 + 0x11] == 0 && p.ram[net + 0x70 + 0x11] == 1);
    // an unlinked ped node compacted by cutNets must also be written back to RAM
    {
        Stage s2;
        PatchRam p2(s2.im);
        const uint32_t pedNet = 0x410000;
        uint16_t cnt = 3;
        std::memcpy(&p2.ram[pedNet], &cnt, 2);
        auto pedAt = [&](uint32_t i, float x, float y, int links, uint16_t other) {
            const uint32_t n = pedNet + 0x10 + 0x30 * i;
            std::memcpy(&p2.ram[n], &x, 4), std::memcpy(&p2.ram[n + 4], &y, 4);
            p2.ram[n + 0x11] = uint8_t(links);
            if (links) std::memcpy(&p2.ram[n + 0x12], &other, 2), p2.ram[n + 0x14] = 4;
        };
        pedAt(0, 0, 0, 0, 0), pedAt(1, 10, 10, 1, 2), pedAt(2, 10, 200, 1, 1);
        lp::Options o2;
        o2.nets.ped = pedNet;
        const lp::Result r2 = p2.run("{\"objects\": [{\"handle\": \"" + hex7(s2.tC) + "\", \"from\": [700, 700, 0], \"pos\": [300, 400, 0]}]}", o2);
        CHECK(lpLogHas(r2, "pedestrians: 1 nodes removed, 2 left"));
        std::memcpy(&cnt, &p2.ram[pedNet], 2);
        CHECK(cnt == 2);
    }
}

namespace
{
    // A POLY_COLL leaf with one block of triangles (a coll_ mesh, local coordinates). Block: vertices +0, numPolys u16 +4, numBoxes
    // u16 +6, polys of 8 bytes (three vertex indices first) from +0x18 + 14 * numBoxes.
    struct Mesh
    {
        std::vector<std::array<float, 3>> vs;
        std::vector<std::array<uint8_t, 3>> tris;
        void quad(uint8_t a, uint8_t b, uint8_t c, uint8_t d) { tris.push_back({a, b, c}), tris.push_back({a, c, d}); }
        // a square of half side h at height z, its z per corner (-x-y, +x-y, +x+y, -x+y) when given
        void floor(float cx, float cy, float h, std::array<float, 4> z)
        {
            const uint8_t k = uint8_t(vs.size());
            vs.push_back({cx - h, cy - h, z[0]}), vs.push_back({cx + h, cy - h, z[1]}), vs.push_back({cx + h, cy + h, z[2]}),
                vs.push_back({cx - h, cy + h, z[3]});
            quad(k, uint8_t(k + 1), uint8_t(k + 2), uint8_t(k + 3));
        }
        // four vertical walls of a square of half side h from z0 to z1, and its roof when asked
        void box(float cx, float cy, float h, float z0, float z1, bool roof)
        {
            const uint8_t k = uint8_t(vs.size());
            const float xy[4][2] = {{cx - h, cy - h}, {cx + h, cy - h}, {cx + h, cy + h}, {cx - h, cy + h}};
            for (const auto &q : xy) vs.push_back({q[0], q[1], z0});
            for (const auto &q : xy) vs.push_back({q[0], q[1], z1});
            for (uint8_t i = 0; i < 4; ++i)
                quad(uint8_t(k + i), uint8_t(k + (i + 1) % 4), uint8_t(k + 4 + (i + 1) % 4), uint8_t(k + 4 + i));
            if (roof) quad(uint8_t(k + 4), uint8_t(k + 5), uint8_t(k + 6), uint8_t(k + 7));
        }
        uint32_t put(Img &im) const
        {
            const uint32_t v = im.alloc(12 * uint32_t(vs.size()));
            for (uint32_t i = 0; i < vs.size(); ++i)
                for (uint32_t c = 0; c < 3; ++c) im.wf(v + 12 * i + 4 * c, vs[i][c]);
            const uint32_t blk = im.alloc(0x18 + 8 * uint32_t(tris.size()));
            im.w32(blk, v), im.w16(blk + 4, uint16_t(tris.size())), im.w16(blk + 6, 0);
            for (uint32_t i = 0; i < tris.size(); ++i)
                for (uint32_t j = 0; j < 3; ++j) *im.at(blk + 0x18 + 8 * i + j) = tris[i][j];
            const uint32_t leaf = im.node(42, 0x10);
            im.w32(leaf + 4, 1), im.w32(leaf + 8, blk);
            return leaf;
        }
    };
    // The move tests' stage with piece C's collision leaf a coll_ mesh, and a vehicle link and a pedestrian pair that run along
    // y = 400 at ground height from x 240 to 360, across (300, 400) where the patch puts C
    struct MeshNetStage
    {
        Stage s;
        static constexpr uint32_t kCar = 0x400000, kPed = 0x410000;
        explicit MeshNetStage(const Mesh &m)
        {
            const uint32_t mesh = m.put(s.im);
            s.im.w32(s.tC + 0x1C + 4, mesh);         // tC = {OBJECT, leaf}
            s.im.w32(s.pC + 0x24 + 8, mesh);         // pC = {world, tC, leaf}
        }
        static void put(PatchRam &p, uint32_t net, uint8_t width)
        {
            uint16_t n = 2;
            std::memcpy(&p.ram[net], &n, 2);
            const float xs[2] = {240, 360}, y = 400;
            for (uint16_t i = 0; i < 2; ++i)
            {
                const uint32_t a = net + 0x10 + 0x30 * i;
                std::memcpy(&p.ram[a], &xs[i], 4), std::memcpy(&p.ram[a + 4], &y, 4);
                const uint16_t other = uint16_t(i ^ 1);
                p.ram[a + 0x11] = 1, std::memcpy(&p.ram[a + 0x12], &other, 2), p.ram[a + 0x14] = width;
            }
        }
        lp::Result run(PatchRam &p) const
        {
            put(p, kCar, 1), put(p, kPed, 4);
            lp::Options o;
            o.nets.fodder = kCar, o.nets.ped = kPed;
            return p.run("{\"objects\": [{\"handle\": \"" + hex7(s.tC) + "\", \"from\": [700, 700, 0], \"pos\": [300, 400, 0]}]}", o);
        }
        // run, and whether the vehicle link and the pedestrian segment were cut
        std::pair<bool, bool> cuts()
        {
            PatchRam p(s.im);
            const lp::Result r = run(p);
            CHECK(r.stats.at("moved") == 1);
            const bool car = lpLogHas(r, "vehicles: link 0-1 cut");
            CHECK(car == (p.ram[kCar + 0x10 + 0x11] == 0));
            return {car, lpLogHas(r, "pedestrians: ")};
        }
    };
}

// A moved coll_ mesh cuts a vehicle link or a pedestrian segment where its floor passes 40 to 100 units above the lane (lvl.py
// Surface) or where the lane is inside its walls (vertical triangles reaching into that band, closed around the point): flat ground
// and a gentle slope under the lane cut nothing, a deck 45 units up cuts, a building (walls and a roof 300 up) cuts, a bridge deck
// 150 up on two pylons beside the lane does not. The numbers behind the wall test (a ground lane through the middle of each tall
// stock building moved by a patch, cut by the floor test alone): CENTRAL 15 of 85, VEGAS 76 of 146, METRO 66 of 238.
TEST(levelpatch_mesh_cuts_nets_by_its_triangles)
{
    auto cuts = [](const Mesh &m) { MeshNetStage ms(m); return ms.cuts(); };
    Mesh flat, slope, deck, building, bridge;
    flat.floor(0, 0, 60, {0, 0, 0, 0});
    slope.floor(0, 0, 60, {0, 30, 30, 0});
    deck.floor(0, 0, 60, {45, 45, 45, 45});
    building.box(0, 0, 30, 0, 300, true);
    bridge.floor(0, 0, 60, {150, 150, 150, 150});
    bridge.box(0, -45, 8, 0, 150, false), bridge.box(0, 45, 8, 0, 150, false);
    CHECK(cuts(flat) == std::make_pair(false, false));
    CHECK(cuts(slope) == std::make_pair(false, false));
    CHECK(cuts(deck) == std::make_pair(true, true));
    CHECK(cuts(building) == std::make_pair(true, true));
    CHECK(cuts(bridge) == std::make_pair(false, false));
    // an open building (no east wall) whose west wall stands 40 units into the lane's east end: from the lane's west part a ray to +X
    // crosses that one wall, but those points are outside the mesh's footprint and stay free. The pedestrian pair keeps its west piece.
    {
        Mesh open;
        const uint8_t k = 0;
        open.vs = {{40, -20, 0}, {80, -20, 0}, {80, 20, 0}, {40, 20, 0}, {40, -20, 300}, {80, -20, 300}, {80, 20, 300}, {40, 20, 300}};
        open.quad(k, 1, 5, 4), open.quad(3, 0, 4, 7), open.quad(2, 3, 7, 6);   // south, west, north
        MeshNetStage ms(open);
        PatchRam p(ms.s.im);
        const lp::Result r = ms.run(p);
        uint16_t n = 0;
        std::memcpy(&n, &p.ram[MeshNetStage::kPed], 2);
        CHECK(lpLogHas(r, "vehicles: link 0-1 cut") && n >= 2 && p.ram[MeshNetStage::kPed + 0x10 + 0x11] == 1);
    }
    // a mesh past the Surface's limits (a corner 2e6 out) keeps the box rule: the vehicle link through its box is cut, the
    // pedestrians walk over a box that low
    Mesh huge = flat;
    huge.vs[0][0] = -2e6f;
    CHECK(cuts(huge) == std::make_pair(true, false));
}

// "clear": "scenery" keeps the whole tree under a node the game finds by its id (dbProcInteractive): the particle textures' GROUPs
// (0x1B58..0x1C1F) give the pedestrians' and the dust's texture through their child OBJECT 0. The bare scenery around them goes.
TEST(levelpatch_clear_keeps_what_the_game_finds_by_id)
{
    Stage s;
    const uint32_t texObj = s.im.object(), texColl = s.im.polycoll();
    const uint32_t texGrp = s.im.group({texObj, texColl}, 0, 0, 0, 20, 0x1B58);
    const uint32_t bare = s.im.object();
    const uint32_t extra = s.im.group({texGrp, bare}, 400, 400, 0, 600);
    const uint32_t texPath = s.im.path(0, 0, 0, 10, 10, 10, {extra, texGrp, texColl});
    s.im.link(s.g, {texPath});
    s.im.roots({s.world, s.g, extra});
    PatchRam p(s.im);
    const lp::Result r = p.run("{\"clear\": \"scenery\"}");
    CHECK(r.stats.at("scenery cleared") >= 1);
    CHECK(p.r32(texGrp + 0x20) == texObj);                    // the texture's OBJECT stays its child 0
    CHECK((p.r32(p.r32(extra + 0x24) & 0x0FFFFFFFu) & 63) == 9);   // the bare OBJECT beside it is out (a NULL node)
    Img after = s.im;
    p.into(after);
    CHECK(!after.cellsOf(s.g, texPath).empty());               // its collision path stays listed
    CHECK(after.cellsOf(s.g, s.pG).empty());                   // the world's bare ground is out
}

// Deleting an object gives its Interactives slots back (copies made after it can take them), and with props the log counts the
// destructible props too
TEST(levelpatch_delete_returns_interactives)
{
    auto taken = [](const lp::Result &r) {
        for (const std::string &l : r.log)
            if (const size_t at = l.find(" interactives, "); at != std::string::npos) return std::atoll(l.c_str() + at + 15);
        return -1ll;
    };
    const std::string tooMany = "\"copies\": [" + [] {
        std::string c;
        for (int i = 0; i < 1000; ++i) c += std::string(i ? "," : "") + "{\"pos\": [100, 700, 0]}";
        return c;
    }() + "]";
    CopyStage a, b;
    PatchRam pa(a.im), pb(b.im);
    const lp::Result ra = pa.run("{\"objects\": [{\"handle\": \"" + hex7(a.tD) + "\", \"from\": [300, 300, 0], " + tooMany + "}]}");
    const lp::Result rb = pb.run("{\"objects\": [{\"handle\": \"" + hex7(b.tE) + "\", \"from\": [700, 100, 0], \"delete\": true},"
                                 "{\"handle\": \"" + hex7(b.tD) + "\", \"from\": [300, 300, 0], " + tooMany + "}]}");
    CHECK(lpLogHas(ra, "copy of ") && lpLogHas(rb, "copy of "));
    CHECK(taken(ra) > 0 && taken(rb) == taken(ra) - 1);       // tE's one INTERACTIVE_STATE went back
}

// The big-map gate (a 128 MB runtime with the gate active, docs/investigacoes/2026-12-16/supermap-phase2-arena): the patch allocates
// from the 16 MB arena above the 64 MB layout and the copies' Interactives budget is the moved table's 2048. Without the gate, or with
// it on a runtime without the RAM, the 4 MB arena and 1024 as before.
TEST(levelpatch_big_arena_behind_the_gate)
{
    const std::string copies = [] {
        std::string c;
        for (int i = 0; i < 1000; ++i) c += std::string(i ? "," : "") + "{\"pos\": [100, 700, 0]}";
        return c;
    }();
    auto patchFor = [&](const CopyStage &s) {
        return "{\"objects\": [{\"handle\": \"" + hex7(s.tD) + "\", \"from\": [300, 300, 0], \"copies\": [" + copies + "]}]}";
    };
    {   // gate active on 128 MB: 1000 copies of a 2-slot piece fit 2048, in the big arena
        CopyStage s;
        PatchRam p(s.im, 128);
        lp::Options o;
        o.bigMap = true, o.ramSize = 128u << 20;
        const lp::Result r = p.run(patchFor(s), o);
        CHECK(r.stats.at("copies") == 1000 && !r.stats.count("skipped"));
        CHECK(r.arena == lp::kBigArena && r.arenaTop > lp::kBigArena && r.arenaTop <= lp::kBigArenaEnd);
        CHECK(r.wraps.size() == 1 && r.wraps[0] >= lp::kBigArena && r.wraps[0] < r.arenaTop);
        CHECK(lpLogHas(r, " of 2048 before the patch"));
        CHECK(std::all_of(p.ram.begin() + lp::kArena, p.ram.begin() + lp::kArenaEnd, [](uint8_t b) { return b == 0; }));
    }
    {   // no gate: the same patch is refused by the 1024 budget, nothing in either arena
        CopyStage s;
        PatchRam p(s.im, 128);
        const lp::Result r = p.run(patchFor(s));
        CHECK(r.arena == lp::kArena && r.arenaTop == lp::kArena && r.stats.at("skipped") == 1);
        CHECK(lpLogHas(r, " of 1024 are taken"));
    }
    {   // the gate asked on a 64 MB runtime: the 4 MB arena and 1024
        CopyStage s;
        PatchRam p(s.im);
        lp::Options o;
        o.bigMap = true;
        const lp::Result r = p.run(patchFor(s), o);
        CHECK(r.arena == lp::kArena && r.stats.at("skipped") == 1);
    }
    {   // which arena, by gate and RAM
        CHECK(lp::arenaFor(true, 128u << 20).base == lp::kBigArena && lp::arenaFor(true, 128u << 20).end == lp::kBigArenaEnd);
        CHECK(lp::kBigArenaEnd - lp::kBigArena == 16u << 20);
        CHECK(lp::arenaFor(false, 128u << 20).base == lp::kArena && lp::arenaFor(true, 64u << 20).base == lp::kArena);
    }
}

// Values that would reach an undefined cast or a platform-sized integer are refused the same way on every machine: a handle string
// past 32 bits, a position that is not finite, a far position that only moves the box off the grid, a net at the end of RAM
TEST(levelpatch_refuses_out_of_range_input)
{
    Stage s;
    PatchRam p(s.im);
    const std::vector<uint8_t> before = p.ram;
    char big[32];
    std::snprintf(big, sizeof big, "0x1%08X", s.tC);   // its low 32 bits are tC
    lp::Result r = p.run(std::string("{\"objects\": [{\"handle\": \"") + big + "\", \"from\": [700, 700, 0], \"pos\": [300, 500, 0]},"
                         "{\"handle\": \"" + hex7(s.tC) + "\", \"from\": [700, 700, 0], \"pos\": [1e400, 500, 0]}]}");
    CHECK(r.stats.at("skipped") == 2 && p.ram == before);
    r = p.run("{\"objects\": [{\"handle\": \"" + hex7(s.tC) + "\", \"from\": [700, 700, 0], \"pos\": [1e39, 500, 0]},"
              "{\"handle\": \"" + hex7(s.tA) + "\", \"from\": [100, 100, 0], \"hp\": 5, \"copies\": [{\"pos\": [300, 300, 0]}], \"pos\": [1e300, 0, 0]}]}");
    CHECK(r.stats.at("skipped") == 2 && p.ram == before);   // past float range: refused, and the copy and hp of a bad entry write nothing
    r = p.run("{\"objects\": [{\"handle\": \"" + hex7(s.tC) + "\", \"from\": [700, 700, 0], \"pos\": [1e8, -1e8, 0]}]}");
    CHECK(r.stats.at("moved") == 1 && p.rf(s.tC + 0x10) == 1e8f);
    Img after = s.im;
    p.into(after);
    CHECK(after.cellsOf(s.g, s.pC).empty());   // past the grid: in no cell, on every machine (and in lvl.py)
    lp::Options opt;
    opt.nets.fodder = (64u << 20) - 0x40;   // a net whose nodes would run past the end of RAM: not read
    p.ram[opt.nets.fodder] = 255;
    r = p.run("{\"objects\": [{\"handle\": \"" + hex7(s.tA) + "\", \"from\": [100, 100, 0], \"pos\": [120, 100, 0]}]}", opt);
    CHECK(r.stats.at("moved") == 1);
}

// Whatever an earlier load left in the arena, the pages the patch uses come out the same: a peer that played other stages first and
// one that starts fresh hash the same (the rollback snapshot and the state hash take the arena by whole 4 KB pages)
TEST(levelpatch_arena_pages_do_not_keep_old_bytes)
{
    CopyStage s;
    PatchRam fresh(s.im), used(s.im);
    std::memset(used.ram.data() + lp::kArena, 0xA5, lp::kArenaSize);
    const std::string json = "{\"objects\": [{\"handle\": \"" + hex7(s.tD) + "\", \"from\": [300, 300, 0], \"copies\": [{\"pos\": [100, 700, 0], \"heading\": 45}]},"
                             "{\"handle\": \"" + hex7(s.tE) + "\", \"from\": [700, 100, 0], \"pos\": [650, 150, 0], \"heading\": 30}]}";
    const lp::Result a = fresh.run(json), b = used.run(json);
    const uint32_t page = (a.arenaTop + 0xFFFu) & ~0xFFFu;
    CHECK(a.arenaTop == b.arenaTop && a.arenaTop > lp::kArena);
    CHECK(std::memcmp(fresh.ram.data() + lp::kArena, used.ram.data() + lp::kArena, page - lp::kArena) == 0);
    CHECK(used.ram[page] == 0xA5);   // past the top's page: left alone
}

// What the patch writes reaches guest RAM in network matches: a fixed patch on a fixed stage, image and arena hashed, must give
// the same bits on every compiler and CPU (moves, turns, deep copies, hp, grid)
// The big map's settings (stageInfo): "bigMap" and "view" at the top of a patch, read without touching guest RAM; a value out of range is
// left at 0 (the stage's own) with a line saying why, and a patch with neither gives nothing
namespace
{
    lp::StageInfo infoOf(const std::string &text, bool &has, std::vector<std::string> &why)
    {
        wotm::json::Value v;
        CHECK(wotm::json::parse(text, v));
        lp::StageInfo info;
        why.clear();
        has = lp::stageInfo(v, info, why);
        return info;
    }
}

TEST(levelpatch_stage_info)
{
    bool has = false;
    std::vector<std::string> why;
    lp::StageInfo i = infoOf("{\"objects\": []}", has, why);
    CHECK(!has && why.empty());
    i = infoOf("{\"bigMap\": true, \"view\": {\"farClip\": 12000, \"fog\": [3000.5, 9000], \"fogMaxVal\": 96}}", has, why);
    CHECK(has && why.empty() && i.bigMap && i.farClip == 12000.f && i.fogMin == 3000.5f && i.fogMax == 9000.f && i.fogMaxVal == 96.f);
    i = infoOf("{\"view\": {\"farClip\": 8000}}", has, why);
    CHECK(has && !i.bigMap && i.farClip == 8000.f && i.fogMin == 0.f && i.fogMax == 0.f && i.fogMaxVal == 0.f);
    i = infoOf("{\"bigMap\": true}", has, why);
    CHECK(has && i.bigMap && i.farClip == 0.f);
    // refused values: each field on its own, with a line
    i = infoOf("{\"bigMap\": 1, \"view\": {\"farClip\": -5, \"fog\": [9000, 3000], \"fogMaxVal\": 300}}", has, why);
    CHECK(has && !i.bigMap && i.farClip == 0.f && i.fogMin == 0.f && i.fogMax == 0.f && i.fogMaxVal == 0.f && why.size() == 4);
    i = infoOf("{\"view\": {\"farClip\": 1e400, \"fog\": [100], \"fogMaxVal\": 12.5}}", has, why);
    CHECK(has && i.farClip == 0.f && i.fogMin == 0.f && i.fogMaxVal == 0.f && why.size() == 3);
    i = infoOf("{\"view\": \"far\"}", has, why);
    CHECK(has && why.size() == 1 && i.farClip == 0.f);
    // checked as the floats the gate gets: a farClip that rounds to 0, a fog pair that rounds to one value, and fogMaxVal 0 (which
    // would read as "keep the stage's") are refused; a fog that starts at 0 is a fog
    i = infoOf("{\"view\": {\"farClip\": 1e-50, \"fog\": [1000000, 1000000.01], \"fogMaxVal\": 0}}", has, why);
    CHECK(has && i.farClip == 0.f && i.fogMin == 0.f && i.fogMax == 0.f && i.fogMaxVal == 0.f && why.size() == 3);
    i = infoOf("{\"view\": {\"fog\": [-0.0, 5000], \"fogMaxVal\": 1}}", has, why);
    CHECK(has && why.empty() && i.fogMax == 5000.f && i.fogMaxVal == 1.f && !std::signbit(i.fogMin) && i.fogMin == 0.f);
}

TEST(levelpatch_same_bits_on_every_machine)
{
    CopyStage s;
    PatchRam p(s.im);
    const lp::Result r = p.run("{\"grid\": {\"min\": [-200, -200], \"max\": [1000, 1000]},"
                               "\"objects\": [{\"handle\": \"" + hex7(s.tE) + "\", \"from\": [700, 100, 0], \"pos\": [650.5, 150.25, 0], \"heading\": 30},"
                               "{\"handle\": \"" + hex7(s.tD) + "\", \"from\": [300, 300, 0], \"hp\": 77, \"copies\": ["
                               "{\"pos\": [590.5, 410.25, 3], \"heading\": 45}, {\"pos\": [395.5, 610.25, 0], \"heading\": 15.5},"
                               "{\"pos\": [-100, 900, 0], \"heading\": -170}]},"
                               "{\"handle\": \"" + hex7(s.tP) + "\", \"from\": [500, 500, 10], \"copies\": [{\"pos\": [650, 120, 10], \"heading\": 90}]}]}");
    CHECK(!r.stats.count("skipped") && r.stats.at("copies") == 4);
    // measured on the Mac (clang, arm64); x86-64 (Rosetta) and wasm (node) must print the same
    CHECK(digestIs("levelpatch", p.digest(r.arenaTop), 0x9953aa21ed36e7e0ull));
}

TEST(stagemap_copy_set)
{
    CopyStage s;
    const sm::CopySet c = s.copySet(s.tD);
    CHECK(c.why == "");
        // preorder; the OBJECTs and the POLY_COLL are shared
    CHECK(c.nodes == std::vector<uint32_t>({s.tD, s.i1, s.d1, s.g0, s.sw, s.em, s.i2, s.d2}));
    CHECK(c.bytes == aligned(0x24) + aligned(0x10) + aligned(0x24) + aligned(0x2C) + aligned(0x14) + aligned(0xB0) + aligned(0x10)
                         + aligned(0x18));
    CHECK(c.interactives == 2 && c.destructibles == 2 && c.pickups == 0 && c.optionGroup == 0);
    const sm::CopySet p = s.copySet(s.tP);
    CHECK(p.why == "" && p.nodes == std::vector<uint32_t>({s.tP, s.gP, s.swP}));
    CHECK(p.interactives == 1 && p.destructibles == 0 && p.pickups == 1);
    CHECK(has(s.copySet(s.g0).why, "not a piece"));

    const sm::Mem m = s.im.mem();
    CHECK(sm::nodeSize(m, s.tD) == 0x24 && sm::nodeSize(m, s.d1) == 0x24 && sm::nodeSize(m, s.sw) == 0x14);
    CHECK(sm::nodeSize(m, s.em) == 0xB0 && sm::nodeSize(m, s.i1) == 0x10 && sm::nodeSize(m, s.g0) == 0x2C);
    CHECK(sm::nodeSize(m, s.obj0) == 0 && sm::nodeSize(m, s.pc) == 0);   // shared kinds are never copied
    const uint32_t ad = s.im.node(sm::kOpActionData, 0x10);
    CHECK(sm::nodeSize(m, ad) == 0);
    CHECK(sm::nodeSize(m, s.im.node(sm::kOpScriptAction, 0x60)) == 0x60);
    const uint32_t lod = s.im.lod(s.obj0, 0, 0, 0, 10), ctl = s.im.node(sm::kOpControl, 0x28);
    *s.im.at(ctl + 0xC) = 2;   // numVolumes 2: bspNodes[] +0x20
    CHECK(sm::nodeSize(m, lod) == 0x30 && sm::nodeSize(m, ctl) == 0x28);
    s.im.w32(lod + 4, 16);     // a LOD of 16 levels is past what slots() reads
    CHECK(sm::nodeSize(m, lod) == 0);
    CHECK(sm::dominoActions(m, s.d1) == std::vector<uint32_t>({s.dom, s.domOut}));
    CHECK(sm::dominoActions(m, s.tD).empty());
}

TEST(stagemap_copy_limits_refuse)
{
    // a child count past what slots() reads (4096) makes nodeSize 0 (the piece is refused), not a truncated copy
    {
        Img im(0x20000);
        const sm::Mem m = im.mem();
        const uint32_t t = im.node(sm::kOpTranslate, 0x1C + 4 * 4097), r = im.node(sm::kOpRotate, 0x50 + 4 * 4097),
                       sc = im.node(sm::kOpScale, 0x2C + 4 * 4097), gr = im.node(sm::kOpGroup, 0x20 + 4 * 4097),
                       d = im.node(sm::kOpDestructible, 0xC + 12 * 4097);
        im.w32(t + 8, 4097), im.w32(r + 8, 4097), im.w32(sc + 8, 4097), im.w16(gr + 8, 4097), im.w16(d + 0xA, 4097);
        CHECK(sm::nodeSize(m, t) == 0 && sm::nodeSize(m, r) == 0 && sm::nodeSize(m, sc) == 0);
        CHECK(sm::nodeSize(m, gr) == 0 && sm::nodeSize(m, d) == 0);
        im.w32(t + 8, 4096), im.w16(gr + 8, 4096);
        CHECK(sm::nodeSize(m, t) == 0x1C + 4 * 4096 && sm::nodeSize(m, gr) == 0x20 + 4 * 4096);
    }
    // action trees past 20 levels or 256 actions in a group refuse the piece instead of being read in part
    {
        CopyStage s;   // a chain of ACT_TRANSFORMs 22 deep under a1
        uint32_t next = s.hat1;
        for (int i = 0; i < 21; ++i)
        {
            const uint32_t xf = s.im.act(sm::kActTransform, 0x50);
            s.im.w32(xf + 8, next);
            next = xf;
        }
        s.im.w32(s.a1 + 0xC, next);
        CHECK(has(s.copySet(s.tD).why, "action tree"));
    }
    {
        CopyStage s;   // 20 levels are read whole: fine
        uint32_t next = s.hat1;
        for (int i = 0; i < 19; ++i)
        {
            const uint32_t xf = s.im.act(sm::kActTransform, 0x50);
            s.im.w32(xf + 8, next);
            next = xf;
        }
        s.im.w32(s.a1 + 0xC, next);
        CHECK(s.copySet(s.tD).why == "");
    }
    {
        CopyStage s;   // an ACT_GROUP of 257 actions
        const uint32_t big = s.im.act(sm::kActGroup, 0xC + 4 * 257);
        s.im.w32(big + 8, 257);
        s.im.w32(s.a1 + 0xC, big);
        CHECK(has(s.copySet(s.tD).why, "action tree"));
        s.im.w32(big + 8, 256);
        CHECK(s.copySet(s.tD).why == "");
    }
}

TEST(stagemap_copy_refusals)
{
    auto why = [](const std::function<void(CopyStage &)> &change) {
        CopyStage s;
        change(s);
        return s.copySet(s.tD).why;
    };
    auto setId = [](CopyStage &s, uint32_t n, uint32_t id1) { s.im.w32(n, (s.im.r32(n) & 0x3FFFFu) | id1 << 18); };
    // special ids on a node traversal hands to dbProcInteractive
    CHECK(has(why([&](CopyStage &s) { setId(s, s.g0, 0x2134); }), "special id 0x2134"));
    CHECK(has(why([&](CopyStage &s) { setId(s, s.g0, 0x20); }), "special id 0x20"));
    // INTERACTIVE_STATE and DESTRUCTIBLE: only the fixed id1 tables
    CHECK(has(why([&](CopyStage &s) { setId(s, s.i1, 0x27AE); }), "fixed id1 table"));
    CHECK(has(why([&](CopyStage &s) { setId(s, s.i2, 0x2715); }), "fixed id1 table"));
    CHECK(why([&](CopyStage &s) { setId(s, s.i1, 0x2134); }) == "");   // any other id on a 39 goes to AddDestruct only
    {
        CopyStage s;   // a refusal carries no partial copy set or counts
        setId(s, s.i2, 0x2715);
        const sm::CopySet c = s.copySet(s.tD);
        CHECK(c.why != "" && c.nodes.empty() && c.bytes == 0 && c.interactives == 0 && c.destructibles == 0);
    }
    CHECK(has(why([&](CopyStage &s) { setId(s, s.em, 0x1D4C); }), "locator"));
    // animated
    CHECK(has(why([&](CopyStage &s) { s.im.w32(s.g0 + 0x24, s.im.holder(sm::kOpAnimXform, 4, 0xCC, {s.pc})); }), "animated"));
    CHECK(has(why([&](CopyStage &s) { s.im.w32(s.a1 + 0xC, s.im.act(sm::kActAnim, 0x10)); }), "animated"));
    CHECK(has(why([&](CopyStage &s) { s.im.w32(s.a1 + 0xC, s.im.act(sm::kActRunScript, 0x10)); }), "script action"));
    CHECK(has(why([&](CopyStage &s) { s.im.w32(s.a1 + 0xC, s.im.act(sm::kActCinema, 0x10)); }), "script action"));
    // a CHAR_INSTANCE above (amendment A1): refused only when an OBJECT of the piece reads an animation channel
    auto underChar = [&](CopyStage &s) { s.im.w32(s.mid + 0x20, s.im.holder(sm::kOpCharInstance, 0x28, 0x2C, {s.tD})); };
    CHECK(why(underChar) == "");
    CHECK(has(why([&](CopyStage &s) { underChar(s), s.im.w16(s.obj0 + 0x30, 0); }), "animated"));
    CHECK(has(why([&](CopyStage &s) { underChar(s), s.im.w16(s.obj2 + 0x3C, 3); }), "animated"));
        // a channel without a CHAR_INSTANCE above: the copy is no worse than the original
    CHECK(why([&](CopyStage &s) { s.im.w16(s.obj0 + 0x30, 0); }) == "");
    // an ACTION_DATA between the root and a per-instance node would be in the copy set
    CHECK(has(why([&](CopyStage &s) {
              const uint32_t ad = s.im.node(sm::kOpActionData, 0x10);
              s.im.w32(ad + 4, s.i1);
              s.im.w32(s.tD + 0x1C, ad);
          }), "ACTION_DATA"));
    // a GROUP over a SWITCH held twice inside the piece: first by g0 (so it is copied), then by `plain` (not copied). The copy's
    // `plain` would still reach the original SWITCH and share its state: refused.
    CHECK(has(why([&](CopyStage &s) {
              const uint32_t gs = s.im.group({s.im.switchNode({s.im.stillObject()})});
              s.im.w32(s.g0 + 0x24, gs);                                        // g0 = {sw, gs, em}
              s.im.w32(s.d1 + 0x18, s.im.group({gs, s.im.stillObject()}));      // state 1 = plain {gs, OBJECT}
          }), "shared node inside"));
    CHECK(why([&](CopyStage &s) {   // `plain` reached first: then both holders (plain, d1) are copied and map to one gs'
              const uint32_t gs = s.im.group({s.im.switchNode({s.im.stillObject()})});
              s.im.w32(s.g0 + 0x24, s.im.group({gs, s.im.stillObject()}));      // g0 = {sw, plain, em}
              s.im.w32(s.d1 + 0x18, gs);                                        // state 1 = gs
          }) == "");
    CHECK(why([&](CopyStage &s) { s.im.w32(s.d1 + 0x18, s.obj0); }) == "");   // a shared OBJECT held twice is fine
    // the other animation kinds: SKEL_BONE and ANIM_SCALE in the piece, a SKEL_BONE above it; an ANIM_SCALE above transforms
    // it, so the source is not a piece at all
    CHECK(has(why([&](CopyStage &s) { s.im.w32(s.g0 + 0x24, s.im.holder(sm::kOpSkelBone, 4, 0xC, {s.pc})); }), "animated"));
    CHECK(has(why([&](CopyStage &s) { s.im.w32(s.g0 + 0x24, s.im.holder(sm::kOpAnimScale, 4, 0x60, {s.pc})); }), "animated"));
    CHECK(has(why([&](CopyStage &s) { s.im.w32(s.mid + 0x20, s.im.holder(sm::kOpSkelBone, 4, 0xC, {s.tD})); }), "animated"));
    CHECK(has(why([&](CopyStage &s) { s.im.w32(s.mid + 0x20, s.im.holder(sm::kOpAnimScale, 4, 0x60, {s.tD})); }), "not a piece"));
    // lost context (amendment A3): part of a destructible's state, mode-masked GROUP above
    CHECK(has(why([&](CopyStage &s) { s.im.w32(s.mid + 0x20, s.im.istate(s.im.destructible({{s.tD, 0}}))); }),
              "in a destructible's state"));
    CHECK(has(why([&](CopyStage &s) { s.im.w16(s.mid + 0xA, 0x21); }), "mode-masked"));
    CHECK(has(why([&](CopyStage &s) { s.im.w16(s.mid + 0xA, 0x81); }), "mode-masked"));
    CHECK(has(why([&](CopyStage &s) { s.im.w16(s.mid + 0xA, 0x11); }), "mode-masked"));   // 0x10: modes 2, 4, 5
    CHECK(why([&](CopyStage &s) { s.im.w16(s.mid + 0xA, 0x4F); }) == "");                 // other low bits are not masks
    {
        CopyStage s;   // a GROUP above with collision-option flags: copyable, named for the log
        s.im.w16(s.mid + 0xA, 0x0102);
        const sm::CopySet c = s.copySet(s.tD);
        CHECK(c.why == "" && c.optionGroup == s.mid);
    }
    // fine: a destructible-range id1 on an OBJECT, a pickup id on a GROUP
    {
        CopyStage s;
        setId(s, s.obj0, 0x1500);
        const sm::CopySet c = s.copySet(s.tD);
        CHECK(c.why == "" && c.destructibles == 3 && c.interactives == 2);
    }
    {
        CopyStage s;
        setId(s, s.g0, 0x12C5);
        const sm::CopySet c = s.copySet(s.tD);
        CHECK(c.why == "" && c.interactives == 3 && c.pickups == 1);
    }
    // a pickup id1 on a node that is not a GROUP: still per-instance (Pickup::init writes into it). A SWITCH is copied (CANYON1
    // has two); an OBJECT cannot be, so the piece is refused rather than two pickups sharing one node
    {
        CopyStage s;
        setId(s, s.sw, 0x12C3);
        const sm::CopySet c = s.copySet(s.tD);
        CHECK(c.why == "" && c.interactives == 3 && c.pickups == 1);
        CHECK(std::find(c.nodes.begin(), c.nodes.end(), s.sw) != c.nodes.end());
    }
    {
        CopyStage s;
        setId(s, s.obj2, 0x12C3);
        CHECK(has(s.copySet(s.tD).why, "kind 0 (OBJECT)"));
    }
}

TEST(stagemap_stage_counts)
{
    CopyStage s;
    {
        const sm::Mem m = s.im.mem();
        const sm::StageCounts c = sm::stageCounts(m, sm::parents(m));
        CHECK(c.interactives == 4 && c.destructibles == 3 && c.pickups == 1);   // i1, i2, iE + gP; d1, d2, dE; gP
    }
    s.im.w32(s.tE, (s.im.r32(s.tE) & ~63u) | sm::kOpNull);   // a NULL ends its branch
    const sm::Mem m = s.im.mem();
    const sm::StageCounts c = sm::stageCounts(m, sm::parents(m));
    CHECK(c.interactives == 3 && c.destructibles == 2 && c.pickups == 1);
}

TEST(stagemap_counts_follow_paths)
{
    // the game registers a node once per path dbsTraverse takes to it, so a node held twice counts twice
    {
        CopyStage s;
        s.im.w32(s.oldLast + 0x20, s.iE);   // iE (and dE under it) held by tE and by oldLast
        const sm::Mem m = s.im.mem();
        const sm::StageCounts c = sm::stageCounts(m, sm::parents(m));
        CHECK(c.interactives == 5 && c.destructibles == 4 && c.pickups == 1);
    }
    {
        CopyStage s;   // inside a piece: an OBJECT with a destructible id1 under sw and under d1's state 1
        s.im.w32(s.obj0, 0x1500u << 18);
        s.im.w32(s.d1 + 0x18, s.obj0);
        const sm::CopySet c = s.copySet(s.tD);
        CHECK(c.why == "" && c.destructibles == 4 && c.interactives == 2);
        const sm::Mem m = s.im.mem();
        CHECK(sm::stageCounts(m, sm::parents(m)).destructibles == 5);
    }
}

TEST(stagemap_copy_build)
{
    {
        CopyStage s;   // one copy of tD at (500, 500, 0): a wrapper G in the world root's last slot = {oldLast, tD'}
        s.im.w32(s.world + 4, 0x1234);   // a GS ctx: the wrapper hands the root's on
        const std::vector<uint8_t> before = s.im.img;
        const std::map<uint32_t, std::vector<uint32_t>> sets{{s.tD, s.copySet(s.tD).nodes}};
        sm::Map map;
        map.copies.push_back(copyAt(s.off(s.tD), 500, 500, 0));
        sm::Reserve res = s.im.reserve();
        const sm::Result r = s.run(map, res);
        CHECK(r.copied == 1 && r.copyRefused == 0 && r.applied == 0 && r.refused == 0);
        const uint32_t G = s.im.r32(s.world + 0x28);
        CHECK(s.inReserve(G) && G < res.next);
        CHECK(s.im.r32(G) == sm::kOpGroup && s.im.r32(G + 4) == 0x1234 && s.im.r16(G + 8) == 2 && s.im.r16(G + 0xA) == 3);
        CHECK(s.im.r32(G + 0x20) == s.oldLast);
        const uint32_t root = s.im.r32(G + 0x24);
        CHECK(s.inReserve(root) && s.im.r32(root) == s.im.r32(s.tD));
        CHECK(s.im.rf(root + 0x10) == 500.f && s.im.rf(root + 0x14) == 500.f && s.im.rf(root + 0x18) == 0.f);
        // follow the copy: its per-instance nodes are in the reserve, its geometry is the image's
        const uint32_t i1c = s.im.r32(root + 0x1C), i2c = s.im.r32(root + 0x20), d1c = s.im.r32(i1c + 0xC),
                       g0c = s.im.r32(d1c + 0xC), swc = s.im.r32(g0c + 0x20), emc = s.im.r32(g0c + 0x28),
                       d2c = s.im.r32(i2c + 0xC);
        const std::vector<uint32_t> copies{root, i1c, d1c, g0c, swc, emc, i2c, d2c};
        bool inRes = true;
        for (uint32_t c : copies)
            inRes = inRes && s.inReserve(c);
        CHECK(inRes && std::set<uint32_t>(copies.begin(), copies.end()).size() == 8);
        CHECK(s.im.r32(g0c + 0x24) == s.pc && s.im.r32(swc + 0xC) == s.obj0 && s.im.r32(swc + 0x10) == s.obj1 &&
              s.im.r32(d1c + 0x18) == s.obj2 && s.im.r32(d2c + 0xC) == s.im.r32(s.d2 + 0xC));
        const std::map<uint32_t, uint32_t> to{{s.tD, root}, {s.i1, i1c}, {s.d1, d1c}, {s.g0, g0c}, {s.sw, swc}, {s.em, emc},
                                              {s.i2, i2c}, {s.d2, d2c}};
        CHECK(copiedBytes(s.im, s.tD, root, 0x10, to) && s.im.r32(root + 0x1C) == i1c && s.im.r32(root + 0x20) == i2c);
        // d1's state 0 actions (+0x10) hold an in-piece domino: the copy has its own tree there (stagemap_copy_actions)
        CHECK(copiedBytes(s.im, s.d1, d1c, 0x10, to) && s.inReserve(s.im.r32(d1c + 0x10)) &&
              std::memcmp(s.im.at(d1c + 0x14), s.im.at(s.d1 + 0x14), 0x10) == 0);
        CHECK(copiedBytes(s.im, s.i1, i1c, 0x10, to) &&
              copiedBytes(s.im, s.g0, g0c, 0x2C, to) && copiedBytes(s.im, s.sw, swc, 0x14, to) &&
              copiedBytes(s.im, s.em, emc, 0xB0, to) && copiedBytes(s.im, s.i2, i2c, 0x10, to) && copiedBytes(s.im, s.d2, d2c, 0x18, to));
        CHECK(copiesStandAlone(s.im, r, sets));
        // the image: only the world root's last slot, its sphere fields and the grid's cell heads changed (the copy's list
        // node is in the reserve: no step 1 remove left any in the pool)
        std::vector<uint8_t> after = s.im.img;
        const uint32_t w = s.world - sm::kBase, gh = s.g + 0x20 - sm::kBase;
        std::copy(before.begin() + w + 0xC, before.begin() + w + 0x20, after.begin() + w + 0xC);
        std::copy(before.begin() + w + 0x28, before.begin() + w + 0x2C, after.begin() + w + 0x28);
        std::copy(before.begin() + gh, before.begin() + gh + 4 * 16, after.begin() + gh);
        CHECK(after == before);
        CHECK(r.copies.size() == 1);
        if (r.copies.size() == 1)
        {
            const sm::CopyInfo &c = r.copies[0];
            CHECK(c.source == s.tD && c.root == root && c.istate == i1c && c.destructible == d1c && c.sourceIstate == s.i1);
        }
        // G's centre is the world root's (its radius: the next block); the world root's 600 already covers the copy
        CHECK(s.im.rf(G + 0x10) == 400.f && s.im.rf(G + 0x14) == 400.f && s.im.rf(G + 0x18) == 0.f);
        CHECK(s.im.rf(s.world + 0x1C) == 600.f && s.im.rf(s.world + 0xC) == 360000.f);
    }
    // G's radius covers each child, whichever is farther: oldLast (a GROUP at (0, 0, 0), 565.7 from the centre) with radius
    // 200 or 5, and the copy (g0's sphere is local to tD: g0' at (800, 800) r20, 565.7 + 20 from the centre)
    for (const float oldR : {200.f, 5.f})
    {
        CopyStage s;
        s.im.sphere(s.oldLast, 0, 0, 0, oldR);
        sm::Map map;
        map.copies.push_back(copyAt(s.off(s.tD), 500, 500, 0));
        const sm::Result r = s.run(map);
        const uint32_t G = s.im.r32(s.world + 0x28);
        const double d = std::sqrt(400.0 * 400.0 * 2.0), oldNeed = d + oldR, copyNeed = d + 20.0;
        const float rad = s.im.rf(G + 0x1C);
        CHECK(r.copied == 1 && double(rad) >= oldNeed && double(rad) >= copyNeed);
        CHECK(near(rad, float(std::max(oldNeed, copyNeed))) && s.im.rf(G + 0xC) == rad * rad);
    }
    {
        CopyStage s;   // two copies: one wrapper per apply, numKids 3, each copy its own nodes
        const std::map<uint32_t, std::vector<uint32_t>> sets{{s.tD, s.copySet(s.tD).nodes}};
        sm::Map map;
        map.copies = {copyAt(s.off(s.tD), 500, 500, 0), copyAt(s.off(s.tD), 100, 500, 0)};
        const sm::Result r = s.run(map);
        const uint32_t G = s.im.r32(s.world + 0x28);
        CHECK(r.copied == 2 && s.im.r16(G + 8) == 3 && s.im.r32(G + 0x20) == s.oldLast);
        const uint32_t c1 = s.im.r32(G + 0x24), c2 = s.im.r32(G + 0x28);
        CHECK(s.inReserve(c1) && s.inReserve(c2) && c1 != c2 && s.im.r32(c1 + 0x1C) != s.im.r32(c2 + 0x1C));
        CHECK(s.im.rf(c2 + 0x10) == 100.f && s.im.rf(c2 + 0x14) == 500.f);
        CHECK(r.copies.size() == 2 && copiesStandAlone(s.im, r, sets));
    }
    {
        CopyStage s;   // turned 90: the TRANSLATE's copy is a ROTATE
        sm::Map map;
        map.copies.push_back(copyAt(s.off(s.tD), 500, 500, 0, 90));
        const sm::Result r = s.run(map);
        const uint32_t root = s.im.r32(s.im.r32(s.world + 0x28) + 0x24);
        CHECK(r.copied == 1 && s.inReserve(root));
        CHECK(s.im.r32(root) == ((s.im.r32(s.tD) & ~63u) | sm::kOpRotate) && s.im.r32(root + 8) == 2 && s.im.r32(root + 0xC) == 0);
        const float want[16] = {0, 1, 0, 0, -1, 0, 0, 0, 0, 0, 1, 0, 500, 500, 0, 1};
        bool ok = true;
        for (uint32_t k = 0; k < 16; ++k)
            ok = ok && s.im.rf(root + 0x10 + 4 * k) == want[k];
        CHECK(ok);
        const uint32_t i1c = s.im.r32(root + 0x50), i2c = s.im.r32(root + 0x54);
        CHECK(s.inReserve(i1c) && s.inReserve(i2c) && s.im.r32(i1c) == s.im.r32(s.i1) && s.inReserve(s.im.r32(i1c + 0xC)));
    }
    {
        CopyStage s;   // a TRANSLATE with action data cannot be turned into a ROTATE (step 1's rule)
        s.im.w32(s.tD + 0xC, s.a1);
        const std::vector<uint8_t> before = s.im.img;
        sm::Map map;
        map.copies.push_back(copyAt(s.off(s.tD), 500, 500, 0, 90));
        const sm::Result r = s.run(map);
        CHECK(r.copied == 0 && r.copyRefused == 1 && logHas(r, "action data") && s.im.img == before);
    }
    {
        CopyStage s;   // a ROTATE source at 30 degrees: unturned it keeps its rows, turned 90 they are 120 degrees
        const uint32_t rB = s.im.rotate({s.im.stillObject()}, 30, 200, 600, 0);
        s.im.w32(s.oldLast + 0x20, rB);
        sm::Map map;
        map.copies = {copyAt(s.off(rB), 100, 700, 0), copyAt(s.off(rB), 100, 700, 0, 90)};
        const sm::Result r = s.run(map);
        const uint32_t G = s.im.r32(s.world + 0x28), c0 = s.im.r32(G + 0x24), c1 = s.im.r32(G + 0x28);
        CHECK(r.copied == 2 && s.im.r32(G + 0x20) == s.oldLast && (s.im.r32(c0) & 63) == sm::kOpRotate);
        bool same = true;
        for (uint32_t k = 0; k < 12; ++k)
            same = same && s.im.r32(c0 + 0x10 + 4 * k) == s.im.r32(rB + 0x10 + 4 * k);
        CHECK(same && s.im.rf(c0 + 0x40) == 100.f && s.im.rf(c0 + 0x44) == 700.f && s.im.rf(c0 + 0x4C) == 1.f);
        CHECK(s.im.r32(c0 + 0x50) == s.im.r32(rB + 0x50));   // its only child is a shared OBJECT
        const M4 want = rotZ(120.f);
        bool ok = true;
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 4; ++j)
                ok = ok && near(s.im.rf(c1 + 0x10 + 16 * uint32_t(i) + 4 * uint32_t(j)), want.m[i][j], 1e-5f);
        CHECK(ok && s.im.rf(c1 + 0x40) == 100.f && s.im.rf(c1 + 0x44) == 700.f);
    }
    {
        CopyStage s;   // a level pickup: its wrapper goes in the pickup root's last slot, the world root is untouched
        s.im.w32(s.proot + 4, 0x55);
        const std::map<uint32_t, std::vector<uint32_t>> sets{{s.tP, s.copySet(s.tP).nodes}, {s.tD, s.copySet(s.tD).nodes}};
        sm::Map map;
        map.copies = {copyAt(s.off(s.tP), 600, 600, 10), copyAt(s.off(s.tD), 500, 500, 0)};
        const sm::Result r = s.run(map);
        CHECK(r.copied == 2);
        const uint32_t W = s.im.r32(s.proot + 0x20);
        CHECK(s.inReserve(W) && s.im.r32(W) == sm::kOpGroup && s.im.r32(W + 4) == 0x55 && s.im.r16(W + 8) == 2 &&
              s.im.r16(W + 0xA) == s.im.r16(s.proot + 0xA));
        CHECK(s.im.r32(W + 0x20) == s.holder);
        const uint32_t tPc = s.im.r32(W + 0x24), gPc = s.im.r32(tPc + 0x1C), swPc = s.im.r32(gPc + 0x20);
        CHECK(s.inReserve(tPc) && s.inReserve(gPc) && s.inReserve(swPc) && s.im.r32(gPc) == s.im.r32(s.gP));
        CHECK(s.im.rf(tPc + 0x10) == 600.f && s.im.rf(tPc + 0x14) == 600.f && s.im.rf(tPc + 0x18) == 10.f);
        CHECK(s.im.r32(swPc + 0xC) == s.im.r32(s.swP + 0xC));
        const uint32_t G = s.im.r32(s.world + 0x28);   // the world copy has its own wrapper
        CHECK(G != W && s.inReserve(G) && s.im.r16(G + 8) == 2 && s.im.r32(G + 0x20) == s.oldLast);
        CHECK(copiesStandAlone(s.im, r, sets));
        CHECK(r.copies.size() == 2 && r.copies[0].istate == 0 && r.copies[0].destructible == 0 && r.copies[0].root == tPc);
    }
    {
        CopyStage s;   // a copy outside the world root's sphere widens it, centre kept
        s.im.sphere(s.world, 400, 400, 0, 100);
        sm::Map map;
        map.copies.push_back(copyAt(s.off(s.tD), 500, 500, 0));
        const sm::Result r = s.run(map);
        // g0's sphere (300, 300, 0) is local to tD, so g0' is at (800, 800) r20 in the world
        const double want = std::sqrt(400.0 * 400.0 * 2.0) + 20.0;
        const float rad = s.im.rf(s.world + 0x1C);
        CHECK(r.copied == 1 && double(rad) >= want && near(rad, float(want)) && s.im.rf(s.world + 0xC) == rad * rad);
        CHECK(s.im.rf(s.world + 0x10) == 400.f && s.im.rf(s.world + 0x14) == 400.f && s.im.rf(s.world + 0x18) == 0.f);
    }
    {
        CopyStage s;   // a source that step 1 removes: its copy is built from the disc state
        const std::map<uint32_t, std::vector<uint32_t>> sets{{s.tD, s.copySet(s.tD).nodes}};
        sm::Map map;
        map.edits.push_back(removal(s.off(s.tD)));
        map.copies.push_back(copyAt(s.off(s.tD), 500, 500, 0));
        const sm::Result r = s.run(map);
        const uint32_t root = s.im.r32(s.im.r32(s.world + 0x28) + 0x24);
        CHECK(r.applied == 1 && r.copied == 1 && (s.im.r32(s.tD) & 63) == sm::kOpNull);
        CHECK((s.im.r32(root) & 63) == sm::kOpTranslate && s.im.rf(root + 0x10) == 500.f && s.im.r32(root + 8) == 2);
        CHECK(s.inReserve(s.im.r32(root + 0x1C)) && s.inReserve(s.im.r32(root + 0x20)) && copiesStandAlone(s.im, r, sets));
    }
    {
        CopyStage s;   // a source that step 1 moves and turns: the copy is the disc TRANSLATE, at the copy's place
        const std::map<uint32_t, std::vector<uint32_t>> sets{{s.tD, s.copySet(s.tD).nodes}};
        sm::Map map;
        map.edits.push_back(moveTo(s.off(s.tD), 100, 500, 0, 90));
        map.copies.push_back(copyAt(s.off(s.tD), 500, 500, 0));
        const sm::Result r = s.run(map);
        const uint32_t root = s.im.r32(s.im.r32(s.world + 0x28) + 0x24), moved = s.im.r32(s.mid + 0x20);
        CHECK(r.applied == 1 && r.copied == 1 && (s.im.r32(moved) & 63) == sm::kOpRotate);
        CHECK((s.im.r32(root) & 63) == sm::kOpTranslate && s.im.rf(root + 0x10) == 500.f && s.im.rf(root + 0x14) == 500.f);
        CHECK(s.im.r32(root + 8) == 2 && s.inReserve(s.im.r32(root + 0x1C)) && s.im.r32(root + 0x1C) != s.i1);
        CHECK(copiesStandAlone(s.im, r, sets));
    }
    {
        CopyStage s;   // a node with two copied holders (copySet allows it): both copies of the holders hold one copy of it
        const uint32_t gs = s.im.group({s.im.switchNode({s.im.stillObject()})});
        const uint32_t plain = s.im.group({gs, s.im.stillObject()});
        s.im.w32(s.g0 + 0x24, plain);   // g0 = {sw, plain, em}
        s.im.w32(s.d1 + 0x18, gs);      // state 1 = gs
        const sm::CopySet cs = s.copySet(s.tD);
        CHECK(cs.why == "");
        const std::map<uint32_t, std::vector<uint32_t>> sets{{s.tD, cs.nodes}};
        sm::Map map;
        map.copies.push_back(copyAt(s.off(s.tD), 500, 500, 0));
        const sm::Result r = s.run(map);
        const uint32_t root = s.im.r32(s.im.r32(s.world + 0x28) + 0x24), d1c = s.im.r32(s.im.r32(root + 0x1C) + 0xC);
        const uint32_t g0c = s.im.r32(d1c + 0xC), plainc = s.im.r32(g0c + 0x24), gsc = s.im.r32(d1c + 0x18);
        CHECK(r.copied == 1 && s.inReserve(plainc) && s.inReserve(gsc) && gsc != gs && s.im.r32(plainc + 0x20) == gsc);
        CHECK(copiesStandAlone(s.im, r, sets));
    }
    // amendment A2: the wrapper takes the root's last slot as it is after step 1. Here the pickup root's last (only) child is
    // the pickup piece tP itself; step 1 turns it (its slot gets a reserve ROTATE) or removes it (NULL)
    for (int turnIt = 0; turnIt < 2; ++turnIt)
    {
        CopyStage s;
        s.im.w32(s.proot + 0x20, s.tP);   // proot = {tP}
        const std::map<uint32_t, std::vector<uint32_t>> sets{{s.tP, s.copySet(s.tP).nodes}};
        sm::Map map;
        map.edits.push_back(turnIt ? turnBy(s.off(s.tP), 90) : removal(s.off(s.tP)));
        map.copies.push_back(copyAt(s.off(s.tP), 600, 600, 10));
        const sm::Result r = s.run(map);
        const uint32_t W = s.im.r32(s.proot + 0x20), live = s.im.r32(W + 0x20), copy = s.im.r32(W + 0x24);
        CHECK(r.applied == 1 && r.copied == 1 && s.inReserve(W) && s.im.r16(W + 8) == 2);
        if (turnIt)
            CHECK(live != s.tP && s.inReserve(live) && (s.im.r32(live) & 63) == sm::kOpRotate && s.im.r32(live + 0x50) == s.gP);
        else
            CHECK(live == s.tP && (s.im.r32(s.tP) & 63) == sm::kOpNull);
        CHECK(copy != live && (s.im.r32(copy) & 63) == sm::kOpTranslate && s.im.rf(copy + 0x10) == 600.f && s.inReserve(s.im.r32(copy + 0x1C)));
        CHECK(copiesStandAlone(s.im, r, sets));
    }
    {
        CopyStage s;   // CopyInfo pairs the first DESTRUCTIBLE with its INTERACTIVE_STATE, not the first one in preorder
        const uint32_t iX = s.im.istate(s.im.stillObject());
        s.im.w32(s.tD + 0x1C, s.im.group({iX, s.i1}));   // tD = {GROUP {iX, i1}, i2}: iX comes first and holds no DESTRUCTIBLE
        CHECK(s.copySet(s.tD).why == "");
        sm::Map map;
        map.copies.push_back(copyAt(s.off(s.tD), 500, 500, 0));
        const sm::Result r = s.run(map);
        CHECK(r.copies.size() == 1);
        if (r.copies.size() == 1)
        {
            const sm::CopyInfo &c = r.copies[0];
            CHECK(c.sourceIstate == s.i1 && s.inReserve(c.istate) && s.im.r32(c.istate + 0xC) == c.destructible && s.inReserve(c.destructible));
        }
    }
}

TEST(stagemap_copy_actions)
{
    // d1's states: 0 -> a1 = {hat1, dom (-> i2, state 1), domOut (-> iE)}, 1 -> hat1. The copy's destructible d1' (d1 + 0xC is
    // its state 0 child g0, + 0x10 its actions, + 0x1C state 1's actions)
    auto rootOf = [](CopyStage &s, size_t k) { return s.im.r32(s.im.r32(s.world + 0x28) + 0x24 + 4 * uint32_t(k)); };
    auto destOf = [](CopyStage &s, uint32_t root) {
        const uint32_t first = (s.im.r32(root) & 63) == sm::kOpRotate ? 0x50 : 0x1C;
        return s.im.r32(s.im.r32(root + first) + 0xC);   // root -> i1' -> d1'
    };
    {
        CopyStage s;   // unturned: the group holding the in-piece domino is private, the hat and the outside domino shared
        const std::vector<uint8_t> a1Before(s.im.img.begin() + (s.a1 - sm::kBase), s.im.img.begin() + (s.a1 - sm::kBase) + 0x18);
        sm::Map map;
        map.copies.push_back(copyAt(s.off(s.tD), 500, 500, 0));
        const sm::Result r = s.run(map);
        CHECK(r.copied == 1);
        const uint32_t root = rootOf(s, 0), d1c = destOf(s, root), i2c = s.im.r32(root + 0x20);
        CHECK(s.inReserve(d1c) && d1c != s.d1 && s.inReserve(i2c));
        const uint32_t a1c = s.im.r32(d1c + 0x10);
        CHECK(s.inReserve(a1c) && a1c != s.a1 && s.im.r16(a1c) == sm::kActGroup && s.im.r32(a1c + 8) == 3);
        const uint32_t domc = s.im.r32(a1c + 0x10);
        CHECK(s.im.r32(a1c + 0xC) == s.hat1 && s.im.r32(a1c + 0x14) == s.domOut);
        CHECK(s.inReserve(domc) && s.im.r16(domc) == sm::kActDomino && s.im.r32(domc + 8) == 1 && s.im.r32(domc + 0xC) == i2c);
        CHECK(s.im.r32(d1c + 0x1C) == s.hat1);   // no domino under state 1: shared
        CHECK(logHas(r, "copy " + hexOff(s.off(s.tD)) + ": 1 domino actions point outside it"));
        CHECK(std::equal(a1Before.begin(), a1Before.end(), s.im.img.begin() + (s.a1 - sm::kBase)));
        CHECK(s.im.r32(s.dom + 0xC) == s.i2 && s.im.r32(s.d1 + 0x10) == s.a1);
    }
    {
        CopyStage s;   // turned 90, twice: each copy has its own turned hat, reached from both states (one memo per copy)
        sm::Map map;
        map.copies = {copyAt(s.off(s.tD), 500, 500, 0, 90), copyAt(s.off(s.tD), 100, 500, 0, 90)};
        const sm::Result r = s.run(map);
        CHECK(r.copied == 2);
        std::vector<uint32_t> hats;
        for (size_t k = 0; k < 2; ++k)
        {
            const uint32_t root = rootOf(s, k), d1c = destOf(s, root), i2c = s.im.r32(root + 0x54);
            const uint32_t a1c = s.im.r32(d1c + 0x10), hatc = s.im.r32(a1c + 0xC), domc = s.im.r32(a1c + 0x10);
            CHECK(s.inReserve(a1c) && s.inReserve(hatc) && hatc != s.hat1 && s.im.r32(d1c + 0x1C) == hatc);
            CHECK(s.im.r16(hatc) == sm::kActHatPickup && s.im.rf(hatc + 8) == 300.f);
            CHECK(s.im.rf(hatc + 0xC) == 0.f && s.im.rf(hatc + 0x10) == 10.f && s.im.rf(hatc + 0x14) == 5.f);
            CHECK(s.inReserve(domc) && s.im.r32(domc + 0xC) == i2c && s.im.r32(a1c + 0x14) == s.domOut);
            hats.push_back(hatc);
        }
        CHECK(hats.size() == 2 && hats[0] != hats[1]);
        CHECK(s.im.rf(s.hat1 + 0xC) == 10.f && s.im.rf(s.hat1 + 0x10) == 0.f && s.im.rf(s.hat1 + 0x14) == 5.f);
        int noted = 0;
        for (const std::string &l : r.log)
            noted += has(l, "domino actions point outside it");
        CHECK(noted == 1);   // once per source
    }
    {
        CopyStage s;   // the hat offset turns with the same bits as a step 1 turn (45 degrees)
        sm::Map map;
        map.copies.push_back(copyAt(s.off(s.tD), 500, 500, 0, 45));
        const sm::Result r = s.run(map);
        CopyStage t;
        t.run([&] { sm::Map m2; m2.edits.push_back(turnBy(t.off(t.tD), 45)); return m2; }());
        const uint32_t hatc = s.im.r32(s.im.r32(destOf(s, rootOf(s, 0)) + 0x10) + 0xC);
        CHECK(r.copied == 1 && s.im.r32(hatc + 0xC) == t.im.r32(t.hat1 + 0xC) && s.im.r32(hatc + 0x10) == t.im.r32(t.hat1 + 0x10));
    }
    {
        CopyStage s;   // a cycle (an ACT_GROUP holding an ACT_TRANSFORM that points back at it) ends, each action copied once
        const uint32_t grp = s.im.act(sm::kActGroup, 0x18), xf = s.im.act(sm::kActTransform, 0x50), hat = s.im.hat(100, 1, 2, 3);
        s.im.w32(grp + 8, 3), s.im.w32(grp + 0xC, xf), s.im.w32(grp + 0x10, hat), s.im.w32(grp + 0x14, grp);
        s.im.w32(xf + 8, grp);
        s.im.w32(s.d1 + 0x1C, xf);
        CHECK(s.copySet(s.tD).why == "");
        sm::Map map;
        map.copies.push_back(copyAt(s.off(s.tD), 500, 500, 0, 90));
        const sm::Result r = s.run(map);
        CHECK(r.copied == 1);
        const uint32_t d1c = destOf(s, rootOf(s, 0)), xfc = s.im.r32(d1c + 0x1C), grpc = s.im.r32(xfc + 8);
        CHECK(s.inReserve(xfc) && s.inReserve(grpc) && s.im.r16(xfc) == sm::kActTransform && s.im.r16(grpc) == sm::kActGroup);
        CHECK(s.im.r32(grpc + 0xC) == xfc && s.im.r32(grpc + 0x14) == grpc);
        const uint32_t hatc = s.im.r32(grpc + 0x10);
        CHECK(s.inReserve(hatc) && s.im.rf(hatc + 0xC) == -2.f && s.im.rf(hatc + 0x10) == 1.f && s.im.rf(hatc + 0x14) == 3.f);
        CHECK(std::memcmp(s.im.at(xfc + 0xC), s.im.at(xf + 0xC), 0x50 - 0xC) == 0);   // the TRANSFORM's matrix copied whole
        CHECK(s.im.r32(grp + 0xC) == xf && s.im.r32(xf + 8) == grp && s.im.rf(hat + 0xC) == 1.f);
    }
    {
        CopyStage s;   // a domino aimed at a node inside the piece that is not copied (an OBJECT with id2 set): kept, logged
        s.im.w32(s.obj0, s.im.r32(s.obj0) | 5u << 7);
        const uint32_t domIn = s.im.domino(s.obj0, 0), grp = s.im.actGroup({s.hat1, domIn});
        s.im.w32(s.d1 + 0x1C, grp);
        sm::Map map;
        map.copies.push_back(copyAt(s.off(s.tD), 500, 500, 0, 90));
        const sm::Result r = s.run(map);
        CHECK(r.copied == 1);
        const uint32_t grpc = s.im.r32(destOf(s, rootOf(s, 0)) + 0x1C);
        CHECK(s.inReserve(grpc) && s.inReserve(s.im.r32(grpc + 0xC)) && s.im.r32(grpc + 0x10) == domIn);
        CHECK(logHas(r, "copy " + hexOff(s.off(s.tD)) + ": domino action " + hexOff(s.off(domIn)) + " targets " +
                            hexOff(s.off(s.obj0)) + " inside it, not copied"));
    }
    {
        CopyStage s;   // atomic: no room for the last action of the copy: refused, nothing written, its reserve given back
        sm::Map map;
        map.copies.push_back(copyAt(s.off(s.tD), 500, 500, 0, 90));
        uint32_t actionsEnd = 0;   // where the copy's actions (a1', hat1', dom') end in a reserve with room for everything
        {
            CopyStage t;
            sm::Reserve full = t.im.reserve();
            CHECK(t.run(map, full).copied == 1);
            const uint32_t a1c = t.im.r32(destOf(t, rootOf(t, 0)) + 0x10);
            const uint32_t hatc = t.im.r32(a1c + 0xC), domc = t.im.r32(a1c + 0x10);
            actionsEnd = std::max({a1c + aligned(0x18), hatc + aligned(0x18), domc + aligned(0x10)});
            CHECK(t.inReserve(a1c) && t.inReserve(hatc) && t.inReserve(domc) && actionsEnd <= full.next);
        }
        const std::vector<uint8_t> img = s.im.img, resBytes = s.im.res;
        sm::Reserve res{sm::kReserve, actionsEnd - 16};
        const sm::Result r = s.run(map, res);
        CHECK(r.copied == 0 && r.copyRefused == 1 && logHas(r, "the reserve is full (no room for its actions)"));
        CHECK(s.im.img == img && s.im.res == resBytes && res.next == sm::kReserve + aligned(0x20 + 4 * 2));
    }
    {
        CopyStage s;   // step 1 turns tD (its hat in the live image turns); an unturned copy keeps the disc's hat bits
        const std::vector<uint8_t> hatDisc(s.im.at(s.hat1), s.im.at(s.hat1) + 0x18);
        sm::Map map;
        map.edits.push_back(turnBy(s.off(s.tD), 90));
        map.copies.push_back(copyAt(s.off(s.tD), 500, 500, 0));
        const sm::Result r = s.run(map);
        CHECK(r.applied == 1 && r.copied == 1);
        CHECK(s.im.rf(s.hat1 + 0xC) == 0.f && s.im.rf(s.hat1 + 0x10) == 10.f);   // step 1's turn
        const uint32_t d1c = destOf(s, rootOf(s, 0)), hatc = s.im.r32(s.im.r32(d1c + 0x10) + 0xC);
        CHECK(s.inReserve(hatc) && s.im.r32(d1c + 0x1C) == hatc && std::memcmp(s.im.at(hatc), hatDisc.data(), 0x18) == 0);
    }
    {
        CopyStage s;   // step 1 turns tD 90; a copy turned 45 turns the disc offset (10, 0) by 45, not the live (0, 10)
        sm::Map map;
        map.edits.push_back(turnBy(s.off(s.tD), 90));
        map.copies.push_back(copyAt(s.off(s.tD), 500, 500, 0, 45));
        const sm::Result r = s.run(map);
        CopyStage t;
        t.run([&] { sm::Map m2; m2.edits.push_back(turnBy(t.off(t.tD), 45)); return m2; }());
        const uint32_t hatc = s.im.r32(s.im.r32(destOf(s, rootOf(s, 0)) + 0x10) + 0xC);
        CHECK(r.copied == 1 && s.im.r32(hatc + 0xC) == t.im.r32(t.hat1 + 0xC) && s.im.r32(hatc + 0x10) == t.im.r32(t.hat1 + 0x10));
    }
    {
        CopyStage s;   // one subtree holding the in-piece domino, shared by two states of d1 and by d2: copied once
        const uint32_t grp = s.im.actGroup({s.dom});
        s.im.w32(s.d1 + 0x1C, grp);    // d1 state 1
        s.im.w32(s.d2 + 0x10, grp);    // d2 state 0
        CHECK(s.copySet(s.tD).why == "");
        sm::Map map;
        map.copies.push_back(copyAt(s.off(s.tD), 500, 500, 0));
        const sm::Result r = s.run(map);
        CHECK(r.copied == 1);
        const uint32_t root = rootOf(s, 0), d1c = destOf(s, root), i2c = s.im.r32(root + 0x20), d2c = s.im.r32(i2c + 0xC);
        const uint32_t a1c = s.im.r32(d1c + 0x10), grpc = s.im.r32(d1c + 0x1C), domc = s.im.r32(a1c + 0x10);
        CHECK(s.inReserve(grpc) && grpc != grp && s.im.r32(d2c + 0x10) == grpc && s.im.r32(grpc + 8) == 1);
        CHECK(s.inReserve(domc) && s.im.r32(grpc + 0xC) == domc && s.im.r32(domc + 0xC) == i2c);   // one dom' for all
        CHECK(s.im.r32(a1c + 0xC) == s.hat1 && s.im.r32(s.d2 + 0x10) == grp && s.im.r32(grp + 0xC) == s.dom);
    }
    {
        CopyStage s;   // an ACT_TRANSFORM on the way to the in-piece domino (no cycle): private, its matrix copied whole
        const uint32_t xf = s.im.act(sm::kActTransform, 0x50);
        for (uint32_t k = 0xC; k < 0x50; k += 4)
            s.im.wf(xf + k, float(k));
        s.im.w32(xf + 8, s.dom);
        s.im.w32(s.d1 + 0x1C, xf);
        sm::Map map;
        map.copies.push_back(copyAt(s.off(s.tD), 500, 500, 0));
        const sm::Result r = s.run(map);
        CHECK(r.copied == 1);
        const uint32_t root = rootOf(s, 0), d1c = destOf(s, root), i2c = s.im.r32(root + 0x20);
        const uint32_t xfc = s.im.r32(d1c + 0x1C), domc = s.im.r32(s.im.r32(d1c + 0x10) + 0x10);
        CHECK(s.inReserve(xfc) && s.im.r16(xfc) == sm::kActTransform && s.im.r32(xfc + 8) == domc && s.im.r32(domc + 0xC) == i2c);
        CHECK(std::memcmp(s.im.at(xfc + 0xC), s.im.at(xf + 0xC), 0x50 - 0xC) == 0 && s.im.r32(xf + 8) == s.dom);
    }
}

namespace
{
    // The paths listed in grid g other than `known`, in the order the cells first list them
    std::vector<uint32_t> otherPaths(Img &im, uint32_t g, const std::set<uint32_t> &known)
    {
        std::vector<uint32_t> out;
        for (int i = 0; i < im.cols(g) * im.rows(g); ++i)
            for (uint32_t ln = im.r32(g + 0x20 + 4 * uint32_t(i)); ln; ln = im.r32(ln))
            {
                const uint32_t p = im.r32(ln + 4);
                if (!known.count(p) && std::find(out.begin(), out.end(), p) == out.end())
                    out.push_back(p);
            }
        return out;
    }
    std::vector<uint32_t> pathList(Img &im, uint32_t p)
    {
        std::vector<uint32_t> out;
        for (uint32_t i = 0; i < im.r32(p + 0x1C) && i < 64; ++i)
            out.push_back(im.r32(p + 0x24 + 4 * i));
        return out;
    }
    // index of the first log line that starts with `what` (-1: none)
    int logLine(const sm::Result &r, const std::string &what)
    {
        for (size_t i = 0; i < r.log.size(); ++i)
            if (r.log[i].rfind(what, 0) == 0)
                return int(i);
        return -1;
    }
    std::string kb(uint32_t bytes) { return std::to_string((bytes + 512) / 1024); }
    sm::StageCounts stockCounts(CopyStage &s)
    {
        const sm::Mem m = s.im.mem();
        return sm::stageCounts(m, sm::parents(m));
    }
}

TEST(stagemap_debris_pickup_bytes)
{
    // Pickup.cpp:1098-1160 (object, then the 0xC list node), each 16-aligned
    CHECK(sm::debrisPickupBytes(0) == 0 && sm::debrisPickupBytes(0x138D - 0x1388) == 0);
    CHECK(sm::debrisPickupBytes(1) == 0x180);                  // a plain Pickup
    CHECK(sm::debrisPickupBytes(0x1395 - 0x1388) == 0x4D0);   // rigid
    CHECK(sm::debrisPickupBytes(0x139E - 0x1388) == 0x4D0);
    CHECK(sm::debrisPickupBytes(0x13A2 - 0x1388) == 0x280);   // car
    CHECK(sm::debrisPickupBytes(0x1393 - 0x1388) == 0x310);   // helicopter
    CHECK(sm::debrisPickupBytes(0x13A3 - 0x1388) == 0x260);   // subway
    CHECK(sm::debrisPickupBytes(0x13A0 - 0x1388) == 0x1E0);   // turret
    CHECK(sm::debrisPickupBytes(31) == 0x180);
    for (uint32_t t = 1; t < 32; ++t)
        CHECK(sm::debrisPickupBytes(t) <= 0x4D0 && sm::debrisPickupBytes(t) % 16 == 0);
    // a level pickup node: createPickup takes the type from its id1 (Pickup.cpp:1094-1095)
    CHECK(sm::levelPickupBytes(0x12C1) == 0x180 && sm::levelPickupBytes(0x1387) == 0x180);   // ids below 0x1388: a Pickup
    CHECK(sm::levelPickupBytes(0x1395) == 0x4D0 && sm::levelPickupBytes(0x13A1) == 0x240 && sm::levelPickupBytes(0x138D) == 0);
    CHECK(sm::levelPickupBytes(0x1388) == 0x180);   // createPickup's default case: a Pickup, not the table's "no pickup"
    for (uint32_t id = sm::kPickupFirst; id <= sm::kPickupLast; ++id)
        CHECK(sm::levelPickupBytes(id) <= 0x4D0 && sm::levelPickupBytes(id) % 16 == 0);
}

// Amendment A4: debris chunks with a pickup type count against the Interactives cap and the pickup memory, in the copy set and in
// the stage's own counts
TEST(stagemap_copy_debris_pickups)
{
    // d1's state 0 actions a1 get a debris action with three chunks: a rigid pickup, none, a plain pickup
    auto withDebris = [](CopyStage &s) {
        const uint32_t deb = s.im.debris({0x1395 - 0x1388, 0, 1});
        s.im.w32(s.a1 + 0x14, deb);   // a1 = {hat1, dom, deb}; the outside domino is dropped
        return deb;
    };
    const uint64_t perCopy = 0x4D0 + 0x180;
    {
        CopyStage s;
        const uint32_t deb = withDebris(s);
        sm::CopySet c = s.copySet(s.tD);
        CHECK(c.why == "" && c.debrisPickups == 2 && c.debrisBytes == perCopy && c.interactives == 2 && c.pickups == 0);
        sm::StageCounts st = stockCounts(s);
        CHECK(st.debrisPickups == 2 && st.debrisBytes == perCopy && st.interactives == 4 && st.pickups == 1);
        // reached from state 1 too (it fires again when d1 enters state 1): counted per state
        s.im.w32(s.d1 + 0x1C, s.im.actGroup({s.hat1, deb}));
        c = s.copySet(s.tD);
        CHECK(c.debrisPickups == 4 && c.debrisBytes == 2 * perCopy);
        // dE (outside tD) gets the same action: the stage counts it, tD's copy set does not
        s.im.w32(s.dE + 0x10, deb);
        CHECK(s.copySet(s.tD).debrisPickups == 4 && stockCounts(s).debrisPickups == 6);
        // more than 32 chunks: Debris::Activate uses the first 32
        CopyStage t;
        std::vector<uint32_t> many(40, 1);
        t.im.w32(t.d2 + 0x10, t.im.debris(many));
        CHECK(t.copySet(t.tD).debrisPickups == 32 && stockCounts(t).debrisPickups == 32);
    }
    {
        // Interactives: 1 + 8 + 4 + the stage's 2 debris pickups = 15; each copy of tD adds 2 + 2
        CopyStage s;
        withDebris(s);
        sm::Limits lim;
        lim.interactives = 15 + 4 + 3;
        sm::Map map;
        map.copies = {copyAt(s.off(s.tD), 500, 500, 0), copyAt(s.off(s.tD), 100, 500, 0)};
        sm::Reserve res = s.im.reserve();
        const sm::Result r = sm::apply(s.im.mem(), 0x8000, map, res, lim);
        CHECK(r.copied == 1 && r.copyRefused == 1 && r.interactives == 15 + 4);
        CHECK(logLine(r, "copy " + hexOff(s.off(s.tD)) + " x1 refused: the Interactives table would pass its cap (22; each copy "
                         "adds 4, 2 of them debris pickups)") >= 0);
        CHECK(r.pickupBytes == sm::levelPickupBytes(0x12C1) + 2 * perCopy);
    }
    {
        // pickup memory: the stage's level pickup and debris, plus one copy's debris
        CopyStage s;
        withDebris(s);
        sm::Limits lim;
        lim.pickupRoom = uint32_t(sm::levelPickupBytes(0x12C1) + 2 * perCopy);
        sm::Map map;
        map.copies = {copyAt(s.off(s.tD), 500, 500, 0), copyAt(s.off(s.tD), 100, 500, 0)};
        sm::Reserve res = s.im.reserve();
        const sm::Result r = sm::apply(s.im.mem(), 0x8000, map, res, lim);
        CHECK(r.copied == 1 && r.copyRefused == 1 && r.pickupBytes == lim.pickupRoom);
        CHECK(logLine(r, "copy " + hexOff(s.off(s.tD)) + " x1 refused: not enough pickup memory (") >= 0);
    }
}

TEST(stagemap_copy_paths)
{
    {
        CopyStage s;   // decision 2: the copy's path is [world, G, tD', i1', d1', g0', pc]; its box is pD's moved by (200, 200, 0)
        s.im.w32(s.pD + 0x18, 0x77), s.im.w32(s.pD + 0x20, 0x1234);   // traceId and flags: copied
        const std::vector<std::pair<int, uint32_t>> pDBefore = s.im.listing(s.g, s.pD);
        const std::map<uint32_t, std::vector<uint32_t>> sets{{s.tD, s.copySet(s.tD).nodes}};
        sm::Map map;
        map.copies.push_back(copyAt(s.off(s.tD), 500, 500, 0));
        sm::Reserve res = s.im.reserve();
        const sm::Result r = s.run(map, res);
        CHECK(r.copied == 1 && r.relinked == 0 && r.fromReserve == 0);
        const std::vector<uint32_t> np = otherPaths(s.im, s.g, {s.pD, s.pE});
        CHECK(np.size() == 1);
        if (np.size() == 1)
        {
            const uint32_t p = np[0], G = s.im.r32(s.world + 0x28), root = s.im.r32(G + 0x24), i1c = s.im.r32(root + 0x1C),
                           d1c = s.im.r32(i1c + 0xC), g0c = s.im.r32(d1c + 0xC);
            CHECK(s.inReserve(p) && p + aligned(0x24 + 4 * 7) <= res.next);
            CHECK(pathList(s.im, p) == std::vector<uint32_t>({s.world, G, root, i1c, d1c, g0c, s.pc}));
            CHECK(s.im.rf(p) == 490.f && s.im.rf(p + 4) == 490.f && s.im.rf(p + 8) == 0.f);
            CHECK(s.im.rf(p + 0xC) == 520.f && s.im.rf(p + 0x10) == 510.f && s.im.rf(p + 0x14) == 40.f);
            CHECK(s.im.r32(p + 0x18) == 0x77 && s.im.r32(p + 0x20) == 0x1234);
            CHECK(s.im.cellsOf(s.g, p) == std::vector<int>({10}) && s.inReserve(s.im.listing(s.g, p)[0].second));
        }
        CHECK(s.im.gridProblems(s.g) == 0 && s.im.listing(s.g, s.pD) == pDBefore);
        CHECK(copiesStandAlone(s.im, r, sets));
    }
    {
        CopyStage s;   // turned 90: the box is the bounds of the turned corners; the path goes through the ROTATE
        sm::Map map;
        map.copies.push_back(copyAt(s.off(s.tD), 500, 500, 0, 90));
        const sm::Result r = s.run(map);
        const std::vector<uint32_t> np = otherPaths(s.im, s.g, {s.pD, s.pE});
        CHECK(r.copied == 1 && np.size() == 1);
        if (np.size() == 1)
        {
            const uint32_t p = np[0], G = s.im.r32(s.world + 0x28), root = s.im.r32(G + 0x24);
            CHECK((s.im.r32(root) & 63) == sm::kOpRotate && pathList(s.im, p).size() == 7 && pathList(s.im, p)[2] == root &&
                  pathList(s.im, p)[3] == s.im.r32(root + 0x50));
            // pD relative to tD: (-10, -10, 0)..(20, 10, 40); turned 90: x in -10..10, y in -10..20
            CHECK(s.im.rf(p) == 490.f && s.im.rf(p + 4) == 490.f && s.im.rf(p + 8) == 0.f);
            CHECK(s.im.rf(p + 0xC) == 510.f && s.im.rf(p + 0x10) == 520.f && s.im.rf(p + 0x14) == 40.f);
        }
        CHECK(s.im.gridProblems(s.g) == 0);
    }
    {
        CopyStage s;   // a source with no paths (the pickup tP) adds none
        sm::Map map;
        map.copies.push_back(copyAt(s.off(s.tP), 600, 600, 10));
        const sm::Result r = s.run(map);
        CHECK(r.copied == 1 && otherPaths(s.im, s.g, {s.pD, s.pE}).empty() && s.im.gridProblems(s.g) == 0);
    }
    {
        CopyStage s;   // decision 10: after a step 1 remove of tE, the copy takes tE's freed list node first
        const std::vector<std::pair<int, uint32_t>> freed = s.im.listing(s.g, s.pE);
        sm::Map map;
        map.edits.push_back(removal(s.off(s.tE)));
        map.copies.push_back(copyAt(s.off(s.tD), 500, 500, 0));
        const sm::Result r = s.run(map);
        const std::vector<uint32_t> np = otherPaths(s.im, s.g, {s.pD});
        CHECK(r.applied == 1 && r.copied == 1 && freed.size() == 1 && np.size() == 1);
        if (np.size() == 1 && freed.size() == 1)
            CHECK(s.im.listing(s.g, np[0]) == decltype(freed)({{10, freed[0].second}}));
        CHECK(s.im.listing(s.g, s.pE).empty() && s.im.gridProblems(s.g) == 0);
    }
    {
        CopyStage s;   // two copies across two cells each: every one listed where its box is
        sm::Map map;
        map.copies = {copyAt(s.off(s.tD), 600, 500, 0), copyAt(s.off(s.tD), 390, 610, 0, 45)};
        const sm::Result r = s.run(map);
        CHECK(r.copied == 2 && otherPaths(s.im, s.g, {s.pD, s.pE}).size() == 2 && s.im.gridProblems(s.g) == 0);
    }
}

TEST(stagemap_copy_caps)
{
    const uint32_t size = 0x8000;
    {
        CopyStage s;   // Interactives: 1 + 8 + the stage's (13 here) + 2 per copy of tD; three copies under stock + 3
        const sm::StageCounts st = stockCounts(s);
        const int base = 1 + sm::kMonsterSlots + st.interactives;
        CHECK(base == 13);
        sm::Limits lim;
        lim.interactives = base + 3;
        sm::Map map;
        map.copies = {copyAt(s.off(s.tD), 500, 500, 0), copyAt(s.off(s.tD), 100, 500, 0), copyAt(s.off(s.tD), 500, 100, 0)};
        sm::Reserve res = s.im.reserve();
        const sm::Result r = sm::apply(s.im.mem(), size, map, res, lim);
        CHECK(r.copied == 1 && r.copyRefused == 2);
        CHECK(logLine(r, "copy " + hexOff(s.off(s.tD)) + " x2 refused: the Interactives table would pass its cap (") >= 0);
        CHECK(r.interactives == base + 2 && r.destructibles == st.destructibles + 2 && r.pickupBytes == uint32_t(st.pickupBytes));
    }
    {
        CopyStage s;   // reaching the cap exactly is fine
        sm::Limits lim;
        lim.interactives = 13 + 4;
        sm::Map map;
        map.copies = {copyAt(s.off(s.tD), 500, 500, 0), copyAt(s.off(s.tD), 100, 500, 0)};
        sm::Reserve res = s.im.reserve();
        const sm::Result r = sm::apply(s.im.mem(), size, map, res, lim);
        CHECK(r.copied == 2 && r.copyRefused == 0 && r.interactives == 17);
    }
    {
        CopyStage s;   // Destructibles: the stage's 3 + 2 per copy
        const sm::StageCounts st = stockCounts(s);
        sm::Limits lim;
        lim.destructibles = st.destructibles + 3;
        sm::Map map;
        map.copies = {copyAt(s.off(s.tD), 500, 500, 0), copyAt(s.off(s.tD), 100, 500, 0), copyAt(s.off(s.tD), 500, 100, 0)};
        sm::Reserve res = s.im.reserve();
        const sm::Result r = sm::apply(s.im.mem(), size, map, res, lim);
        CHECK(r.copied == 1 && r.copyRefused == 2);
        CHECK(logLine(r, "copy " + hexOff(s.off(s.tD)) + " x2 refused: the Destructibles table would pass its cap (") >= 0);
        CHECK(r.destructibles == st.destructibles + 2 && r.interactives == 13 + 2);
    }
    {
        CopyStage s;   // pickup memory: room for the stage's pickup and one more; a copy with no pickup is not held back
        const sm::StageCounts st = stockCounts(s);
        sm::Limits lim;
        lim.pickupRoom = uint32_t(st.pickupBytes) + sm::levelPickupBytes(0x12C1);
        sm::Map map;
        map.copies = {copyAt(s.off(s.tP), 600, 600, 10), copyAt(s.off(s.tP), 100, 600, 10), copyAt(s.off(s.tD), 500, 500, 0)};
        sm::Reserve res = s.im.reserve();
        const sm::Result r = sm::apply(s.im.mem(), size, map, res, lim);
        CHECK(r.copied == 2 && r.copyRefused == 1);
        CHECK(logLine(r, "copy " + hexOff(s.off(s.tP)) + " x1 refused: ") >= 0 && logHas(r, "pickup memory"));
        CHECK(r.pickupBytes == uint32_t(st.pickupBytes) + sm::levelPickupBytes(0x12C1) && r.interactives == 13 + 1 + 2);
    }
    {
        CopyStage s;   // a stage already past a cap still takes copies that add nothing to it
        sm::Limits lim;
        lim.pickupRoom = 0;
        sm::Map map;
        map.copies = {copyAt(s.off(s.tD), 500, 500, 0)};
        sm::Reserve res = s.im.reserve();
        CHECK(sm::apply(s.im.mem(), size, map, res, lim).copied == 1);
    }
}

TEST(stagemap_copy_atomic)
{
    {
        CopyStage s;   // room for the wrapper and half a copy: refused, nothing written, the reserve back where the wrapper left it
        const uint32_t wrapper = aligned(0x20 + 4 * 2);
        const std::vector<uint8_t> img = s.im.img, resBytes = s.im.res;
        sm::Reserve res{sm::kReserve, sm::kReserve + wrapper + aligned(s.copySet(s.tD).bytes / 2)};
        sm::Map map;
        map.copies.push_back(copyAt(s.off(s.tD), 500, 500, 0));
        const sm::Result r = s.run(map, res);
        CHECK(r.copied == 0 && r.copyRefused == 1 && logHas(r, "the reserve is full"));
        CHECK(res.next == sm::kReserve + wrapper && s.im.img == img && s.im.res == resBytes);
    }
    {
        // after a step 1 remove of tE: a copy over two cells takes tE's freed list node for the first and a reserve node for the
        // second. With no room for that one it is refused, and the freed node stays unused (the image is the remove's alone)
        sm::Map map;
        map.edits.push_back(removal(0));
        map.copies.push_back(copyAt(0, 600, 500, 0));
        uint32_t pathEnd = 0, freedNode = 0;
        {
            CopyStage t;
            map.edits[0].node = t.off(t.tE), map.copies[0].node = t.off(t.tD);
            freedNode = t.im.listing(t.g, t.pE)[0].second;
            sm::Reserve full = t.im.reserve();
            CHECK(t.run(map, full).copied == 1);
            const std::vector<uint32_t> np = otherPaths(t.im, t.g, {t.pD});
            CHECK(np.size() == 1);
            if (np.size() == 1)
            {
                const auto ls = t.im.listing(t.g, np[0]);
                CHECK(ls.size() == 2 && ls[0] == std::make_pair(10, freedNode) && ls[1].first == 11 && t.inReserve(ls[1].second));
                pathEnd = np[0] + aligned(0x24 + 4 * 7);
                CHECK(ls.size() == 2 && ls[1].second == pathEnd);   // the reserve node comes right after the path
            }
        }
        CopyStage removed;   // the remove alone
        {
            sm::Map only;
            only.edits.push_back(removal(removed.off(removed.tE)));
            CHECK(removed.run(only).applied == 1);
        }
        CopyStage s;
        sm::Reserve res{sm::kReserve, pathEnd};
        const sm::Result r = s.run(map, res);
        CHECK(r.applied == 1 && r.copied == 0 && r.copyRefused == 1 && logHas(r, "the reserve is full (no room for its collision grid nodes)"));
        CHECK(s.im.img == removed.im.img && s.im.res == removed.im.res && res.next == sm::kReserve + aligned(0x20 + 4 * 2));
        CHECK(s.im.gridProblems(s.g) == 0);
    }
    {
        // the grid's lists and the pool are put back after a refusal that had already linked a list node: a copy of tD over
        // cells 2 and 3 takes tE's freed node for cell 2, then finds no room for cell 3's. The next copy (tE at its own place,
        // cell 3) gets that freed node, and the bytes are those of a map without the refused copy
        auto mapWith = [](CopyStage &s, bool refusedFirst) {
            sm::Map map;
            map.edits.push_back(removal(s.off(s.tE)));
            if (refusedFirst)
                map.copies.push_back(copyAt(s.off(s.tD), 600, 100, 0));
            map.copies.push_back(copyAt(s.off(s.tE), 700, 100, 0));
            return map;
        };
        uint32_t pathEnd = 0;
        {
            CopyStage t;
            sm::Map map;
            map.edits.push_back(removal(t.off(t.tE)));
            map.copies.push_back(copyAt(t.off(t.tD), 600, 100, 0));
            sm::Reserve full = t.im.reserve();
            CHECK(t.run(map, full).copied == 1);
            const std::vector<uint32_t> np = otherPaths(t.im, t.g, {t.pD});
            CHECK(np.size() == 1 && t.im.cellsOf(t.g, np[0]) == std::vector<int>({2, 3}));
            if (np.size() == 1)
                pathEnd = np[0] + aligned(0x24 + 4 * 7);
        }
        CopyStage s, t;
        const uint32_t freedNode = s.im.listing(s.g, s.pE)[0].second;
        sm::Reserve rs{sm::kReserve, pathEnd}, rt{sm::kReserve, pathEnd};
        const sm::Result a = s.run(mapWith(s, true), rs), b = t.run(mapWith(t, false), rt);
        CHECK(a.copied == 1 && a.copyRefused == 1 && logHas(a, "no room for its collision grid nodes") && b.copied == 1);
        const std::vector<uint32_t> np = otherPaths(s.im, s.g, {s.pD});
        CHECK(np.size() == 1 && s.im.listing(s.g, np[0]) == decltype(s.im.listing(s.g, 0))({{3, freedNode}}));
        CHECK(s.im.gridProblems(s.g) == 0 && s.im.img == t.im.img && s.im.res == t.im.res && rs.next == rt.next);
    }
    {
        // a copy refused half-way (the reserve runs out in its nodes) between two that apply leaves the same bytes as one refused
        // before it took anything (a turned TRANSLATE with action data): the last copy gets the reserve the first left
        sm::Map late, early;
        CopyStage s, t;
        s.im.w32(s.tD + 0xC, s.a1), t.im.w32(t.tD + 0xC, t.a1);
        late.copies = {copyAt(s.off(s.tP), 600, 600, 10), copyAt(s.off(s.tD), 500, 500, 0), copyAt(s.off(s.tP), 100, 600, 10)};
        early.copies = late.copies;
        early.copies[1].turn = 90;
        const uint32_t pickupCopy = aligned(0x20) + aligned(0x24) + aligned(0x10);   // tP, gP, swP
        const uint32_t end = sm::kReserve + 2 * aligned(0x20 + 4 * 3) + 2 * pickupCopy;   // two wrappers (room for 2 and 1)
        sm::Reserve rs{sm::kReserve, end}, rt{sm::kReserve, end};
        const sm::Result a = s.run(late, rs), b = t.run(early, rt);
        CHECK(a.copied == 2 && a.copyRefused == 1 && logHas(a, "the reserve is full (no room for its nodes)"));
        CHECK(b.copied == 2 && b.copyRefused == 1 && logHas(b, "action data"));
        CHECK(s.im.img == t.im.img && s.im.res == t.im.res && rs.next == rt.next && rs.next == end);
    }
}

TEST(stagemap_copy_logs)
{
    {
        // three copies of tD: the second past the grid's edge (clamped), the third refused by the Interactives cap
        CopyStage s;
        sm::Limits lim;
        lim.interactives = 13 + 4;
        sm::Map map;
        map.copies = {copyAt(s.off(s.tD), 500, 500, 0), copyAt(s.off(s.tD), 790, 500, 0), copyAt(s.off(s.tD), 100, 500, 0)};
        sm::Reserve res = s.im.reserve();
        const sm::Result r = sm::apply(s.im.mem(), 0x8000, map, res, lim);
        CHECK(r.copied == 2 && r.copyRefused == 1);
        const std::string src = hexOff(s.off(s.tD));
        const uint32_t copyBytes = res.next - (sm::kReserve + aligned(0x20 + 4 * 3));   // after the wrapper (room for 3)
        const int clamp = logLine(r, "copy " + src + " (edit 2): kept inside the collision grid's edge, at 780.0 500.0 0.0");
        const int copied = logLine(r, "copied " + src + " x2 (" + kb(copyBytes) + " KB, 2 grid nodes)");
        const int refused = logLine(r, "copy " + src + " x1 refused: the Interactives table would pass its cap (");
        CHECK(clamp >= 0 && copied > clamp && refused > copied);
        CHECK(int(r.log.size()) == refused + 1);   // the refusals come last
        CHECK(r.copySummary == "copies: 2 applied, 1 refused; reserve " + kb(res.next - sm::kReserve) +
                                   " of 16 KB; interactives 17 of 17, destructibles 7 of 1400, pickup room 0 KB (no limit)");
    }
    {
        CopyStage s;   // the edit number counts the piece edits written before the copies (write()'s order)
        sm::Map map;
        map.edits.push_back(moveTo(s.off(s.tE), 600, 100, 0));
        map.copies = {copyAt(s.off(s.tD), 500, 500, 0), copyAt(s.off(s.tD), 790, 500, 0)};
        const sm::Result r = s.run(map);
        CHECK(r.copied == 2 && logLine(r, "copy " + hexOff(s.off(s.tD)) + " (edit 3): kept inside") >= 0);
        CHECK(r.applied == 1);   // copies are not counted as edits
    }
    {
        CopyStage s;   // pickup room with a limit; refusals grouped per source and reason, in first-appearance order
        sm::Limits lim;
        lim.pickupRoom = sm::levelPickupBytes(0x12C1) * 2;
        sm::Map map;
        map.copies = {copyAt(s.off(s.tP), 600, 600, 10), copyAt(s.off(s.mid), 0, 0, 0), copyAt(s.off(s.tP), 100, 600, 10),
                      copyAt(s.off(s.tP), 200, 600, 10), copyAt(s.off(s.mid), 0, 0, 0)};
        sm::Reserve res = s.im.reserve();
        const sm::Result r = sm::apply(s.im.mem(), 0x8000, map, res, lim);
        CHECK(r.copied == 1 && r.copyRefused == 4);
        const int notPiece = logLine(r, "copy " + hexOff(s.off(s.mid)) + " x2 refused: not a piece");
        const int room = logLine(r, "copy " + hexOff(s.off(s.tP)) + " x2 refused: ");
        CHECK(logLine(r, "copied " + hexOff(s.off(s.tP)) + " x1 (") >= 0 && notPiece >= 0 && room > notPiece);
        CHECK(has(r.copySummary, "pickup room 1 of 1 KB"));   // 2 x 0x180 bytes (a plain Pickup), rounded
    }
    {
        // a source under a CONTROL, a LOD, a SWITCH and a GROUP with collision-option flags: one line each, however many copies;
        // the copies' paths drop them (decision 2)
        CopyStage s;
        const uint32_t sw2 = s.im.switchNode({s.mid}), l = s.im.lod(sw2, 300, 300, 0, 100), ctl = s.im.control(l, 0);
        s.im.w32(s.world + 0x20, ctl);
        s.im.w16(s.mid + 0xA, 0x0101);
        const uint32_t pD2 = s.im.path(290, 290, 0, 320, 310, 40, {s.world, ctl, l, sw2, s.mid, s.tD, s.i1, s.d1, s.g0, s.pc});
        for (const auto &c : s.im.listing(s.g, s.pD))
            s.im.w32(c.second + 4, pD2);
        CHECK(s.copySet(s.tD).why == "" && s.copySet(s.tD).optionGroup == s.mid);
        sm::Map map;
        map.copies = {copyAt(s.off(s.tD), 500, 500, 0), copyAt(s.off(s.tD), 100, 500, 0), copyAt(s.off(s.tD), 500, 100, 0, 90)};
        const sm::Result r = s.run(map);
        CHECK(r.copied == 3);
        const std::string src = "copy " + hexOff(s.off(s.tD)) + ": ";
        int lines[4] = {0, 0, 0, 0};
        for (const std::string &line : r.log)
        {
            lines[0] += line == src + "CONTROL " + hexOff(s.off(ctl)) + " above it does not hang over its copies";
            lines[1] += line == src + "LOD " + hexOff(s.off(l)) + " above it does not hang over its copies";
            lines[2] += line == src + "SWITCH " + hexOff(s.off(sw2)) + " above it does not hang over its copies";
            lines[3] += line.rfind(src + "GROUP " + hexOff(s.off(s.mid)) + " above it does not hang over its copies", 0) == 0;
        }
        CHECK(lines[0] == 1 && lines[1] == 1 && lines[2] == 1 && lines[3] == 1);
        const std::vector<uint32_t> np = otherPaths(s.im, s.g, {pD2, s.pE});
        CHECK(np.size() == 3 && s.im.gridProblems(s.g) == 0);
        for (uint32_t p : np)
        {
            const std::vector<uint32_t> nodes = pathList(s.im, p);
            CHECK(nodes.size() == 7 && nodes[0] == s.world && nodes[1] == s.im.r32(s.world + 0x28) && nodes.back() == s.pc);
        }
    }
}

namespace
{
    // ';'-separated list from the environment (empty when unset)
    std::vector<std::string> envList(const char *name)
    {
        std::vector<std::string> out;
        const char *v = std::getenv(name);
        std::string cur;
        for (const char *c = v ? v : ""; ; ++c)
        {
            if (*c == ';' || !*c)
            {
                if (!cur.empty())
                    out.push_back(cur);
                cur.clear();
                if (!*c)
                    break;
            }
            else
                cur += *c;
        }
        return out;
    }
    bool readFile(const std::string &path, std::vector<uint8_t> &out)
    {
        std::ifstream f(path, std::ios::binary);
        if (!f)
            return false;
        out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
        return true;
    }
    bool writeFile(const std::string &path, const std::vector<uint8_t> &data)
    {
        std::ofstream f(path, std::ios::binary);
        f.write(reinterpret_cast<const char *>(data.data()), std::streamsize(data.size()));
        return bool(f);
    }

    // The grid rule on a real stage (thousands of paths, so sets instead of Img::gridProblems): every listed path in exactly
    // the cells sm::covered() gives for its box, once per cell, no list node in two cells, no broken list. `listed` gets each
    // path's cells.
    struct GridScan { int problems = 0, nodes = 0; std::map<uint32_t, std::vector<int>> listed; };
    GridScan scanGrid(const sm::Mem &m, uint32_t g)
    {
        GridScan s;
        const sm::GridDims d{m.s16(g + 4), m.s16(g + 6), m.f32(g + 8), m.f32(g + 0xC), m.f32(g + 0x10), m.f32(g + 0x14), m.f32(g + 0x18)};
        std::set<uint32_t> seen;
        auto problem = [&](const std::string &what) {
            if (s.problems++ < 10)
                std::printf("  grid: %s\n", what.c_str());
        };
        for (int i = 0; i < d.nCols * d.nRows; ++i)
        {
            std::set<uint32_t> here;
            for (uint32_t ln = m.u32(g + 0x20 + 4 * uint32_t(i)); ln; ln = m.u32(ln))
            {
                if (!m.ok(ln, 8) || !seen.insert(ln).second)
                {
                    problem("cell " + std::to_string(i) + ": list node " + hexOff(ln) + " unmapped or in two cells");
                    break;
                }
                ++s.nodes;
                const uint32_t p = m.u32(ln + 4);
                if (!here.insert(p).second)
                    problem("path " + hexOff(p) + " twice in cell " + std::to_string(i));
                s.listed[p].push_back(i);
            }
        }
        for (auto &kv : s.listed)
        {
            const uint32_t p = kv.first;
            kv.second.erase(std::unique(kv.second.begin(), kv.second.end()), kv.second.end());
            const float lo[3] = {m.f32(p), m.f32(p + 4), m.f32(p + 8)}, hi[3] = {m.f32(p + 0xC), m.f32(p + 0x10), m.f32(p + 0x14)};
            if (!m.ok(p, 0x24) || sm::covered(d, lo, hi) != kv.second)
                problem("path " + hexOff(p) + ": listed cells differ from the cells its box covers");
        }
        return s;
    }

    // Each copy's collision path (the listed paths in the reserve) is [header root, its wrapper (in the root's last slot, a
    // reserve GROUP with ids 0), a copy's root] then a chain of children down to the hull. A NULL on the way (as on the disc:
    // AIRPORT, ISLAND and VEGAS have such paths) has no children to check: the game stops there (hdTraverse.cpp:179), for the
    // source and its copies alike; it must be a NULL on the disc (`disc`: the image bytes before apply). Prints the first bad
    // paths.
    struct CopyPathScan { size_t paths = 0; int bad = 0, throughNull = 0; };
    CopyPathScan scanCopyPaths(const sm::Mem &m, const sm::Result &r, const GridScan &scan, const std::vector<uint8_t> &disc,
                               const std::string &stem)
    {
        CopyPathScan s;
        const std::vector<uint32_t> rs = sm::roots(m);
        std::set<uint32_t> copyRoots;
        for (const sm::CopyInfo &c : r.copies)
            copyRoots.insert(c.root);
        for (const auto &kv : scan.listed)
        {
            const uint32_t p = kv.first;
            if (p < sm::kReserve)
                continue;
            ++s.paths;
            const uint32_t len = m.u32(p + 0x1C);
            std::vector<uint32_t> nodes;
            for (uint32_t i = 0; i < len && i < 256; ++i)
                nodes.push_back(m.u32(p + 0x24 + 4 * i));
            bool ok = nodes.size() >= 4 && std::find(rs.begin(), rs.end(), nodes[0]) != rs.end();
            if (ok)
            {
                const std::vector<uint32_t> sl = sm::slots(m, nodes[0]);
                ok = !sl.empty() && m.u32(sl.back()) == nodes[1] && nodes[1] >= sm::kReserve &&
                     (m.u32(nodes[1]) & 63) == sm::kOpGroup && (m.u32(nodes[1]) >> 7) == 0 && copyRoots.count(nodes[2]);
            }
            for (size_t j = 1; ok && j + 1 < nodes.size(); ++j)
            {
                if ((m.u32(nodes[j]) & 63) == sm::kOpNull)
                {
                    ok = nodes[j] < sm::kReserve && (disc[nodes[j] - sm::kBase] & 63) == sm::kOpNull;   // NULL on the disc
                    ++s.throughNull;
                    break;
                }
                const std::vector<uint32_t> ks = sm::children(m, nodes[j]);
                ok = std::find(ks.begin(), ks.end(), nodes[j + 1]) != ks.end();
            }
            if (!ok && s.bad++ < 5)
            {
                std::printf("  %s: copy path %s is not [root, wrapper, copy root, children...]:", stem.c_str(), hexOff(p).c_str());
                for (uint32_t n : nodes)
                    std::printf(" %s/%u", hexOff(n).c_str(), m.u32(n) & 63);
                std::printf("\n");
            }
        }
        return s;
    }
}

// Cross-check against a stock stage (spec "PR 1 checks", 1f and 1i). Needs the disc, so it runs only with these set:
//   WOTM_TEST_STAGE        raw inflated images, ';'-separated, e.g. from
//                          python tools/stage_map.py inflate disc/LVL/CENTRAL.NGP %TEMP%\CENTRAL.bin
//   WOTM_TEST_PIECES       optional, one file per image (same order): python tools/stage_map.py pieces disc/LVL/CENTRAL.NGP > %TEMP%\CENTRAL.pieces
//   WOTM_TEST_STAGE_DUMP   optional folder: the edited image and reserve go to <folder>/<stage>.edited.bin(.reserve), for
//                          python tools/stage_map.py check <folder>/<stage>.edited.bin   (must print OK)
// Per stage: the C++ coverage rule gives exactly the stock cells, the C++ pieces equal stage_map.py's, and a realistic edit
// set (a destructible removed, a piece moved across cells, a TRANSLATE turned 90, a ROTATE turned 15) all applies and leaves
// the grid rule holding.
// Map editor core (wotm_mapedit.hpp) on the stagemap tests' Stage: pieces tA (TRANSLATE 100,100,0, a GROUP of radius 20 under it),
// rB (ROTATE 30 degrees at 500,100,0, an OBJECT of radius 10) and tC (TRANSLATE 700,700,0, an OBJECT of radius 10)
namespace
{
    namespace me = wotm::mapedit;
    int pieceIndex(const std::vector<me::Piece> &ps, uint32_t node)
    {
        for (size_t i = 0; i < ps.size(); ++i)
            if (ps[i].node == node)
                return int(i);
        return -1;
    }
}

TEST(mapedit_pieces_and_pick)
{
    Stage s;
    const std::vector<me::Piece> ps = me::pieces(s.im.mem());
    CHECK(ps.size() == 3);
    const int a = pieceIndex(ps, s.tA), b = pieceIndex(ps, s.rB), c = pieceIndex(ps, s.tC);
    CHECK(a >= 0 && b >= 0 && c >= 0);
    if (a < 0 || b < 0 || c < 0)
        return;
    CHECK(ps[a].pos[0] == 100.f && ps[a].pos[1] == 100.f && ps[a].pos[2] == 0.f);
    CHECK(ps[b].pos[0] == 500.f && ps[b].pos[1] == 100.f);
    CHECK(near(ps[a].centre[0], 100.f) && near(ps[a].centre[1], 100.f) && near(ps[a].radius, 20.f));
    CHECK(near(ps[c].centre[0], 700.f) && near(ps[c].radius, 10.f));
    // straight down onto tA; down onto empty ground; along X from the left: tA (x 100) is hit before rB (x 500)
    const float down[3] = {0, 0, -1}, east[3] = {1, 0, 0};
    const float overA[3] = {100, 105, 500}, overNothing[3] = {300, 600, 500}, west[3] = {-100, 100, 0};
    CHECK(me::pick(ps, overA, down) == a);
    CHECK(me::pick(ps, overNothing, down) == -1);
    CHECK(me::pick(ps, west, east) == a);
    const float behind[3] = {1000, 100, 0};   // looking further east from past every piece: nothing in front
    CHECK(me::pick(ps, behind, east) == -1);
}

TEST(mapedit_session_edits_round_trip)
{
    Stage s;
    const std::vector<me::Piece> ps = me::pieces(s.im.mem());
    const int a = pieceIndex(ps, s.tA), b = pieceIndex(ps, s.rB), c = pieceIndex(ps, s.tC);
    me::Session ses("CENTRAL", 0x0123456789abcdefull, ps);
    CHECK(ses.toMap("m1", "EMPTY").edits.empty() && !ses.undo());   // nothing done yet: no edits, nothing to undo
    ses.selectPiece(a);
    ses.move(50, 0, 0);
    ses.turn(90);
    ses.selectPiece(b);
    ses.remove();
    ses.selectPiece(c);
    ses.copy(100, 0);            // the copy is selected: the next move moves it, not tC
    ses.move(0, 0, 5);
    float at[3];
    CHECK(ses.position(at) && at[0] == 800.f && at[1] == 700.f && at[2] == 5.f);
    sm::Map m = ses.toMap("m1", "TEST MAP");
    CHECK(m.id == "m1" && m.name == "TEST MAP" && m.base == "CENTRAL" && m.baseHash == 0x0123456789abcdefull);
    CHECK(m.edits.size() == 2 && m.copies.size() == 1);
    if (m.edits.size() == 2 && m.copies.size() == 1)
    {
        CHECK(m.edits[0].node == s.off(s.tA) && m.edits[0].move && m.edits[0].pos[0] == 150.f && m.edits[0].turn == 90.f);
        CHECK(m.edits[1].node == s.off(s.rB) && m.edits[1].remove);
        CHECK(m.copies[0].node == s.off(s.tC) && m.copies[0].at[0] == 800.f && m.copies[0].at[2] == 5.f);
    }
    sm::Map back;
    std::string why;
    CHECK(sm::parse(sm::write(m), back, why) && sm::write(back) == sm::write(m));
    // the edit list applies through the loader: the move and turn of tA and the removal of rB
    Stage fresh;
    sm::Reserve res = fresh.im.reserve();
    const sm::Result r = sm::apply(fresh.im.mem(), uint32_t(fresh.im.img.size()), m, res);
    CHECK(r.applied == 2 && r.refused == 0 && r.copied + r.copyRefused == 1);
    // undo walks back one step at a time: the copy's move, the copy, the removal
    CHECK(ses.undo() && ses.undo() && ses.toMap("m1", "X").copies.empty());
    CHECK(ses.undo() && ses.toMap("m1", "X").edits.size() == 1);
    // reset puts the selected piece back where the disc has it
    ses.selectPiece(a);
    ses.reset();
    CHECK(ses.toMap("m1", "X").edits.empty());
}

TEST(mapedit_pick_finds_items_where_they_stand_now)
{
    Stage s;
    const std::vector<me::Piece> ps = me::pieces(s.im.mem());
    me::Session ses("CENTRAL", 1, ps);
    const int a = pieceIndex(ps, s.tA), c = pieceIndex(ps, s.tC);
    const float down[3] = {0, 0, -1}, overA[3] = {100, 100, 500}, newA[3] = {300, 300, 500}, overC[3] = {700, 700, 500},
                besideC[3] = {700, 500, 500};
    ses.selectPiece(a);
    ses.move(200, 200, 0);
    CHECK(ses.pickItem(overA, down) == -1);   // tA no longer stands at its disc place
    CHECK(ses.pickItem(newA, down) == a);
    ses.selectPiece(c);
    ses.copy(0, -200);                        // a copy of tC at (700, 500): picked there, as its own item
    const int copyItem = ses.selected();
    CHECK(copyItem >= int(ps.size()) && ses.selectedIsCopy() && ses.pieceOf() == c);
    CHECK(ses.pickItem(besideC, down) == copyItem);
    ses.remove();                             // a removed copy is gone from the map and from picking
    CHECK(ses.pickItem(besideC, down) == -1 && ses.toMap("m", "M").copies.empty());
    ses.selectPiece(c);
    ses.remove();
    CHECK(ses.pickItem(overC, down) == -1);
    // the view lists every item as it stands: the stock pieces first, then the copies; the drawing and the preview read it
    const std::vector<me::ItemView> v = ses.view();
    CHECK(v.size() == ps.size() + 1);
    if (v.size() == ps.size() + 1)
    {
        CHECK(v[size_t(a)].pos[0] == 300.f && !v[size_t(a)].copy && !v[size_t(a)].removed && v[size_t(a)].node == s.tA);
        CHECK(v[size_t(c)].removed && v.back().copy && v.back().removed && near(v[size_t(a)].centre[0], 300.f) && v[size_t(a)].radius > 0);
    }
}

// WOTM_MAPEDIT_TEST: the editor's commands as text, run on a session (the runtime check drives the editor this way)
TEST(mapedit_script_commands)
{
    std::vector<me::Command> cmds;
    std::string why;
    CHECK(me::parseScript("select 0x100; move 50 0 0 ;turn 90;copy 10 -20; remove; undo; reset;save", cmds, why) && cmds.size() == 8);
    CHECK(!me::parseScript("select zz", cmds, why) && why.find("select") != std::string::npos);
    CHECK(!me::parseScript("move 1 2", cmds, why) && why.find("move") != std::string::npos);
    CHECK(!me::parseScript("fly 3", cmds, why) && why.find("fly") != std::string::npos);
    CHECK(!me::parseScript("move 1e9 0 0", cmds, why));   // a place the loader would refuse (+-1000000)

    Stage s;
    const std::vector<me::Piece> ps = me::pieces(s.im.mem());
    me::Session ses("CENTRAL", 1, ps);
    char text[160];
    std::snprintf(text, sizeof text, "select 0x%x; move 50 0 0; turn 90; select 0x%x; copy 100 0; select 0x%x; remove; save", s.off(s.tA),
                  s.off(s.tC), s.off(s.rB));
    CHECK(me::parseScript(text, cmds, why));
    int saves = 0;
    for (const me::Command &c : cmds)
        saves += me::run(ses, c) ? 1 : 0;   // run() says true for a save: the caller writes the file
    CHECK(saves == 1);
    const sm::Map m = ses.toMap("ed", "ED");
    CHECK(m.edits.size() == 2 && m.copies.size() == 1);
    CHECK(!m.edits.empty() && m.edits[0].node == s.off(s.tA) && m.edits[0].pos[0] == 150.f && m.edits[0].turn == 90.f);
    CHECK(!m.copies.empty() && m.copies[0].node == s.off(s.tC) && m.copies[0].at[0] == 800.f);
}

TEST(mapedit_slide_follows_the_camera)
{
    Stage s;
    const std::vector<me::Piece> ps = me::pieces(s.im.mem());
    me::Session ses("CENTRAL", 1, ps);
    ses.selectPiece(pieceIndex(ps, s.tA));
    float at[3];
    ses.slide(10, 0, 0.f);     // camera looking along +X: forward is +X
    CHECK(ses.position(at) && near(at[0], 110.f) && near(at[1], 100.f));
    ses.slide(10, 0, 90.f);    // looking along +Y
    CHECK(ses.position(at) && near(at[0], 110.f) && near(at[1], 110.f));
    ses.slide(0, 10, 90.f);    // right of +Y is +X
    CHECK(ses.position(at) && near(at[0], 120.f) && near(at[1], 110.f));
    ses.selectPiece(-1);       // nothing selected: moves do nothing
    ses.slide(10, 0, 0.f);
    CHECK(!ses.position(at));
}


TEST(mapedit_pick_ignores_spheres_around_the_eye_and_prefers_the_piece_inside)
{
    const auto sphere = [](float x, float r) { me::Piece p; p.centre[0] = x, p.radius = r; return p; };
    const float east[3] = {1, 0, 0}, eye[3] = {0, 0, 0}, outside[3] = {-500, 0, 0};
    // the eye stands inside a big piece's sphere (the ground): aiming at nothing picks nothing, not the sphere's far side
    CHECK(me::pick({sphere(0, 1000)}, eye, east) == -1);
    // ... and a small piece in front inside that sphere is the one picked
    CHECK(me::pick({sphere(0, 1000), sphere(300, 10)}, eye, east) == 1);
    // from outside, a small piece wholly inside the nearer big sphere is picked rather than the big one
    CHECK(me::pick({sphere(0, 100), sphere(20, 10)}, outside, east) == 1);
    // a small piece behind a big one, not inside it, stays hidden behind it
    CHECK(me::pick({sphere(0, 100), sphere(300, 10)}, outside, east) == 0);
    // two pieces inside the big sphere, both on the ray: the nearer one, whatever their order
    CHECK(me::pick({sphere(0, 100), sphere(30, 10), sphere(-30, 10)}, outside, east) == 2);
    CHECK(me::pick({sphere(0, 100), sphere(-30, 10), sphere(30, 10)}, outside, east) == 1);
    // the same rules for a session's items
    me::Session ses("CENTRAL", 1, {sphere(0, 100), sphere(20, 10)});
    CHECK(ses.pickItem(outside, east) == 1);
}

TEST(mapedit_undo_keeps_the_last_steps_only)
{
    Stage s;
    const std::vector<me::Piece> ps = me::pieces(s.im.mem());
    me::Session ses("CENTRAL", 1, ps);
    ses.selectPiece(pieceIndex(ps, s.tA));
    for (int i = 0; i < me::kUndoSteps + 50; ++i)
        ses.move(1, 0, 0);
    int undone = 0;
    while (ses.undo())
        ++undone;
    CHECK(undone == me::kUndoSteps);
    float at[3];
    CHECK(ses.position(at) && near(at[0], 100.f + 50.f));   // the 50 oldest steps are gone for good
}

TEST(mapedit_window_commands_wait_in_a_bounded_queue)
{
    WotmMapEdit live;
    me::Command c;
    c.kind = me::Command::Undo;
    for (int i = 0; i < WotmMapEdit::kMaxQueued + 40; ++i)
        live.push(c);
    CHECK(int(live.cmds.size()) == WotmMapEdit::kMaxQueued);
}
TEST(stagemap_stock_grid_rule)
{
    const std::vector<std::string> stages = envList("WOTM_TEST_STAGE"), pieceFiles = envList("WOTM_TEST_PIECES");
    const char *dumpDir = std::getenv("WOTM_TEST_STAGE_DUMP");
    if (stages.empty())
    {
        std::printf("  skip (WOTM_TEST_STAGE not set)\n");
        return;
    }
    for (size_t si = 0; si < stages.size(); ++si)
    {
        const std::string stem = std::filesystem::path(stages[si]).stem().string();
        std::vector<uint8_t> file;
        CHECK(readFile(stages[si], file) && file.size() > 8);
        if (file.size() <= 8)
            continue;
        Img im(uint32_t(file.size()), sm::kReserveSize);
        im.img = file;
        const sm::Mem m = im.mem();
        const std::map<uint32_t, uint32_t> par = sm::parents(m);
        uint32_t g = 0;
        int grids = 0;
        for (const auto &kv : par)
            if ((m.u32(kv.first) & 63) == sm::kOpGrid)
                g = kv.first, ++grids;
        CHECK(grids == 1);
        if (grids != 1)
            continue;

        // 1. the stock grid follows the C++ rule
        const GridScan stock = scanGrid(m, g);
        CHECK(stock.problems == 0 && !stock.listed.empty());

        // the C++ pieces, the same set as stage_map.py's
        std::set<uint32_t> pieces;
        for (const auto &kv : par)
            if (sm::isPiece(m, par, kv.first))
                pieces.insert(kv.first - sm::kBase);
        size_t pyCount = 0;
        if (si < pieceFiles.size())
        {
            std::ifstream f(pieceFiles[si]);
            CHECK(bool(f));
            std::set<uint32_t> py;
            std::string line;
            while (std::getline(f, line))
                if (line.rfind("0x", 0) == 0)
                    py.insert(uint32_t(std::strtoul(line.c_str(), nullptr, 16))), ++pyCount;
            CHECK(py.size() == pyCount && py == pieces);
            for (uint32_t n : pieces)
                if (!py.count(n))
                    std::printf("  %s: C++ piece %s not in stage_map.py's\n", stem.c_str(), hexOff(n).c_str());
            for (uint32_t n : py)
                if (!pieces.count(n))
                    std::printf("  %s: stage_map.py piece %s not in C++'s\n", stem.c_str(), hexOff(n).c_str());
        }

        // 2. a realistic edit set, picked from the pieces
        std::map<uint32_t, std::vector<uint32_t>> through;   // node -> paths through it
        for (const auto &kv : stock.listed)
        {
            std::set<uint32_t> nodes;
            const uint32_t k = std::min<uint32_t>(m.u32(kv.first + 0x1C), 256);
            for (uint32_t i = 0; i < k; ++i)
                nodes.insert(m.u32(kv.first + 0x24 + 4 * i));
            for (uint32_t n : nodes)
                through[n].push_back(kv.first);
        }
        std::map<uint32_t, int> holders;   // pointers to each node from child slots
        for (const auto &kv : par)
            for (uint32_t sl : sm::slots(m, kv.first))
                if (const uint32_t k = m.u32(sl))
                    ++holders[k];
        auto above = [&](uint32_t n, uint32_t op) {   // a node of this opcode on the first-parent chain
            for (uint32_t a = par.at(n); a; a = par.at(a))
                if ((m.u32(a) & 63) == op)
                    return true;
            return false;
        };
        auto destructible = [&](uint32_t n) {
            for (uint32_t k : sm::subtree(m, n))
                if ((m.u32(k) & 63) == sm::kOpDestructible)
                    return true;
            return false;
        };
        std::set<uint32_t> used;
        // first piece (address order) that passes `want`, preferring one with a CONTROL or LOD above it
        auto pick = [&](const std::function<bool(uint32_t)> &want) {
            uint32_t best = 0;
            for (uint32_t off : pieces)
            {
                const uint32_t n = off + sm::kBase;
                if (used.count(n) || holders[n] != 1 || !through.count(n) || !want(n))
                    continue;
                if (above(n, sm::kOpControl) || above(n, sm::kOpLod))
                {
                    best = n;
                    break;
                }
                if (!best)
                    best = n;
            }
            if (best)
                used.insert(best);
            return best;
        };
        auto opOf = [&](uint32_t n) { return m.u32(n) & 63; };
        const uint32_t rm = pick([&](uint32_t n) { return destructible(n); });
        const uint32_t mv = pick([&](uint32_t n) { return opOf(n) == sm::kOpTranslate; });
        const uint32_t t90 = pick([&](uint32_t n) { return opOf(n) == sm::kOpTranslate && m.u32(n + 0xC) == 0; });
        uint32_t t15 = pick([&](uint32_t n) { return opOf(n) == sm::kOpRotate; });
        const char *t15kind = "ROTATE";
        if (!t15)   // CENTRAL has no ROTATE piece with collision paths: turn a second TRANSLATE by 15 instead
            t15 = pick([&](uint32_t n) { return opOf(n) == sm::kOpTranslate && m.u32(n + 0xC) == 0; }), t15kind = "TRANSLATE";
        if (!(rm && mv && t90 && t15))
        {   // BIGSHOT, DBALL and TRAINING have 0 to 2 pieces with collision paths: the grid rule and the piece set above still ran
            std::printf("  %s: edit set skipped: not enough pieces with collision paths (remove %s, move %s, turn 90 %s, turn 15 %s)\n",
                        stem.c_str(), rm ? "found" : "none", mv ? "found" : "none", t90 ? "found" : "none", t15 ? "found" : "none");
            continue;
        }
        // the move: three cells in X and two in Y, toward the middle of the grid
        const float cell = m.f32(g + 8), minX = m.f32(g + 0xC), minY = m.f32(g + 0x10), maxX = m.f32(g + 0x14), maxY = m.f32(g + 0x18);
        const float px = m.f32(mv + 0x10), py = m.f32(mv + 0x14), pz = m.f32(mv + 0x18);
        const float nx = px + (px < (minX + maxX) / 2 ? 3 : -3) * cell, ny = py + (py < (minY + maxY) / 2 ? 2 : -2) * cell;
        sm::Map map;
        map.edits = {removal(rm - sm::kBase), moveTo(mv - sm::kBase, nx, ny, pz), turnBy(t90 - sm::kBase, 90), turnBy(t15 - sm::kBase, 15)};
        const uint32_t t90parent = par.at(t90);
        std::vector<std::pair<uint32_t, std::pair<float, float>>> hats;   // the 90-degree piece's hat offsets, before
        for (uint32_t k : sm::subtree(m, t90))
            for (uint32_t h : sm::hatActions(m, k))
                if (std::none_of(hats.begin(), hats.end(), [&](const auto &x) { return x.first == h; }))
                    hats.push_back({h, {m.f32(h + 0xC), m.f32(h + 0x10)}});
        sm::Reserve res = im.reserve();
        const sm::Result r = sm::apply(m, uint32_t(im.img.size()), map, res);
        CHECK(r.applied == 4 && r.refused == 0);
        for (const std::string &l : r.log)
            std::printf("  %s: %s\n", stem.c_str(), l.c_str());

        const GridScan after = scanGrid(m, g);
        CHECK(after.problems == 0);
        for (uint32_t p : through[rm])
            CHECK(!after.listed.count(p));   // the removed piece's paths left the grid
        for (uint32_t p : through[mv])
            CHECK(after.listed.count(p) && after.listed.at(p) != stock.listed.at(p));   // the moved piece's paths changed cells
        CHECK(after.listed.size() + through[rm].size() == stock.listed.size());
        CHECK((m.u32(rm) & 63) == sm::kOpNull && m.f32(mv + 0x10) == nx && m.f32(mv + 0x14) == ny);
        bool slotTurned = false;   // the 90-degree TRANSLATE is now a ROTATE in the reserve, in its parent's slot
        for (uint32_t sl : sm::slots(m, t90parent))
        {
            const uint32_t k = m.u32(sl);
            slotTurned = slotTurned || (k >= sm::kReserve && (m.u32(k) & 63) == sm::kOpRotate && m.u32(k + 0x50) == m.u32(t90 + 0x1C));
        }
        CHECK(slotTurned);
        bool hatsTurned = true;   // (x, y) -> (-y, x)
        for (const auto &h : hats)
            hatsTurned = hatsTurned && m.f32(h.first + 0xC) == -h.second.second && m.f32(h.first + 0x10) == h.second.first;
        CHECK(hatsTurned);
        if (stem == "CENTRAL")
            CHECK(!hats.empty());   // CENTRAL's turned piece (0x165a70) has 2: the check above is not vacuous there
        std::printf("  %s: %zu hat offsets of %s turned\n", stem.c_str(), hats.size(), hexOff(t90 - sm::kBase).c_str());
        std::printf("  %s: %zu pieces (stage_map.py %zu); removed %s, moved %s, turned %s by 90 and %s %s by 15; applied %d, "
                    "relinked %d (%d from reserve); grid %zu paths, %d list nodes, %d problems\n",
                    stem.c_str(), pieces.size(), pyCount, hexOff(rm - sm::kBase).c_str(), hexOff(mv - sm::kBase).c_str(),
                    hexOff(t90 - sm::kBase).c_str(), t15kind, hexOff(t15 - sm::kBase).c_str(), r.applied, r.relinked, r.fromReserve,
                    after.listed.size(), after.nodes, after.problems);
        if (dumpDir && *dumpDir)
        {
            const std::string out = (std::filesystem::path(dumpDir) / (stem + ".edited.bin")).string();
            CHECK(writeFile(out, im.img) && writeFile(out + ".reserve", im.res));
            std::printf("  %s: wrote %s(.reserve)\n", stem.c_str(), out.c_str());
        }
    }
}

// Review focus 1, 2 and 4 on every stock stage (same WOTM_TEST_STAGE images; WOTM_TEST_STAGE_DUMP writes <stem>.copies.bin and
// .reserve for python tools/stage_map.py check): a piece removed (its list nodes go to the pool), then up to three copyable
// pieces with collision paths (a destructible, a TRANSLATE, a ROTATE: address order) each copied twice, three cells over and
// turned 90 two cells the other way. Every copy applies, the grid rule holds, the listed paths are the stock ones minus the
// removed piece's plus one per copied path, every per-instance node keeps one holder, the Interactives estimate is the
// stage's plus the copies' (debris pickups included, amendment A4), the copies take the pool's list nodes before the
// reserve's, and each copy path is [header root, wrapper, copy root] then a chain of children (to a disc NULL at most). Prints
// each stage's own counts, debris pickups included.
TEST(stagemap_stock_copies_grid_rule)
{
    const std::vector<std::string> stages = envList("WOTM_TEST_STAGE");
    const char *dumpDir = std::getenv("WOTM_TEST_STAGE_DUMP");
    if (stages.empty())
    {
        std::printf("  skip (WOTM_TEST_STAGE not set)\n");
        return;
    }
    for (const std::string &file : stages)
    {
        const std::string stem = std::filesystem::path(file).stem().string();
        std::vector<uint8_t> bytes;
        CHECK(readFile(file, bytes) && bytes.size() > 8);
        if (bytes.size() <= 8)
            continue;
        Img im(uint32_t(bytes.size()), sm::kReserveSize);
        im.img = bytes;
        const sm::Mem m = im.mem();
        const std::map<uint32_t, uint32_t> par = sm::parents(m);
        uint32_t g = 0;
        for (const auto &kv : par)
            if ((m.u32(kv.first) & 63) == sm::kOpGrid)
                g = kv.first;
        {
            const sm::StageCounts sc = sm::stageCounts(m, par);   // amendment A4: the stage's own debris pickups
            std::printf("  %s: stock interactives %d, destructibles %d, level pickups %d, debris pickups %d (%llu KB)\n", stem.c_str(),
                        sc.interactives, sc.destructibles, sc.pickups, sc.debrisPickups,
                        (unsigned long long)((sc.debrisBytes + 512) / 1024));
        }
        if (!g)
            continue;
        const GridScan stock = scanGrid(m, g);
        std::map<uint32_t, std::set<uint32_t>> through;
        for (const auto &kv : stock.listed)
        {
            const uint32_t k = std::min<uint32_t>(m.u32(kv.first + 0x1C), 256);
            for (uint32_t i = 0; i < k; ++i)
                through[m.u32(kv.first + 0x24 + 4 * i)].insert(kv.first);
        }
        std::map<uint32_t, int> holders;
        for (const auto &kv : par)
            for (uint32_t sl : sm::slots(m, kv.first))
                if (const uint32_t k = m.u32(sl))
                    ++holders[k];
        auto destructible = [&](uint32_t n) {
            for (uint32_t k : sm::subtree(m, n))
                if ((m.u32(k) & 63) == sm::kOpDestructible)
                    return true;
            return false;
        };
        // sources: copyable pieces with paths, one held by its parent only; the removed piece: any other piece with paths
        std::map<uint32_t, sm::CopySet> sets;
        std::vector<uint32_t> sources;
        uint32_t removed = 0;
        const std::function<bool(uint32_t)> wants[3] = {
            [&](uint32_t n) { return destructible(n); },
            [&](uint32_t n) { return (m.u32(n) & 63) == sm::kOpTranslate; },
            [&](uint32_t n) { return (m.u32(n) & 63) == sm::kOpRotate; }};
        for (const auto &want : wants)
            for (const auto &kv : par)
            {
                const uint32_t n = kv.first;
                if (sets.count(n) || holders[n] != 1 || !through.count(n) || !sm::isPiece(m, par, n) || !want(n))
                    continue;
                sm::CopySet cs = sm::copySet(m, par, n);
                if (!cs.why.empty())
                    continue;
                // a TRANSLATE with action data cannot be turned
                if ((m.u32(n) & 63) == sm::kOpTranslate && m.u32(n + 0xC) != 0)
                    continue;
                sets[n] = std::move(cs);
                sources.push_back(n);
                break;
            }
        for (const auto &kv : par)
            if (!sets.count(kv.first) && holders[kv.first] == 1 && through.count(kv.first) && sm::isPiece(m, par, kv.first))
            {
                bool feeds = false;   // a source's paths must not be the removed piece's
                for (uint32_t s : sources)
                    for (uint32_t p : through[s])
                        feeds = feeds || through[kv.first].count(p);
                if (!feeds)
                {
                    removed = kv.first;
                    break;
                }
            }
        if (sources.empty() || !removed)
        {
            std::printf("  %s: copies skipped (%zu copyable pieces with paths)\n", stem.c_str(), sources.size());
            continue;
        }
        const float cell = m.f32(g + 8), minX = m.f32(g + 0xC), minY = m.f32(g + 0x10), maxX = m.f32(g + 0x14), maxY = m.f32(g + 0x18);
        sm::Map map;
        map.edits.push_back(removal(removed - sm::kBase));
        std::map<uint32_t, std::vector<uint32_t>> setNodes;
        int addInteractives = 0;
        size_t addPaths = 0;
        for (uint32_t n : sources)
        {
            const uint32_t at = (m.u32(n) & 63) == sm::kOpRotate ? 0x40 : 0x10;
            const float px = m.f32(n + at), py = m.f32(n + at + 4), pz = m.f32(n + at + 8);
            const float dx = (px < (minX + maxX) / 2 ? 3 : -3) * cell, dy = (py < (minY + maxY) / 2 ? 2 : -2) * cell;
            map.copies.push_back(copyAt(n - sm::kBase, px + dx, py + dy, pz));
            map.copies.push_back(copyAt(n - sm::kBase, px - dx / 3 * 2, py - dy, pz, 90));
            setNodes[n] = sets[n].nodes;
            addInteractives += 2 * (sets[n].interactives + sets[n].debrisPickups);   // amendment A4: debris pickups too
            addPaths += 2 * through[n].size();
        }
        sm::StageCounts after;   // the stage's counts after the remove alone
        {
            Img only(uint32_t(bytes.size()), 0x10);
            only.img = bytes;
            sm::Map rm;
            rm.edits = map.edits;
            sm::Reserve r0 = only.reserve();
            sm::apply(only.mem(), uint32_t(bytes.size()), rm, r0);
            const sm::Mem om = only.mem();
            after = sm::stageCounts(om, sm::parents(om));
        }
        sm::Reserve res = im.reserve();
        const sm::Result r = sm::apply(m, uint32_t(bytes.size()), map, res);
        for (const std::string &l : r.log)
            std::printf("  %s: %s\n", stem.c_str(), l.c_str());
        std::printf("  %s: %s\n", stem.c_str(), r.copySummary.c_str());
        CHECK(r.applied == 1 && r.copied == int(map.copies.size()) && r.copyRefused == 0);
        const GridScan scan = scanGrid(m, g);
        CHECK(scan.problems == 0);
        CHECK(scan.listed.size() == stock.listed.size() - through[removed].size() + addPaths);
        CHECK(copiesStandAlone(im, r, setNodes));
        {
            const CopyPathScan cp = scanCopyPaths(m, r, scan, bytes, stem);
            CHECK(cp.bad == 0 && cp.paths == addPaths);
            std::printf("  %s: %zu copy paths [root, wrapper, copy root, children...] (%d through a disc NULL)\n", stem.c_str(),
                        cp.paths, cp.throughNull);
        }
        CHECK(r.interactives == 1 + sm::kMonsterSlots + after.interactives + after.debrisPickups + addInteractives);
        // the pool first: the copies' list nodes include every node the remove freed, or all of theirs are freed ones
        const sm::Mem disc{{{sm::kBase, bytes.data(), uint32_t(bytes.size())}}};
        const int cells = m.s16(g + 4) * m.s16(g + 6);
        std::set<uint32_t> nowListed;
        for (int i = 0; i < cells; ++i)
            for (uint32_t ln = m.u32(g + 0x20 + 4 * uint32_t(i)); ln; ln = m.u32(ln))
                nowListed.insert(ln);
        int freed = 0, reused = 0;
        for (int i = 0; i < cells; ++i)
            for (uint32_t ln = disc.u32(g + 0x20 + 4 * uint32_t(i)); ln; ln = disc.u32(ln))
                if (through[removed].count(disc.u32(ln + 4)))
                    ++freed, reused += int(nowListed.count(ln));
        const int copyNodes = scan.nodes - (stock.nodes - freed);
        CHECK(reused == std::min(freed, copyNodes));
        std::printf("  %s: removed %s, copied %zu sources x2; %d of %d freed list nodes reused; grid %zu paths, %d list nodes\n",
                    stem.c_str(), hexOff(removed - sm::kBase).c_str(), sources.size(), reused, freed, scan.listed.size(), scan.nodes);
        if (dumpDir && *dumpDir)
        {
            const std::string out = (std::filesystem::path(dumpDir) / (stem + ".copies.bin")).string();
            CHECK(writeFile(out, im.img) && writeFile(out + ".reserve", im.res));
        }
    }
}

namespace
{
    // A copy refusal reason with its addresses blanked ("0x6e7a70" -> "0x.."), to count refusals by kind
    std::string reasonKind(const std::string &why)
    {
        std::string out;
        for (size_t i = 0; i < why.size(); ++i)
        {
            if (why.compare(i, 2, "0x") == 0 && (i == 0 || !std::isalnum(static_cast<unsigned char>(why[i - 1]))))
            {
                out += "0x..";
                for (i += 2; i < why.size() && std::isxdigit(static_cast<unsigned char>(why[i])); ++i)
                    ;
                --i;
            }
            else
                out += why[i];
        }
        return out;
    }

    // stage_map.py pieces' copy column at the end of a piece line: "copy B B iI dD pP" plus " debris N (M B)" with debris pickups,
    // or "no copy (why)" (the reason may hold parentheses: up to the last ')'). False when the line has neither.
    bool parseCopyColumn(const std::string &line, sm::CopySet &out)
    {
        const size_t no = line.find("  no copy (");
        if (no != std::string::npos)
        {
            const size_t from = no + std::strlen("  no copy ("), to = line.rfind(')');
            if (to == std::string::npos || to < from)
                return false;
            out.why = line.substr(from, to - from);
            return !out.why.empty();
        }
        const size_t at = line.rfind("  copy ");
        if (at == std::string::npos)
            return false;
        unsigned bytes = 0;
        int used = 0;
        if (std::sscanf(line.c_str() + at, "  copy %u B i%d d%d p%d%n", &bytes, &out.interactives, &out.destructibles, &out.pickups,
                        &used) != 4)
            return false;
        out.bytes = bytes;
        if (out.pickups)   // " (M B)": the level pickups' memory
        {
            unsigned long long pb = 0;
            if (std::sscanf(line.c_str() + at + used, " (%llu B)", &pb) != 1)
                return false;
            out.pickupBytes = pb;
        }
        const size_t deb = line.find(" debris ", at);
        if (deb != std::string::npos)
        {
            unsigned long long db = 0;
            if (std::sscanf(line.c_str() + deb, " debris %d (%llu B)", &out.debrisPickups, &db) != 2)
                return false;
            out.debrisBytes = db;
        }
        return true;
    }
}

// Copies on real stages (plan 2026-11-10-map-copy.md, Task 13; same WOTM_TEST_STAGE images and WOTM_TEST_PIECES files as
// stagemap_stock_grid_rule; WOTM_TEST_STAGE_DUMP writes <stem>.copied.bin and .reserve for python tools/stage_map.py check).
// Runs on CENTRAL, METRO, VEGAS and ISLAND, and on VOLCANO and UFO, whose pickup root's last child is itself a pickup piece
// (amendment A2: the pickup wrapper holds a copy's source first).
// 1. Every piece's copySet() against stage_map.py's copy column (reason text, bytes, counts, debris pickups).
// 2. CENTRAL, METRO, VEGAS, ISLAND: three copyable destructible pieces with collision paths (address order; VEGAS prefers pieces
//    whose dominoes target their own nodes, ISLAND pieces under a LOD), each copied twice (three cells over; elsewhere turned 90,
//    15 and 90), and the first copyable level pickup once: 7 copies. VOLCANO, UFO: the pickup root's last child copied twice
//    (three cells over; elsewhere turned 90) and the first other copyable pickup once: 3 copies.
//    Every copy applies; the grid rule holds and the listed paths grew by the copies' paths, each [root, wrapper, copy root,
//    children...]; one wrapper per root that got copies, holding the root's old last child first; every per-instance node keeps
//    one holder and no reserve node (but a wrapper's first slot) holds a source's copied node; each copy's dominoes target its
//    own nodes as its source's target the source's; the estimates are the stage's plus the copies'.
TEST(stagemap_stock_copies)
{
    const std::vector<std::string> stages = envList("WOTM_TEST_STAGE"), pieceFiles = envList("WOTM_TEST_PIECES");
    const char *dumpDir = std::getenv("WOTM_TEST_STAGE_DUMP");
    if (stages.empty())
    {
        std::printf("  skip (WOTM_TEST_STAGE not set)\n");
        return;
    }
    const std::set<std::string> buildings = {"CENTRAL", "METRO", "VEGAS", "ISLAND"}, pickupStages = {"VOLCANO", "UFO"};
    for (size_t si = 0; si < stages.size(); ++si)
    {
        const std::string stem = std::filesystem::path(stages[si]).stem().string();
        if (!buildings.count(stem) && !pickupStages.count(stem))
        {
            std::printf("  %s: skip (copies run on CENTRAL, METRO, VEGAS, ISLAND, VOLCANO and UFO)\n", stem.c_str());
            continue;
        }
        std::vector<uint8_t> bytes;
        CHECK(readFile(stages[si], bytes) && bytes.size() > 8);
        if (bytes.size() <= 8)
            continue;
        Img im(uint32_t(bytes.size()), sm::kReserveSize);
        im.img = bytes;
        const sm::Mem m = im.mem();
        const std::map<uint32_t, uint32_t> par = sm::parents(m);

        // 1. copy verdicts, C++ against stage_map.py
        std::map<uint32_t, sm::CopySet> sets;   // every piece (guest address)
        for (const auto &kv : par)
            if (sm::isPiece(m, par, kv.first))
                sets[kv.first] = sm::copySet(m, par, kv.first);
        int copyable = 0;
        std::vector<std::string> kinds;   // refusal kinds, first appearance order
        std::map<std::string, int> refusedBy;
        for (const auto &kv : sets)
        {
            if (kv.second.why.empty())
            {
                ++copyable;
                continue;
            }
            const std::string k = reasonKind(kv.second.why);
            if (!refusedBy[k]++)
                kinds.push_back(k);
        }
        if (si < pieceFiles.size())
        {
            std::ifstream f(pieceFiles[si]);
            CHECK(bool(f));
            std::set<uint32_t> seen;
            int differ = 0;
            std::string line;
            while (std::getline(f, line))
            {
                if (line.rfind("0x", 0) != 0)
                    continue;
                const uint32_t n = uint32_t(std::strtoul(line.c_str(), nullptr, 16)) + sm::kBase;
                seen.insert(n);
                sm::CopySet py;
                const bool parsed = parseCopyColumn(line, py);
                const auto it = sets.find(n);
                bool same = parsed && it != sets.end();
                if (same)
                {
                    const sm::CopySet &cs = it->second;
                    same = py.why == cs.why &&
                           (!cs.why.empty() || (py.bytes == cs.bytes && py.interactives == cs.interactives &&
                                                py.destructibles == cs.destructibles && py.pickups == cs.pickups &&
                                                py.pickupBytes == cs.pickupBytes &&
                                                py.debrisPickups == cs.debrisPickups && py.debrisBytes == cs.debrisBytes));
                }
                if (!same && differ++ < 10)
                {
                    std::printf("  %s: copy column differs: %s\n", stem.c_str(), line.c_str());
                    if (it != sets.end())
                        std::printf("    C++: %s (%u B i%d d%d p%d debris %d (%llu B))\n",
                                    it->second.why.empty() ? "copy" : ("no copy: " + it->second.why).c_str(), it->second.bytes,
                                    it->second.interactives, it->second.destructibles, it->second.pickups, it->second.debrisPickups,
                                    (unsigned long long)it->second.debrisBytes);
                }
            }
            // pieces the C++ finds that the file lacks (missing) and lines that are no C++ piece (extra)
            std::vector<uint32_t> missing, extra;
            for (const auto &kv : sets)
                if (!seen.count(kv.first))
                    missing.push_back(kv.first);
            for (uint32_t n : seen)
                if (!sets.count(n))
                    extra.push_back(n);
            auto first = [](const std::vector<uint32_t> &v) {
                std::string s;
                for (size_t i = 0; i < v.size() && i < 10; ++i)
                    s += " " + hexOff(v[i] - sm::kBase);
                return v.size() > 10 ? s + " ..." : s;
            };
            CHECK(differ == 0 && missing.empty() && extra.empty());
            std::printf("  %s: copy column of %zu pieces compared with stage_map.py's: %d differ, %zu missing, %zu extra\n",
                        stem.c_str(), seen.size(), differ, missing.size(), extra.size());
            if (!missing.empty())
                std::printf("    missing:%s\n", first(missing).c_str());
            if (!extra.empty())
                std::printf("    extra:%s\n", first(extra).c_str());
        }
        else
        {
            std::printf("  %s: no WOTM_TEST_PIECES entry (%zu for %zu stages): copy column not compared\n", stem.c_str(),
                        pieceFiles.size(), stages.size());
            CHECK(si < pieceFiles.size());   // WOTM_TEST_PIECES must list one file per WOTM_TEST_STAGE image
        }
        {
            std::string by;
            for (const std::string &k : kinds)
                by += (by.empty() ? "" : "; ") + k + " x" + std::to_string(refusedBy[k]);
            std::printf("  %s: %zu pieces, %d copyable, refused by reason: %s\n", stem.c_str(), sets.size(), copyable,
                        by.empty() ? "none" : by.c_str());
        }

        // 2. a copy map
        uint32_t g = 0;
        for (const auto &kv : par)
            if ((m.u32(kv.first) & 63) == sm::kOpGrid)
                g = kv.first;
        CHECK(g != 0);
        if (!g)
            continue;
        const GridScan stock = scanGrid(m, g);
        std::map<uint32_t, std::set<uint32_t>> through;
        for (const auto &kv : stock.listed)
        {
            const uint32_t k = std::min<uint32_t>(m.u32(kv.first + 0x1C), 256);
            for (uint32_t i = 0; i < k; ++i)
                through[m.u32(kv.first + 0x24 + 4 * i)].insert(kv.first);
        }
        std::map<uint32_t, int> holders;
        for (const auto &kv : par)
            for (uint32_t sl : sm::slots(m, kv.first))
                if (const uint32_t k = m.u32(sl))
                    ++holders[k];
        auto above = [&](uint32_t n, uint32_t op) {
            for (uint32_t a = par.at(n); a; a = par.at(a))
                if ((m.u32(a) & 63) == op)
                    return true;
            return false;
        };
        // dominoes of the destructibles under `root` whose target is under `root` too
        auto ownDominoes = [&](uint32_t root) {
            const std::vector<uint32_t> sub = sm::subtree(m, root);
            const std::set<uint32_t> under(sub.begin(), sub.end());
            int n = 0;
            for (uint32_t k : sub)
                if ((m.u32(k) & 63) == sm::kOpDestructible)
                    for (uint32_t a : sm::dominoActions(m, k))
                        n += int(under.count(m.u32(a + 0xC)));
            return n;
        };
        auto topOf = [&](uint32_t n) {
            while (par.at(n))
                n = par.at(n);
            return n;
        };
        // copyable, held by its parent only, and turnable (a TRANSLATE with action data cannot be turned)
        auto eligible = [&](uint32_t n) {
            return sets.at(n).why.empty() && holders[n] == 1 && !((m.u32(n) & 63) == sm::kOpTranslate && m.u32(n + 0xC) != 0);
        };
        std::vector<uint32_t> sources;   // in map order, each once
        std::vector<std::pair<uint32_t, float>> placed;   // (source, turn) per copy; the first of each source three cells over
        uint32_t lastPickup = 0;   // VOLCANO, UFO: the source that is its pickup root's last child
        if (buildings.count(stem))
        {
            auto preferred = [&](uint32_t n) {
                return stem == "VEGAS" ? ownDominoes(n) > 0 : stem == "ISLAND" ? above(n, sm::kOpLod) : false;
            };
            for (int pass = 0; pass < 2 && sources.size() < 3; ++pass)
                for (const auto &kv : sets)
                {
                    const uint32_t n = kv.first;
                    if (sources.size() == 3)
                        break;
                    if (std::find(sources.begin(), sources.end(), n) != sources.end() || !eligible(n) || !kv.second.destructibles ||
                        !through.count(n) || (pass == 0 && !preferred(n)))
                        continue;
                    sources.push_back(n);
                }
            const float turns[3] = {90, 15, 90};
            for (size_t i = 0; i < sources.size(); ++i)
                placed.push_back({sources[i], 0.f}), placed.push_back({sources[i], turns[i]});
            for (const auto &kv : sets)
                if (eligible(kv.first) && kv.second.pickups > 0)
                {
                    sources.push_back(kv.first), placed.push_back({kv.first, 0.f});
                    break;
                }
            CHECK(placed.size() == 7);
            if (stem == "VEGAS")
                CHECK(ownDominoes(sources[0]) > 0);   // VEGAS has copyable pieces whose dominoes stay inside them
            if (stem == "ISLAND")
                CHECK(above(sources[0], sm::kOpLod));   // and ISLAND pieces under a LOD
        }
        else
        {
            for (const auto &kv : sets)
            {
                const uint32_t n = kv.first;
                if (eligible(n) && kv.second.pickups > 0)
                {
                    const std::vector<uint32_t> sl = sm::slots(m, topOf(n));
                    if (!sl.empty() && m.u32(sl.back()) == n)
                        lastPickup = n;
                }
            }
            CHECK(lastPickup != 0);
            if (!lastPickup)
                continue;
            sources.push_back(lastPickup), placed.push_back({lastPickup, 0.f}), placed.push_back({lastPickup, 90.f});
            for (const auto &kv : sets)
                if (kv.first != lastPickup && eligible(kv.first) && kv.second.pickups > 0)
                {
                    sources.push_back(kv.first), placed.push_back({kv.first, 0.f});
                    break;
                }
            CHECK(placed.size() == 3);
        }

        const float cell = m.f32(g + 8), minX = m.f32(g + 0xC), minY = m.f32(g + 0x10), maxX = m.f32(g + 0x14), maxY = m.f32(g + 0x18);
        sm::Map map;
        std::map<uint32_t, std::vector<uint32_t>> setNodes;
        std::set<uint32_t> sourceNodes;   // every source's copied nodes
        std::map<uint32_t, int> srcDominoes;
        int addInteractives = 0, addDestructibles = 0;
        uint64_t addPickupBytes = 0;
        size_t addPaths = 0;
        std::set<uint32_t> firstDone;
        for (const auto &pc : placed)
        {
            const uint32_t n = pc.first;
            const sm::CopySet &cs = sets.at(n);
            const uint32_t at = (m.u32(n) & 63) == sm::kOpRotate ? 0x40 : 0x10;
            const float px = m.f32(n + at), py = m.f32(n + at + 4), pz = m.f32(n + at + 8);
            const float dx = (px < (minX + maxX) / 2 ? 3 : -3) * cell, dy = (py < (minY + maxY) / 2 ? 2 : -2) * cell;
            if (firstDone.insert(n).second)
                map.copies.push_back(copyAt(n - sm::kBase, px + dx, py + dy, pz, pc.second));
            else
                map.copies.push_back(copyAt(n - sm::kBase, px - dx / 3 * 2, py - dy, pz, pc.second));
            setNodes[n] = cs.nodes;
            sourceNodes.insert(cs.nodes.begin(), cs.nodes.end());
            srcDominoes[n] = ownDominoes(n);
            addInteractives += cs.interactives + cs.debrisPickups;
            addDestructibles += cs.destructibles;
            addPickupBytes += cs.pickupBytes + cs.debrisBytes;
            addPaths += through.count(n) ? through.at(n).size() : 0;
        }
        const sm::StageCounts sc = sm::stageCounts(m, par);
        std::map<uint32_t, uint32_t> oldLast;   // each header root's last child, before
        for (uint32_t rt : sm::roots(m))
        {
            const std::vector<uint32_t> sl = sm::slots(m, rt);
            if (!sl.empty())
                oldLast[rt] = m.u32(sl.back());
        }
        std::set<uint32_t> copiedTops;
        for (uint32_t n : sources)
            copiedTops.insert(topOf(n));

        sm::Reserve res = im.reserve();
        const uint32_t reserveStart = res.next;
        const sm::Result r = sm::apply(m, uint32_t(bytes.size()), map, res);
        for (const std::string &l : r.log)
            std::printf("  %s: %s\n", stem.c_str(), l.c_str());
        std::printf("  %s: %s\n", stem.c_str(), r.copySummary.c_str());
        CHECK(r.applied == 0 && r.refused == 0 && r.copied == int(map.copies.size()) && r.copyRefused == 0 &&
              r.copies.size() == map.copies.size());

        const GridScan scan = scanGrid(m, g);
        CHECK(scan.problems == 0);
        CHECK(scan.listed.size() == stock.listed.size() + addPaths);
        const CopyPathScan cp = scanCopyPaths(m, r, scan, bytes, stem);
        CHECK(cp.bad == 0 && cp.paths == addPaths);
        CHECK(copiesStandAlone(im, r, setNodes));

        // the wrappers: one per root that got copies, in its last slot, holding the old last child first
        const std::map<uint32_t, uint32_t> after = sm::parents(m);
        std::set<uint32_t> wrappers;
        for (uint32_t rt : sm::roots(m))
        {
            const std::vector<uint32_t> sl = sm::slots(m, rt);
            const uint32_t w = sl.empty() ? 0 : m.u32(sl.back());
            if (w < sm::kReserve)
            {
                CHECK(!copiedTops.count(rt));
                continue;
            }
            wrappers.insert(w);
            const std::vector<uint32_t> ws = sm::slots(m, w);
            CHECK(copiedTops.count(rt) && (m.u32(w) & 63) == sm::kOpGroup && !ws.empty() && m.u32(ws[0]) == oldLast.at(rt));
        }
        CHECK(wrappers.size() == copiedTops.size());
        bool underWrapper = true;
        for (const sm::CopyInfo &c : r.copies)
            underWrapper = underWrapper && after.count(c.root) && wrappers.count(after.at(c.root));
        CHECK(underWrapper);
        if (lastPickup)   // amendment A2: the source itself is the wrapper's first child now, held by it alone
        {
            int held = 0;
            for (const auto &kv : after)
                for (uint32_t sl : sm::slots(m, kv.first))
                    held += int(m.u32(sl) == lastPickup);
            CHECK(wrappers.count(after.at(lastPickup)) && held == 1);
        }

        // no reserve node holds a source's copied node (a wrapper's first slot holds the root's old last child)
        int strays = 0;
        for (const auto &kv : after)
        {
            if (kv.first < sm::kReserve)
                continue;
            const std::vector<uint32_t> sl = sm::slots(m, kv.first);
            for (size_t i = wrappers.count(kv.first) ? 1 : 0; i < sl.size(); ++i)
                if (sourceNodes.count(m.u32(sl[i])) && strays++ < 5)
                    std::printf("  %s: reserve node %s holds source node %s\n", stem.c_str(), hexOff(kv.first).c_str(),
                                hexOff(m.u32(sl[i]) - sm::kBase).c_str());
        }
        CHECK(strays == 0);

        // each copy's dominoes: none targets its source's copied nodes, and as many target the copy's own nodes as the source's
        // target the source's
        int dominoBad = 0, ownCopied = 0;
        for (const sm::CopyInfo &c : r.copies)
        {
            const std::vector<uint32_t> &orig = setNodes.at(c.source);
            for (uint32_t k : sm::subtree(m, c.root))
                if ((m.u32(k) & 63) == sm::kOpDestructible)
                    for (uint32_t a : sm::dominoActions(m, k))
                        dominoBad += int(std::find(orig.begin(), orig.end(), m.u32(a + 0xC)) != orig.end());
            const int own = ownDominoes(c.root);
            dominoBad += int(own != srcDominoes.at(c.source));
            ownCopied += own;
        }
        CHECK(dominoBad == 0);
        if (stem == "VEGAS")
            CHECK(ownCopied > 0);
        if (stem == "ISLAND")
            CHECK(logHas(r, "does not hang over its copies"));
        if (stem == "CENTRAL")
            CHECK(logHas(r, "kept inside the collision grid's edge"));   // the grid-edge clamp stays covered

        CHECK(r.interactives == 1 + sm::kMonsterSlots + sc.interactives + sc.debrisPickups + addInteractives);
        CHECK(r.destructibles == sc.destructibles + addDestructibles);
        CHECK(r.pickupBytes == sc.pickupBytes + sc.debrisBytes + addPickupBytes);
        std::printf("  %s: %d copies of %zu sources (%s), %zu wrappers, %d own dominoes copied, reserve %u KB; grid %zu paths "
                    "(+%zu), %d list nodes (+%d)\n",
                    stem.c_str(), r.copied, sources.size(),
                    [&] {
                        std::string s;
                        for (uint32_t n : sources)
                            s += (s.empty() ? "" : " ") + hexOff(n - sm::kBase);
                        return s;
                    }().c_str(),
                    wrappers.size(), ownCopied, (res.next - reserveStart + 512) / 1024, scan.listed.size(), addPaths, scan.nodes,
                    scan.nodes - stock.nodes);
        if (dumpDir && *dumpDir)
        {
            const std::string out = (std::filesystem::path(dumpDir) / (stem + ".copied.bin")).string();
            CHECK(writeFile(out, im.img) && writeFile(out + ".reserve", im.res));
            std::printf("  %s: wrote %s(.reserve)\n", stem.c_str(), out.c_str());
        }
    }
}

TEST(glsl_desktop_source_unchanged)
{
    const std::string src = "#version 330\nin vec2 uv;\nvoid main() {}\n";
    CHECK(wotm_glsl::forTarget(src, false) == src);
}

TEST(glsl_es_rewrites_version_and_adds_precision)
{
    CHECK(wotm_glsl::forTarget("#version 330\nin vec2 uv;\nvoid main() {}\n", true) ==
          "#version 300 es\nprecision highp float;\nprecision highp int;\nprecision highp sampler2D;\nin vec2 uv;\nvoid main() {}\n");
}

TEST(glsl_es_leaves_source_without_version_alone)
{
    const std::string src = "in vec2 uv;\nvoid main() {}\n";
    CHECK(wotm_glsl::forTarget(src, true) == src);
}

TEST(card_root_defaults_to_mc0_next_to_the_elf)
{
    CHECK(wotm::settings::cardRoot({}, "/game", nullptr) == std::filesystem::path("/game/mc0"));
}

TEST(card_root_keeps_the_runtime_card_folder)
{
    CHECK(wotm::settings::cardRoot("/cards/mc0", "/game", "") == std::filesystem::path("/cards/mc0"));
}

TEST(card_root_follows_the_save_folder)
{
    CHECK(wotm::settings::cardRoot("/cards/mc0", "/disc", "/save") == std::filesystem::path("/save/mc0"));
}

// Lock-on target switching (Tab/R/wheel): the nearest to the right or left on screen, wrapping around at the end
TEST(lockon_cycles_targets_on_screen)
{
    namespace lo = wotm::lockon;
    const float me[3] = {0.f, 0.f, 0.f}, right[2] = {1.f, 0.f}, fwd[2] = {0.f, 1.f};   // camera looking down +Y
    // ahead (1), ahead-right (2), right (3), ahead-left (4); 5 is behind the player, the farthest left on screen
    const lo::Candidate all[] = {{1, {0.f, 10.f, 0.f}}, {2, {5.f, 10.f, 0.f}}, {3, {10.f, 0.f, 0.f}}, {4, {-5.f, 10.f, 0.f}}, {5, {-1.f, -10.f, 0.f}}};
    auto next = [&](uint32_t cur, int dir) {
        std::vector<lo::Candidate> others;
        float curA = 0.f;
        for (const lo::Candidate &c : all)
            if (c.id == cur)
                curA = lo::screenAngle(me, c.pos, right, fwd);
            else
                others.push_back(c);
        return lo::nextTarget(me, curA, others.data(), others.size(), right, fwd, dir);
    };
    uint32_t t = 1;
    const uint32_t rightward[] = {2, 3, 5, 4, 1};   // after 3 (right) wraps around to the farthest left
    for (uint32_t want : rightward)
        CHECK((t = next(t, 1)) == want);
    const uint32_t leftward[] = {4, 5, 3, 2, 1};
    for (uint32_t want : leftward)
        CHECK((t = next(t, -1)) == want);
    CHECK(lo::nextTarget(me, 0.f, nullptr, 0, right, fwd, 1) == 0);

    // The pick is game state, so it must not depend on the machine's libm. P and Q have the same detmath angle (the earlier one, P,
    // wins the tie); Apple's atan2f puts Q 1 ulp lower, which would pick Q on the Mac and P on Windows.
    const lo::Candidate pq[] = {{0x10, {0x1.c81efp-1f, 0x1.00026cp+0f, 0.f}}, {0x20, {0x1.c81f1p-1f, 0x1.00027ep+0f, 0.f}}};
    CHECK(bitsOf(lo::screenAngle(me, pq[0].pos, right, fwd)) == bitsOf(lo::screenAngle(me, pq[1].pos, right, fwd)));
    CHECK(lo::nextTarget(me, 0.f, pq, 2, right, fwd, 1) == 0x10);
}

// HUD at the window's edges (health and power bars, the WINS text): a wide window moves each side out by the extra width;
// a 4:3 view, or a narrower one such as a split-screen half, stays as the game placed it
TEST(hud_edge_shift_reaches_the_window_edge)
{
    namespace he = wotm::hudedge;
    const float wide = (4.f / 3.f) / (16.f / 9.f);   // 16:9: the 4:3 picture's half-width is 0.75 of the window's
    CHECK(he::shift(wide, false) == -0.25f);
    CHECK(he::shift(wide, true) == 0.25f);
    CHECK(he::shift(wide, true) * 1920.f / 2.f == (1920.f - 1440.f) / 2.f);   // in pixels: the whole side margin
    CHECK(he::shift(1.f, false) == 0.f);
    CHECK(he::shift(1.f, true) == 0.f);
    const float splitHalf = (4.f / 3.f) / (8.f / 9.f);   // half of a 16:9 window
    CHECK(he::shift(splitHalf, false) == 0.f);
    CHECK(he::shift(splitHalf, true) == 0.f);
    // only Hud::update's two WINS buffers go to the edge (any address segment); other text stays
    CHECK(he::isWinsText(0x006EA920u) && he::isWinsText(0x006EA938u) && he::isWinsText(0x206EA920u));
    CHECK(!he::isWinsText(0x006EA924u) && !he::isWinsText(0));
}

// Health icon of the HUD on view 1 with one full view per player (WOTM_LOCALPLAYER, 2 players): the game takes the right
// split-screen half's origin off its x, which only that half's poly origin puts back; in a full view the x goes back up
TEST(health_icon_x_restores_the_right_half_origin_in_a_full_view)
{
    namespace he = wotm::hudedge;
    CHECK(he::healthIconX(307, true) == 307 + 320);
    CHECK(he::healthIconX(307, false) == 307);
    CHECK(he::healthIconX(-13, true) == 307);   // what the game gave for a projection at 2035 GS px: 2035 - 2048, and 2035 - 1728 for view 0
}

// The enemy bars block on the local player's quadrant shown full screen (WOTM_LOCALPLAYER in a 3 or 4 player fight) moves with the
// center of the box it is drawn in, after the quadrant corrections; the game's raw icon center (the column's x and the row's y applied
// twice) would put the block 320 px to the right in the right column and a row down in the bottom row
TEST(bars_to_full_screen_follow_the_corrected_box_center)
{
    namespace he = wotm::hudedge;
    float dx = 0.f, dy = 0.f;
    // top-right quadrant (320 x 112 at 320, 0): the box center 485, 56 lands at 330, 112 on the whole screen
    he::barsToFullShift(320.f, 0.f, 320.f, 112.f, 485.f, 56.f, dx, dy);
    CHECK(std::fabs(dx - -155.f) < 1e-3f);
    CHECK(std::fabs(dy - 56.f) < 1e-3f);
    // the raw center (805: the column's 320 twice) would land at 970: 320 px right of where the monster is
    he::barsToFullShift(320.f, 0.f, 320.f, 112.f, 805.f, 56.f, dx, dy);
    CHECK(std::fabs(dx - 165.f) < 1e-3f);
    // bottom-left quadrant (0, 112): a corrected center in the quadrant's band maps into the screen
    he::barsToFullShift(0.f, 112.f, 320.f, 112.f, 160.f, 168.f, dx, dy);
    CHECK(std::fabs(dx - 160.f) < 1e-3f);
    CHECK(std::fabs(dy - -56.f) < 1e-3f);
    // a full view (one view per player) moves nothing
    he::barsToFullShift(0.f, 0.f, 640.f, 224.f, 485.f, 56.f, dx, dy);
    CHECK(dx == 0.f && dy == 0.f);
}

// 3-player strip HUD bar (view 2, 640 x 112): its guest position is the one a 4:3 window needs, whatever the window; a wide window's
// extra offset is a drawing shift
TEST(strip_bar_position_ignores_the_window_and_the_shift_restores_wide_placement)
{
    namespace he = wotm::hudedge;
    CHECK(he::stripBarShift(1.f) == 0.f);
    CHECK(he::stripBarShift(1.2f) == 0.f);   // narrower than 4:3: as placed
    const float half43 = (4.f / 3.f) / (16.f / 9.f);
    CHECK(he::stripBarShift(half43) == he::shift(half43, false) * 0.5f);
    const float t[3] = {10.f, 20.f, 30.f}, ax[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, p[3] = {110.f, 520.f, 80.f};
    const float fq = 300.f, fs = 400.f;
    float out[3];
    CHECK(he::stripBarPosition(p, t, ax, fq, fs, out));
    // right = the bar's right minus 160 GS px at its depth; depth scaled by fs / fq; height kept
    CHECK(std::fabs(out[0] - (t[0] + 100.f - 160.f / fq * 500.f)) < 1e-3f);
    CHECK(std::fabs(out[1] - (t[1] + 500.f * fs / fq)) < 1e-3f);
    CHECK(std::fabs(out[2] - 80.f) < 1e-3f);
    const float behind[3] = {110.f, 10.f, 80.f};   // not in front of the camera
    CHECK(!he::stripBarPosition(behind, t, ax, fq, fs, out));
    // the strip's projection on a window `wide` times wider than 4:3 spans 320 * wide GS px on each side of the center; the bar's NDC x
    // with the 4:3 placement plus the drawing shift is where a placement made for that window put it (-160 GS px)
    for (const float wide : {1.f, 1.25f, 4.f / 3.f, 16.f / 9.f / (4.f / 3.f), 2.f})
    {
        float state[3];
        CHECK(he::stripBarPosition(p, t, ax, fq, fs, state));
        const float depth = state[1] - t[1], right = state[0] - t[0];
        const float ndcState = right * fs / depth / (320.f * wide);
        const float ndcWide = (100.f * fq / 500.f - 160.f * wide) / (320.f * wide);   // the quadrant's 60 GS px, minus 160 * wide: as placed for that window
        CHECK(std::fabs(ndcState + he::stripBarShift(1.f / wide) - ndcWide) < 1e-4f);
    }
}

// half43 as drawHudAtEdges reads it off the view's projection: for the 3-player strip (640 x 112 GS px, aspect 8/3 at 4:3, twice as
// wide for its height as a full view) the 4:3 band is 1 / wide of the view, not the 0.5 / wide a full view's formula gives
TEST(hud_half43_reads_the_projection_of_the_strip_and_of_a_full_view)
{
    namespace he = wotm::hudedge;
    for (const float wide : {1.f, 4.f / 3.f, 16.f / 9.f / (4.f / 3.f), 21.f / 9.f / (4.f / 3.f)})
    {
        const float fullAspect = 4.f / 3.f * wide, stripAspect = 8.f / 3.f * wide;   // m0 = m5 / aspect
        CHECK(std::fabs(he::half43(1.f / fullAspect, 1.f, 4.f / 3.f) - 1.f / wide) < 1e-5f);
        CHECK(std::fabs(he::half43(1.f / stripAspect, 1.f, 8.f / 3.f) - 1.f / wide) < 1e-5f);
        // the strip's left bar goes to the window's left edge by as much as the first view's HUD does (nothing at 4:3)
        CHECK(std::fabs(he::shift(he::half43(1.f / stripAspect, 1.f, 8.f / 3.f), false) - he::shift(he::half43(1.f / fullAspect, 1.f, 4.f / 3.f), false)) < 1e-5f);
    }
    CHECK(he::half43(0.f, 0.f, 4.f / 3.f) == 1.f);   // no projection yet
}

// The game's right-stick curve (inputFixAnalogValue): a dead zone in the middle, then piecewise lines to +-127
TEST(orbitturn_analog_value_is_the_games_curve)
{
    namespace ot = wotm::orbitturn;
    const int want[][2] = {{0, -127}, {29, -65}, {30, -64}, {60, -33}, {90, -2}, {91, 0}, {92, 0}, {128, 0}, {162, 0},
                           {163, 0},  {164, 2},  {200, 38}, {225, 63}, {226, 66}, {240, 96}, {255, 127}};
    for (const auto &w : want)
        CHECK(ot::analogValue(static_cast<uint8_t>(w[0])) == w[1]);
    for (int v = 0; v < 255; ++v)   // never decreasing
        CHECK(ot::analogValue(static_cast<uint8_t>(v)) <= ot::analogValue(static_cast<uint8_t>(v + 1)));
}

// a sample's raw right stick becomes the GamePad's bytes (twice the value, on its side; up is a low raw value) and then the orbit's stick
TEST(orbitturn_stick_from_a_sample)
{
    namespace ot = wotm::orbitturn;
    const ot::StickBytes full = ot::stickBytes(255, 0), left = ot::stickBytes(0, 128);
    CHECK(full.right == 254 && full.left == 0 && full.up == 254 && full.down == 0);
    CHECK(left.left == 254 && left.right == 0 && left.up == 0 && left.down == 0);
    float x = 0.f, y = 0.f;
    ot::stick(ot::stickBytes(255, 128), x, y);
    CHECK(std::fabs(x - 0.9951f) < 1e-4f && y == 0.f);
    ot::stick(ot::StickBytes{0, 40, 0, 0}, x, y);   // inside the radial dead zone
    CHECK(x == 0.f && y == 0.f);
}

// a thin player's turn ahead of the copy: only the samples of frames past the ones the copy ran, the stick and the mouse each from its
// own frame; the elevation stays in its range; nothing while the orbit does not take the stick (a target locked)
TEST(orbitturn_ahead_counts_only_the_samples_the_copy_has_not_run)
{
    namespace ot = wotm::orbitturn;
    wotm::camsettings::Settings cam;
    cam.modern = true;
    uint32_t frames[5];
    wotm_net::PadState samples[5];
    for (int i = 0; i < 5; ++i)
    {
        frames[i] = 9u + static_cast<uint32_t>(i);
        samples[i].rx = 255, samples[i].mouseX = 100, samples[i].cam = wotm::camsettings::pack(cam);
    }
    ot::Report r;
    r.on = 1, r.stickFrame = 10, r.mouseFrame = 11;
    const ot::Ahead a = ot::ahead(r, frames, samples, 5);
    CHECK(std::fabs(a.az - (3.f * 0.9951f * 0.05f + 2.f * 100.f * 0.0025f)) < 1e-4f && a.elev == 0.f);   // stick 11 to 13, mouse 12 and 13
    for (wotm_net::PadState &s : samples)
        s.rx = 128, s.ry = 255, s.mouseX = 0;   // stick down
    r.elev = 0.88f;   // three frames of stick at 0.012 each reach the top
    CHECK(ot::ahead(r, frames, samples, 5).elev == 0.9f);
    cam.invertY = true;
    for (wotm_net::PadState &s : samples)
        s.cam = wotm::camsettings::pack(cam);
    CHECK(ot::ahead(r, frames, samples, 5).elev < 0.88f);
    r.on = 0;
    const ot::Ahead off = ot::ahead(r, frames, samples, 5);
    CHECK(off.az == 0.f && off.elev == 0.88f);
}

// the orbit's per-frame math, written out as plain expressions, against the header the orbit runs: the same bits for every stick byte
// combination tried, sensitivity, invert, elevation and mouse motion (the orbit's turn is game state: a replay must turn alike)
TEST(orbitturn_gives_the_bits_of_the_orbits_math_written_out)
{
    namespace ot = wotm::orbitturn;
    const uint8_t bytes[] = {0, 17, 51, 128, 200, 254};
    const float elevs[] = {-0.6f, 0.f, 0.5f, 0.89f};
    const int16_t mice[] = {0, 3, -40};
    auto same = [](float a, float b) { return std::memcmp(&a, &b, sizeof a) == 0; };
    int differ = 0;
    for (uint8_t l : bytes)
        for (uint8_t r : bytes)
            for (uint8_t u : bytes)
                for (uint8_t d : bytes)
                {
                    float x = (float(r) - float(l)) / 255.f, y = (float(u) - float(d)) / 255.f;
                    const float mag = std::sqrt(x * x + y * y);
                    const float scale = mag > 0.2f ? std::min(1.f, (mag - 0.2f) / 0.8f) / mag : 0.f;
                    x *= scale;
                    y *= scale;
                    float hx = 0.f, hy = 0.f;
                    ot::stick(ot::StickBytes{l, r, u, d}, hx, hy);
                    differ += same(x, hx) && same(y, hy) ? 0 : 1;
                    for (int sensSetting = 1; sensSetting <= 10; ++sensSetting)
                        for (bool invert : {false, true})
                        {
                            wotm::camsettings::Settings cam;
                            cam.sens = sensSetting, cam.invertY = invert;
                            const float sens = float(std::clamp(cam.sens, 1, 10)) * 0.2f;
                            const float sx = x * sens, sy = y * (cam.invertY ? -sens : sens);
                            const float hsx = hx * ot::sensitivity(cam), hsy = hy * ot::verticalSensitivity(cam);
                            differ += same(sx, hsx) && same(sy, hsy) ? 0 : 1;
                            for (float elev : elevs)
                                for (int16_t m : mice)
                                {
                                    const float e1 = std::clamp(elev - sy * 0.012f, -0.6f, 0.9f), he1 = ot::stickElevation(elev, hsy);
                                    float mx = m, my = m, hmx = m, hmy = m;
                                    mx *= 0.0025f * sens;
                                    my *= 0.0025f * (cam.invertY ? -sens : sens);
                                    hmx *= ot::kMousePx * sens;
                                    hmy *= ot::kMousePx * ot::verticalSensitivity(cam);
                                    const float e2 = std::clamp(e1 + my, -0.6f, 0.9f), he2 = ot::mouseElevation(he1, hmy);
                                    const float az = 0.3f + sx * 0.05f + mx, haz = 0.3f + hsx * ot::kStickAz + hmx;
                                    differ += same(e1, he1) && same(e2, he2) && same(mx, hmx) && same(az, haz) ? 0 : 1;
                                }
                        }
                }
    CHECK(differ == 0);
}

// the inputs ahead of a report: the seat's sealed ones from the first frame the report's stick or mouse had not run, up to the end of the
// sealed frames, then the player's own samples past that (an own sample of a sealed frame is the sealed one's business: it came late)
TEST(orbitturn_inputs_ahead_are_the_sealed_ones_then_the_players_own)
{
    namespace ot = wotm::orbitturn;
    ot::Report r;
    r.on = 1, r.stickFrame = 9, r.mouseFrame = 10;
    auto sealed = [](uint32_t frame) {
        wotm_net::PadState s;
        s.mouseX = static_cast<int16_t>(frame);
        return s;
    };
    std::deque<std::pair<uint32_t, wotm_net::PadState>> sent;
    for (uint32_t f = 11; f <= 15; ++f)
    {
        wotm_net::PadState s;
        s.mouseX = static_cast<int16_t>(1000 + f);
        sent.emplace_back(f, s);
    }
    std::vector<uint32_t> frames;
    std::vector<wotm_net::PadState> inputs;
    ot::inputsAhead(r, 13, sealed, sent, frames, inputs);
    CHECK((frames == std::vector<uint32_t>{10, 11, 12, 13, 14, 15}));
    CHECK(inputs[0].mouseX == 10 && inputs[2].mouseX == 12 && inputs[3].mouseX == 1013 && inputs[5].mouseX == 1015);
    ot::inputsAhead(r, 1000, sealed, sent, frames, inputs);   // the copy far behind: the last kAheadMax sealed frames only
    CHECK(frames.size() == ot::kAheadMax && frames.front() == 1000 - ot::kAheadMax && frames.back() == 999);
}

// between two of the copy's reports: each one's stick and mouse frames bound what counts (its stick may run a frame behind its mouse)
TEST(orbitturn_between_two_reports_counts_each_ones_frames)
{
    namespace ot = wotm::orbitturn;
    wotm::camsettings::Settings cam;
    cam.modern = true;
    auto sealed = [&](uint32_t) {
        wotm_net::PadState s;
        s.rx = 255, s.mouseX = 100, s.cam = wotm::camsettings::pack(cam);
        return s;
    };
    ot::Report r1, r2;
    r1.on = 1, r1.stickFrame = 9, r1.mouseFrame = 10;
    r2.on = 1, r2.stickFrame = 13, r2.mouseFrame = 14;
    const ot::Ahead a = ot::between(r1, r2, sealed);   // stick of 10 to 13, mouse of 11 to 14
    CHECK(std::fabs(a.az - (4.f * 0.9951f * 0.05f + 4.f * 100.f * 0.0025f)) < 1e-4f);
}

// the drawn camera turned around the pivot: at the same distance, still aimed at the point above the pivot; no turn leaves it as it was
TEST(orbitturn_turned_camera_orbits_its_pivot)
{
    namespace ot = wotm::orbitturn;
    wotm::GameCamera c;
    c.ok = true;
    c.pos[0] = 0.f, c.pos[1] = 200.f, c.pos[2] = 100.f;   // az 0: on +Y of the pivot
    const float aim[3] = {0.f, 0.f, ot::kAimUp};
    auto aimsAt = [&](const wotm::GameCamera &k) {
        float d[3], n = 0.f;
        for (int i = 0; i < 3; ++i)
            d[i] = aim[i] - k.pos[i], n += d[i] * d[i];
        n = std::sqrt(n);
        return std::fabs(d[0] / n - k.fwd[0]) < 1e-4f && std::fabs(d[1] / n - k.fwd[1]) < 1e-4f && std::fabs(d[2] / n - k.fwd[2]) < 1e-4f;
    };
    {
        const float d[3] = {0.f, -200.f, ot::kAimUp - 100.f}, n = std::sqrt(d[1] * d[1] + d[2] * d[2]);
        for (int i = 0; i < 3; ++i)
            c.fwd[i] = d[i] / n;
    }
    ot::Report r;
    r.on = 1, r.base = 0.4f;
    ot::Ahead a;
    const wotm::GameCamera same = ot::turned(c, r, a);
    CHECK(std::memcmp(&same, &c, sizeof c) == 0);
    a.az = 3.14159265f / 2.f;
    const wotm::GameCamera side = ot::turned(c, r, a);
    CHECK(std::fabs(side.pos[0] - 200.f) < 1e-3f && std::fabs(side.pos[1]) < 1e-3f && std::fabs(side.pos[2] - 100.f) < 1e-3f && aimsAt(side));
    a.az = 0.f, a.elev = 0.1f;
    const wotm::GameCamera up = ot::turned(c, r, a);
    const float dist = std::sqrt(up.pos[1] * up.pos[1] + up.pos[2] * up.pos[2]);
    CHECK(std::fabs(dist - std::sqrt(200.f * 200.f + 100.f * 100.f)) < 1e-2f && up.pos[2] > 100.f && std::fabs(up.pos[0]) < 1e-3f && aimsAt(up));
    CHECK(std::fabs(std::atan2(up.pos[2], up.pos[1]) - (std::atan2(100.f, 200.f) + 0.1f)) < 1e-4f);
    r.on = 0;
    CHECK(std::memcmp(&c, &static_cast<const wotm::GameCamera &>(ot::turned(c, r, a)), sizeof c) == 0);
}

// Chase camera of players 5 to 8 (drawing only): the eye is pulled along the line to its monster until the segment between them is
// free of buildings, keeping a margin, and never closer than a minimum distance
TEST(chase_camera_stops_in_front_of_a_building)
{
    namespace cc = wotm::chasecam;
    // a wall: the plane y = 100 (solid for y >= 100 and x in [-50, 50]); a segment is blocked when it reaches into the solid part
    const auto wall = [](const float a[3], const float b[3]) {
        if (a[1] >= 100.f)
            return a[0] >= -50.f && a[0] <= 50.f;
        if (b[1] < 100.f)
            return false;
        const float x = a[0] + (b[0] - a[0]) * (100.f - a[1]) / (b[1] - a[1]);   // where it reaches y = 100
        return x >= -50.f && x <= 50.f;
    };
    const float target[3] = {0.f, 0.f, 60.f};
    float eye[3] = {0.f, -300.f, 440.f};   // behind the monster: no wall in between
    float clear[3] = {eye[0], eye[1], eye[2]};
    cc::pullIn(target, clear, 20.f, 80.f, wall);
    CHECK(clear[0] == eye[0] && clear[1] == eye[1] && clear[2] == eye[2]);
    float behind[3] = {0.f, 300.f, 440.f};   // on the other side of the wall
    cc::pullIn(target, behind, 20.f, 80.f, wall);
    const float d = std::sqrt(behind[0] * behind[0] + behind[1] * behind[1] + (behind[2] - 60.f) * (behind[2] - 60.f));
    CHECK(!wall(target, behind));
    CHECK(behind[1] > 0.f && behind[1] < 100.f);   // in front of the wall
    CHECK(behind[0] == 0.f);
    CHECK(std::fabs(behind[1] / (behind[2] - 60.f) - 300.f / 380.f) < 1e-4f);   // along the same line
    const float full = std::sqrt(300.f * 300.f + 380.f * 380.f);
    CHECK(d < full && d > 80.f);
    // margin: the eye is about `margin` short of the wall along the line
    const float tWall = 100.f / 300.f;
    CHECK(std::fabs(d - (tWall * full - 20.f)) < 1.f);
    // a wall right at the monster: the eye stops at the minimum distance
    const auto close = [](const float a[3], const float b[3]) { (void)a; (void)b; return true; };
    float pinned[3] = {0.f, 300.f, 440.f};
    cc::pullIn(target, pinned, 20.f, 80.f, close);
    const float dp = std::sqrt(pinned[0] * pinned[0] + pinned[1] * pinned[1] + (pinned[2] - 60.f) * (pinned[2] - 60.f));
    CHECK(std::fabs(dp - 80.f) < 1e-2f);
    CHECK(std::fabs(pinned[1] / (pinned[2] - 60.f) - 300.f / 380.f) < 1e-4f);   // still on the line
    // an eye already closer than the minimum is left alone
    float near[3] = {0.f, 20.f, 100.f};
    cc::pullIn(target, near, 20.f, 80.f, close);
    CHECK(near[1] == 20.f && near[2] == 100.f);
    // the eye eased toward a free spot while trailing behind the wall: every frame it ends clear, it settles instead of jumping back and
    // forth by the margin, and it reaches the spot once the way is open
    float pos[3] = {0.f, 250.f, 400.f};
    const float want[3] = {400.f, -300.f, 440.f};
    float last[3] = {pos[0], pos[1], pos[2]};
    float biggestStep = 0.f;
    for (int frame = 0; frame < 80; ++frame)
    {
        for (int i = 0; i < 3; ++i)
            pos[i] += (want[i] - pos[i]) * 0.2f;
        cc::pullIn(target, pos, 5.f, 80.f, wall);
        CHECK(!wall(target, pos));
        const float step = std::sqrt((pos[0] - last[0]) * (pos[0] - last[0]) + (pos[1] - last[1]) * (pos[1] - last[1]) + (pos[2] - last[2]) * (pos[2] - last[2]));
        biggestStep = frame > 0 && step > biggestStep ? step : biggestStep;
        for (int i = 0; i < 3; ++i)
            last[i] = pos[i];
    }
    CHECK(std::fabs(pos[0] - want[0]) < 1.f && std::fabs(pos[1] - want[1]) < 1.f && std::fabs(pos[2] - want[2]) < 1.f);
    CHECK(biggestStep < 150.f);   // a step is the easing's, never the margin snapped back on top of it each frame
    // a test that isn't monotonic along the line (an eye inside a building is a point test): the result is always a point it passes
    const auto pocket = [](const float a[3], const float b[3]) {
        const float d = std::sqrt((b[0] - a[0]) * (b[0] - a[0]) + (b[1] - a[1]) * (b[1] - a[1]) + (b[2] - a[2]) * (b[2] - a[2]));
        return d > 300.f || (d >= 250.f && d <= 262.f);
    };
    float far[3] = {0.f, 0.f, 460.f};   // 400 above the target: past 300, and 45 back from 300 is in the pocket
    cc::pullIn(target, far, 45.f, 80.f, pocket);
    CHECK(!pocket(target, far));
}

// What a chase camera's scene collects: a sphere in the camera's view (planes through the eye, the vertical angle from fovy, the
// horizontal from the widest screen it may be drawn on) or reaching the sphere around the monster where its eye looks for buildings
TEST(chase_view_keeps_what_the_camera_sees_and_what_is_near_the_monster)
{
    namespace cc = wotm::chasecam;
    // the eye 400 behind the monster on -y, looking along +y, up +z, fovy 60 (half angle 30: tan 0.577); widest screen 2:1
    const float eye[3] = {0.f, -400.f, 0.f}, fwd[3] = {0.f, 1.f, 0.f}, up[3] = {0.f, 0.f, 1.f}, monster[3] = {0.f, 0.f, 0.f};
    const cc::View v = cc::view(eye, fwd, up, 60.f, 2.f, monster, 500.f);
    const float ahead[3] = {0.f, 1000.f, 0.f};
    CHECK(cc::sees(v, ahead, 1.f));
    // far behind the eye and far from the monster: out
    const float behind[3] = {0.f, -2000.f, 0.f};
    CHECK(!cc::sees(v, behind, 10.f));
    CHECK(!cc::nearMonster(v, behind, 10.f));
    // behind the eye but near the monster's sphere: kept (a building the eye may back into)
    const float backing[3] = {0.f, -700.f, 0.f};
    CHECK(cc::sees(v, backing, 250.f) && cc::nearMonster(v, backing, 250.f));
    CHECK(!cc::sees(v, backing, 150.f));
    // 1000 ahead of the eye: the top edge at z = 577, the side edges at x = 1155 (2:1)
    const float above[3] = {0.f, 600.f, 700.f}, side[3] = {1100.f, 600.f, 0.f}, past[3] = {1300.f, 600.f, 0.f};
    CHECK(!cc::sees(v, above, 50.f));
    CHECK(cc::sees(v, above, 150.f));   // its sphere reaches over the edge
    CHECK(cc::sees(v, side, 1.f));
    CHECK(!cc::sees(v, past, 1.f));
    // far ahead and out of the monster's sphere: seen but not near
    CHECK(!cc::nearMonster(v, ahead, 1.f));
    // off: everything is seen (the scene collects the whole stage)
    CHECK(cc::sees(cc::View{}, behind, 0.f));
}

// The building collision queries the chase camera uses (wotm_bsp.hpp), on a small stage built in a byte array: a CONTROL node whose
// volume is the plane y = 100 (solid for y >= 100), as in the game's layout (plane at +0x10..+0x1C, leaves at +0xC and +0xE)
namespace
{
struct StageRam
{
    std::vector<uint8_t> bytes = std::vector<uint8_t>(0x4000, 0);
    bool ok(uint32_t a, uint32_t n = 4) const { return a >= 0x1000 && uint64_t(a) + n <= bytes.size(); }
    template <class T> T get(uint32_t a) const { T v{}; if (ok(a, sizeof v)) std::memcpy(&v, &bytes[a], sizeof v); return v; }
    template <class T> void put(uint32_t a, T v) { std::memcpy(&bytes[a], &v, sizeof v); }
    uint32_t u32(uint32_t a) const { return get<uint32_t>(a); }
    uint16_t u16(uint32_t a) const { return get<uint16_t>(a); }
    uint8_t u8(uint32_t a) const { return get<uint8_t>(a); }
    float f32(uint32_t a) const { return get<float>(a); }
    // a BSP node with one plane: front (d >= 0) and back leaves, no children
    void plane(uint32_t at, float nx, float ny, float nz, float d, uint16_t frontLeaf, uint16_t backLeaf)
    {
        put<uint32_t>(at, 0), put<uint32_t>(at + 4, 0), put<uint16_t>(at + 0xC, frontLeaf), put<uint16_t>(at + 0xE, backLeaf);
        put<float>(at + 0x10, nx), put<float>(at + 0x14, ny), put<float>(at + 0x18, nz), put<float>(at + 0x1C, d);
    }
    // a CONTROL node: `n` volumes and the volume type (0 = a point test for a camera inside, otherwise a segment test)
    void control(uint32_t at, uint8_t vtype, std::initializer_list<uint32_t> volumes)
    {
        put<uint8_t>(at + 0xC, uint8_t(volumes.size())), put<uint8_t>(at + 0xE, vtype);
        uint32_t k = 0;
        for (uint32_t v : volumes)
            put<uint32_t>(at + 0x20 + 4 * k++, v);
    }
};
}

TEST(bsp_segment_queries_find_buildings_on_a_stage_in_memory)
{
    namespace bsp = wotm::bsp;
    StageRam ram;
    ram.plane(0x2000, 0, 1, 0, 100.f, 1, 0x200);   // y >= 100 is solid
    ram.control(0x2100, 1, {0x2000});
    ram.control(0x2200, 0, {0x2000});
    const wotm::M4 id = wotm::ident();
    const std::vector<bsp::Blocker> segmentNode = {{id, 0x2100}}, pointNode = {{id, 0x2200}};
    const float in[3] = {0, 50, 0}, out[3] = {0, 150, 0}, farOut[3] = {0, 300, 0};
    CHECK(bsp::segmentBlocked(ram, segmentNode, in, out));
    CHECK(!bsp::segmentBlocked(ram, segmentNode, in, in));
    CHECK(bsp::segmentBlocked(ram, segmentNode, out, farOut));   // starts inside the solid
    // a point node is about where the segment ends, not what it crosses
    CHECK(bsp::segmentBlocked(ram, pointNode, in, out));
    CHECK(!bsp::segmentBlocked(ram, pointNode, out, in));
    // the node's matrix: a building moved 1000 along y has its wall at y = 1100
    wotm::M4 moved = wotm::ident();
    moved.m[3][1] = 1000.f;
    CHECK(!bsp::segmentBlocked(ram, std::vector<bsp::Blocker>{{moved, 0x2100}}, in, out));
    const float high[3] = {0, 1150, 0};
    CHECK(bsp::segmentBlocked(ram, std::vector<bsp::Blocker>{{moved, 0x2100}}, in, high));
    // memory that is not a BSP node: a plane of NaNs, and a node that is its own child, must end the query with "no hit"
    StageRam junk;
    junk.plane(0x2000, std::nanf(""), 0, 0, 0, 1, 0x200);
    junk.control(0x2100, 1, {0x2000});
    CHECK(!bsp::segmentBlocked(junk, segmentNode, in, out));
    StageRam loop;
    loop.plane(0x2000, 0, 1, 0, 100.f, 1, 0x200);
    loop.put<uint32_t>(0x2000, 0x2000), loop.put<uint32_t>(0x2004, 0x2000);
    loop.control(0x2100, 1, {0x2000});
    CHECK(!bsp::segmentBlocked(loop, segmentNode, in, out));
    // the node's bounding sphere (center +0x10, radius +0x1C, node space) skips the volumes of a building the segment can't reach; a node
    // without a radius is always tested
    StageRam ball = ram;
    ball.put<float>(0x2100 + 0x10, 0.f), ball.put<float>(0x2100 + 0x14, 120.f), ball.put<float>(0x2100 + 0x18, 0.f), ball.put<float>(0x2100 + 0x1C, 40.f);
    const float nearWall[3] = {0, 90, 0}, nearWall2[3] = {0, 130, 0}, away[3] = {5000, 90, 0}, away2[3] = {5000, 130, 0};
    CHECK(bsp::segmentBlocked(ball, segmentNode, nearWall, nearWall2));   // inside the sphere: the wall is hit
    CHECK(!bsp::segmentBlocked(ball, segmentNode, away, away2));          // the plane is infinite, the building is not
    CHECK(bsp::segmentBlocked(ram, segmentNode, away, away2));            // no radius: no sphere test
    const float graze1[3] = {-100, 90, 0}, graze2[3] = {100, 130, 0};   // passes within the radius of the center, not through it
    CHECK(bsp::segmentBlocked(ball, segmentNode, graze1, graze2));
    // a point node uses its end point
    StageRam ballPoint = ball;
    ballPoint.put<float>(0x2200 + 0x10, 0.f), ballPoint.put<float>(0x2200 + 0x14, 120.f), ballPoint.put<float>(0x2200 + 0x18, 0.f), ballPoint.put<float>(0x2200 + 0x1C, 40.f);
    CHECK(bsp::segmentBlocked(ballPoint, pointNode, in, out));
    CHECK(!bsp::segmentBlocked(ballPoint, pointNode, in, away2));
    // a volume pointer outside memory is skipped
    StageRam wild;
    wild.control(0x2100, 1, {0xFFFFFFF0u});
    CHECK(!bsp::segmentBlocked(wild, segmentNode, in, out));
}

// Watchdog pace window (ps2_runtime.cpp): game frames per second over a 2 s window, and whether the window counts toward SLOW
TEST(watchdog_pace_window_rate_and_counting)
{
    namespace pc = wotm::pace;
    const pc::Window normal = pc::measure(1000, 1120, 2.0, false, 0.02, false);
    CHECK(normal.counted && normal.fps == 60.0);
    // g_frame starts again after a match: the unsigned difference would wrap to ~4 billion, so the window doesn't count
    const pc::Window restarted = pc::measure(50000, 30, 2.0, false, 0.02, false);
    CHECK(!restarted.counted && restarted.fps == 0.0);
    CHECK(!pc::measure(1000, 1000, 2.0, false, 0.0, false).counted);   // stuck: the freeze check handles it
    CHECK(!pc::measure(1000, 1120, 2.0, true, 0.02, false).counted);   // a movie
    CHECK(!pc::measure(1000, 1120, 2.0, false, 1.5, false).counted);   // a loading gap of over 1 s
    CHECK(pc::measure(1000, 1120, 2.0, false, 1.0, false).counted);
    CHECK(!pc::measure(1000, 1120, 2.0, false, 0.02, true).counted);   // a deliberate pause
}

    // raylib's audio device opens when something first needs it, once; a device that failed to open is not tried again
    TEST(lazy_device_opens_on_first_use_once)
    {
        bool deviceUp = false, canOpen = true;
        int opens = 0;
        wotm::lazydevice::Lazy lazy([&] { ++opens; deviceUp = canOpen; return deviceUp; }, [&] { return deviceUp; });
        CHECK(opens == 0 && !lazy.opened());   // nothing asked yet: nothing opened
        CHECK(lazy.ensure() && opens == 1 && lazy.opened());
        CHECK(lazy.ensure() && opens == 1);    // already up
        deviceUp = false;
        canOpen = false;
        wotm::lazydevice::Lazy broken([&] { ++opens; return false; }, [&] { return deviceUp; });
        CHECK(!broken.ensure() && !broken.ensure() && opens == 2);   // one try, not one per call
    }

    TEST(lazy_device_waits_for_a_caller_that_is_opening_it)
    {
        std::atomic<bool> deviceUp{false};
        std::atomic<int> opens{0};
        wotm::lazydevice::Lazy lazy([&] { ++opens; std::this_thread::sleep_for(std::chrono::milliseconds(80)); deviceUp = true; return true; }, [&] { return deviceUp.load(); });
        bool first = false, second = false;
        std::thread a([&] { first = lazy.ensure(); });
        std::this_thread::sleep_for(std::chrono::milliseconds(20));   // a is inside open
        std::thread b([&] { second = lazy.ensure(); });
        a.join();
        b.join();
        CHECK(first && second && opens == 1);   // b waited for the open that was running, and got the device
    }

// Input latency (wotm_latency.hpp): one press followed through sample, frame start, capture and present, split into its stages
TEST(latency_press_is_split_into_its_stages)
{
    wotm::latency::Tracker t;
    t.sampled(10, 1000.0, 1004.0, 50.0);   // seen by the page at 1000, sampled at 1004 for frame 10, 50 ms of network waits so far
    t.frameStarted(9, 1020.0, 50.0);       // an earlier frame starts nothing
    t.frameStarted(10, 1070.0, 56.0);      // 6 ms of the 66 were waits for the others' input
    t.captured(1075.0);
    t.taken(10);
    t.drew(0, 0);
    t.presented(1083.0);
    const wotm::latency::Window w = t.take();
    CHECK(w.n == 1u);
    CHECK(w.total == 83.0 && w.p95 == 83.0 && w.max == 83.0);
    CHECK(w.sample == 4.0 && w.delay == 60.0 && w.stall == 6.0 && w.sim == 5.0 && w.present == 8.0 && w.blend == 0.0);
    CHECK(t.take().n == 0u);   // a window is taken once
}

// Present phase (wotm_framephase.hpp): the game's frame grid locks to 60 and 120 Hz displays (the display period divides the game's,
// and the 2 ms margin is a small part of its frame)
TEST(framephase_locks_only_to_60_and_120_hz_displays)
{
    namespace fp = wotm::framephase;
    const double game = 1000.0 / 60.0;
    CHECK(fp::locks(game, 1000.0 / 60.0));
    CHECK(fp::locks(game, 1000.0 / 120.0));
    CHECK(!fp::locks(game, 1000.0 / 240.0));   // the margin would be half its frame: off already waits ~2 ms there
    CHECK(fp::locks(game, 1000.0 / 59.94));    // a 59.94 Hz display: close enough, it drifts slower than the slew
    CHECK(!fp::locks(game, 1000.0 / 144.0));
    CHECK(!fp::locks(game, 1000.0 / 165.0));
    CHECK(!fp::locks(game, 1000.0 / 75.0));
    CHECK(!fp::locks(game, 1000.0 / 30.0));    // half the game frames never shown: no single phase to aim at
    CHECK(!fp::locks(game, 0.0));              // no display period measured yet
}

// One capture's step moves the next frame boundary so it lands the margin before an animation frame, at most maxStep a frame
TEST(framephase_slew_aims_the_capture_just_before_an_animation_frame)
{
    namespace fp = wotm::framephase;
    const double game = 1000.0 / 60.0, d60 = 1000.0 / 60.0;
    // animation frames at 1000 + k * d60; the target is 2 ms before one
    CHECK(fp::stepFor(fp::errorMs(1000.0 + d60 - 2.0, 1000.0, d60, game)) == 0.0);           // on target
    CHECK(fp::stepFor(fp::errorMs(1000.0 + d60 - 2.1, 1000.0, d60, game)) == 0.0);           // within the dead band
    CHECK(fp::stepFor(fp::errorMs(1000.0 + d60 - 7.0, 1000.0, d60, game)) == 0.5);           // 5 ms early: later, by the step at most
    CHECK(fp::stepFor(fp::errorMs(1000.0 + d60 - 1.0, 1000.0, d60, game)) == -0.5);          // 1 ms past the target: earlier
    CHECK(fp::stepFor(fp::errorMs(1000.0 + 0.5, 1000.0, d60, game)) == -0.5);                // just after an animation frame: aim at the one it missed
    CHECK(fp::stepFor(fp::errorMs(1000.0 + 5 * d60 - 7.0, 1000.0, d60, game)) == 0.5);       // any later animation frame of the same grid
    CHECK(fp::stepFor(fp::errorMs(1000.0 + d60 - 7.0, 1000.0, 1000.0 / 144.0, game)) == 0.0); // a display that does not lock: nothing
    CHECK(fp::stepFor(fp::errorMs(3000.0, 1000.0, d60, game)) == 0.0);                       // no animation frame for 2 s (hidden tab): nothing
    CHECK(fp::stepFor(fp::errorMs(1000.0 + d60 - 7.0, 1000.0, 0.0, game)) == 0.0);           // no display period yet: nothing
}

// The display's period is the median of its recent animation frames' intervals, and follows a change of display mid-match
TEST(framephase_display_period_follows_the_animation_frames)
{
    namespace fp = wotm::framephase;
    fp::Display d;
    CHECK(d.periodMs() == 0.0);
    double t = 100.0;
    for (int i = 0; i < 20; ++i, t += (i == 10 ? 40.0 : 1000.0 / 60.0))   // one late frame among them does not move the median
        d.raf(t);
    CHECK(std::fabs(d.periodMs() - 1000.0 / 60.0) < 0.01);
    CHECK(d.lastMs() == t - 1000.0 / 60.0);
    for (int i = 0; i < 20; ++i, t += 1000.0 / 120.0)                     // the window moves to a 120 Hz display
        d.raf(t);
    CHECK(std::fabs(d.periodMs() - 1000.0 / 120.0) < 0.01);
}

// Closed loop (a model: here each step moves the next capture; in the runtime the vblank that applies it falls after the next frame
// started, so it moves the one after, which a scratch simulation found makes no difference): frames start on the grid, take a busy
// time with jitter, and the wait from capture to the next
// animation frame falls from about half a display period to about the margin, on 60 and 120 Hz and through a change between them;
// a 144 Hz display is never slewed
TEST(framephase_closed_loop_brings_the_wait_for_the_display_down_to_the_margin)
{
    namespace fp = wotm::framephase;
    const double game = 1000.0 / 60.0;
    // waitAfter: the mean wait from capture to the next animation frame over the last 120 of `frames` frames
    auto run = [&](double displayHz, double switchHz, int frames, double &slewed) {
        fp::Aim aim;
        double boundary = 3.7, waits = 0.0, rafOrigin = 0.0, period = 1000.0 / displayHz;
        int counted = 0;
        slewed = 0.0;
        for (int f = 0; f < frames; ++f)
        {
            if (f == frames / 2 && switchHz > 0)
            {
                rafOrigin = boundary + 1.3;   // the new display's grid has a phase of its own
                period = 1000.0 / switchHz;
            }
            const double capture = boundary + 6.0 + ((f * 7) % 5) * 0.3;   // 6 to 7.2 ms of work
            const double since = std::fmod(capture - rafOrigin, period);
            const double lastRaf = capture - since;
            if (f >= frames - 120)
            {
                waits += period - since;
                ++counted;
            }
            aim.add(fp::errorMs(capture, lastRaf, period, game), period);
            const double s = aim.slewMs();
            slewed += std::fabs(s);
            boundary += game + s;
        }
        return waits / counted;
    };
    double slewed = 0.0;
    CHECK(run(60.0, 0.0, 600, slewed) < 3.0);
    CHECK(run(120.0, 0.0, 600, slewed) < 3.0);
    CHECK(run(60.0, 120.0, 1200, slewed) < 3.0);
    CHECK(run(120.0, 60.0, 1200, slewed) < 3.0);
    const double untouched = run(144.0, 0.0, 600, slewed);
    CHECK(slewed == 0.0 && untouched > 0.0);
}

// With a frame time that jitters by several ms, aiming one capture (the median) at the margin leaves many frames just past an animation
// frame, each waiting a whole display frame; Aim moves the latest of the recent captures (their 10th percentile error) to the margin,
// so the mean wait stays below the unslewed one (averaged over the grid's starting phases: a player's phase is random) at 60 Hz, and
// below aiming the median capture (the 50th percentile, as a one-capture step would)
TEST(framephase_aim_keeps_jittery_frames_ahead_of_the_display)
{
    namespace fp = wotm::framephase;
    const double game = 1000.0 / 60.0, display = 1000.0 / 60.0;
    auto meanWait = [&](bool slew, bool aimLate, double start) {
        fp::Aim aim(aimLate ? 0.1 : 0.5);
        double boundary = start, waits = 0.0;
        int counted = 0;
        for (int f = 0; f < 1200; ++f)
        {
            const double capture = boundary + 6.0 + ((f * 37) % 13) * 0.5;   // 6 to 12 ms of work: 6 ms of jitter, past the margin
            const double since = std::fmod(capture, display);
            if (f >= 600)
            {
                waits += display - since;
                ++counted;
            }
            double s = 0.0;
            if (slew)
            {
                aim.add(fp::errorMs(capture, capture - since, display, game), display);
                s = aim.slewMs();
            }
            boundary += game + s;
        }
        return waits / counted;
    };
    double none = 0.0, median = 0.0, late = 0.0;
    for (int phase = 0; phase < 16; ++phase)
    {
        none += meanWait(false, false, phase * display / 16) / 16;
        median += meanWait(true, false, phase * display / 16) / 16;
        late += meanWait(true, true, phase * display / 16) / 16;
    }
    CHECK(late < none);
    CHECK(late < median);
    CHECK(late < 2.0 + 6.0 / 2 + 1.0);   // the margin, half the jitter and a little
}

// Aim: no slew before 16 captures or with a non-locking display (errorMs gives NaN); the step, the window moving with it; a stale
// window starts over
TEST(framephase_aim_waits_for_enough_captures_and_starts_over_when_stale)
{
    namespace fp = wotm::framephase;
    const double d60 = 1000.0 / 60.0;
    fp::Aim aim;
    aim.add(5.0, d60);
    CHECK(aim.slewMs() == 0.0);   // one capture is not enough
    for (int i = 0; i < 14; ++i)
        aim.add(5.0, d60);
    CHECK(aim.slewMs() == 0.0);   // nor 15
    aim.add(5.0, d60);
    CHECK(aim.slewMs() == 0.5);   // all early: later, by the step
    CHECK(aim.slewMs() == 0.5);   // the window moved with the step: 4.5 early still steps 0.5
    for (int i = 0; i < 20; ++i)
        aim.slewMs();
    CHECK(aim.slewMs() == 0.0);   // after steps that add up to its error the window says on target, no overshoot
    for (int i = 0; i < 40; ++i)
        aim.add(-2.0, d60);
    CHECK(aim.slewMs() == -0.5);   // late: earlier
    aim.add(std::nan(""), d60);      // no lock or a hidden tab: what the window held is stale, it starts over
    CHECK(aim.slewMs() == 0.0);
    for (int i = 0; i < 16; ++i)
        aim.add(-2.0, d60);
    CHECK(aim.slewMs() == -0.5);
    aim.add(-2.0, 1000.0 / 120.0);  // the display's period changed: the window starts over
    CHECK(aim.slewMs() == 0.0);
    CHECK(std::isnan(fp::errorMs(1000.0, 990.0, 1000.0 / 144.0, 1000.0 / 60.0)));
    CHECK(std::isnan(fp::errorMs(3000.0, 1000.0, 1000.0 / 60.0, 1000.0 / 60.0)));
}

// One outlier, newest or not, does not turn the window's step around: 31 captures 3 ms late and one 6 ms early still step earlier
TEST(framephase_aim_is_not_turned_by_one_outlier)
{
    namespace fp = wotm::framephase;
    const double d60 = 1000.0 / 60.0;
    fp::Aim newest;
    for (int i = 0; i < 31; ++i)
        newest.add(-3.0, d60);
    newest.add(6.0, d60);
    CHECK(newest.slewMs() == -0.5);
    fp::Aim first;
    first.add(6.0, d60);
    for (int i = 0; i < 31; ++i)
        first.add(-3.0, d60);
    CHECK(first.slewMs() == -0.5);
    fp::Aim wrap;   // a cluster where the wrap falls (opposite the target), its newest capture on the other side of it
    for (int i = 0; i < 31; ++i)
        wrap.add(i % 2 ? 8.2 : -8.2, d60);
    wrap.add(8.3, d60);
    CHECK(std::fabs(wrap.slewMs()) == 0.5);   // one cluster: it steps (either way is the same distance), the guard does not freeze it
}

// Frame times that jitter by a large part of the display's frame give no phase to aim at (the wrapped errors look uniform, and shifting
// them would step the same way forever, changing the game's pace): Aim then does not slew at all, on 60 and 120 Hz
TEST(framephase_aim_does_not_drift_when_jitter_is_wide_against_the_display)
{
    namespace fp = wotm::framephase;
    const double game = 1000.0 / 60.0;
    auto netSlew = [&](double displayHz, double jitterMs) {
        const double display = 1000.0 / displayHz;
        fp::Aim aim;
        double boundary = 2.3, net = 0.0;
        for (int f = 0; f < 3000; ++f)
        {
            const double capture = boundary + 6.0 + ((f * 37) % 13) * (jitterMs / 12.0);
            aim.add(fp::errorMs(capture, capture - std::fmod(capture, display), display, game), display);
            const double s = aim.slewMs();
            net += s;
            boundary += game + s;
        }
        return net;
    };
    CHECK(std::fabs(netSlew(120.0, 6.0)) < 5.0);
    CHECK(std::fabs(netSlew(120.0, 10.0)) < 5.0);
    CHECK(std::fabs(netSlew(60.0, 10.0)) < 5.0);
}

// The present that draws a frame is the first one after the draw took it: a capture that arrives after the draw waits for the next present
TEST(latency_present_counts_only_frames_the_draw_took)
{
    wotm::latency::Tracker t;
    t.sampled(5, 0.0, 100.0, 0.0);   // the page gave no press time: the press counts from the sample
    t.frameStarted(5, 150.0, 0.0);
    t.taken(4);                       // the draw took an older frame
    t.drew(0, 0);
    t.captured(160.0);
    t.presented(165.0);
    CHECK(t.take().n == 0u);
    t.taken(5);
    t.drew(0, 0);
    t.presented(181.0);
    const wotm::latency::Window w = t.take();
    CHECK(w.n == 1u && w.unknownPress == 1u && w.present == 21.0);
    CHECK(w.total == 0.0 && w.p95 == 0.0 && w.max == 0.0 && w.sample == 0.0);   // no press time: no total (counting from the sample would read low)
    CHECK(w.unknownPress == 1u);
}

// Frame interpolation draws a blend of the last frames: the press counts as shown at the first present that gives its frame any weight,
// and the time until a present shows that frame whole is the blend stage
TEST(latency_blend_until_the_frame_is_shown_whole)
{
    wotm::latency::Tracker t;
    t.frameStarted(7, 50.0, 0.0);
    t.captured(55.0);
    t.taken(7);                        // frame 7
    t.drew(0, 0);
    t.presented(60.0);
    t.sampled(8, 70.0, 72.0, 0.0);
    t.frameStarted(8, 90.0, 0.0);
    t.captured(100.0);
    t.taken(8);                        // frame 8; frame 7 is the one before it
    t.drew(1, 1);                      // alpha 0: the image is still frame 7
    t.presented(107.0);
    t.drew(0, 1);                      // part of frame 8
    t.presented(114.0);
    CHECK(t.take().n == 0u);           // not shown whole yet
    t.drew(0, 0);
    t.presented(135.0);
    const wotm::latency::Window w = t.take();
    CHECK(w.n == 1u && w.total == 44.0 && w.present == 14.0 && w.blend == 21.0);
}

// The present asks for the newest captured frame under the capture's lock; a page time too far before the sample is not this press;
// a new match starts from nothing
TEST(latency_newest_capture_implausible_press_and_reset)
{
    wotm::latency::Tracker t;
    uint32_t f = 0;
    CHECK(!t.newest(f));
    t.frameStarted(3, 10.0, 0.0);
    t.captured(12.0);
    CHECK(t.newest(f) && f == 3u);
    t.sampled(9, 100.0, 5000.0, 0.0);   // 4.9 s: a key from long before (or another clock), counted from the sample
    t.frameStarted(9, 5050.0, 0.0);
    t.captured(5051.0);
    t.taken(9);
    t.drew(0, 0);
    t.presented(5060.0);
    const wotm::latency::Window w = t.take();
    CHECK(w.n == 1u && w.unknownPress == 1u && w.total == 0.0 && w.present == 9.0);
    t.sampled(20, 6000.0, 6001.0, 0.0);
    t.reset();
    CHECK(t.pending() == 0u && !t.newest(f) && t.take().n == 0u);
}

// A press with no page time counts in the later stages but not in the total, p95, max or sample
TEST(latency_unknown_press_stays_out_of_the_total)
{
    wotm::latency::Tracker t;
    t.sampled(1, 0.0, 100.0, 0.0);      // no page time
    t.sampled(1, 90.0, 100.0, 0.0);     // seen 10 ms before the sample
    t.frameStarted(1, 120.0, 0.0);
    t.captured(130.0);
    t.taken(1);
    t.drew(0, 0);
    t.presented(140.0);
    const wotm::latency::Window w = t.take();
    CHECK(w.n == 2u && w.unknownPress == 1u);
    CHECK(w.total == 50.0 && w.p95 == 50.0 && w.max == 50.0 && w.sample == 10.0);
    CHECK(w.delay == 20.0 && w.sim == 10.0 && w.present == 10.0);
}

// Medians per stage and the total's 95th percentile and max over a window; a press that never reaches the screen expires
TEST(latency_window_medians_and_expiry)
{
    wotm::latency::Tracker t;
    for (uint32_t i = 0; i < 20; ++i)
    {
        const double at = 1000.0 * (i + 1), total = i == 19 ? 200.0 : 50.0 + i;   // 50..68 and one 200
        t.sampled(i * 10, at, at, 0.0);
        t.frameStarted(i * 10, at + total - 2.0, 0.0);
        t.captured(at + total - 1.0);
        t.taken(i * 10);
        t.drew(0, 0);
        t.presented(at + total);
    }
    const wotm::latency::Window w = t.take();
    CHECK(w.n == 20u);
    CHECK(w.total == 59.5);   // median of 50..68 and 200
    CHECK(w.p95 == 68.0 && w.max == 200.0);
    t.sampled(500, 30000.0, 30000.0, 0.0);   // never started (the match ended)
    t.sampled(600, 33000.0, 33000.0, 0.0);
    t.frameStarted(600, 33050.0, 0.0);
    t.captured(33051.0);
    t.taken(600);
    t.drew(0, 0);
    t.presented(33060.0);
    CHECK(t.take().n == 1u);
    CHECK(t.pending() == 0u);   // frame 500 expired: frame 600 already reached the screen
}

// Inflate (wotm_zip.hpp): a fixed-Huffman deflate stream, as the game's zipInflateBlockFixed hands it to zipInflateCodes, in a fake
// 64 MB guest RAM. The tables are built in the guest layout by gzip's huft_build (the game's zipBuildHuffmanTable).
namespace zipt
{
    namespace z = wotm::zip;

    const uint16_t kMask[17] = {0x0000, 0x0001, 0x0003, 0x0007, 0x000f, 0x001f, 0x003f, 0x007f, 0x00ff,
                                0x01ff, 0x03ff, 0x07ff, 0x0fff, 0x1fff, 0x3fff, 0x7fff, 0xffff};
    constexpr uint32_t kMaskAddr = 0x006F4E28u;

    struct Ram
    {
        std::vector<uint8_t> m = std::vector<uint8_t>(64u << 20);   // the runtime's guest RAM (PS2_RAM_SIZE)
        uint32_t heap = 0x01000000u;   // bump allocator for the tables
        Ram() { std::memcpy(&m[kMaskAddr], kMask, sizeof kMask); }   // mask_bits where the game has it
        uint32_t alloc(uint32_t bytes) { const uint32_t a = heap; heap += (bytes + 15u) & ~15u; return a; }
        void put8(uint32_t a, uint8_t v) { m[a] = v; }
        void put16(uint32_t a, uint16_t v) { std::memcpy(&m[a], &v, 2); }
        void put32(uint32_t a, uint32_t v) { std::memcpy(&m[a], &v, 4); }
    };

    const uint16_t kLens[31] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258, 0, 0};
    const uint16_t kLext[31] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0, 99, 99};
    const uint16_t kDist[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073,
                                4097, 6145, 8193, 12289, 16385, 24577};
    const uint16_t kDext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

    std::array<uint64_t, 256> crcTable()
    {
        std::array<uint64_t, 256> t{};
        for (uint32_t n = 0; n < 256; ++n)
        {
            uint32_t c = n;
            for (int k = 0; k < 8; ++k)
                c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[n] = c;
        }
        return t;
    }

    // gzip's huft_build, writing struct huft (e, b, v at +4) into the guest RAM; returns the table's address
    uint32_t buildTable(Ram &ram, const unsigned *b, unsigned n, unsigned s, const uint16_t *d, const uint16_t *e, int &m)
    {
        constexpr int BMAX = 16;
        unsigned c[BMAX + 1] = {}, v[288] = {}, x[BMAX + 1] = {};
        uint32_t u[BMAX] = {};
        for (unsigned i = 0; i < n; ++i)
            c[b[i]]++;
        int l = m;
        unsigned j, i;
        for (j = 1; j <= BMAX; j++)
            if (c[j])
                break;
        int k = int(j);
        if (unsigned(l) < j)
            l = int(j);
        for (i = BMAX; i; i--)
            if (c[i])
                break;
        const int g = int(i);
        if (unsigned(l) > i)
            l = int(i);
        m = l;
        int y;
        for (y = 1 << j; j < i; j++, y <<= 1)
            y -= int(c[j]);
        y -= int(c[i]);
        c[i] += unsigned(y);
        x[1] = j = 0;
        for (unsigned q = 1, *xp = x + 2; --i;)
            *xp++ = (j += c[q++]);
        for (i = 0; i < n; ++i)
            if ((j = b[i]) != 0)
                v[x[j]++] = i;
        n = x[g];
        x[0] = i = 0;
        unsigned p = 0;
        int h = -1, w = -l;
        uint32_t q = 0, first = 0;
        unsigned z = 0;
        for (; k <= g; k++)
        {
            unsigned a = c[k];
            while (a--)
            {
                while (k > w + l)
                {
                    h++;
                    w += l;
                    z = unsigned(g - w) > unsigned(l) ? unsigned(l) : unsigned(g - w);
                    unsigned f;
                    if ((f = 1u << (j = unsigned(k - w))) > a + 1)
                    {
                        f -= a + 1;
                        unsigned xi = unsigned(k);
                        if (j < z)
                            while (++j < z)
                            {
                                if ((f <<= 1) <= c[++xi])
                                    break;
                                f -= c[xi];
                            }
                    }
                    z = 1u << j;
                    q = ram.alloc((z + 1) * 8) + 8;   // the entry before the table links the tables (freed by zipFreeHuffmanTable)
                    if (!first)
                        first = q;
                    u[h] = q;
                    if (h)
                    {
                        x[h] = i;
                        const uint32_t r = u[h - 1] + 8 * (i >> (w - l));
                        ram.put8(r, uint8_t(16 + j));
                        ram.put8(r + 1, uint8_t(l));
                        ram.put32(r + 4, q);
                    }
                }
                uint8_t re, rb = uint8_t(k - w);
                uint16_t rn = 0;
                if (p >= n)
                    re = 99;
                else if (v[p] < s)
                {
                    re = uint8_t(v[p] < 256 ? 16 : 15);
                    rn = uint16_t(v[p++]);
                }
                else
                {
                    re = uint8_t(e[v[p] - s]);
                    rn = d[v[p++] - s];
                }
                const unsigned f = 1u << (k - w);
                for (j = i >> w; j < z; j += f)
                {
                    ram.put8(q + 8 * j, re);
                    ram.put8(q + 8 * j + 1, rb);
                    ram.put16(q + 8 * j + 4, rn);
                }
                for (j = 1u << (k - 1); i & j; j >>= 1)
                    i ^= j;
                i ^= j;
                while ((i & ((1u << w) - 1)) != x[h])
                {
                    h--;
                    w -= l;
                }
            }
        }
        return first;
    }

    // A deflate block with the fixed codes (BTYPE 1): greedy matches of 3 to 258 bytes up to 32 KB back
    struct BitWriter
    {
        std::vector<uint8_t> out;
        uint32_t acc = 0, n = 0;
        void bits(uint32_t v, uint32_t count) { acc |= v << n; n += count; while (n >= 8) { out.push_back(uint8_t(acc)); acc >>= 8; n -= 8; } }
        void huff(uint32_t code, uint32_t len) { uint32_t r = 0; for (uint32_t i = 0; i < len; ++i) r |= ((code >> i) & 1) << (len - 1 - i); bits(r, len); }
        void lit(uint32_t c)
        {
            if (c < 144) huff(0x30 + c, 8);
            else if (c < 256) huff(0x190 + c - 144, 9);
            else if (c < 280) huff(c - 256, 7);
            else huff(0xC0 + c - 280, 8);
        }
    };

    std::vector<uint8_t> deflateFixed(const std::vector<uint8_t> &data)
    {
        BitWriter bw;
        bw.bits(1, 1);   // BFINAL
        bw.bits(1, 2);   // BTYPE fixed
        std::map<uint32_t, size_t> last;   // last position of each 3-byte prefix
        for (size_t i = 0; i < data.size();)
        {
            size_t len = 0, dist = 0;
            if (i + 3 <= data.size())
            {
                const uint32_t key = data[i] | data[i + 1] << 8 | data[i + 2] << 16;
                auto it = last.find(key);
                if (it != last.end() && i - it->second <= 32768)
                {
                    dist = i - it->second;
                    while (len < 258 && i + len < data.size() && data[i + len] == data[i + len - dist])
                        ++len;
                }
                last[key] = i;
            }
            if (len < 3)
            {
                bw.lit(data[i++]);
                continue;
            }
            int lc = 28;
            while (kLens[lc] > len) --lc;
            bw.lit(257 + lc);
            bw.bits(uint32_t(len - kLens[lc]), kLext[lc]);
            int dc = 29;
            while (kDist[dc] > dist) --dc;
            bw.huff(uint32_t(dc), 5);
            bw.bits(uint32_t(dist - kDist[dc]), kDext[dc]);
            i += len;
        }
        bw.lit(256);
        bw.bits(0, 7);
        return bw.out;
    }

    // ~1.6 MB: random bytes with copies (near and up to 32 KB back, some overlapping runs) so the stream spans three 512 KB read
    // blocks and the output four windows, with copies across a window boundary
    std::vector<uint8_t> sample()
    {
        std::mt19937 rng(80);
        std::vector<uint8_t> d;
        while (d.size() < 1600000)
        {
            const uint32_t kind = rng() % 4;
            if (kind == 0 || d.size() < 40000)
                for (int i = 0; i < 1024; ++i)
                    d.push_back(uint8_t(rng()));
            else
            {
                const size_t dist = kind == 1 ? 1 + rng() % 4 : 1 + rng() % 32768, len = 3 + rng() % 300;
                for (size_t i = 0; i < len; ++i)
                    d.push_back(d[d.size() - dist]);
            }
        }
        return d;
    }
}

// The desync check's upper blocks: 128 KB blocks above 32 MB, hashed only over the ranges in use; the same bytes give the same hash from
// the live RAM (addressed) and from a kept state's paged bytes (the ranges one after the other, the lower 32 MB first)
namespace
{
    namespace mh = wotm::memhash;
    struct Guest
    {
        std::vector<uint8_t> ram = std::vector<uint8_t>(64u << 20, 0);
        mh::Ranges ranges = {{0u, 32u << 20}, {32u << 20, (32u << 20) + 0x31000u}, {0x3BFF000u, 64u << 20}};
        std::vector<uint8_t> paged() const   // what a kept state holds
        {
            std::vector<uint8_t> p;
            for (const auto &[from, to] : ranges)
                p.insert(p.end(), ram.begin() + from, ram.begin() + to);
            return p;
        }
    };
}

TEST(memhash_upper_blocks_cover_only_the_ranges_in_use)
{
    Guest g;
    const mh::Ram live{g.ram.data(), &g.ranges, false};
    const uint64_t before = mh::upperBlock(live, 0), unused = mh::upperBlock(live, 100);
    CHECK(unused == 0u);   // no range in use in block 100 (0x2C80000)
    g.ram[(32u << 20) + 0x31000u + 8u] = 1;   // just past the end of the load: not in use
    g.ram[(32u << 20) + 100u * mh::kBlockSize] = 1;
    CHECK(mh::upperBlock(live, 0) == before && mh::upperBlock(live, 100) == 0u);
    g.ram[(32u << 20) + 16u] = 9;   // inside the load
    CHECK(mh::upperBlock(live, 0) != before);
    const uint32_t reserveBlock = (0x3BFF000u - (32u << 20)) / mh::kBlockSize;
    const uint64_t r = mh::upperBlock(live, reserveBlock);
    g.ram[0x3BFF000u + 24u] = 5;   // the map reserve
    CHECK(mh::upperBlock(live, reserveBlock) != r);
    g.ram[(64u << 20) - 8u] = 3;   // the slots at the top of RAM
    CHECK(mh::upperBlock(live, mh::kUpperBlocks - 1u) != 0u);
}

TEST(memhash_kept_state_hashes_like_the_live_ram)
{
    Guest g;
    for (uint32_t a = 32u << 20; a < (32u << 20) + 0x31000u; a += 4093u)
        g.ram[a] = static_cast<uint8_t>(a);
    g.ram[0x3BFF000u + 0x1234u] = 0x77;
    g.ram[(64u << 20) - 1u] = 0x42;
    const std::vector<uint8_t> p = g.paged();
    const mh::Ram live{g.ram.data(), &g.ranges, false}, kept{p.data(), &g.ranges, true};
    bool same = true;
    for (uint32_t j = 0; j < mh::kUpperBlocks; ++j)
        same = same && mh::upperBlock(live, j) == mh::upperBlock(kept, j);
    CHECK(same);
    CHECK(mh::bytes(g.ram.data(), mh::kBlockSize) == mh::bytes(p.data(), mh::kBlockSize));   // the lower blocks come first in both
}

TEST(zip_crc32_is_zlibs)
{
    zipt::Ram ram;
    const auto tab = zipt::crcTable();
    std::memcpy(&ram.m[0x1000], "123456789", 9);
    CHECK(wotm::zip::crc32(tab.data(), 0, ram.m.data(), 0x1000, 9) == 0xCBF43926u);
    CHECK(wotm::zip::crc32(tab.data(), wotm::zip::crc32(tab.data(), 0, ram.m.data(), 0x1000, 4), ram.m.data(), 0x1004, 5) == 0xCBF43926u);
    CHECK(wotm::zip::crc32(tab.data(), 0x1234, ram.m.data(), 0, 9) == 0);   // a null buffer gives 0
    std::memcpy(&ram.m[0x021F6B80], "123456789", 9);   // above 32 MB: the stages unzip there
    CHECK(wotm::zip::crc32(tab.data(), 0, ram.m.data(), 0x021F6B80, 9) == 0xCBF43926u);
}

// Inflates zipt::sample() to `dest` and checks the output, the globals and the CRC; guest addresses wrap at the end of RAM. With a guard
// (`ramEnd`, `keepLo`..`keepHi`) that refuses a window, checks the result 2 and that nothing was written past the limit or in the range
static void checkInflateTo(uint32_t dest, uint32_t ramEnd = 0, uint32_t keepLo = 0, uint32_t keepHi = 0, bool refused = false)
{
    namespace z = wotm::zip;
    zipt::Ram ram;
    const auto tab = zipt::crcTable();
    static const std::vector<uint8_t> data = zipt::sample(), packed = zipt::deflateFixed(data);
    CHECK(packed.size() > 2 * z::kReadBufSize);

    // zipInflateBlockFixed's tables: literal/length codes 7 bits deep, distances 5
    unsigned l[288];
    for (unsigned i = 0; i < 288; ++i)
        l[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
    int bl = 7, bd = 5;
    const uint32_t tl = zipt::buildTable(ram, l, 288, 257, zipt::kLens, zipt::kLext, bl);
    for (unsigned i = 0; i < 30; ++i)
        l[i] = 5;
    const uint32_t td = zipt::buildTable(ram, l, 30, 0, zipt::kDist, zipt::kDext, bd);

    // fileReads: the next 512 KB of the stream into the read window
    uint32_t block = 0;
    auto refill = [&]() {
        const size_t off = size_t(block++) * z::kReadBufSize;
        std::memset(&ram.m[z::kReadBuf], 0, z::kReadBufSize);
        if (off < packed.size())
            std::memcpy(&ram.m[z::kReadBuf], packed.data() + off, std::min<size_t>(z::kReadBufSize, packed.size() - off));
    };
    refill();

    z::State s;
    s.fileBuf = z::kReadBuf;
    s.outBuf = s.outWindow = dest;
    s.outSize = data.size();
    s.ramEnd = ramEnd, s.keepLo = keepLo, s.keepHi = keepHi;
    // the block header's 3 bits are already in the bit buffer, as zipInflateBlock leaves them
    s.bitBucket = ram.m[z::kReadBuf] >> 3;
    s.bitCount = 5;
    s.fileBuf++;
    const int r = z::inflateCodes(ram.m.data(), tab.data(), zipt::kMaskAddr, s, tl, td, bl, bd, refill);
    if (refused)
    {
        CHECK(r == 2);
        bool clean = true;
        for (uint32_t a = ramEnd ? ramEnd : keepLo; a < (ramEnd ? uint32_t(ram.m.size()) : keepHi); ++a)
            clean = clean && ram.m[a] == 0;
        CHECK(clean);
        return;
    }
    CHECK(r == 0);
    CHECK(s.outWindow == s.outBuf || s.outWindow == s.outBuf - z::kWindow);   // where the last copy read from
    z::flush(ram.m.data(), tab.data(), s, s.windowPos);   // zipInflateAll's last zipFlush

    CHECK(block == (packed.size() + z::kReadBufSize - 1) / z::kReadBufSize);
    bool same = true;
    for (size_t i = 0; i < data.size(); ++i)
        same = same && ram.m[(dest + i) & z::kRamMask] == data[i];
    CHECK(same);
    CHECK(s.outBuf == dest + data.size());
    CHECK(s.outSize == 0);
    std::vector<uint8_t> copy(data.size() + 0x10);
    std::memcpy(&copy[0x10], data.data(), data.size());
    CHECK(s.crc == wotm::zip::crc32(tab.data(), 0, copy.data(), 0x10, int64_t(data.size())));
    CHECK(s.windowPos == data.size() % z::kWindow);
}

// Esc leaves fullscreen and the pointer lock in a browser and cannot be prevented, so the pause (Start) is on Tab and Enter, and the next
// target on the wheel; Esc is no default key at all (it only closes menus, wotm_pad.inc)
TEST(default_keyboard_opens_the_pause_with_tab_not_esc)
{
    namespace st = wotm::settings;
    const auto has = [](st::Bind b, int code) {
        const uint32_t v = st::kDefaultKb[b];
        return int(v & 0xFFFF) == code || int(v >> 16) == code;
    };
    constexpr int kTab = 258, kEnter = 257, kEsc = 256, kWheelDown = 1011;
    CHECK(has(st::BStart, kTab) && has(st::BStart, kEnter) && !has(st::BStart, kEsc));
    CHECK(st::kDefaultKb[st::BTargetNext] == st::kbPair(kWheelDown));
    for (int b = 0; b < st::kBinds; ++b)
        CHECK(!has(st::Bind(b), kEsc));
    CHECK(st::kKbLayout == 5);
}

// Layout 5: specials on R and F next to WASD, grab on E, taunt on G, walk on C, targets on the wheel only; strafing is A and D with the
// lock-on held, so the strafe binds have no key
TEST(default_keyboard_layout_5_puts_the_specials_next_to_wasd)
{
    namespace st = wotm::settings;
    constexpr int kC = 67, kE = 69, kF = 70, kG = 71, kR = 82, kWheelUp = 1010, kWheelDown = 1011;
    CHECK(st::kDefaultKb[st::BTriCircle] == st::kbPair(kR));
    CHECK(st::kDefaultKb[st::BCrossSquare] == st::kbPair(kF));
    CHECK(st::kDefaultKb[st::BCircle] == st::kbPair(kE));
    CHECK(st::kDefaultKb[st::BSelect] == st::kbPair(kG));
    CHECK(st::kDefaultKb[st::BWalk] == st::kbPair(kC));
    CHECK(st::kDefaultKb[st::BTargetNext] == st::kbPair(kWheelDown) && st::kDefaultKb[st::BTargetPrev] == st::kbPair(kWheelUp));
    CHECK(st::kDefaultKb[st::BStrafeL] == 0 && st::kDefaultKb[st::BStrafeR] == 0);
}

// A page in a browser cannot keep Ctrl+W (close the tab), Alt+D or Alt+F (address bar, browser menu) or Esc (leaves fullscreen) from
// the browser, so no default key is a Ctrl, Alt, Super or Esc key, and no two binds share a key
TEST(default_keyboard_binds_no_browser_shortcut_key)
{
    namespace st = wotm::settings;
    constexpr int kBanned[] = {256, 341, 342, 343, 345, 346, 347};   // Esc, left and right Ctrl, Alt, Super
    std::vector<int> seen;
    for (int b = 0; b < st::kBinds; ++b)
        for (const int code : {int(st::kDefaultKb[b] & 0xFFFF), int(st::kDefaultKb[b] >> 16)})
        {
            if (!code) continue;
            for (const int banned : kBanned) CHECK(code != banned);
            CHECK(std::find(seen.begin(), seen.end(), code) == seen.end());
            seen.push_back(code);
        }
}

// A settings file from layout 4 keeps every key the player changed; a bind still on its layout 4 default moves to the layout 5 default,
// minus any key a changed bind already holds; one left with no key keeps the layout 4 keys nobody else holds
TEST(keyboard_layout_4_keeps_custom_keys_and_moves_the_defaults)
{
    namespace st = wotm::settings;
    constexpr int kR = 82, kP = 80;
    uint32_t kb[st::kBinds];
    for (int b = 0; b < st::kBinds; ++b) kb[b] = st::kLayout4DefaultKb[b];
    st::migrateKb(4, kb);
    for (int b = 0; b < st::kBinds; ++b) CHECK(kb[b] == st::kDefaultKb[b]);

    for (int b = 0; b < st::kBinds; ++b) kb[b] = st::kLayout4DefaultKb[b];
    kb[st::BSelect] = st::kbPair(kR);           // the player's taunt on R: kept, so special 1 cannot take R
    kb[st::BTargetPrev] = st::kbPair(kP);       // the player's own previous target: kept
    st::migrateKb(4, kb);
    CHECK(kb[st::BSelect] == st::kbPair(kR));
    CHECK(kb[st::BTargetPrev] == st::kbPair(kP));
    CHECK(kb[st::BTriCircle] == st::kLayout4DefaultKb[st::BTriCircle]);   // R is taken: it keeps 1
    CHECK(kb[st::BCrossSquare] == st::kDefaultKb[st::BCrossSquare]);
    CHECK(kb[st::BTargetNext] == st::kDefaultKb[st::BTargetNext]);
    for (int b = 0; b < st::kBinds; ++b)
        for (int o = b + 1; o < st::kBinds; ++o)
            for (const int code : {int(kb[b] & 0xFFFF), int(kb[b] >> 16)})
                CHECK(!code || (int(kb[o] & 0xFFFF) != code && int(kb[o] >> 16) != code));

    for (int b = 0; b < st::kBinds; ++b) kb[b] = st::kLayout4DefaultKb[b];
    kb[st::BCircle] = st::kbPair(70, 69);   // F and E: the layout 4 default in the other order is still the default
    st::migrateKb(4, kb);
    CHECK(kb[st::BCircle] == st::kDefaultKb[st::BCircle]);
}

// The cases in keyboard_layout4_cases.txt (compiled in, keyboard_layout4_cases.h), which web/keybinds.test.mjs runs on the page's readBinds
// too: the same layout 4 file must give the same keys in the game and on the page. Each file is all layout 4 defaults plus the case's
// "in" lines
TEST(keyboard_layout_4_cases_shared_with_the_page)
{
    namespace st = wotm::settings;
    std::istringstream file(kKeyboardLayout4Cases);
    CHECK(std::string(kKeyboardLayout4Cases).find("case ") != std::string::npos);
    const auto bindOf = [](const std::string &name) {
        for (int b = 0; b < st::kBinds; ++b)
            if (name == st::kBindNames[b]) return b;
        return -1;
    };
    struct Line { int bind; uint32_t keys; };
    struct Case { std::string name; std::vector<Line> in, out; };
    std::vector<Case> cases;
    for (std::string line; std::getline(file, line);)
    {
        if (line.rfind("case ", 0) == 0) cases.push_back({line.substr(5), {}, {}});
        const bool in = line.rfind("in KB_", 0) == 0, out = line.rfind("out KB_", 0) == 0;
        if (!in && !out) continue;
        const std::string kv = line.substr(in ? 6 : 7);
        const size_t eq = kv.find('=');
        const int bind = bindOf(kv.substr(0, eq));
        CHECK(!cases.empty() && eq != std::string::npos && bind >= 0);
        if (cases.empty() || bind < 0) continue;
        (in ? cases.back().in : cases.back().out).push_back({bind, st::parseKb(kv.substr(eq + 1))});
    }
    CHECK(cases.size() >= 7);
    for (const Case &c : cases)
    {
        uint32_t kb[st::kBinds];
        for (int b = 0; b < st::kBinds; ++b) kb[b] = st::kLayout4DefaultKb[b];
        for (const Line &l : c.in) kb[l.bind] = l.keys;
        st::migrateKb(4, kb);
        bool ok = true;
        for (const Line &l : c.in)
            ok = ok && (kb[l.bind] == l.keys || std::any_of(c.out.begin(), c.out.end(), [&](const Line &o) { return o.bind == l.bind; }));
        for (const Line &l : c.out) ok = ok && st::sameKeys(kb[l.bind], l.keys);
        for (int b = 0; b < st::kBinds; ++b)
            for (int o = b + 1; o < st::kBinds; ++o)
                for (const int code : {int(kb[b] & 0xFFFF), int(kb[b] >> 16)})
                    ok = ok && (!code || (int(kb[o] & 0xFFFF) != code && int(kb[o] >> 16) != code));
        if (!ok) std::printf("  case %s\n", c.name.c_str());
        CHECK(ok);
    }
}

// An empty KB_ line is a bind with no key (the page writes the strafe lines that way), not one that falls back to its default
TEST(keyboard_empty_line_is_no_key)
{
    CHECK(wotm::settings::parseKb("") == 0);
}

// A settings file from layout 3 keeps the player's own keys; only the two binds still on layout 3's defaults (Start Enter+Esc, next
// target Tab+wheel) move to the layout 4 defaults, and from there on as from layout 4. Layouts older than 3 are not migrated (their keys
// are ignored altogether).
TEST(keyboard_layout_3_keeps_custom_keys_and_moves_the_two_changed_defaults)
{
    namespace st = wotm::settings;
    uint32_t kb[st::kBinds];
    for (int b = 0; b < st::kBinds; ++b) kb[b] = st::kbPair(100 + b);
    kb[st::BStart] = st::kbPair(257, 256);
    kb[st::BTargetNext] = st::kbPair(258, 1011);
    st::migrateKb(3, kb);
    CHECK(kb[st::BStart] == st::kDefaultKb[st::BStart] && kb[st::BTargetNext] == st::kDefaultKb[st::BTargetNext]);
    CHECK(kb[st::BCross] == st::kbPair(100 + st::BCross));
    kb[st::BStart] = st::kbPair(80);   // a player's own Start (P) stays
    kb[st::BTargetNext] = st::kbPair(258, 1011);
    st::migrateKb(3, kb);
    CHECK(kb[st::BStart] == st::kbPair(80));
    uint32_t other[st::kBinds] = {};
    other[st::BStart] = st::kbPair(257, 256);
    st::migrateKb(2, other);   // not from layout 3: untouched
    CHECK(other[st::BStart] == st::kbPair(257, 256));
}

TEST(zip_inflate_codes_decodes_a_stream_across_read_blocks_and_windows)
{
    checkInflateTo(0x01FFFC00u);   // right after the read window: the output runs past 32 MB, as the stages' does
}

// The guest's addresses wrap at the end of RAM: an output running off the end of the 64 MB continues at 0, never past the array
TEST(zip_inflate_codes_wraps_at_the_end_of_ram)
{
    for (uint32_t end : {0x40000u, 0x80000u + 1000u, 0x80000u + 70001u, 0x123457u})   // ends among the copies, in several windows
        checkInflateTo(0x04000000u - end);
}

// The guard the stages' unzip runs with (wotm_overrides.cpp): a window of output that would run past the end of RAM or into a kept-out
// range (a big fight's tables) is refused with 2 before any byte of it is written; within them the output is the same
TEST(zip_inflate_codes_refuses_a_window_past_the_end_of_ram_or_into_the_kept_out_range)
{
    checkInflateTo(0x02000000u, 0x03000000u);                              // far from both: the same output
    checkInflateTo(0x03000000u - 0x40000u, 0x03000000u, 0, 0, true);    // the first window already runs past the end
    checkInflateTo(0x03000000u - 0x90000u, 0x03000000u, 0, 0, true);    // a later window does: the earlier ones were written
    checkInflateTo(0x02000000u, 0x04000000u, 0x02100000u, 0x02101000u, true);   // the output reaches the kept-out page
    checkInflateTo(0x02000000u, 0x04000000u, 0x03BFE000u, 0x03BFF000u);       // a page far above it: the same output
}

// windowOk's edges: a window may end exactly at the end of RAM or at the kept-out range, start exactly at its end, and the address is
// taken without the KSEG bits (never folded into the RAM)
TEST(zip_window_guard_edges)
{
    namespace z = wotm::zip;
    z::State s;
    s.ramEnd = 0x04000000u;
    s.outBuf = 0x04000000u - z::kWindow;
    CHECK(z::windowOk(s));
    s.outBuf += 1;
    CHECK(!z::windowOk(s));
    s.outBuf = 0x80000000u | (0x04000000u - z::kWindow);   // KSEG0: the same window
    CHECK(z::windowOk(s));
    s.outBuf = 0x04000100u;   // past the end: never folded back to the bottom
    CHECK(!z::windowOk(s));
    s.keepLo = 0x03000000u, s.keepHi = 0x03001000u;
    s.outBuf = 0x03000000u - z::kWindow;   // ends where the range starts
    CHECK(z::windowOk(s));
    s.outBuf = 0x03001000u;   // starts where it ends
    CHECK(z::windowOk(s));
    s.outBuf = 0x03000FFFu;
    CHECK(!z::windowOk(s));
}

// An invalid code (e 99) stops with 1 and leaves the bit state and window position as they were
TEST(zip_inflate_codes_stops_on_an_invalid_code)
{
    namespace z = wotm::zip;
    zipt::Ram ram;
    const auto tab = zipt::crcTable();
    const uint32_t tl = 0x00100000u;
    for (uint32_t i = 0; i < 2; ++i)
        ram.put8(tl + 8 * i, 99);
    z::State s;
    s.fileBuf = z::kReadBuf;
    s.bitBucket = 0x5;
    s.bitCount = 3;
    s.windowPos = 0x1234;
    CHECK(z::inflateCodes(ram.m.data(), tab.data(), zipt::kMaskAddr, s, tl, tl, 1, 1, [] {}) == 1);
    CHECK(s.bitBucket == 0x5 && s.bitCount == 3 && s.windowPos == 0x1234);
    // bl is a guest register: mask_bits + 2 * bl is a 32-bit guest address, here the halfword before the table (0: entry 0)
    CHECK(z::inflateCodes(ram.m.data(), tab.data(), zipt::kMaskAddr, s, tl, tl, 0x7FFFFFFF, 1, [] {}) == 1);
    CHECK(s.bitBucket == 0x5 && s.bitCount == 3 && s.windowPos == 0x1234);
}

// the score the page's result card reads (wotm_matchresult.hpp): a RAM of zeros, then a session of two fighters
struct FakeRam
{
    std::vector<uint8_t> m = std::vector<uint8_t>(0x600000, 0);
    bool ok(uint32_t a, uint32_t n = 4) const { return a >= 0x1000 && uint64_t(a) + n <= m.size(); }
    uint32_t u32(uint32_t a) const { uint32_t v = 0; if (ok(a)) std::memcpy(&v, &m[a], 4); return v; }
    void set(uint32_t a, uint32_t v) { std::memcpy(&m[a], &v, 4); }
};

// the offsets are the game's (include/game/game.h and shell.h; TheGame at shellGame 0x2B35A0, Shell at shellInfo 0x414D80), written out here
// so a slip in the constants shows up
TEST(matchresult_addresses_are_the_games_fields)
{
    namespace mr = wotm::matchresult;
    CHECK(mr::kMonsters == 0x2B35A0u + 0x120380u && mr::kNumMonsters == 0x2B35A0u + 0x1203D8u);
    CHECK(mr::kTypeBits == 0x14u && mr::kWinsThisGame == 0x3Cu);
    CHECK(mr::kKillTarget == 0x414D80u + 0x2A44u && mr::kRoundsPlayed == 0x414D80u + 0x2B5Cu);
    CHECK(mr::kInSession == 0x414D80u + 0x2BCCu);
}

// kills and deaths per monster slot (the global world): cell 21 says the game counts them, 22 to 51 are deaths, 52 to 81 kills, for up to 30
// seats (a big-map world seats past 16; the score's own cells stay at 8 fighters); web/kd_overlay.js reads these indices
TEST(matchresult_publishes_kills_and_deaths_of_30_seats_in_cells_21_to_81)
{
    namespace mr = wotm::matchresult;
    CHECK(mr::kMaxSeats == 30 && mr::kKdTracked == 21 && mr::kKdDeaths == 22 && mr::kKdKills == 52 && mr::kCells == 82);
    if (mr::kMaxSeats < 30)   // the cells below hold fewer seats: no read past them
        return;
    int kills[30] = {3, 0, 1, 0, 0, 0, 0, 7, 9, 0, 0, 0, 0, 0, 0, 4};
    int deaths[30] = {1, 2, 0, 0, 0, 0, 0, 5, 9, 0, 0, 0, 0, 0, 0, 6};
    kills[29] = 11, deaths[20] = 2;
    mr::publishKillsAndDeaths(true, kills, deaths, 31);
    CHECK(mr::cell(mr::kKdTracked).load() == 30);   // the slots counted, at most 30
    mr::publishKillsAndDeaths(true, kills, deaths, 3);
    CHECK(mr::cell(mr::kKdTracked).load() == 3);
    mr::publishKillsAndDeaths(true, kills, deaths, 30);
    CHECK(mr::cell(mr::kKdKills + 0).load() == 3 && mr::cell(mr::kKdKills + 7).load() == 7 && mr::cell(mr::kKdKills + 15).load() == 4);
    CHECK(mr::cell(mr::kKdKills + 29).load() == 11 && mr::cell(mr::kKdDeaths + 20).load() == 2);
    CHECK(mr::cell(mr::kKdDeaths + 1).load() == 2 && mr::cell(mr::kKdDeaths + 8).load() == 9 && mr::cell(mr::kKdDeaths + 15).load() == 6);
    mr::publishKillsAndDeaths(true, kills, deaths, 0);   // no slots known: untracked, never a read of the arrays
    CHECK(mr::cell(mr::kKdTracked).load() == 0 && mr::cell(mr::kKdKills + 0).load() == 0 && mr::cell(mr::kKdDeaths + 1).load() == 0);
    mr::publishKillsAndDeaths(true, kills, deaths, 30);
    mr::publishKillsAndDeaths(false, kills, deaths, 30);   // not counting: tracked 0 and no numbers
    CHECK(mr::cell(mr::kKdTracked).load() == 0 && mr::cell(mr::kKdKills + 0).load() == 0 && mr::cell(mr::kKdDeaths + 29).load() == 0);
}

TEST(matchresult_reads_only_inside_a_session)
{
    namespace mr = wotm::matchresult;
    FakeRam ram;
    ram.set(mr::kNumMonsters, 2);
    CHECK(!mr::read(ram).session);
    CHECK(mr::read(ram).count == 0);   // menus: stale monsters are not read
}

TEST(matchresult_reads_fighters_target_and_rounds)
{
    namespace mr = wotm::matchresult;
    FakeRam ram;
    ram.set(mr::kInSession, 1);
    ram.set(mr::kNumMonsters, 2);
    ram.set(mr::kKillTarget, 3);
    ram.set(mr::kRoundsPlayed, 4);
    ram.set(mr::kMonsters, 0x80100000u);       // KSEG0 pointer, masked like the game does
    ram.set(mr::kMonsters + 4, 0xA0200000u);   // KSEG1
    ram.set(0x100000 + mr::kTypeBits, 5u << 5);
    ram.set(0x100000 + mr::kWinsThisGame, 3);
    ram.set(0x200000 + mr::kTypeBits, 1u << 5);
    ram.set(0x200000 + mr::kWinsThisGame, 1);
    const mr::Result r = mr::read(ram);
    CHECK(r.session && r.count == 2 && r.target == 3 && r.rounds == 4);
    CHECK(r.fighter[0].type == 5 && r.fighter[0].wins == 3 && r.fighter[1].type == 1 && r.fighter[1].wins == 1);
    CHECK(r.totalWins() == 4);
    CHECK(r.winner() == 0);
}

TEST(matchresult_winner_needs_the_target_and_a_clear_lead)
{
    namespace mr = wotm::matchresult;
    mr::Result r;
    r.count = 2;
    r.fighter[0].wins = 2;
    r.fighter[1].wins = 1;
    r.target = 3;
    CHECK(r.winner() == -1);   // nobody at the target yet
    r.fighter[1].wins = 3;
    CHECK(r.winner() == 1);
    r.fighter[0].wins = 3;
    CHECK(r.winner() == -2);   // a tie at the target is no winner
    r.target = 0;
    CHECK(r.winner() == -1);   // endless
    r.target = 3;
    r.fighter[0].wins = 3;
    r.fighter[1].wins = 3;
    r.count = 3;
    r.fighter[2].wins = 4;
    CHECK(r.winner() == 2);   // the most wins at the target, wherever the tie is in the list
}

// the monsters' and the camera's positions for the page's voice chat (wotm_voicepos.hpp): read-only, like the score
TEST(voicepos_reads_each_slots_position_from_its_cs)
{
    namespace vp = wotm::voicepos;
    namespace mr = wotm::matchresult;
    FakeRam ram;
    const auto setF = [&ram](uint32_t a, float f) { uint32_t v; std::memcpy(&v, &f, 4); ram.set(a, v); };
    wotm::GameCamera cam;
    CHECK(vp::read(ram, cam).count == 0);   // menus: nothing
    ram.set(mr::kInSession, 1);
    ram.set(mr::kNumMonsters, 3);
    ram.set(mr::kMonsters, 0x80100000u);
    ram.set(mr::kMonsters + 4, 0x80200000u);
    ram.set(mr::kMonsters + 8, 0x80300000u);
    ram.set(0x100000 + vp::kCs, 0x80110000u);   // Monster + 0xC: its _cs, the world position at + 0x10
    ram.set(0x200000 + vp::kCs, 0x80210000u);
    ram.set(0x300000 + vp::kCs, 0x99999999u);   // a _cs outside RAM: the slot has no position
    setF(0x110000 + 0x10, 1.f), setF(0x110000 + 0x14, 2.f), setF(0x110000 + 0x18, 3.f);
    setF(0x210000 + 0x10, -4.f), setF(0x210000 + 0x14, 5.f), setF(0x210000 + 0x18, 6.5f);
    setF(0x100000 + vp::kBodyHeight, 90.f), setF(0x100000 + vp::kHeightAboveCog, 30.f);   // Monster::getHeight: body height plus height above the COG
    cam.ok = true;
    cam.pos[0] = 10.f, cam.fwd[1] = 1.f, cam.up[2] = 1.f;
    const vp::Frame f = vp::read(ram, cam);
    CHECK(f.count == 3);
    CHECK(f.has[0] && f.pos[0][0] == 1.f && f.pos[0][1] == 2.f && f.pos[0][2] == 3.f);
    CHECK(f.has[1] && f.pos[1][0] == -4.f && f.pos[1][2] == 6.5f);
    CHECK(f.height[0] == 120.f && f.height[1] == 0.f);
    CHECK(!f.has[2]);
    CHECK(f.cam.ok && f.cam.pos[0] == 10.f);
}

// a parked fight whose game has one player (WOTM_NETPARK=1): seat i's position is its monster's, the AIs' from slot 4 (the page's
// seat i is the cells' slot i)
TEST(voicepos_reads_the_seats_of_a_game_with_one_player)
{
    namespace vp = wotm::voicepos;
    namespace mr = wotm::matchresult;
    FakeRam ram;
    const auto setF = [&ram](uint32_t a, float f) { uint32_t v; std::memcpy(&v, &f, 4); ram.set(a, v); };
    wotm::GameCamera cam;
    ram.set(mr::kInSession, 1);
    ram.set(mr::kNumMonsters, 2);
    ram.set(mr::kMonsters, 0x80100000u);
    ram.set(mr::kMonsters + 16, 0x80200000u);   // m_monsters[4]: the first AI, seat 2
    ram.set(0x100000 + vp::kCs, 0x80110000u);
    ram.set(0x200000 + vp::kCs, 0x80210000u);
    setF(0x110000 + 0x10, 1.f);
    setF(0x210000 + 0x10, -4.f);
    CHECK(!vp::read(ram, cam).has[1]);   // read as a game of 4 players, slot 1 is empty
    const vp::Frame f = vp::read(ram, cam, 1);
    CHECK(f.count == 2 && f.has[0] && f.pos[0][0] == 1.f && f.has[1] && f.pos[1][0] == -4.f);
}

// a fight of 30 seats (a big-map world past 16): seats past slot 16 have their monsters on the past-16 table (wotm_bigfight.hpp
// monsterEntryAddr), and every one of the 30 has its cells
TEST(voicepos_reads_the_seats_past_16_from_the_past_16_table)
{
    namespace vp = wotm::voicepos;
    namespace mr = wotm::matchresult;
    namespace bf = wotm::bigfight;
    FakeRam ram;
    ram.m.resize(0x8000000);   // a 128 MB game: the past-16 table is near its top
    const auto setF = [&ram](uint32_t a, float f) { uint32_t v; std::memcpy(&v, &f, 4); ram.set(a, v); };
    wotm::GameCamera cam;
    CHECK(vp::kSlots == 30);
    if (vp::kSlots < 30)   // a Frame of fewer slots: no read past them
        return;
    ram.set(mr::kInSession, 1);
    ram.set(mr::kNumMonsters, 30);
    ram.set(bf::monsterEntryAddr(wotm::sym::shellGame, 29), 0x80100000u);   // seat 30: slot 29, on the past-16 table
    ram.set(0x100000 + vp::kCs, 0x80110000u);
    setF(0x110000 + 0x10, 7.f);
    const vp::Frame f = vp::read(ram, cam, 4);
    CHECK(f.count == 30 && f.has[29] && f.pos[29][0] == 7.f && !f.has[28]);
}

// cell 0 is a sequence number, odd while a frame is being written, so the page keeps only a read whose number was even and the same
// before and after
TEST(voicepos_publishes_cells_behind_a_sequence_number)
{
    namespace vp = wotm::voicepos;
    vp::Frame f;
    f.count = 2;
    f.has[0] = true, f.pos[0][0] = 1.f, f.pos[0][1] = 2.f, f.pos[0][2] = 3.f;
    f.has[1] = false;
    f.cam.ok = true, f.cam.pos[2] = 9.f, f.cam.fwd[0] = 1.f, f.cam.up[1] = 1.f;
    f.right[2] = -1.f;
    f.height[1] = 75.f;
    const float seq = vp::cell(vp::kSeq).load();
    vp::publish(f);
    CHECK(vp::cell(vp::kSeq).load() == seq + 2.f);
    CHECK(vp::cell(vp::kCount).load() == 2.f);
    CHECK(vp::cell(vp::kHas + 0).load() == 1.f && vp::cell(vp::kHas + 1).load() == 0.f);
    CHECK(vp::cell(vp::kPos + 0).load() == 1.f && vp::cell(vp::kPos + 2).load() == 3.f);
    CHECK(vp::cell(vp::kCamOk).load() == 1.f && vp::cell(vp::kCamPos + 2).load() == 9.f);
    CHECK(vp::cell(vp::kCamFwd + 0).load() == 1.f && vp::cell(vp::kCamUp + 1).load() == 1.f);
    CHECK(vp::cell(vp::kCamRight + 2).load() == -1.f);
    CHECK(vp::cell(vp::kHeight + 1).load() == 75.f);
    CHECK(vp::kHeight == vp::kCamRight + 3 && vp::kCells == vp::kHeight + vp::kSlots);
    CHECK(vp::kSlots == 30 && vp::kPos == 32 && vp::kCamOk == 122 && vp::kHeight == 135 && vp::kCells == 165);   // web/voice_space.js CELLS
}

// the screen's right in the world, from the game's world-to-screen matrix: row 0 is 384 * right + 2048 * forward (readGameCamera),
// so it holds whichever way the game's axes turn
TEST(voicepos_screen_right_comes_from_the_matrix_row_0)
{
    namespace vp = wotm::voicepos;
    FakeRam ram;
    const auto setF = [&ram](uint32_t a, float f) { uint32_t v; std::memcpy(&v, &f, 4); ram.set(a, v); };
    const uint32_t wm = 0x150000;
    const float fwd[3] = {0.f, 1.f, 0.f};
    setF(wm + 0, -384.f), setF(wm + 4, 2048.f), setF(wm + 8, 0.f);   // right is -x for a camera looking down +y
    float right[3] = {};
    CHECK(vp::screenRight(ram, wm, fwd, right));
    CHECK(std::fabs(right[0] + 1.f) < 1e-6f && std::fabs(right[1]) < 1e-6f && std::fabs(right[2]) < 1e-6f);
    setF(wm + 0, 0.f), setF(wm + 4, 2048.f);   // nothing but forward: no right to give
    CHECK(!vp::screenRight(ram, wm, fwd, right));
}

TEST(matchresult_skips_a_slot_outside_ram_and_caps_the_fighters)
{
    namespace mr = wotm::matchresult;
    FakeRam ram;
    ram.set(mr::kInSession, 1);
    ram.set(mr::kNumMonsters, 12);   // more slots than the card holds
    for (uint32_t i = 0; i < 12; ++i) ram.set(mr::kMonsters + 4 * i, 0x100000 + i * 0x1000);
    CHECK(mr::read(ram).count == mr::kMaxFighters);
    ram.set(mr::kMonsters + 4, 0x7FFFFFF0u);   // a pointer past RAM ends the list there
    CHECK(mr::read(ram).count == 1);
}

// a parked fight whose game has one player (WOTM_NETPARK=1): the AIs are in slots 4 and up, and fighter i is seat i
TEST(matchresult_reads_the_seats_of_a_game_with_one_player)
{
    namespace mr = wotm::matchresult;
    FakeRam ram;
    ram.set(mr::kInSession, 1);
    ram.set(mr::kNumMonsters, 3);
    ram.set(mr::kMonsters, 0x80100000u);
    ram.set(mr::kMonsters + 16, 0x80200000u);   // m_monsters[4]: the first AI, seat 2
    ram.set(mr::kMonsters + 20, 0x80300000u);   // m_monsters[5]: seat 3
    ram.set(0x100000 + mr::kTypeBits, 5u << 5);
    ram.set(0x200000 + mr::kTypeBits, 1u << 5);
    ram.set(0x300000 + mr::kTypeBits, 7u << 5);
    CHECK(mr::read(ram).count == 1);   // read as a game of 4 players, slot 1 is empty
    const mr::Result r = mr::read(ram, 1);
    CHECK(r.count == 3 && r.fighter[0].type == 5 && r.fighter[1].type == 1 && r.fighter[2].type == 7);
}

TEST(matchresult_publishes_the_cells_the_page_reads)
{
    namespace mr = wotm::matchresult;
    mr::Result r;
    r.session = true;
    r.count = 2;
    r.target = 3;
    r.rounds = 4;
    r.fighter[0] = {5, 3};
    r.fighter[1] = {1, 1};
    mr::publish(r);
    CHECK(mr::cell(0) == 1 && mr::cell(1) == 2 && mr::cell(2) == 3 && mr::cell(3) == 4 && mr::cell(4) == 0);
    CHECK(mr::cell(5) == 5 && mr::cell(6) == 3 && mr::cell(7) == 1 && mr::cell(8) == 1);
    CHECK(mr::cell(9) == 0 && mr::cell(10) == 0);   // slots past the fighters read 0
}

TEST(flaregpu_depth_threshold_matches_cpu_gsz)
{
    namespace fg = wotm::flaregpu;
    const float zScale = 0.0f, zOff = 16777215.0f;
    const double zn = 2.0, zf = 20000.0;
    const uint32_t thrs[] = {0u, 800u, 2000u, 10000u, 100000u, 1000000u, 8000000u, 16777214u, 16777215u};
    for (uint32_t thr : thrs)
    {
        const float dThr = fg::depthThreshold(thr, zScale, zOff, zn, zf);
        // Check a dense sweep of 16-bit and 24-bit depth values away from the exact float32 rounding boundary
        for (int i = 0; i <= 4096; ++i)
        {
            const float d = float(i) / 4096.0f;
            if (std::fabs(d - dThr) < 1e-6f) continue;
            const bool cpuVis = fg::refGsZ(d, zScale, zOff, zn, zf) <= thr;
            const bool gpuVis = (d >= 1.0f) || (d > dThr);
            CHECK(cpuVis == gpuVis);
        }
    }
    // Edge cases: thr above 24-bit max is always visible; negative dz only shows sky (d >= 1.0)
    CHECK(fg::depthThreshold(16777215u, zScale, zOff, zn, zf) < 0.0f);
    CHECK(fg::depthThreshold(5u, 100.0f, zOff, zn, zf) == 1.0f);
    CHECK(fg::depthThreshold(100u, 50.0f, 0.0f, zn, zf) < 0.0f);
    CHECK(fg::depthThreshold(40u, 50.0f, 0.0f, zn, zf) == 1.0f);
}

TEST(flaregpu_depth_tex_format_maps_all_webgl2_and_gl3_depth_formats)
{
    namespace fg = wotm::flaregpu;
    const fg::DepthTexFmt d16 = fg::depthTexFormat(0x81A5);
    CHECK(d16.internalFmt == 0x81A5 && d16.format == 0x1902 && d16.type == 0x1403 && d16.attachment == 0x8D00);
    const fg::DepthTexFmt d24 = fg::depthTexFormat(0x81A6);
    CHECK(d24.internalFmt == 0x81A6 && d24.format == 0x1902 && d24.type == 0x1405 && d24.attachment == 0x8D00);
    const fg::DepthTexFmt d32 = fg::depthTexFormat(0x81A7);
    CHECK(d32.internalFmt == 0x81A7 && d32.format == 0x1902 && d32.type == 0x1405 && d32.attachment == 0x8D00);
    const fg::DepthTexFmt dUnsized = fg::depthTexFormat(0x1902);
    CHECK(dUnsized.internalFmt == 0x81A6 && dUnsized.attachment == 0x8D00);
    const fg::DepthTexFmt dUnsized16 = fg::depthTexFormat(0x1902, 16);
    CHECK(dUnsized16.internalFmt == 0x81A5 && dUnsized16.type == 0x1403 && dUnsized16.attachment == 0x8D00);
    const fg::DepthTexFmt dUnsized32 = fg::depthTexFormat(0x1902, 32);
    CHECK(dUnsized32.internalFmt == 0x81A7 && dUnsized32.type == 0x1405 && dUnsized32.attachment == 0x8D00);
    const fg::DepthTexFmt d32f = fg::depthTexFormat(0x8CAC);
    CHECK(d32f.internalFmt == 0x8CAC && d32f.type == 0x1406 && d32f.attachment == 0x8D00);
    const fg::DepthTexFmt d24s8 = fg::depthTexFormat(0x88F0);
    CHECK(d24s8.internalFmt == 0x88F0 && d24s8.format == 0x84F9 && d24s8.type == 0x84FA && d24s8.attachment == 0x821A);
    const fg::DepthTexFmt d32fs8 = fg::depthTexFormat(0x8CAD);
    CHECK(d32fs8.internalFmt == 0x8CAD && d32fs8.format == 0x84F9 && d32fs8.type == 0x8DAD && d32fs8.attachment == 0x821A);
}

TEST(flaregpu_draw_policy_keeps_browser_default_off_and_never_falls_back_to_cpu)
{
    namespace fg = wotm::flaregpu;
    // Desktop: CPU by default; WOTM_GPUFLARE=1 allows GPU with CPU fallback; WOTM_NOFLARE/WOTM_NOFX skips
    CHECK(fg::resolveDrawPolicy(false, nullptr, nullptr, nullptr) == fg::DrawPolicy::Cpu);
    CHECK(fg::resolveDrawPolicy(false, nullptr, nullptr, "0") == fg::DrawPolicy::Cpu);
    CHECK(fg::resolveDrawPolicy(false, nullptr, nullptr, "1") == fg::DrawPolicy::GpuWithCpuFallback);
    CHECK(fg::resolveDrawPolicy(false, nullptr, "1", "1") == fg::DrawPolicy::Skip);
    CHECK(fg::resolveDrawPolicy(false, "1", nullptr, "1") == fg::DrawPolicy::Skip);
    CHECK(fg::resolveDrawPolicy(false, "0", "0", "1") == fg::DrawPolicy::GpuWithCpuFallback);
    // Browser (__EMSCRIPTEN__): OFF by default; WOTM_GPUFLARE=1 enables GPU-only (never CPU glReadPixels fallback)
    CHECK(fg::resolveDrawPolicy(true, nullptr, nullptr, nullptr) == fg::DrawPolicy::Skip);
    CHECK(fg::resolveDrawPolicy(true, nullptr, nullptr, "0") == fg::DrawPolicy::Skip);
    CHECK(fg::resolveDrawPolicy(true, nullptr, "0", nullptr) == fg::DrawPolicy::Skip);
    CHECK(fg::resolveDrawPolicy(true, nullptr, nullptr, "1") == fg::DrawPolicy::GpuOnly);
    CHECK(fg::resolveDrawPolicy(true, nullptr, "1", "1") == fg::DrawPolicy::Skip);
    CHECK(fg::resolveDrawPolicy(true, "1", nullptr, "1") == fg::DrawPolicy::Skip);
}

TEST(flaregpu_chunk_ranges_cover_unbounded_flare_counts)
{
    namespace fg = wotm::flaregpu;
    CHECK(fg::chunkCount(0, 128) == 0);
    CHECK(fg::chunkCount(1, 128) == 1);
    CHECK(fg::chunkCount(128, 128) == 1);
    CHECK(fg::chunkCount(129, 128) == 2);
    CHECK(fg::chunkCount(300, 128) == 3);
    CHECK(fg::chunkLen(300, 0, 128) == 128);
    CHECK(fg::chunkLen(300, 128, 128) == 128);
    CHECK(fg::chunkLen(300, 256, 128) == 44);
}

TEST(flaregpu_prepare_entry_computes_bounds_direction_and_layer_cutoffs)
{
    namespace fg = wotm::flaregpu;
    struct FakeFl { float x, y, z, w, zfudge, dot, bw, rgb[3], intensity; uint32_t flags, id; };
    struct FakeSpr { float rgba[4]; };
    FakeSpr spr[3] = {{{128.f, 128.f, 128.f, 1.f}}, {{64.f, 32.f, 16.f, 0.5f}}, {{32.f, 16.f, 8.f, 0.25f}}};

    // Infinity flare with debounce ID 7 and directional cone
    FakeFl sun{2048.f, 2048.f, 100.f, 100.f, 0.f, 0.9f, 0.5f, {1.f, 0.8f, 0.5f}, 4000.f, 0x89u, 7u};
    fg::PrepEntry pe;
    CHECK(fg::prepareEntry(sun, 2048.f, 2048.f, 640.f, 224.f, 0.f, 16777215.f, 2.0, 20000.0, spr, 3, pe));
    CHECK(pe.inf && pe.debId == 7 && pe.drawOn);
    CHECK(pe.bx == 318 && pe.by == 112);   // 2048 - (2048 - 320) - 2 = 318; 2048 - (2048 - 112) = 112
    // Directional factor: k = 0.9 + 0.5 - 1 = 0.4; dirMul = 0.4 / 0.5 = 0.8; q = 0.01
    CHECK(std::fabs(pe.qDir - 0.008f) < 1e-6f);
    CHECK(std::fabs(pe.q2Dir - 0.00008f) < 1e-8f);
    // Layer 0 maxC = 128 >= 1 -> layer 1 minBright = 0; layer 1 scale = 64 * 1 * 0.5 = 32 -> layer 2 minBright = 1/32
    CHECK(pe.minBright[0] == 0.f && pe.minBright[1] == 0.f);
    CHECK(std::fabs(pe.minBright[2] - (1.f / 32.f)) < 1e-6f);

    // Directional light outside its cone is still occlusion-tested/debounced if flags & 0xFF, but not drawn
    FakeFl offCone = sun;
    offCone.dot = 0.1f;   // k = 0.1 + 0.5 - 1 = -0.4 <= 0
    CHECK(fg::prepareEntry(offCone, 2048.f, 2048.f, 640.f, 224.f, 0.f, 16777215.f, 2.0, 20000.0, spr, 3, pe));
    CHECK(!pe.drawOn && pe.debId == 7);

    // Zero flags byte is skipped completely
    FakeFl dead = sun;
    dead.flags = 0;
    CHECK(!fg::prepareEntry(dead, 2048.f, 2048.f, 640.f, 224.f, 0.f, 16777215.f, 2.0, 20000.0, spr, 3, pe));
}

static bool checkShaderStructure(const char *src)
{
    const std::string es = wotm_glsl::forTarget(src, true);
    if (es.rfind("#version 300 es\n", 0) != 0) return false;
    if (es.find("precision ") == std::string::npos) return false;
    if (es.find("void main()") == std::string::npos) return false;
    int brace = 0, paren = 0;
    for (char c : es)
    {
        if (c == '{') ++brace;
        else if (c == '}') { if (--brace < 0) return false; }
        else if (c == '(') ++paren;
        else if (c == ')') { if (--paren < 0) return false; }
    }
    return brace == 0 && paren == 0;
}

TEST(flaregpu_shaders_convert_to_glsl_es_300)
{
    namespace fg = wotm::flaregpu;
    const char *srcs[] = {fg::occVertexShader(), fg::occFragmentShader(), fg::debVertexShader(),
                          fg::debFragmentShader(), fg::sprVertexShader(), fg::sprFragmentShader()};
    for (const char *s : srcs) CHECK(checkShaderStructure(s));
    // Verify uniform and varying interfaces match between VS/FS and C++ callers
    CHECK(std::string(fg::occFragmentShader()).find("uDepthTex") != std::string::npos);
    CHECK(std::string(fg::occFragmentShader()).find("uDebounceTex") != std::string::npos);
    CHECK(std::string(fg::occFragmentShader()).find("uFbSize") != std::string::npos);
    CHECK(std::string(fg::occFragmentShader()).find("uMap") != std::string::npos);
    CHECK(std::string(fg::debFragmentShader()).find("uOccTex") != std::string::npos);
    CHECK(std::string(fg::sprVertexShader()).find("uOccTex") != std::string::npos);
    CHECK(std::string(fg::sprVertexShader()).find("uSprGeom") != std::string::npos);
    CHECK(std::string(fg::sprFragmentShader()).find("uTex") != std::string::npos);
    CHECK(std::string(fg::sprFragmentShader()).find("uAlphaRef") != std::string::npos);
    CHECK(std::string(fg::sprFragmentShader()).find("uGsTrunc") != std::string::npos);
}

TEST(partgpu_quad_expansion_matches_billboard_and_rotated_debris)
{
    namespace pg = wotm::partgpu;
    const float R[3] = {1.f, 0.f, 0.f}, U[3] = {0.f, 0.f, 1.f};
    // Unrotated sprite: corners (-r,-r), (+r,-r), (+r,+r), (-r,+r) with UV (u0,v1), (u1,v1), (u1,v0), (u0,v0)
    const pg::PartInst spr{10.f, 20.f, 30.f, 4.f, 0.1f, 0.2f, 0.9f, 0.8f, 0.f, {128, 64, 32, 128}};
    float pos[4][3], uv[4][2];
    pg::expandQuadCpu(spr, R, U, pos, uv);
    CHECK(pos[0][0] == 6.f && pos[0][1] == 20.f && pos[0][2] == 26.f);
    CHECK(pos[1][0] == 14.f && pos[1][1] == 20.f && pos[1][2] == 26.f);
    CHECK(pos[2][0] == 14.f && pos[2][1] == 20.f && pos[2][2] == 34.f);
    CHECK(pos[3][0] == 6.f && pos[3][1] == 20.f && pos[3][2] == 34.f);
    CHECK(uv[0][0] == 0.1f && uv[0][1] == 0.8f && uv[2][0] == 0.9f && uv[2][1] == 0.2f);

    // Rotated debris (+90 deg): ax = U * hs, ay = -R * hs
    const pg::PartInst deb{0.f, 0.f, 0.f, 2.f, 0.f, 0.f, 1.f, 1.f, 1.57079632679f, {128, 128, 128, 128}};
    pg::expandQuadCpu(deb, R, U, pos, uv);
    CHECK(std::fabs(pos[0][0] - 2.f) < 1e-5f && std::fabs(pos[0][2] - (-2.f)) < 1e-5f);
    CHECK(std::fabs(pos[1][0] - 2.f) < 1e-5f && std::fabs(pos[1][2] - 2.f) < 1e-5f);
    CHECK(std::fabs(pos[2][0] - (-2.f)) < 1e-5f && std::fabs(pos[2][2] - 2.f) < 1e-5f);
}

TEST(partgpu_batch_coalesces_matching_state_and_preserves_draw_order)
{
    namespace pg = wotm::partgpu;
    pg::Batch b;
    const float R[3] = {1.f, 0.f, 0.f}, U[3] = {0.f, 1.f, 0.f};
    const float U2[3] = {0.f, 0.f, 1.f};
    const pg::PartInst p{0, 0, 0, 1, 0, 0, 1, 1, 0, {128, 128, 128, 128}};
    b.pushQuad(p, 10, 0x44, false, false, true, 0.f, R, U);
    b.pushQuad(p, 10, 0x44, false, false, true, 0.f, R, U);   // merges into cmd 0
    b.pushQuad(p, 11, 0x44, false, false, true, 0.f, R, U);   // different texture -> cmd 1
    b.pushQuad(p, 11, 0x44, false, false, true, 0.f, R, U2);  // different axis (e.g. peds) -> cmd 2
    const pg::PartVert v{0, 0, 0, 0, 0, {128, 128, 128, 128}};
    b.pushTri(v, v, v, 11, 0x48, true, false, true, true, 0.f);   // tri -> cmd 3
    b.pushTri(v, v, v, 11, 0x48, true, false, true, true, 0.f);   // merges into cmd 3
    b.pushLine(v, v, 1, 0x44, false, false, false, 0.f);          // line -> cmd 4
    CHECK(b.insts().size() == 4 && b.verts().size() == 8 && b.cmds().size() == 5);
    CHECK(b.cmds()[0].kind == pg::Cmd::InstQuad && b.cmds()[0].first == 0 && b.cmds()[0].count == 2);
    CHECK(b.cmds()[1].kind == pg::Cmd::InstQuad && b.cmds()[1].first == 2 && b.cmds()[1].count == 1);
    CHECK(b.cmds()[2].kind == pg::Cmd::InstQuad && b.cmds()[2].first == 3 && b.cmds()[2].count == 1);
    CHECK(b.cmds()[3].kind == pg::Cmd::Tri && b.cmds()[3].first == 0 && b.cmds()[3].count == 6 && b.cmds()[3].repS);
    CHECK(b.cmds()[4].kind == pg::Cmd::Line && b.cmds()[4].first == 6 && b.cmds()[4].count == 2 && !b.cmds()[4].fge);
}

TEST(partgpu_shaders_convert_to_glsl_es_300)
{
    namespace pg = wotm::partgpu;
    const char *srcs[] = {pg::instVertexShader(), pg::vertVertexShader(), pg::fragmentShader()};
    for (const char *s : srcs) CHECK(checkShaderStructure(s));
    for (const char *vs : {pg::instVertexShader(), pg::vertVertexShader()})
    {
        const std::string v(vs);
        CHECK(v.find("uMvp") != std::string::npos && v.find("uFogParams") != std::string::npos &&
              v.find("out vec2 fragTexCoord;") != std::string::npos &&
              v.find("out vec4 fragColor;") != std::string::npos &&
              v.find("out float fragFog;") != std::string::npos);
    }
    const std::string fs(pg::fragmentShader());
    CHECK(fs.find("in vec2 fragTexCoord;") != std::string::npos &&
          fs.find("in vec4 fragColor;") != std::string::npos &&
          fs.find("in float fragFog;") != std::string::npos &&
          fs.find("uTex") != std::string::npos && fs.find("uAlphaRef") != std::string::npos &&
          fs.find("uFogColor") != std::string::npos && fs.find("uGsTrunc") != std::string::npos &&
          fs.find("uFge") != std::string::npos && fs.find("uPm") != std::string::npos);
}

// ---- the recorded drawing's bytes (wotm_scenestream.hpp): one field list per struct, read back with bounds checks
namespace scenestream_test
{
    struct Bone { float m[2][3] = {}; };
    struct Item
    {
        float pos[3] = {};
        uint16_t id = 0;
        bool flag = false;
        int8_t view = 0;
        std::vector<Bone> bones;
        std::shared_ptr<std::vector<float>> shared;
    };
    template <class A, class S> std::enable_if_t<std::is_same_v<std::remove_const_t<S>, Bone>> io(A &a, S &s) { a(s.m); }
}
namespace scenestream_test
{
    template <class A, class S> void ioItem(A &a, S &s)
    {
        a(s.pos), a(s.id), a(s.flag), a(s.view), a(s.bones), a(s.shared);
    }
}

TEST(scenestream_records_values_arrays_vectors_and_shared_values)
{
    using namespace scenestream_test;
    Item it;
    it.pos[0] = 1.5f, it.pos[2] = -3.f;
    it.id = 0xBEEF, it.flag = true, it.view = -2;
    it.bones.resize(2);
    it.bones[1].m[1][2] = 7.25f;
    it.shared = std::make_shared<std::vector<float>>(std::vector<float>{1.f, 2.f});
    wotm::scenestream::Out out;
    ioItem(out, static_cast<const Item &>(it));
    const std::vector<uint8_t> bytes = out.take();
    CHECK(bytes.size() == 12u + 2u + 1u + 1u + 4u + 2u * 24u + 1u + 4u + 8u);
    Item back;
    wotm::scenestream::In in(bytes);
    ioItem(in, back);
    CHECK(in.done() && back.pos[0] == 1.5f && back.pos[2] == -3.f && back.id == 0xBEEF && back.flag && back.view == -2);
    CHECK(back.bones.size() == 2u && back.bones[1].m[1][2] == 7.25f && back.shared && *back.shared == *it.shared);
    Item none;
    wotm::scenestream::Out out2;
    ioItem(out2, static_cast<const Item &>(none));
    Item back2;
    back2.shared = std::make_shared<std::vector<float>>();
    const std::vector<uint8_t> bytes2 = out2.take();
    wotm::scenestream::In in2(bytes2);
    ioItem(in2, back2);
    CHECK(in2.done() && !back2.shared && back2.bones.empty());
}

TEST(scenestream_refuses_short_and_hostile_bytes)
{
    using namespace scenestream_test;
    Item it;
    it.bones.resize(3);
    wotm::scenestream::Out out;
    ioItem(out, static_cast<const Item &>(it));
    std::vector<uint8_t> bytes = out.take();
    std::vector<uint8_t> cut(bytes.begin(), bytes.end() - 1);
    Item back;
    wotm::scenestream::In in(cut);
    ioItem(in, back);
    CHECK(!in.ok());
    std::vector<uint8_t> hostile = bytes;
    hostile[16] = 0xFF, hostile[17] = 0xFF, hostile[18] = 0xFF, hostile[19] = 0x7F;   // the bones' count, past the bytes there are
    wotm::scenestream::In in2(hostile);
    ioItem(in2, back);
    CHECK(!in2.ok() && back.bones.empty());
    std::vector<uint8_t> flag = bytes;
    flag.back() = 2;   // the shared value's present flag is 0 or 1
    wotm::scenestream::In in3(flag);
    ioItem(in3, back);
    CHECK(!in3.ok() && !back.shared);
}

// a half float: the IEEE 754 binary16 of the value, rounded to nearest even; through a half once, a value comes back the same every
// time after (so a frame recorded from what it played back records the same bytes)
TEST(scenestream_half_rounds_once_and_comes_back_the_same)
{
    namespace ss = wotm::scenestream;
    CHECK(ss::toHalf(0.f) == 0x0000 && ss::toHalf(-0.f) == 0x8000 && ss::toHalf(1.f) == 0x3C00 && ss::toHalf(-2.f) == 0xC000);
    CHECK(ss::toHalf(65504.f) == 0x7BFF && ss::toHalf(1e6f) == 0x7C00 && ss::toHalf(5.9604645e-8f) == 0x0001);   // max, inf, least
    CHECK(ss::fromHalf(0x3C00) == 1.f && ss::fromHalf(0x3555) > 0.333f && ss::fromHalf(0x3555) < 0.3334f && ss::fromHalf(0x0001) > 0.f);
    CHECK(ss::toHalf(1.f + 1.f / 2048.f) == 0x3C00 && ss::toHalf(1.f + 3.f / 2048.f) == 0x3C02);   // ties to even
    for (float v : {0.1f, -0.7071f, 3.14159f, 123.456f, 0.0001f, -1e-6f, 40000.f})
    {
        const uint16_t h = ss::toHalf(v);
        CHECK(ss::toHalf(ss::fromHalf(h)) == h);
        CHECK(std::fabs(ss::fromHalf(h) - v) <= std::fabs(v) / 1024.f + 6e-8f);
    }
    int changed = 0;   // every half: the same again, and a not-a-number one still not a number
    for (uint32_t h = 0; h <= 0xFFFFu; ++h)
    {
        const bool nan = (h & 0x7C00u) == 0x7C00u && (h & 0x3FFu) != 0u;
        const uint16_t again = ss::toHalf(ss::fromHalf(static_cast<uint16_t>(h)));
        changed += nan ? !((again & 0x7C00u) == 0x7C00u && (again & 0x3FFu) != 0u) : again != h;
    }
    CHECK(changed == 0);
    CHECK(ss::halfFit(65504.f) && ss::halfFit(-65504.f) && !ss::halfFit(65505.f) && !ss::halfFit(70000.f) &&
          !ss::halfFit(std::numeric_limits<float>::infinity()) && !ss::halfFit(std::nanf("")));
}

// a position in sixteenths of a unit: through it once, a value comes back the same every time after
TEST(scenestream_sixteenths_round_once_and_come_back_the_same)
{
    namespace ss = wotm::scenestream;
    for (float v : {0.f, 1.03125f, -1234.567f, 2800.f, 0.03f})
    {
        const int32_t q = ss::toSixteenths(v);
        CHECK(ss::toSixteenths(ss::fromSixteenths(q)) == q && std::fabs(ss::fromSixteenths(q) - v) <= 1.f / 32.f + 1e-4f);
    }
    CHECK(ss::sixteenthsFit(500000.f) && !ss::sixteenthsFit(2e6f) && !ss::sixteenthsFit(std::nanf("")));
    CHECK(ss::sixteenthsFit(1048575.9375f) && ss::fromSixteenths(ss::toSixteenths(1048575.9375f)) == 1048575.9375f);   // the edge
    CHECK(ss::fromSixteenths(ss::toSixteenths(2e6f)) == ss::kSixteenthsReach && ss::fromSixteenths(ss::toSixteenths(-2e6f)) == -ss::kSixteenthsReach);
    const float inf = std::numeric_limits<float>::infinity();   // not a number and infinity come back as they went, not as a position
    CHECK(std::isnan(ss::fromSixteenths(ss::toSixteenths(std::nanf("")))) && ss::fromSixteenths(ss::toSixteenths(inf)) == inf &&
          ss::fromSixteenths(ss::toSixteenths(-inf)) == -inf);
    CHECK(ss::toSixteenths(ss::fromSixteenths(ss::kSixteenthsNaN)) == ss::kSixteenthsNaN);
}

// a 4 x 4 matrix: an affine one that halves can hold goes quantized (31 bytes), any other whole (65), and each comes back the same
// after the first time; a flag byte other than 0 or 1 is no matrix
TEST(scenestream_matrix_goes_quantized_only_when_it_fits)
{
    namespace ss = wotm::scenestream;
    auto there = [](const float (&m)[4][4], float (&back)[4][4]) {
        ss::Out out;
        ss::matrix(out, m);
        const std::vector<uint8_t> bytes = out.take();
        ss::In in(bytes);
        ss::matrix(in, back);
        return in.done() ? bytes.size() : size_t{0};
    };
    const float c = std::cos(0.3f), s = std::sin(0.3f);
    const float turned[4][4] = {{c, 0.f, -s, 0.f}, {0.f, 1.f, 0.f, 0.f}, {s, 0.f, c, 0.f}, {1234.567f, -20.01f, 801.5f, 1.f}};
    float back[4][4] = {}, again[4][4] = {};
    CHECK(there(turned, back) == 31u);
    bool near = true;
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            near = near && std::fabs(back[i][j] - turned[i][j]) <= (i == 3 ? 1.f / 32.f : 1.f / 1024.f);
    CHECK(near && there(back, again) == 31u && std::memcmp(back, again, sizeof back) == 0);
    auto whole = [&](const float (&m)[4][4]) {
        float b[4][4] = {};
        return there(m, b) == 65u && std::memcmp(b, m, sizeof b) == 0;
    };
    float scaled[4][4] = {{70000.f, 0.f, 0.f, 0.f}, {0.f, 1.f, 0.f, 0.f}, {0.f, 0.f, 1.f, 0.f}, {0.f, 0.f, 0.f, 1.f}};   // past a half
    CHECK(whole(scaled));
    float far[4][4] = {{1.f, 0.f, 0.f, 0.f}, {0.f, 1.f, 0.f, 0.f}, {0.f, 0.f, 1.f, 0.f}, {2e6f, 0.f, 0.f, 1.f}};   // past the reach
    CHECK(whole(far));
    float projective[4][4] = {{1.f, 0.f, 0.f, 0.f}, {0.f, 1.f, 0.f, 0.f}, {0.f, 0.f, 1.f, 0.f}, {0.f, 0.f, 0.f, 0.5f}};
    CHECK(whole(projective));
    ss::Out out;
    ss::matrix(out, turned);
    std::vector<uint8_t> bytes = out.take();
    bytes[0] = 2;
    ss::In in(bytes);
    ss::matrix(in, back);
    CHECK(!in.ok());
}

// A palette's bone (scenestream::bone): a rotation times a uniform scale goes as a quaternion, a half and sixteenths (22 bytes), within
// s/512 of each element (s its scale) and 1/32 of a unit of the translation; any other as scenestream::matrix would (its flag byte is
// the mode byte).
// Either way the bytes are a fixed point: the bone read back records the same bytes again (the thin round trip compares them)
namespace bone_test
{
namespace ss = wotm::scenestream;
using Bone = float[4][4];
inline std::vector<uint8_t> bytesOf(const Bone &m)
{
    ss::Out out;
    ss::bone(out, m);
    return out.take();
}
// the bone read back from its bytes; false if they did not read whole
inline bool readBack(const std::vector<uint8_t> &bytes, Bone &back)
{
    ss::In in(bytes);
    ss::bone(in, back);
    return in.done();
}
// s * R(axis, angle) with translation t (row 3), R as the game's matrices hold it (rows)
inline void turned(Bone &m, float ax, float ay, float az, float angle, float s, float tx, float ty, float tz)
{
    const float n = std::sqrt(ax * ax + ay * ay + az * az);
    ax /= n, ay /= n, az /= n;
    const float c = std::cos(angle), si = std::sin(angle), k = 1.f - c;
    const float r[3][3] = {{c + ax * ax * k, ax * ay * k + az * si, ax * az * k - ay * si},
                           {ay * ax * k - az * si, c + ay * ay * k, ay * az * k + ax * si},
                           {az * ax * k + ay * si, az * ay * k - ax * si, c + az * az * k}};
    for (int i = 0; i < 3; ++i)
        m[i][0] = s * r[i][0], m[i][1] = s * r[i][1], m[i][2] = s * r[i][2], m[i][3] = 0.f;
    m[3][0] = tx, m[3][1] = ty, m[3][2] = tz, m[3][3] = 1.f;
}
// the bytes of a bone read back are the bone's own
inline bool fixedPoint(const Bone &m)
{
    const std::vector<uint8_t> bytes = bytesOf(m);
    Bone back = {};
    return readBack(bytes, back) && bytesOf(back) == bytes;
}
}

TEST(scenestream_bone_goes_as_a_quaternion_within_its_bound)
{
    using namespace bone_test;
    uint32_t seed = 12345u;
    auto next = [&] { return (seed = seed * 1664525u + 1013904223u) >> 8 & 0xFFFFFFu; };
    auto unit = [&] { return static_cast<float>(next()) / 16777216.f; };
    unsigned quat = 0, near = 0, fixed = 0;
    const int kBones = 20000;
    for (int b = 0; b < kBones; ++b)
    {
        Bone m = {}, back = {};
        // half of them a quarter or half turn about an axis (a quaternion with two equal parts), the rest any turn
        const float angle = b % 2 ? (b % 4 == 1 ? 1.5707964f : 3.1415927f) * (b % 8 < 4 ? 1.f : -1.f) : unit() * 6.2831853f;
        const float s = b % 3 == 0 ? 1.f : 0.05f + unit() * 4.f;
        const int axis = b % 5;
        turned(m, axis == 0 ? 1.f : unit() - 0.5f, axis == 1 ? 1.f : axis == 0 ? 0.f : unit() - 0.5f, axis == 2 ? 1.f : unit() - 0.5f, angle, s,
               (unit() - 0.5f) * 5000.f, (unit() - 0.5f) * 800.f, (unit() - 0.5f) * 5000.f);
        const std::vector<uint8_t> bytes = bytesOf(m);
        quat += bytes.size() == 22u && bytes[0] == 2;
        bool ok = readBack(bytes, back);
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 4; ++j)
                ok = ok && std::fabs(back[i][j] - m[i][j]) <= (i == 3 ? 1.f / 32.f : s / 512.f);
        near += ok;
        fixed += ok && bytesOf(back) == bytes;
    }
    CHECK(quat == static_cast<unsigned>(kBones));
    CHECK(near == static_cast<unsigned>(kBones));
    CHECK(fixed == static_cast<unsigned>(kBones));
}

TEST(scenestream_bone_that_is_no_turn_goes_as_a_matrix)
{
    using namespace bone_test;
    auto asMatrix = [](const Bone &m) {
        ss::Out out;
        ss::matrix(out, m);
        return out.take();
    };
    // stretched along one axis, mirrored, and a projective or far one: each goes as scenestream::matrix's bytes after a mode byte
    Bone stretched = {}, mirrored = {}, projective = {}, far = {};
    turned(stretched, 0.f, 1.f, 0.f, 0.7f, 1.f, 10.f, 20.f, 30.f);
    stretched[0][0] *= 1.25f, stretched[0][1] *= 1.25f, stretched[0][2] *= 1.25f;
    turned(mirrored, 1.f, 1.f, 0.f, 0.3f, 2.f, 0.f, 0.f, 0.f);
    mirrored[2][0] = -mirrored[2][0], mirrored[2][1] = -mirrored[2][1], mirrored[2][2] = -mirrored[2][2];
    turned(projective, 0.f, 0.f, 1.f, 1.f, 1.f, 0.f, 0.f, 0.f);
    projective[3][3] = 0.5f;
    turned(far, 0.f, 0.f, 1.f, 1.f, 1.f, 2e6f, 0.f, 0.f);
    for (const Bone *m : {&stretched, &mirrored, &projective, &far})
    {
        CHECK(bytesOf(*m) == asMatrix(*m));
        CHECK(fixedPoint(*m));
    }
    // stretches that grow by small steps across where a bone stops going as a turn (about 1.006): every one of them a fixed point,
    // whichever way it goes
    unsigned fixed = 0, turns = 0, bones = 0;
    for (int c = 0; c < 16; ++c)
        for (int k = 0; k <= 3500; ++k, ++bones)
        {
            Bone m = {};
            turned(m, 0.3f + 0.1f * static_cast<float>(c), 1.f, -0.2f * static_cast<float>(c % 5), 0.9f + 0.37f * static_cast<float>(c),
                   0.5f + 0.25f * static_cast<float>(c), -100.f, 5.f, 77.f);
            const float stretch = 1.003f + static_cast<float>(k) * 2e-6f;
            const int row = c % 3;
            m[row][0] *= stretch, m[row][1] *= stretch, m[row][2] *= stretch;
            fixed += fixedPoint(m);
            turns += bytesOf(m)[0] == 2;
        }
    CHECK(fixed == bones && turns > 0u && turns < bones);
    // a hidden bone (scale 0) goes as a turn and comes back all zero
    Bone hidden = {}, back = {};
    hidden[3][0] = 12.f, hidden[3][3] = 1.f;
    const std::vector<uint8_t> bytes = bytesOf(hidden);
    CHECK(bytes.size() == 22u && readBack(bytes, back) && std::memcmp(back, hidden, sizeof back) == 0);
}

// Turns whose quaternion has equal parts (quarter and half turns about an axis, a third of a turn about (1, 1, 1): all four parts 0.5),
// and scales at a half's ends (subnormal, the largest), each a fixed point; the turns within their bound
TEST(scenestream_bone_ties_and_scale_ends_are_fixed_points)
{
    using namespace bone_test;
    const float kQuarter = 1.5707964f, kHalf = 3.1415927f, kThird = 2.0943952f;
    const float axes[4][3] = {{1.f, 0.f, 0.f}, {0.f, 1.f, 0.f}, {0.f, 0.f, 1.f}, {1.f, 1.f, 1.f}};
    unsigned turns = 0, near = 0, fixed = 0, n = 0;
    for (const auto &ax : axes)
        for (const float angle : {kQuarter, -kQuarter, kHalf, kThird, -kThird})
            for (const float s : {1.f, 0.25f, 3.f})
            {
                Bone m = {}, back = {};
                turned(m, ax[0], ax[1], ax[2], angle, s, 12.5f, -3.f, 700.f);
                const std::vector<uint8_t> bytes = bytesOf(m);
                turns += bytes.size() == 22u;
                bool ok = readBack(bytes, back);
                for (int i = 0; i < 3; ++i)
                    for (int j = 0; j < 3; ++j)
                        ok = ok && std::fabs(back[i][j] - m[i][j]) <= s / 512.f;
                near += ok;
                fixed += fixedPoint(m);
                ++n;
            }
    CHECK(turns == n && near == n && fixed == n);
    // scales a half holds only as subnormals (below 2^-14), and the largest it holds, at turns that are and are not near a tie
    unsigned ends = 0, endsFixed = 0;
    for (int e = 24; e >= 14; --e)
        for (const float deg : {0.f, 29.9993f, 45.f, 90.f, 137.f})
        {
            Bone m = {};
            turned(m, 0.f, 0.f, 1.f, deg * 0.017453292f, std::ldexp(1.f, -e), 1.f, 2.f, 3.f);
            endsFixed += fixedPoint(m), ++ends;
        }
    for (const float deg : {0.f, 30.f, 90.f})
    {
        Bone m = {};
        turned(m, 0.f, 1.f, 0.f, deg * 0.017453292f, wotm::scenestream::kHalfMax, 0.f, 0.f, 0.f);
        endsFixed += fixedPoint(m), ++ends;
    }
    CHECK(endsFixed == ends);
}

TEST(scenestream_bone_refuses_bytes_no_writer_makes)
{
    using namespace bone_test;
    Bone m = {}, back = {};
    turned(m, 1.f, 2.f, 3.f, 0.4f, 1.f, 0.f, 0.f, 0.f);
    std::vector<uint8_t> bytes = bytesOf(m);
    CHECK(bytes.size() == 22u);
    std::vector<uint8_t> mode = bytes, largest = bytes;
    mode[0] = 3;   // no such mode
    largest[7] = 4;   // the quaternion's largest part is one of four
    CHECK(!readBack(mode, back) && !readBack(largest, back));
    // a scale no writer makes: infinity, not a number, negative, minus zero (bytes 8 and 9, little-endian)
    unsigned badScales = 0;
    for (const uint16_t h : {uint16_t{0x7C00}, uint16_t{0x7E00}, uint16_t{0xBC00}, uint16_t{0x8000}, uint16_t{0xFC00}})
    {
        std::vector<uint8_t> b = bytes;
        b[8] = static_cast<uint8_t>(h & 0xFF), b[9] = static_cast<uint8_t>(h >> 8);
        badScales += !readBack(b, back);
    }
    CHECK(badScales == 5u);
    // small parts no writer makes: their squares past 1, or -32768 (bytes 1 to 6)
    auto withSmall = [&](int16_t x, int16_t y, int16_t z) {
        std::vector<uint8_t> b = bytes;
        const int16_t s[3] = {x, y, z};
        std::memcpy(b.data() + 1, s, sizeof s);
        return b;
    };
    CHECK(!readBack(withSmall(32767, 32767, 32767), back) && !readBack(withSmall(-32768, 0, 0), back));
    CHECK(readBack(withSmall(0, 0, 0), back));   // (the identity turn is one a writer makes)
    // cut short anywhere
    unsigned cut = 0;
    for (size_t n = 0; n < bytes.size(); ++n)
        cut += !readBack(std::vector<uint8_t>(bytes.begin(), bytes.begin() + static_cast<ptrdiff_t>(n)), back);
    CHECK(cut == bytes.size());
    // a layout that takes bones is not one that takes matrices
    ss::Shape a, b;
    ss::bone(a, m), ss::matrix(b, m);
    CHECK(a.id() != b.id());
}

// values that fit go as halves after a flag byte; past a half's range (a point light's falloff or far position) they all go whole, never
// as infinity; a scalar the same way
TEST(scenestream_half_or_whole_keeps_what_a_half_cannot_hold)
{
    namespace ss = wotm::scenestream;
    auto there = [](float (&v)[3], float (&back)[3]) {
        ss::Out out;
        ss::halfOr(out, v);
        const std::vector<uint8_t> bytes = out.take();
        ss::In in(bytes);
        ss::halfOr(in, back);
        return in.done() ? bytes.size() : size_t{0};
    };
    float near[3] = {1.5f, -20.25f, 0.125f}, back[3] = {};
    CHECK(there(near, back) == 7u && back[0] == 1.5f && back[1] == -20.25f && back[2] == 0.125f);
    float far[3] = {70000.f, -1e6f, 0.3f};
    CHECK(there(far, back) == 13u && back[0] == 70000.f && back[1] == -1e6f && back[2] == 0.3f);
    float fall = 2e5f, fallBack = 0.f;
    ss::Out out;
    ss::halfOr(out, fall);
    const std::vector<uint8_t> bytes = out.take();
    ss::In in(bytes);
    ss::halfOr(in, fallBack);
    CHECK(in.done() && fallBack == 2e5f);
    std::vector<uint8_t> bad = bytes;
    bad[0] = 2;
    ss::In badIn(bad);
    ss::halfOr(badIn, fallBack);
    CHECK(!badIn.ok());
    // a frame is recorded from a const snapshot (DrawItem's point lights)
    const float constFar[3] = {70000.f, 1.f, 2.f}, constFall = 2e5f;
    ss::Out constOut;
    ss::halfOr(constOut, constFar), ss::halfOr(constOut, constFall);
    CHECK(constOut.take().size() == 13u + 5u);
}

// raw bytes (a thin frame's particle RAM ranges) go as they are, and a read past the end fails without touching the destination
TEST(scenestream_records_raw_bytes_and_refuses_them_past_the_end)
{
    namespace ss = wotm::scenestream;
    const uint8_t some[5] = {1, 2, 3, 4, 5};
    ss::Out out;
    out(uint16_t{7}), out.bytes(some, sizeof some);
    const std::vector<uint8_t> bytes = out.take();
    CHECK(bytes.size() == 7u);
    uint8_t back[5] = {};
    uint16_t v = 0;
    ss::In in(bytes);
    in(v), in.bytes(back, sizeof back);
    CHECK(in.done() && v == 7 && std::memcmp(back, some, sizeof some) == 0);
    uint8_t untouched[6] = {9, 9, 9, 9, 9, 9};
    ss::In past(bytes);
    past(v), past.bytes(untouched, sizeof untouched);
    CHECK(!past.ok() && untouched[0] == 9 && untouched[5] == 9);
}

TEST(scenestream_reads_a_bool_only_as_0_or_1)
{
    for (uint8_t b : {uint8_t{0}, uint8_t{1}, uint8_t{2}, uint8_t{255}})
    {
        const std::vector<uint8_t> bytes{b};
        wotm::scenestream::In in(bytes);
        bool v = true;
        in(v);
        CHECK(in.ok() == (b <= 1) && v == (b == 1));
    }
}

// a count far past the bytes there are fails without making room for it first: the elements are read one by one
TEST(scenestream_grows_a_vector_only_as_its_elements_are_read)
{
    using namespace scenestream_test;
    std::vector<uint8_t> bytes(4 + 3 * 24, 0);
    bytes[0] = 0xFF, bytes[1] = 0xFF, bytes[2] = 0x0F;   // about a million bones, with three of them there
    wotm::scenestream::In in(bytes);
    std::vector<Bone> bones;
    in(bones);
    CHECK(!in.ok() && bones.empty());
}

// the shape of a field list (the size of each field, in order) tells two layouts apart, so a reader refuses a record of another build
TEST(scenestream_shape_tells_field_lists_apart)
{
    using namespace scenestream_test;
    Item a;
    wotm::scenestream::Shape s1, s2, s3;
    ioItem(s1, static_cast<const Item &>(a));
    ioItem(s2, static_cast<const Item &>(a));
    CHECK(s1.id() == s2.id());
    ioItem(s3, static_cast<const Item &>(a));
    s3(uint8_t{0});   // one more field
    CHECK(s3.id() != s1.id());
    wotm::scenestream::Shape s4;
    s4(a.pos), s4(a.flag), s4(a.id), s4(a.view), s4(a.bones), s4(a.shared);   // two fields swapped, of different sizes
    CHECK(s4.id() != s1.id());
    wotm::scenestream::Shape f, i;   // a float and an integer of the same size
    f(1.f), i(int32_t{1});
    CHECK(f.id() != i.id());
    CHECK((!std::is_constructible_v<wotm::scenestream::In, std::vector<uint8_t> &&>));   // never over a temporary's bytes
}

// ---- fights with more than 8 monsters: the retail tables that stop the engine at 12, 13 and 15 (wotm_bigfight.hpp) ----

namespace bf = wotm::bigfight;

static std::vector<uint8_t> bigfightRam()
{
    return std::vector<uint8_t>(0x4000000, 0);
}
static uint32_t rd32v(const std::vector<uint8_t> &r, uint32_t a) { uint32_t v; std::memcpy(&v, r.data() + a, 4); return v; }
static void wr32v(std::vector<uint8_t> &r, uint32_t a, uint32_t v) { std::memcpy(r.data() + a, &v, 4); }

TEST(bigfight_file_table_starts_from_the_retail_struct_and_marks_itself)
{
    auto ram = bigfightRam();
    uint8_t *r = ram.data();
    wr32v(ram, bf::kRetailFiles + 0x3C, 0xA00000);   // ngpAddr[0], ngpAddr[1]
    wr32v(ram, bf::kRetailFiles + 0x40, 0x1000080);
    ram[bf::kRetailFiles + 0x74] = 1;                // ngpLoaded
    std::memcpy(r + bf::kRetailFiles + 0xB1, "central", 8);
    CHECK(!bf::FileTable::active(r));
    bf::FileTable::activate(r);
    CHECK(bf::FileTable::active(r));
    CHECK(bf::FileTable::count(r, bf::kNgp) == 1);
    CHECK(bf::FileTable::addr(r, bf::kNgp, 0) == 0xA00000u);
    CHECK(bf::FileTable::next(r, bf::kNgp) == 0x1000080u);
    CHECK(std::strcmp(reinterpret_cast<const char *>(r + bf::FileTable::nameAddr(0)), "central") == 0);
    bf::FileTable::deactivate(r);
    CHECK(!bf::FileTable::active(r));
}

TEST(bigfight_file_table_rounds_each_end_like_the_retail_accessors)
{
    auto ram = bigfightRam();
    uint8_t *r = ram.data();
    bf::FileTable::activate(r);
    bf::FileTable::only(r, bf::kNgp, 0xA00000, 0x100);   // a multiple of 128: no padding
    CHECK(bf::FileTable::next(r, bf::kNgp) == 0xA00100u);
    bf::FileTable::add(r, bf::kNgp, 0x2000000, 0x101);   // NGP: rounded up to 128, then 0x80 more
    CHECK(bf::FileTable::next(r, bf::kNgp) == 0x2000000u + 0x180 + 0x80);
    bf::FileTable::add(r, bf::kTex, 0x3000000, 0x10);    // TEX and RES: rounded up, then 0x70 more
    CHECK(bf::FileTable::next(r, bf::kTex) == 0x3000000u + 0x80 + 0x70);
    CHECK(bf::FileTable::count(r, bf::kNgp) == 2);
    CHECK(bf::FileTable::count(r, bf::kTex) == 1);
}

TEST(bigfight_file_table_holds_32_files_and_mirrors_the_first_14_into_the_retail_struct)
{
    auto ram = bigfightRam();
    uint8_t *r = ram.data();
    bf::FileTable::activate(r);
    bf::FileTable::only(r, bf::kNgp, 0xA00000, 0x80);
    for (uint32_t i = 1; i < 32; ++i)
        CHECK(bf::FileTable::add(r, bf::kNgp, 0x2000000 + 0x100000 * i, 0x80));
    CHECK(bf::FileTable::count(r, bf::kNgp) == 32);
    CHECK(!bf::FileTable::add(r, bf::kNgp, 0x3F00000, 0x80));   // the 33rd is refused
    CHECK(bf::FileTable::count(r, bf::kNgp) == 32);
    CHECK(ram[bf::kRetailFiles + 0x74] == 13);                    // the retail count, capped
    CHECK(rd32v(ram, bf::kRetailFiles + 0x3C + 4 * 13) == 0x2000000u + 0x100000 * 13);
    CHECK(rd32v(ram, bf::kRetailFiles + 0x38) == 0u);             // texLoaded byte and the next words untouched by the NGP mirror
    CHECK(bf::FileTable::addr(r, bf::kNgp, 31) == 0x2000000u + 0x100000 * 31);
    CHECK(bf::FileTable::addr(r, bf::kNgp, 32) == 0u);            // past the count: 0, like getNgpAddr
}

TEST(bigfight_file_table_finds_names_and_addresses_like_the_retail_lookups)
{
    auto ram = bigfightRam();
    uint8_t *r = ram.data();
    bf::FileTable::activate(r);
    bf::FileTable::only(r, bf::kNgp, 0xA00000, 0x80);
    std::memcpy(r + 0x100000, "central", 8);
    bf::FileTable::addName(r, 0x100000);
    bf::FileTable::add(r, bf::kNgp, 0x2000000, 0x80);
    std::memcpy(r + 0x100010, "lizard0longer", 14);   // 8 letters kept
    bf::FileTable::addName(r, 0x100010);
    std::memcpy(r + 0x100030, "lizard0l", 9);
    CHECK(bf::FileTable::idxOfName(r, 0x100030) == 1);
    std::memcpy(r + 0x100040, "lizard0", 8);
    CHECK(bf::FileTable::idxOfName(r, 0x100040) == -1);   // "lizard0" is not "lizard0l"
    CHECK(bf::FileTable::idxOfName(r, 0x100000) == 0);
    bf::FileTable::only(r, bf::kTex, 0x3000000, 0x80);
    CHECK(bf::FileTable::idxOfAddr(r, bf::kTex, 0x3000000) == 0);
    CHECK(bf::FileTable::idxOfAddr(r, bf::kTex, 0x3000004) == -1);
    bf::FileTable::setMax(r, bf::kMaxTexId, 5, 0x1234);
    CHECK(bf::FileTable::max(r, bf::kMaxTexId, 5) == 0x1234);
    bf::FileTable::clearMax(r);
    CHECK(bf::FileTable::max(r, bf::kMaxTexId, 5) == 0);
}

TEST(bigfight_curve_evaluators_are_kept_from_before_the_15th_manager_lands_on_them)
{
    auto ram = bigfightRam();
    uint8_t *r = ram.data();
    for (uint32_t i = 0; i < 18; ++i)
        wr32v(ram, bf::kEvalTable + 4 * i, 0x1F2000u + 8 * i);
    bf::EvalCopy copy;
    CHECK(copy.capture(r));
    wr32v(ram, bf::kEvalTable, 0x2EADDA0);   // animMgrs[14]
    bf::EvalCopy late;
    CHECK(!late.capture(r));                 // not code any more: nothing taken
    CHECK(copy.evaluator(0, 0) == 0x1F2000u);
    CHECK(copy.evaluator(5, 2) == 0x1F2000u + 8 * 17);
    CHECK(copy.evaluator(6, 0) == 0u);       // past the table
    CHECK(copy.evaluator(2, 3) == 0u);
}

TEST(bigfight_the_16th_enemy_row_is_swapped_in_only_while_its_users_run)
{
    auto ram = bigfightRam();
    uint8_t *r = ram.data();
    for (uint32_t i = 0; i < bf::kRowLen; i += 4)
        wr32v(ram, bf::kRow16 + i, 0xAAAA0000u + i);   // what lives after the table (pedestrian groups)
    bf::RowSwap swap;
    swap.enter(r);
    CHECK(rd32v(ram, bf::kRow16) == 0u);               // the side buffer's (empty) row is in place
    wr32v(ram, bf::kRow16 + 8, 0x12345678);            // EnemyInfo::update writes the row
    swap.enter(r);                                     // a nested user
    swap.leave(r);
    CHECK(rd32v(ram, bf::kRow16 + 8) == 0x12345678u);  // still in place inside the outer user
    swap.leave(r);
    CHECK(rd32v(ram, bf::kRow16) == 0xAAAA0000u);      // the covered data is back
    CHECK(rd32v(ram, bf::kRow16 + 8) == 0xAAAA0008u);
    CHECK(rd32v(ram, bf::kRowSide + 8) == 0x12345678u);   // and the row is kept for the next user
    swap.enter(r);
    CHECK(rd32v(ram, bf::kRow16 + 8) == 0x12345678u);
    swap.leave(r);
}

TEST(bigfight_ai_costumes_past_the_shell_table_borrow_four_words_until_init_players)
{
    auto ram = bigfightRam();
    uint8_t *r = ram.data();
    for (uint32_t i = 0; i < 4; ++i)
        wr32v(ram, bf::kLentCostumes + 4 * i, 0x50 + i);
    bf::CostumeLend lend;
    lend.lend(r);
    wr32v(ram, bf::kLentCostumes, 2);   // m_costume[13]
    lend.lend(r);                       // twice: still the first values saved
    lend.giveBack(r);
    CHECK(rd32v(ram, bf::kLentCostumes) == 0x50u);
    CHECK(rd32v(ram, bf::kLentCostumes + 12) == 0x53u);
    lend.giveBack(r);                   // nothing lent: nothing written
    CHECK(rd32v(ram, bf::kLentCostumes) == 0x50u);
}

TEST(bigfight_a_rematch_gets_the_borrowed_costume_words_lent_again)
{
    auto ram = bigfightRam();
    uint8_t *r = ram.data();
    for (uint32_t i = 0; i < 4; ++i)
        wr32v(ram, bf::kLentCostumes + 4 * i, 0x2710 + i);   // the words' own values
    bf::CostumeLend lend;
    lend.lend(r);                                          // the match setup
    wr32v(ram, bf::kLentCostumes, 3);                      // m_costume[13]: AI 11's costume
    lend.keep(r);                                          // the fight's costumes, for later InitPlayers
    lend.giveBack(r);                                      // the first InitPlayers returned
    CHECK(rd32v(ram, bf::kLentCostumes) == 0x2710u);
    lend.lendAgain(r);                                     // a retry calls InitPlayers in place
    CHECK(rd32v(ram, bf::kLentCostumes) == 3u);
    lend.giveBack(r);
    CHECK(rd32v(ram, bf::kLentCostumes) == 0x2710u && rd32v(ram, bf::kLentCostumes + 12) == 0x2713u);
    bf::CostumeLend none;                                  // nothing kept (a fight of 8 or fewer): nothing written
    none.lendAgain(r);
    CHECK(!none.lent && rd32v(ram, bf::kLentCostumes) == 0x2710u);
}

TEST(bigfight_the_monsters_on_m_costume_12_take_m_modes_value)
{
    // m_costume[2 + AI] in play layout; with 3 or 4 players, split4's load layout puts players 3 and 4 first
    CHECK(bf::takesModeCostume(1, 11) == std::vector<int>{10});
    CHECK(bf::takesModeCostume(2, 12) == std::vector<int>{10});
    CHECK(bf::takesModeCostume(4, 12) == (std::vector<int>{8, 10}));
    CHECK(bf::takesModeCostume(3, 12) == (std::vector<int>{9, 10}));
    CHECK(bf::takesModeCostume(4, 8).empty());   // 12 monsters: entry 12 is never read
    CHECK(bf::takesModeCostume(1, 10).empty());
    CHECK(bf::takesModeCostume(4, 7) == std::vector<int>{});
    CHECK(bf::takesModeCostume(4, 9) == std::vector<int>{8});   // load layout reaches 12, play layout only 10
}

TEST(bigfight_file_table_counts_and_guest_pointers_are_bounded)
{
    auto ram = bigfightRam();
    uint8_t *r = ram.data();
    bf::FileTable::activate(r);
    wr32v(ram, bf::FileTable::countAt(bf::kNgp), 0x7FFFFFFF);   // a count from a hostile state
    CHECK(bf::FileTable::count(r, bf::kNgp) == int32_t(bf::kSlots) - 1);
    std::memcpy(r + (0xFFFFFFF0u & bf::kRamMask), "zz", 3);
    CHECK(bf::FileTable::idxOfName(r, 0xFFFFFFF0u) == -1);        // a pointer past the RAM: masked into it, no read outside
    wr32v(ram, bf::FileTable::countAt(bf::kNgp), 0xFFFFFFFF);
    CHECK(bf::FileTable::count(r, bf::kNgp) == 0);
    bf::FileTable::addName(r, 0xFFFFFFF0u);                       // nothing to name: no write
    CHECK(bf::FileTable::active(r));
}

TEST(bigfight_a_file_reaching_the_tables_is_refused)
{
    auto ram = bigfightRam();
    uint8_t *r = ram.data();
    bf::FileTable::activate(r);
    bf::FileTable::only(r, bf::kNgp, 0xA00000, 0x80);
    CHECK(!bf::FileTable::add(r, bf::kRes, bf::kBase - 0x80, 0x81));   // its rounded end passes kBase
    CHECK(bf::FileTable::count(r, bf::kRes) == 0);
    CHECK(bf::FileTable::add(r, bf::kRes, bf::kBase - 0x1000, 0x80));
    CHECK(bf::FileTable::active(r));
}

TEST(bigfight_a_pointer_into_the_16th_row_is_rebased_into_its_side_buffer)
{
    CHECK(bf::RowSwap::rebase(bf::kRow16) == bf::kRowSide);
    CHECK(bf::RowSwap::rebase(bf::kRow16 + 0x30 * 14) == bf::kRowSide + 0x30 * 14);
    CHECK(bf::RowSwap::rebase(bf::kRow16 + bf::kRowLen) == bf::kRow16 + bf::kRowLen);   // past the row: as it is
    CHECK(bf::RowSwap::rebase(bf::kRow16 - 0x30) == bf::kRow16 - 0x30);                 // the 15th row: the table's own
    CHECK(bf::RowSwap::rebase(0) == 0u);
    // what the rebased pointer reads after the swap is undone is the row the users wrote
    auto ram = bigfightRam();
    uint8_t *r = ram.data();
    bf::RowSwap swap;
    swap.enter(r);
    wr32v(ram, bf::kRow16 + 0x30 * 3 + 0xC, 0x43480000);   // dist of the 4th entry
    swap.leave(r);
    CHECK(rd32v(ram, bf::RowSwap::rebase(bf::kRow16 + 0x30 * 3) + 0xC) == 0x43480000u);
}

TEST(bigfight_a_fight_turns_the_tables_on_and_gives_the_evaluators_back_when_off)
{
    auto ram = bigfightRam();
    uint8_t *r = ram.data();
    for (uint32_t i = 0; i < 18; ++i)
        wr32v(ram, bf::kEvalTable + 4 * i, 0x1F2000u + 8 * i);
    bf::Fight f;
    f.set(r, 8);
    CHECK(!f.on && !bf::FileTable::active(r));   // 8 monsters: nothing written
    for (uint32_t i = 0; i < 0x1000; i += 4)
        CHECK(rd32v(ram, bf::kBase + i) == 0u);
    f.capture(r);
    wr32v(ram, bf::kRowSide, 0x1234);
    f.set(r, 16);
    CHECK(f.on && bf::FileTable::active(r));
    CHECK(rd32v(ram, bf::kRowSide) == 0u);       // the side row starts empty
    wr32v(ram, bf::kEvalTable, 0x2EADDA0);       // animMgrs[14]
    f.afterAnimationInit(r);                     // animationInitGlobal cleared 0..13; 14..31 too
    CHECK(rd32v(ram, bf::kEvalTable) == 0u && rd32v(ram, bf::kEvalTable + 4 * 17) == 0u);
    f.set(r, 8);
    CHECK(!f.on && !bf::FileTable::active(r));
    CHECK(rd32v(ram, bf::kEvalTable) == 0x1F2000u);   // the evaluators are back
    CHECK(rd32v(ram, bf::kEvalTable + 4 * 17) == 0x1F2000u + 8 * 17);
    f.afterAnimationInit(r);                          // off: the table is the game's again, left alone
    CHECK(rd32v(ram, bf::kEvalTable) == 0x1F2000u);
}

TEST(bigfight_the_evaluators_are_copied_when_a_big_fight_turns_on_before_any_load)
{
    auto ram = bigfightRam();
    uint8_t *r = ram.data();
    bf::EvalCopy empty;
    CHECK(!empty.capture(r));   // all zero: not the evaluators (not initialized yet, or cleared)
    for (uint32_t i = 0; i < 18; ++i)
        wr32v(ram, bf::kEvalTable + 4 * i, 0x1F2000u + 8 * i);
    bf::Fight f;
    f.set(r, 16);                // no animationSetGlobal yet in this process
    f.afterAnimationInit(r);     // the level load clears the words for animMgrs[14..31]
    CHECK(f.eval.valid && f.eval.evaluator(5, 2) == 0x1F2000u + 8 * 17);
    CHECK(rd32v(ram, bf::kEvalTable) == 0u);
    f.set(r, 8);
    CHECK(rd32v(ram, bf::kEvalTable + 4 * 17) == 0x1F2000u + 8 * 17);
}

TEST(bigfight_an_ai_on_m_modes_costume_must_have_that_costume_on_the_disc)
{
    // players then AIs; 16 monsters with 4 players: AIs 8 and 10 take m_mode (3)
    std::vector<int> m = {3, 1, 2, 4, 5, 7, 8, 9, 10, 11, 3, 1, 2, 4, 5, 7};
    CHECK(bf::modeCostumeProblem(4, m, 3) == -1);
    m[4 + 8] = 14;   // jelly: one costume
    CHECK(bf::modeCostumeProblem(4, m, 3) == 8);
    std::vector<int> two = {3, 1, 2, 4, 5, 7, 8, 9, 10, 11, 3, 1, 14, 4};   // 2 players, 12 AIs: AI 10 is the 13th monster
    CHECK(bf::modeCostumeProblem(2, two, 3) == 10);
    two[12] = 13;   // assboss: 2 costumes, none numbered 3
    CHECK(bf::modeCostumeProblem(2, two, 3) == 10);
    two[12] = 1;
    CHECK(bf::modeCostumeProblem(2, two, 3) == -1);
}

// a runtime with 128 MB (the server's copy): files that would come near the tables go above the 64 MB layout instead, all of them after
// the highest file already there, whatever their kind; a 64 MB runtime never moves one
TEST(bigfight_files_past_the_64_mb_layout_continue_above_it_in_a_larger_runtime)
{
    auto ram = bigfightRam();
    uint8_t *r = ram.data();
    constexpr uint32_t k128 = 0x8000000u, k64 = 0x4000000u, top = wotm::guestmem::kLayoutTop;
    bf::FileTable::activate(r);
    bf::FileTable::only(r, bf::kNgp, 0xA00000, 0x100000);   // the stage, below 32 MB
    CHECK(bf::FileTable::loadAddr(r, bf::kNgp, k128) == bf::FileTable::next(r, bf::kNgp));
    CHECK(bf::FileTable::add(r, bf::kNgp, 0x2000000, 0x1000000));
    const uint32_t nearTables = bf::kBase - bf::kSpillMargin + 0x80u;   // less than the margin left under the tables
    CHECK(bf::FileTable::add(r, bf::kNgp, bf::FileTable::next(r, bf::kNgp), nearTables - bf::FileTable::next(r, bf::kNgp)));
    CHECK(bf::FileTable::next(r, bf::kNgp) >= nearTables);
    CHECK(bf::FileTable::loadAddr(r, bf::kNgp, k64) == bf::FileTable::next(r, bf::kNgp));   // 64 MB: as the table says
    CHECK(bf::FileTable::loadAddr(r, bf::kNgp, k128) == top);                                // 128 MB: above the layout
    CHECK(bf::FileTable::add(r, bf::kNgp, top, 0x200000, k128));
    CHECK(bf::FileTable::loadAddr(r, bf::kNgp, k128) == top + 0x200000u);
    bf::FileTable::only(r, bf::kTex, nearTables, 0x10);   // another kind near the tables: after the highest file up there
    CHECK(bf::FileTable::loadAddr(r, bf::kTex, k128) == top + 0x200000u);
    CHECK(bf::FileTable::add(r, bf::kTex, top + 0x200000u, 0x100000, k128));
    CHECK(bf::FileTable::loadAddr(r, bf::kNgp, k128) == top + 0x200000u);   // its own next is up there already
    CHECK(bf::FileTable::loadAddr(r, bf::kRes, k128) == bf::FileTable::next(r, bf::kRes));   // far below the tables: stays
}

TEST(bigfight_a_cd_read_past_the_end_of_ram_is_caught)
{
    CHECK(!bf::readPastRam(0x4000000u - 0x800u, 1, 0x4000000u));
    CHECK(bf::readPastRam(0x4000000u - 0x800u, 2, 0x4000000u));
    CHECK(!bf::readPastRam(0x4000000u, 4, 0x8000000u));       // above the 64 MB layout, inside 128 MB
    CHECK(bf::readPastRam(0x8000100u, 1, 0x8000000u));         // starts past the end: it would wrap to the bottom of RAM
    CHECK(bf::readPastRam(0x80000000u | 0x8000000u, 1, 0x8000000u));   // the same through KSEG0
    CHECK(!bf::readPastRam(0x80000000u | 0x7FFF800u, 1, 0x8000000u));
}

TEST(bigfight_a_file_exactly_the_margin_under_the_tables_stays)
{
    auto ram = bigfightRam();
    uint8_t *r = ram.data();
    bf::FileTable::activate(r);
    bf::FileTable::only(r, bf::kNgp, 0x2000000, bf::kBase - bf::kSpillMargin - 0x2000000);
    CHECK(bf::FileTable::next(r, bf::kNgp) == bf::kBase - bf::kSpillMargin);
    CHECK(bf::FileTable::loadAddr(r, bf::kNgp, 0x8000000u) == bf::kBase - bf::kSpillMargin);   // room for the largest file: stays
}

TEST(bigfight_a_cd_read_onto_the_tables_is_caught_before_it_lands)
{
    CHECK(!bf::readReachesTables(bf::kBase - 0x800, 1));       // its last byte is just under the tables
    CHECK(bf::readReachesTables(bf::kBase - 0x800, 2));
    CHECK(bf::readReachesTables(bf::kBase + 0xFFF, 1));
    CHECK(!bf::readReachesTables(bf::kBase + 0x1000, 4));
    CHECK(bf::readReachesTables(0x20000000u | bf::kBase, 1));   // an uncached alias of the same RAM
    CHECK(!bf::readReachesTables(0xA00000, 0));
    CHECK(bf::readReachesTables(0x1000000, 0x10000));           // a 128 MB read over everything
}

// the drawing's reader over guest RAM, as Scene's Ram does it
struct FileViewRam {
    const std::vector<uint8_t> &r;
    uint32_t u32(uint32_t a) const { return rd32v(r, a); }
    uint16_t u16(uint32_t a) const { uint16_t v; std::memcpy(&v, r.data() + a, 2); return v; }
    uint8_t u8(uint32_t a) const { return r[a]; }
};

TEST(bigfight_the_drawing_reads_the_retail_files_and_a_big_fights_32_file_table)
{
    auto ram = bigfightRam();
    uint8_t *r = ram.data();
    wr32v(ram, bf::kRetailFiles + 0x3C, 0xA00000);   // ngpAddr[0], ngpAddr[1]
    wr32v(ram, bf::kRetailFiles + 0x40, 0x1000080);
    ram[bf::kRetailFiles + 0x74] = 1;                // ngpLoaded
    std::memcpy(r + bf::kRetailFiles + 0xB1, "central", 8);
    std::memcpy(r + bf::kRetailFiles + 0x14C, "\x34\x12", 2);   // maxTexAddr[0]
    const FileViewRam fr{ram};
    {
        const wotm::FileView fv(fr);
        CHECK(!fv.big);
        CHECK(fv.slots() == 14);
        CHECK(fv.count(1) == 1);
        CHECK(fv.addr(1, 0) == 0xA00000u);
        CHECK(fv.addr(1, 1) == 0x1000080u);
        CHECK(fv.nameChar(0, 0) == 'c');
        CHECK(fv.max(1, 0) == 0x1234);
    }
    bf::FileTable::activate(r);
    for (int i = 1; i < 20; ++i)
        CHECK(bf::FileTable::add(r, bf::kNgp, bf::FileTable::next(r, bf::kNgp), 0x80));
    bf::FileTable::addName(r, 0x500000);
    std::memcpy(r + 0x500000, "zz", 3);
    for (int i = 1; i < 20; ++i)
        bf::FileTable::addName(r, 0x500000);
    {
        const wotm::FileView fv(fr);
        CHECK(fv.big);
        CHECK(fv.slots() == int(bf::kSlots) - 1);
        CHECK(fv.count(1) == 20);
        CHECK(fv.addr(1, 0) == 0xA00000u);
        CHECK(fv.addr(1, 19) == bf::FileTable::addr(r, bf::kNgp, 19));
        CHECK(fv.addr(1, 20) == bf::FileTable::next(r, bf::kNgp));
        CHECK(fv.nameChar(0, 0) == 'c');
        CHECK(fv.nameChar(19, 0) == 'z');
        CHECK(fv.max(1, 0) == 0x1234);
    }
}

// The level a thin client draws against must be the copy's (docs/investigacoes/2026-12-16/supermap-thin-client): a signature of the
// loaded file table and the level patch's arena right after the patch, the same for the same load and different when a file's place,
// the arena's range or one of its bytes differs
TEST(levelsig_tells_a_different_load_or_arena_apart)
{
    auto ram = bigfightRam();
    wr32v(ram, bf::kRetailFiles + 0x3C, 0xA00000);   // ngpAddr[0], ngpAddr[1]
    wr32v(ram, bf::kRetailFiles + 0x40, 0x1000080);
    ram[bf::kRetailFiles + 0x74] = 1;                // ngpLoaded
    const uint32_t arena = wotm::levelpatch::kArena;
    ram[arena] = 7, ram[arena + 100] = 9;
    const uint32_t size = uint32_t(ram.size());
    const uint64_t base = wotm::levelsig::of(ram.data(), size, arena, arena + 0x1000);
    CHECK(base != 0 && base == wotm::levelsig::of(ram.data(), size, arena, arena + 0x1000));
    CHECK(base != wotm::levelsig::of(ram.data(), size, arena, arena + 0x2000));             // a longer arena
    CHECK(base != wotm::levelsig::of(ram.data(), size, wotm::levelpatch::kBigArena & (size - 1), (wotm::levelpatch::kBigArena & (size - 1)) + 0x1000));
    auto other = ram;
    other[arena + 100] = 8;                                                                  // one byte of the arena
    CHECK(base != wotm::levelsig::of(other.data(), size, arena, arena + 0x1000));
    other = ram;
    wr32v(other, bf::kRetailFiles + 0x40, 0x1000100);                                       // a file's end
    CHECK(base != wotm::levelsig::of(other.data(), size, arena, arena + 0x1000));
    other = ram;
    other[arena + 0x1000] = 5;                                                               // past the arena's top: not the level's
    CHECK(base == wotm::levelsig::of(other.data(), size, arena, arena + 0x1000));
    // an arena that does not fit the RAM given is cut at its end, never read past it
    CHECK(wotm::levelsig::of(ram.data(), size, size - 16, size + 0x1000) == wotm::levelsig::of(ram.data(), size, size - 16, size));
}

TEST(bigfight_limits)
{
    CHECK(bf::maxMonsters(1) == 13);   // AIs live in m_monsters[4..15]: 12 of them
    CHECK(bf::maxMonsters(2) == 14);
    CHECK(bf::maxMonsters(4) == 16);
    CHECK(bf::big(8) == false);
    CHECK(bf::big(9) == true);
}

TEST(bigfight_past16_table_layout_and_address_helpers)
{
    constexpr uint32_t kGame = 0x2B35A0u;
    CHECK(bf::kRetailSlots == 16u);
    CHECK(bf::kExtraSlotCount == 14u);
    CHECK(bf::kMaxSlots == 30u);
    CHECK(bf::kExtraTableEnd == bf::kExtraInteractives + 0x38u);
    CHECK(bf::kExtraTablePageEnd == 0x7FE0000u);
    CHECK(bf::kExtraWindowLo == bf::kExtraSlots - bf::kSlotStride - 0xB80u);
    // spilled files stop under the level patch's big arena (wotm_levelpatch.hpp kBigArena), which ends at the super map tables
    CHECK(bf::kSpillLimit == std::min({wotm::bigmap::kMemPool, wotm::levelpatch::kBigArena, wotm::bigmap::kBase, bf::kExtraWindowLo & ~0xFFFu}));
    CHECK(bf::spillCap(128u << 20) == wotm::bigmap::kMemPool && wotm::bigmap::kMemPool + wotm::bigmap::kMemPoolBytes == wotm::levelpatch::kBigArena && wotm::levelpatch::kBigArenaEnd == wotm::bigmap::kBase);
    CHECK(bf::slotAddr(kGame, 0) == kGame + 0xB80u);
    CHECK(bf::slotAddr(kGame, 15) == kGame + 0xB80u + 15u * bf::kSlotStride);
    CHECK(bf::slotAddr(kGame, 16) == bf::kExtraSlots);
    CHECK(bf::slotAddr(kGame, 23) == bf::kExtraSlots + 7u * bf::kSlotStride);
    CHECK(bf::slotAddr(kGame, 29) == bf::kExtraSlots + 13u * bf::kSlotStride);
    CHECK(bf::monsterEntryAddr(kGame, 0) == kGame + 0x120380u);
    CHECK(bf::monsterEntryAddr(kGame, 15) == kGame + 0x1203BCu);
    CHECK(bf::monsterEntryAddr(kGame, 16) == bf::kExtraMonsters);
    CHECK(bf::monsterEntryAddr(kGame, 23) == bf::kExtraMonsters + 28u);
    CHECK(bf::monsterEntryAddr(kGame, 29) == bf::kExtraMonsters + 52u);
    CHECK(bf::interactiveEntryAddr(kGame, 0) == kGame + 0x1203FCu);
    CHECK(bf::interactiveEntryAddr(kGame, 15) == kGame + 0x120438u);
    CHECK(bf::interactiveEntryAddr(kGame, 16) == bf::kExtraInteractives);
    CHECK(bf::interactiveEntryAddr(kGame, 23) == bf::kExtraInteractives + 28u);
    CHECK(bf::interactiveEntryAddr(kGame, 29) == bf::kExtraInteractives + 52u);

    std::vector<uint8_t> ram(bf::kExtraTablePageEnd, 0xA5u);
    bf::clearExtraArrays(ram.data());
    CHECK(ram[bf::kExtraMonsters - 1u] == 0xA5u);
    for (uint32_t i = 0; i < 0x38u; ++i)
    {
        CHECK(ram[bf::kExtraMonsters + i] == 0u);
        CHECK(ram[bf::kExtraInteractives + i] == 0u);
    }
    CHECK(ram[bf::kExtraTableEnd] == 0xA5u);
}

namespace bm = wotm::bigmap;

TEST(bigmap_tables_sit_above_every_spilled_file_and_under_the_past16_window)
{
    CHECK(bf::kSpillLimit <= bm::kBase);
    CHECK(bm::kEnd <= bf::kExtraWindowLo);
    CHECK(bf::spillCap(0x8000000u) <= bm::kBase);
    for (const bm::Table &t : bm::kTables)
    {
        CHECK(t.moved >= bm::kBase + 0x1000u && t.moved + t.movedBytes <= bm::kEnd);
        CHECK(t.movedBytes >= t.stockBytes);
        for (const bm::Table &u : bm::kTables)   // no two moved tables overlap
            CHECK(&t == &u || t.moved + t.movedBytes <= u.moved || u.moved + u.movedBytes <= t.moved);
    }
    CHECK(bm::interactiveSlots(false) == 1024u && bm::interactiveSlots(true) == 2048u);
    CHECK(bm::interactiveSlots(true) - 1u == 0x7FFu);   // the highest id _hierhead::id2 (11 bits) holds
    CHECK(bm::texIdCount(false) == 1000u && bm::texIdCount(true) == 4096u);
}

// The global memory stack's pool: the retail 512 KB with the gate off; with it on, 1 MB above the 64 MB layout, under the big arena and
// above every spilled file, since a 16-monster fight with 80 traffic cars runs the retail pool past its end at its setup
TEST(bigmap_memstack_pool_is_retail_off_and_a_bigger_one_above_the_spill_on)
{
    const bm::Pool off = bm::memStackPool(false), on = bm::memStackPool(true);
    CHECK(off.start == 0x800E90u && off.end == 0x880E90u);   // MemoryStack::globalPool, 0x80000 bytes
    CHECK(on.end - on.start == 0x100000u && on.end - on.start > off.end - off.start);
    CHECK(on.start >= wotm::guestmem::kLayoutTop && on.end <= wotm::levelpatch::kBigArena);
    CHECK(bf::kSpillLimit <= on.start && bf::spillCap(0x8000000u) <= on.start);
    CHECK(on.start % 16u == 0u);
}

// The pool a fight's clear takes is its own setup's choice (armed), never the gate left on by the fight before: a stock fight after a
// big one in the same process gets the pool a fresh process gets
TEST(bigmap_memstack_pool_follows_the_fight_to_come)
{
    const bm::Pool stock = bm::memStackPool(false), big = bm::memStackPool(true);
    bm::Gate fresh{0x8000000u};
    CHECK(fresh.arm(false));
    CHECK(bm::memStackPool(fresh).start == stock.start && bm::memStackPool(fresh).end == stock.end);
    bm::Gate g{0x8000000u};
    CHECK(g.arm(true));
    CHECK(bm::memStackPool(g).start == big.start);   // the clear comes before the stage load: armed, not yet on
    CHECK(g.onStageLoad() == bm::Gate::kOn);
    CHECK(bm::memStackPool(g).start == big.start);
    CHECK(g.arm(false));   // the next fight's setup: a stock stage
    CHECK(g.active);       // still on until its stage load
    CHECK(bm::memStackPool(g).start == stock.start && bm::memStackPool(g).end == stock.end);
    CHECK(g.onStageLoad() == bm::Gate::kOff);
    CHECK(bm::memStackPool(g).start == stock.start);
}

TEST(bigmap_gate_arms_only_with_room_and_changes_at_a_stage_load)
{
    bm::Gate g;   // 64 MB
    CHECK(!g.arm(true));
    CHECK(!g.armed);
    CHECK(g.onStageLoad() == bm::Gate::kNone);
    CHECK(g.arm(false));
    g.ramSize = 0x8000000u;
    CHECK(g.arm(true));
    CHECK(g.armed && !g.active);   // nothing changes before the stage load
    CHECK(g.onStageLoad() == bm::Gate::kOn);
    CHECK(g.active);
    CHECK(g.onStageLoad() == bm::Gate::kNone);   // a reload of the same kind of stage
    CHECK(g.arm(false));
    CHECK(g.active);
    CHECK(g.onStageLoad() == bm::Gate::kOff);
    CHECK(!g.active);
}

TEST(bigmap_skips_only_the_rtx_vram_abort_and_only_with_the_gate_on)
{
    CHECK(bm::skipsExit(bm::kResAbortReturn, true));
    CHECK(!bm::skipsExit(bm::kResAbortReturn, false));   // a stock stage still stops on too much texture
    CHECK(!bm::skipsExit(bm::kResAbortReturn + 8u, true));   // any other exit of the game still exits
    CHECK(bm::kResAbortReturn == 0x206B28u);
}

TEST(bigmap_view_parses_far_clip_and_fog_and_keeps_the_stage_values_it_does_not_set)
{
    bm::View none = bm::View::parse(nullptr, nullptr);
    float minR = 300.f, maxR = 2000.f, maxV = 220.f, far = 2000.f;
    none.apply(minR, maxR, maxV, far);
    CHECK(minR == 300.f && maxR == 2000.f && maxV == 220.f && far == 2000.f);

    bm::View v = bm::View::parse("9000", "1500,8000");
    CHECK(v.farClip == 9000.f && v.fogMin == 1500.f && v.fogMax == 8000.f && v.fogMaxVal == 0.f);
    v.apply(minR, maxR, maxV, far);
    CHECK(minR == 1500.f && maxR == 8000.f && maxV == 220.f && far == 9000.f);

    bm::View w = bm::View::parse(nullptr, "100,6000,255");
    float m2 = 1.f, x2 = 2.f, v2 = 3.f, f2 = 4.f;
    w.apply(m2, x2, v2, f2);
    CHECK(m2 == 100.f && x2 == 6000.f && v2 == 255.f && f2 == 4.f);

    // refused: a fog whose near range is not under its far one (fogUpdate would skip it), junk, negative clip
    CHECK(bm::View::parse(nullptr, "8000,1500").fogMax == 0.f);
    CHECK(bm::View::parse("abc", "x,y").farClip == 0.f);
    CHECK(bm::View::parse("-5", nullptr).farClip == 0.f);
    CHECK(bm::View::parse(nullptr, "100").fogMax == 0.f);
}

TEST(bigmap_relocate_stage_moves_the_header_roots_and_the_ptr_list_words)
{
    std::vector<uint8_t> ram(0x4100000u, 0);
    uint8_t *r = ram.data();
    const uint32_t img = bm::kStage, size = 0x100, list = 0x3000000u;
    auto put = [&](uint32_t a, uint32_t v) { wotm::guestmem::put<uint32_t>(r, a, v); };
    // header: 2 roots, linked for 0xA00000; a pointer word at +0x40 and one at +0x80; a plain word at +0x60
    put(img, 2);
    put(img + 4, bm::kStockStage + 0x20);
    put(img + 8, bm::kStockStage + 0x30);
    put(img + 0x40, bm::kStockStage + 0x80);
    put(img + 0x80, bm::kStockStage + 0x10);
    put(img + 0x60, 0x12345678u);
    // the .PTR as dbsRelocateFileZero reads it: pointer offsets, texIds (1 entry), GS words (1 entry)
    put(list, 2);
    put(list + 4, 0x40);
    put(list + 8, 0x80);
    put(list + 12, 1);
    put(list + 16, 0x60);
    put(list + 20, 1);
    put(list + 24, 0x60);

    CHECK(bm::relocateStage(r, img, size, list, uint32_t(ram.size())) == 4u);
    const uint32_t d = img - bm::kStockStage;
    CHECK(bf::rd32(r, img) == 2u);
    CHECK(bf::rd32(r, img + 4) == bm::kStockStage + 0x20 + d);
    CHECK(bf::rd32(r, img + 8) == bm::kStockStage + 0x30 + d);
    CHECK(bf::rd32(r, img + 0x40) == bm::kStockStage + 0x80 + d);
    CHECK(bf::rd32(r, img + 0x80) == bm::kStockStage + 0x10 + d);
    CHECK(bf::rd32(r, img + 0x60) == 0x12345678u);   // the texId and GS lists are not pointers

    // an image at the retail address moves nothing; a list naming a word past the image is refused before any write
    CHECK(bm::relocateStage(r, bm::kStockStage, size, list, uint32_t(ram.size())) == 0u);
    put(list + 8, size);
    const uint32_t before = bf::rd32(r, img + 4);
    CHECK(bm::relocateStage(r, img, size, list, uint32_t(ram.size())) == 0u);
    CHECK(bf::rd32(r, img + 4) == before);
    put(img, 100);   // more roots than the image holds
    put(list + 8, 0x80);
    CHECK(bm::relocateStage(r, img, size, list, uint32_t(ram.size())) == 0u);
}

TEST(bigmap_relocate_tree_moves_the_child_slots_the_ptr_list_leaves_out)
{
    // a moved image whose root GROUP (moved by the list) holds an INTERACTIVE_STATE whose +0xC child still points into 0xA00000's
    // range (the .PTR lists leave kOpInteractive's child out), and a GROUP leaf below it that loops back to the root (already moved)
    std::vector<uint8_t> ram(0x4100000u, 0);
    uint8_t *r = ram.data();
    const uint32_t img = bm::kStage, size = 0x200, d = img - bm::kStockStage;
    auto put = [&](uint32_t a, uint32_t v) { wotm::guestmem::put<uint32_t>(r, a, v); };
    const uint32_t root = img + 0x10, inter = img + 0x80, leaf = img + 0x100;
    put(img, 1);
    put(img + 4, root);                                   // header root, already moved
    put(root, wotm::stagemap::kOpGroup);
    wotm::guestmem::put<uint16_t>(r, root + 8, 1);
    put(root + 0x20, inter);                              // listed child, already moved
    put(inter, wotm::stagemap::kOpInteractive);
    put(inter + 0xC, leaf - d);                           // not in the list: still linked for 0xA00000
    put(leaf, wotm::stagemap::kOpGroup);
    wotm::guestmem::put<uint16_t>(r, leaf + 8, 1);
    put(leaf + 0x20, root);                               // a cycle back up: visited once

    CHECK(bm::relocateTree(r, img, size, uint32_t(ram.size())) == 1u);
    CHECK(bf::rd32(r, inter + 0xC) == leaf);
    CHECK(bf::rd32(r, root + 0x20) == inter);
    CHECK(bf::rd32(r, leaf + 0x20) == root);
    CHECK(bm::relocateTree(r, img, size, uint32_t(ram.size())) == 0u);   // nothing left in the old range
}

// The big-map version of a stage only when the match asks for it (WOTM_BIGMAP=1, from MATCH bigmap=1 or the copy's environment):
// without it every game, 64 or 128 MB, plays the stock stage, whatever its level patch says
TEST(bigmap_stage_choice_takes_the_level_patch_then_the_test_variables)
{
    const bm::View env = bm::View::parse("9000", "1500,8000");
    // no patch: WOTM_BIGMAP and its variables decide
    bm::StageChoice c = bm::choose(nullptr, false, env);
    CHECK(!c.wanted);
    c = bm::choose(nullptr, true, env);
    CHECK(c.wanted && c.view.farClip == 9000.f && c.view.fogMax == 8000.f);
    // a patch that asks for the big map with its own view: the patch's view, whatever the variables say
    wotm::levelpatch::StageInfo info;
    info.bigMap = true;
    info.farClip = 12000.f;
    info.fogMin = 0.f;
    info.fogMax = 10000.f;
    info.fogMaxVal = 255.f;
    c = bm::choose(&info, false, env);   // the match did not ask: the stock stage, no gate and none of the patch's view
    CHECK(!c.wanted && c.view.farClip == 0.f && c.view.fogMax == 0.f);
    c = bm::choose(&info, true, env);
    CHECK(c.wanted && c.view.farClip == 12000.f && c.view.fogMin == 0.f && c.view.fogMax == 10000.f && c.view.fogMaxVal == 255.f);
    // a patch with a view but no bigMap: no gate (the view applies only under it)
    info.bigMap = false;
    CHECK(!bm::choose(&info, false, env).wanted);
    // a patch that asks for the big map with no view: the variables' view (a test run's far clip and fog)
    wotm::levelpatch::StageInfo bare;
    bare.bigMap = true;
    c = bm::choose(&bare, true, env);
    CHECK(c.wanted && c.view.farClip == 9000.f && c.view.fogMin == 1500.f);
    CHECK(!bm::choose(&bare, false, env).wanted);
}

// A level patch that asks for the big map is applied only to a load with the big map on (the match asked and the gate armed);
// otherwise the stage loads stock, with none of its copies in a 64 MB arena. A patch that asks for nothing applies to every load
TEST(levelpatch_a_big_map_patch_applies_only_on_a_big_map_load)
{
    wotm::levelpatch::StageInfo big;
    big.bigMap = true;
    CHECK(!wotm::levelpatch::appliesTo(big, false));
    CHECK(wotm::levelpatch::appliesTo(big, true));
    const wotm::levelpatch::StageInfo stock;
    CHECK(wotm::levelpatch::appliesTo(stock, false) && wotm::levelpatch::appliesTo(stock, true));
}

TEST(bigmap_rollback_range_holds_every_moved_table_and_the_marker_only_while_on)
{
    uint32_t lo = 1, hi = 1;
    CHECK(!bm::rollbackRange(false, lo, hi));
    CHECK(bm::rollbackRange(true, lo, hi));
    CHECK(lo == bm::kBase && hi % 0x1000u == 0u);   // the marker page first, whole pages for the paged snapshot
    for (const bm::Table &t : bm::kTables)
        CHECK(t.moved >= lo && t.moved + t.movedBytes <= hi);
    CHECK(hi <= bf::kExtraWindowLo && bf::kSpillLimit <= lo);   // under the past-16 window, above every spilled file
}

TEST(bigmap_a_level_patch_writes_the_tables_the_game_reads)
{
    // the level patch cuts the traffic and pedestrian nets and fills texInfo for its props: with the gate on, the game reads the
    // moved ones, so those are what the patch must write; with it off, the retail ones
    const bm::PatchTargets off = bm::patchTargets(false), on = bm::patchTargets(true);
    CHECK(off.fodderNet == wotm::sym::x_7PathNet_fodder && off.pedNet == wotm::sym::x_7PathNet_ped && off.texInfo == wotm::sym::texInfo);
    CHECK(on.fodderNet == bm::kFodderNet && on.pedNet == bm::kPedNet && on.texInfo == bm::kTexInfo);
    // each target is the moved form of the retail table it stands for
    auto movedOf = [](uint32_t stock) {
        for (const bm::Table &t : bm::kTables)
            if (t.stock == stock)
                return t.moved;
        return 0u;
    };
    CHECK(on.fodderNet == movedOf(off.fodderNet) && on.pedNet == movedOf(off.pedNet) && on.texInfo == movedOf(off.texInfo));
}

TEST(bigmap_turn_on_moves_the_tables_and_turn_off_brings_them_back)
{
    std::vector<uint8_t> ram(0x8000000u, 0);
    uint8_t *r = ram.data();
    CHECK(!bm::inUse(r, 0x8000000u));
    CHECK(bm::texInfoBase(r, 0x8000000u) == bm::kStockTexInfo);
    for (const bm::Table &t : bm::kTables)
    {
        for (uint32_t i = 0; i < t.stockBytes; ++i)
            r[t.stock + i] = uint8_t(i * 7u + 1u);
        std::memset(r + t.moved + t.stockBytes, 0xA5, t.movedBytes - t.stockBytes);   // last big map's leftovers
    }
    for (const bm::Pointer &p : bm::kPointers)
        wotm::guestmem::put<uint32_t>(r, p.at, p.stock);

    bm::turnOn(r);
    CHECK(bm::inUse(r, 0x8000000u));
    CHECK(!bm::inUse(r, 0x4000000u));   // a 64 MB runtime never reads past its RAM
    CHECK(bm::texInfoBase(r, 0x8000000u) == bm::kTexInfo);
    for (const bm::Table &t : bm::kTables)
    {
        CHECK(std::memcmp(r + t.moved, r + t.stock, t.stockBytes) == 0);
        bool cleared = true;
        for (uint32_t i = t.stockBytes; i < t.movedBytes; ++i)
            cleared = cleared && r[t.moved + i] == 0;
        CHECK(cleared);
    }
    for (const bm::Pointer &p : bm::kPointers)
        CHECK(bf::rd32(r, p.at) == p.moved);
    // the game's initialized pointers to AiPathNet::monster (Ai::s_pathNet, AiNavigator::s_net) follow it
    CHECK(bf::rd32(r, 0x6F7918u) == bm::kMonsterNet && bf::rd32(r, 0x6F7A14u) == bm::kMonsterNet);

    // the big map's stage writes its tables past the retail sizes, then a stock stage loads
    for (const bm::Table &t : bm::kTables)
    {
        r[t.moved] = 0x5C;
        r[t.moved + t.stockBytes] = 0x5D;
    }
    const uint8_t pastStock = r[bm::kStockInteractives + 4u * bm::kStockInteractiveSlots];
    bm::turnOff(r);
    CHECK(!bm::inUse(r, 0x8000000u));
    for (const bm::Table &t : bm::kTables)
        CHECK(r[t.stock] == 0x5C);
    CHECK(r[bm::kStockInteractives + 4u * bm::kStockInteractiveSlots] == pastStock);   // nothing past a retail table is written
    for (const bm::Pointer &p : bm::kPointers)
        CHECK(bf::rd32(r, p.at) == p.stock);
    CHECK(bf::rd32(r, 0x6F7918u) == bm::kStockMonsterNet && bf::rd32(r, 0x6F7A14u) == bm::kStockMonsterNet);
}

TEST(bigfight_past16_gate_refuses_64mb_and_tables_that_cannot_hold_slot_17)
{
    constexpr uint32_t k64 = 0x4000000u, k128 = 0x8000000u;
    CHECK(!bf::Past16Gate::hasRam(k64));
    CHECK(bf::Past16Gate::hasRam(k128));
    // 64 MB runtime always refuses past 16
    CHECK(bf::Past16Gate::tableCap(4, k64, true, true) == 16);
    CHECK(bf::Past16Gate::tableCap(2, k64, true, true) == 14);
    // flag off never exceeds retail bigfight cap
    CHECK(bf::Past16Gate::tableCap(4, k128, false, true) == 16);
    CHECK(bf::Past16Gate::tableCap(2, k128, false, true) == 14);
    // without widened EnemyInfo/m_opponents, refuses slot 17 even with flag on in 128 MB
    CHECK(bf::Past16Gate::tableCap(4, k128, true, false) == 16);
    CHECK(bf::Past16Gate::tableCap(2, k128, true, false) == 14);
    // with widened tables, AIs at m_monsters[4 + ai] stop at m_monsters[29] (26 AIs): players + 26, at most the 30-slot table
    CHECK(bf::Past16Gate::tableCap(1, k128, true, true) == 27);
    CHECK(bf::Past16Gate::tableCap(2, k128, true, true) == 28);
    CHECK(bf::Past16Gate::tableCap(3, k128, true, true) == 29);
    CHECK(bf::Past16Gate::tableCap(4, k128, true, true) == 30);
}

TEST(bigfight_past16_gate_lifecycle_arms_in_init_and_clears_only_on_teardown)
{
    constexpr uint32_t k64 = 0x4000000u, k128 = 0x8000000u;
    // 64 MB refuses
    bf::Past16Gate g64{k64};
    CHECK(!g64.arm(17, 2, true, true));
    CHECK(!g64.armed && !g64.onInitBeforeDbLoad());

    // 128 MB before startup constructor refuses
    bf::Past16Gate g{k128};
    CHECK(!g.arm(17, 2, true, true));
    CHECK(!g.onInitBeforeDbLoad());

    g.constructed = true;
    static_assert(wotm_monsters::kFitsCap == bf::kMaxSlots, "WOTM_MATCH parser cap matches past-16 native slot table");
    // fights whose slots and m_monsters[4 + ai] indices stay within 0..15 never arm g_wotmSlotsPast16
    CHECK(g.arm(8, 2, true, true));
    CHECK(!g.armed && !g.onInitBeforeDbLoad());
    CHECK(g.arm(13, 1, true, true));   // 1 player + 12 AIs -> m_monsters[4..15]
    CHECK(!g.armed && !g.onInitBeforeDbLoad());
    CHECK(g.arm(16, 4, true, true));   // 4 players + 12 AIs -> m_monsters[0..15]
    CHECK(!g.armed && !g.onInitBeforeDbLoad());
    // fights with >12 AIs write m_monsters[16+] even when total monsters <= 16: must arm (or refuse without flag/widened tables)
    CHECK(!g.arm(16, 2, false, true));   // 2 players + 14 AIs: refused without flag
    CHECK(!g.arm(14, 1, false, true));   // 1 player + 13 AIs: refused without flag
    CHECK(!g.arm(16, 2, true, false));   // refused before tables widened
    CHECK(g.arm(16, 2, true, true));     // 2 players + 14 AIs -> m_monsters[16..17]: must arm
    CHECK(g.armed && !g.active);
    CHECK(g.arm(14, 1, true, true));     // 1 player + 13 AIs -> m_monsters[16]: must arm
    CHECK(g.armed && !g.active);
    CHECK(g.arm(15, 2, true, true));     // 2 players + 13 AIs -> m_monsters[16]: must arm
    CHECK(g.armed && !g.active);
    // refuses >16 when flag is off, or tables are not widened, or count exceeds the 30-slot table cap
    CHECK(!g.arm(17, 2, false, true));
    CHECK(!g.arm(17, 2, true, false));
    CHECK(!g.arm(31, 2, true, true));
    CHECK(!g.arm(31, 1, true, true));
    CHECK(!g.arm(31, 4, true, true));
    // more than 26 AIs would store m_monsters[30..] past the table's 14 entries: refused
    CHECK(!g.arm(30, 1, true, true) && !g.armed);   // 1 player + 29 AIs
    CHECK(!g.arm(28, 1, true, true) && !g.armed);   // 1 player + 27 AIs
    CHECK(!g.arm(29, 2, true, true) && !g.armed);   // 2 players + 27 AIs
    CHECK(!g.arm(30, 3, true, true) && !g.armed);   // 3 players + 27 AIs
    // valid fights up to 26 AIs across 1..4 players arm at setup
    CHECK(g.arm(20, 1, true, true) && g.armed && !g.active);
    CHECK(g.arm(20, 4, true, true) && g.armed && !g.active);
    CHECK(g.arm(24, 4, true, true) && g.armed && !g.active);
    CHECK(g.arm(25, 4, true, true) && g.armed && !g.active);
    CHECK(g.arm(27, 1, true, true) && g.armed && !g.active);
    CHECK(g.arm(28, 2, true, true) && g.armed && !g.active);
    CHECK(g.arm(29, 3, true, true) && g.armed && !g.active);
    CHECK(g.arm(30, 4, true, true) && g.armed && !g.active);
    // valid 20-monster fight with 2 players: arms at setup, activates at InitBeforeDbLoad, clears active on teardown
    CHECK(g.arm(20, 2, true, true));
    CHECK(g.armed && !g.active);
    CHECK(g.onInitBeforeDbLoad());
    CHECK(g.active);
    // teardown clears active (g_wotmSlotsPast16) while keeping armed for the retail restart/rematch path
    // (finishedMultPlayBattleLevel row 1 sets m_inMenus=1 -> ps2_main reruns InitBeforeDbLoad without userintMain/setFight)
    CHECK(!g.onTeardown());
    CHECK(!g.active && g.armed);
    // rematch: InitBeforeDbLoad after teardown re-activates the flag
    CHECK(g.onInitBeforeDbLoad());
    CHECK(g.active);
    CHECK(!g.onTeardown());
    CHECK(!g.active && g.armed);
    // next setFight with a normal fight disarms cleanly
    CHECK(g.arm(8, 4, true, true));
    CHECK(!g.armed && !g.onInitBeforeDbLoad());
}

TEST(bigfight_enemyinfo_wide_layout_init_and_indexing)
{
    CHECK(bf::kEnemyInfoWide == 0x7FE0000u);
    CHECK(bf::kEnemyInfoRowLen == 29u * 0x30u);
    CHECK(bf::kEnemyInfoWideBytes == 30u * 29u * 0x30u);
    CHECK(bf::kEnemyInfoWideEnd == bf::kEnemyInfoWide + bf::kEnemyInfoWideBytes);
    CHECK(bf::kPast16TablePageEnd == 0x7FEB000u);
    CHECK(bf::EnemyInfoWide::infoAddr(0, 0) == 0u);
    CHECK(bf::EnemyInfoWide::infoAddr(30, 0) == 0u);
    CHECK(bf::EnemyInfoWide::infoAddr(0, 30) == 0u);
    CHECK(bf::EnemyInfoWide::infoAddr(0, 1) == bf::kEnemyInfoWide);
    CHECK(bf::EnemyInfoWide::infoAddr(1, 0) == bf::kEnemyInfoWide + bf::kEnemyInfoRowLen);
    CHECK(bf::EnemyInfoWide::infoAddr(29, 28) == bf::kEnemyInfoWideEnd - 0x30u);
    CHECK(bf::kExtraHighlights == bf::kEnemyInfoWideEnd);
    CHECK(bf::kExtraHighlightsEnd == bf::kExtraHighlights + 4u * bf::kExtraSlotCount);
    CHECK(bf::kPast16ActiveEnd == bf::kExtraHighlightsEnd);
    CHECK(bf::kPast16TablePageEnd == 0x7FEB000u);

    std::vector<uint8_t> ram(bf::kPast16TablePageEnd, 0xCCu);
    constexpr uint32_t kInitDist = 0x501502F9u;   // 1e10f
    bf::EnemyInfoWide::initTable(ram.data(), kInitDist);
    for (uint32_t i = 0; i < 30u; ++i)
        for (uint32_t j = 0; j < 30u; ++j)
            if (i != j)
            {
                const uint32_t p = bf::EnemyInfoWide::infoAddr(i, j);
                CHECK(rd32v(ram, p + 0x00u) == kInitDist);
                CHECK(rd32v(ram, p + 0x0Cu) == kInitDist);
                CHECK(rd32v(ram, p + 0x14u) == 0x3F800000u);
                CHECK(rd32v(ram, p + 0x18u) == 0x3F800000u);
                CHECK(rd32v(ram, p + 0x1Cu) == 0x3F800000u);
                CHECK(rd32v(ram, p + 0x20u) == 0u);
            }
}

TEST(bigfight_enemyinfo24_pair_math_and_los_round_robin)
{
    std::vector<uint8_t> ram(bf::kPast16TablePageEnd, 0u);
    constexpr uint32_t kGame = 0x2B35A0u;
    const uint32_t m0 = bf::slotAddr(kGame, 0), m19 = bf::slotAddr(kGame, 19);
    const uint32_t cs0 = 0x500000u, cs19 = 0x500100u;
    auto wrf = [&](uint32_t a, float v) { uint32_t b; std::memcpy(&b, &v, 4); wr32v(ram, a, b); };
    auto rdf = [&](uint32_t a) { uint32_t b = rd32v(ram, a); float v; std::memcpy(&v, &b, 4); return v; };

    wr32v(ram, m0 + 0xCu, cs0);
    wr32v(ram, m19 + 0xCu, cs19);
    // pos0 = (0, 0, 0), pos19 = (3, 4, 12) -> dist2D = 5, dist = 13
    wrf(m0 + 0x3E30u, 0.f); wrf(m0 + 0x3E34u, 0.f); wrf(m0 + 0x3E38u, 0.f);
    wrf(m19 + 0x3E30u, 3.f); wrf(m19 + 0x3E34u, 4.f); wrf(m19 + 0x3E38u, 12.f);
    // fwd0 = (1, 0, 0), fwd19 = (0, 1, 0)
    wrf(cs0 + 0x30u, 1.f); wrf(cs0 + 0x34u, 0.f); wrf(cs0 + 0x38u, 0.f);
    wrf(cs19 + 0x30u, 0.f); wrf(cs19 + 0x34u, 1.f); wrf(cs19 + 0x38u, 0.f);

    bf::EnemyInfoWide::updatePairMath(ram.data(), 0, 19, m0, m19);
    const uint32_t p019 = bf::EnemyInfoWide::infoAddr(0, 19), p190 = bf::EnemyInfoWide::infoAddr(19, 0);
    CHECK(std::fabs(rdf(p019 + 0x00u) - 3.f) < 1e-5f);
    CHECK(std::fabs(rdf(p190 + 0x00u) + 3.f) < 1e-5f);
    CHECK(std::fabs(rdf(p019 + 0x0Cu) - 13.f) < 1e-5f);
    CHECK(std::fabs(rdf(p190 + 0x0Cu) - 13.f) < 1e-5f);
    CHECK(std::fabs(rdf(p019 + 0x10u) - 5.f) < 1e-5f);
    CHECK(std::fabs(rdf(p019 + 0x14u) - (3.f / 13.f)) < 1e-5f);
    CHECK(std::fabs(rdf(p190 + 0x14u) - (-4.f / 13.f)) < 1e-5f);
    CHECK(std::fabs(rdf(p019 + 0x18u) - (3.f / 5.f)) < 1e-5f);
    CHECK(std::fabs(rdf(p190 + 0x18u) - (-4.f / 5.f)) < 1e-5f);
    CHECK(std::fabs(rdf(p019 + 0x1Cu) - 0.f) < 1e-5f);

    // round-robin LOS pair visits all 190 unordered pairs for 20 slots and wraps back to (0, 1)
    uint32_t li = 0, lj = 1, count = 0;
    do
    {
        CHECK(li < lj && lj < 20u);
        ++count;
        bf::EnemyInfoWide::advanceLosPair(20u, li, lj);
    } while (!(li == 0u && lj == 1u) && count < 500u);
    CHECK(count == 190u);
}

TEST(bigfight_enemyinfo24_closest_monster_queries_reach_slots_past_16)
{
    std::vector<uint8_t> ram(bf::kPast16TablePageEnd, 0u);
    constexpr uint32_t kGame = 0x2B35A0u;
    auto wrf = [&](uint32_t a, float v) { uint32_t b; std::memcpy(&b, &v, 4); wr32v(ram, a, b); };
    wr32v(ram, kGame + 0x1203D4u, 20u);   // m_numSlots = 20
    bf::EnemyInfoWide::initTable(ram.data(), 0x501502F9u);
    for (uint32_t s = 0; s < 20u; ++s)
    {
        const uint32_t m = bf::slotAddr(kGame, s);
        wr32v(ram, m + 0x18u, s == 0 ? 1u : 2u);   // m_playerNum
        wr32v(ram, m + 0x28u, s);                   // m_monsterNum
        ram[m + 0x4u] = 6u;                         // m_flags bits 1 and 2 set
    }
    const uint32_t self = bf::slotAddr(kGame, 0);
    // slot 18: dist 20, dist2D 18, dot 0.9, los 1
    const uint32_t p18 = bf::EnemyInfoWide::infoAddr(0, 18);
    wrf(p18 + 0x0Cu, 20.f); wrf(p18 + 0x10u, 18.f); wrf(p18 + 0x14u, 0.9f); wr32v(ram, p18 + 0x20u, 1u);
    // slot 19: dist 10, dist2D 9, dot 0.8, los 0 (closer, no LOS)
    const uint32_t p19 = bf::EnemyInfoWide::infoAddr(0, 19);
    wrf(p19 + 0x0Cu, 10.f); wrf(p19 + 0x10u, 9.f); wrf(p19 + 0x14u, 0.8f); wr32v(ram, p19 + 0x20u, 0u);

    CHECK(bf::EnemyInfoWide::closestMonster(ram.data(), kGame, self, 100.f, bf::EnemyInfoWide::kDist3D) == bf::slotAddr(kGame, 19));
    CHECK(bf::EnemyInfoWide::closestMonster(ram.data(), kGame, self, 100.f, bf::EnemyInfoWide::kDist2D) == bf::slotAddr(kGame, 19));
    CHECK(bf::EnemyInfoWide::closestMonster(ram.data(), kGame, self, 100.f, bf::EnemyInfoWide::kWithLos) == bf::slotAddr(kGame, 18));
    CHECK(bf::EnemyInfoWide::closestToOrientation(ram.data(), kGame, self, 0.5f, 100.f) == bf::slotAddr(kGame, 18));
    CHECK(bf::EnemyInfoWide::closestToPunchSearch(ram.data(), kGame, self, 0.5f, 100.f, 50.f, false, false) == bf::slotAddr(kGame, 18));
    CHECK(bf::EnemyInfoWide::lookAtTargetSearch(ram.data(), kGame, self, 0.2588f, 1000.f) == bf::slotAddr(kGame, 18));
}

TEST(bigfight_opponents_cap_keeps_15_nearest_and_never_overflows_pad)
{
    uint32_t cand[23], out[16];
    float distSq[23];
    for (uint32_t i = 0; i < 23u; ++i)
    {
        cand[i] = 0x1000u + i;
        distSq[i] = float(23u - i) * 10.f;   // later entries are closer
    }
    const size_t n10 = bf::selectNearestOpponents(cand, distSq, 10u, out);
    CHECK(n10 == 10u);
    CHECK(out[0] == 0x1000u && out[9] == 0x1009u && out[10] == 0u);

    const size_t n23 = bf::selectNearestOpponents(cand, distSq, 23u, out);
    CHECK(n23 == bf::kMaxOpponents);
    CHECK(out[15] == 0u);   // null terminator at [15], never reaches Ai::pad at +0x44
    // the 15 closest are indices 8..22 (distSq 150 down to 10), kept in original slot order like retail
    for (size_t i = 0; i < 15u; ++i)
        CHECK(out[i] == 0x1008u + static_cast<uint32_t>(i));

    // 30 monsters: 29 opponents, the 15 nearest are indices 14..28
    uint32_t cand29[29];
    float dist29[29];
    for (uint32_t i = 0; i < 29u; ++i)
    {
        cand29[i] = 0x2000u + i;
        dist29[i] = float(29u - i) * 10.f;
    }
    CHECK(bf::selectNearestOpponents(cand29, dist29, 29u, out) == bf::kMaxOpponents);
    CHECK(out[0] == 0x200Eu && out[14] == 0x201Cu && out[15] == 0u);
}

TEST(bigfight_spill_cap_protects_extra_table_and_downward_step_window)
{
    constexpr uint32_t k64M = 64u * 1024u * 1024u, k128M = 128u * 1024u * 1024u;
    CHECK(bf::spillCap(k64M) == k64M);
    CHECK(bf::spillCap(k128M) == bf::kSpillLimit);
    CHECK((bf::kSpillLimit & 0xFFFu) == 0u);
    CHECK(bf::kSpillLimit <= bf::kExtraWindowLo && bf::kExtraWindowLo < bf::kExtraSlots);

    // 1 sector (2048 bytes) ending right at kSpillLimit fits; 2 sectors crosses into the downward-step window and is refused
    CHECK(!bf::readPastSpillCap(bf::kSpillLimit - 2048u, 1u, k128M));
    CHECK(bf::readPastSpillCap(bf::kSpillLimit - 2048u, 2u, k128M));
    CHECK(bf::readPastSpillCap(bf::kSpillLimit, 1u, k128M));
    CHECK(bf::readPastSpillCap(bf::kExtraSlots, 1u, k128M));
    CHECK(!bf::readPastSpillCap(k64M - 2048u, 1u, k64M));
    CHECK(bf::readPastSpillCap(k64M - 2048u, 2u, k64M));

    // a read into the global memory stack's big-map pool (a buffer the game took from it, wotm_bigmap.hpp memStackPool) lies past the
    // spill cap but is the game's own: it is allowed when it stays inside the pool, KSEG bits aside
    const uint32_t pool = wotm::bigmap::kMemPool, poolEnd = pool + wotm::bigmap::kMemPoolBytes;
    CHECK(bf::readInMemPool(pool, 1u) && bf::readInMemPool(poolEnd - 2048u, 1u) && bf::readInMemPool(0x20000000u | pool, 2u));
    CHECK(!bf::readInMemPool(poolEnd - 2048u, 2u));   // runs into the big arena
    CHECK(!bf::readInMemPool(pool - 2048u, 2u) && !bf::readInMemPool(bf::kSpillLimit - 2048u, 1u));

    // FileTable::add enforces kSpillLimit on spilled files (rounded end included) in 128 MB RAM
    std::vector<uint8_t> ram(k64M, 0u);
    bf::FileTable::activate(ram.data());
    CHECK(bf::FileTable::add(ram.data(), bf::kTex, bf::kSpillLimit - 0x80u, 0x80u, k128M));    // exact aligned end at kSpillLimit fits
    CHECK(!bf::FileTable::add(ram.data(), bf::kTex, bf::kSpillLimit - 0x80u, 0x81u, k128M));   // 1 byte over crosses kSpillLimit
    CHECK(!bf::FileTable::add(ram.data(), bf::kTex, bf::kSpillLimit - 0x40u, 0x10u, k128M));   // rounded + kExtra crosses kSpillLimit
    CHECK(!bf::FileTable::add(ram.data(), bf::kNgp, bf::kExtraSlots, 0x100u, k128M));
}

TEST(bigfight_past16_rollback_saves_and_restores_extra_slots_and_enemyinfo_wide)
{
    namespace rb = wotm::rollback;
    std::vector<uint8_t> ram(bf::kPast16TablePageEnd, 0u);
    std::vector<uint8_t> flags(bf::kPast16TablePageEnd >> 12, 0u);
    auto mark = [&](uint32_t addr, uint32_t n) {
        for (uint32_t p = addr >> 12; p <= (addr + n - 1u) >> 12; ++p)
            flags[p] = 1u;
    };
    const uint32_t aSlot23 = bf::kExtraSlots + 7u * bf::kSlotStride + 0x28u;
    const uint32_t aMon23 = bf::kExtraMonsters + 7u * 4u;
    const uint32_t aInt23 = bf::kExtraInteractives + 7u * 4u;
    const uint32_t aInfo = bf::EnemyInfoWide::infoAddr(23u, 22u) + 0x0Cu;
    // the last slot (29) and the widened highlights, the end of what the past-16 range saves (#475 review)
    const uint32_t aSlot29 = bf::kExtraSlots + 13u * bf::kSlotStride + 0x28u;
    const uint32_t aMon29 = bf::kExtraMonsters + 13u * 4u;
    const uint32_t aInfo29 = bf::EnemyInfoWide::infoAddr(29u, 28u) + 0x0Cu;
    const uint32_t aHigh29 = bf::kExtraHighlights + 13u * 4u;

    wr32v(ram, aSlot23, 23u); mark(aSlot23, 4u);
    wr32v(ram, aMon23, 0x7F77AF0u); mark(aMon23, 4u);
    wr32v(ram, aInt23, 0x1234u); mark(aInt23, 4u);
    wr32v(ram, aInfo, 0x42C80000u); mark(aInfo, 4u);
    for (const uint32_t a : {aSlot29, aMon29, aInfo29, aHigh29})
    {
        wr32v(ram, a, a ^ 0x29u);
        mark(a, 4u);
    }

    rb::State state;
    state.addPaged("RAM", ram.data(), flags.data(), [] {
        return rb::Ranges{{0u, 0x1000u}, {bf::kExtraSlots, bf::kPast16TablePageEnd}};
    }, 0u);
    rb::Snapshot snapA, snapB;
    state.save(snapA, 10u);
    CHECK(state.verify(snapA) == rb::State::kVerified);

    wr32v(ram, aSlot23, 99u); mark(aSlot23, 4u);
    wr32v(ram, aMon23, 0xDEADBEEFu); mark(aMon23, 4u);
    wr32v(ram, aInt23, 0x5678u); mark(aInt23, 4u);
    wr32v(ram, aInfo, 0x43480000u); mark(aInfo, 4u);
    for (const uint32_t a : {aSlot29, aMon29, aInfo29, aHigh29})
    {
        wr32v(ram, a, 0xDEADBEEFu);
        mark(a, 4u);
    }
    state.save(snapB, 11u);
    CHECK(state.verify(snapB) == rb::State::kVerified);
    const rb::State::Diff diff = state.compare(snapA, snapB);
    CHECK(!diff.equal);
    CHECK(rb::State::pagedAddress(snapA, diff.offset) == aSlot23);

    CHECK(state.load(snapA));
    CHECK(rd32v(ram, aSlot23) == 23u);
    CHECK(rd32v(ram, aMon23) == 0x7F77AF0u);
    CHECK(rd32v(ram, aInt23) == 0x1234u);
    CHECK(rd32v(ram, aInfo) == 0x42C80000u);
    for (const uint32_t a : {aSlot29, aMon29, aInfo29, aHigh29})
        CHECK(rd32v(ram, a) == (a ^ 0x29u));
}

TEST(memhash_fold_range_covers_past16_table_only_when_present_in_ranges)
{
    namespace mh = wotm::memhash;
    std::vector<uint8_t> ram(bf::kPast16TablePageEnd, 0u);
    const uint32_t aSlot16 = bf::kExtraSlots + 0x10u;
    const uint32_t aInfo23 = bf::EnemyInfoWide::infoAddr(23u, 0u) + 0x0Cu;
    wr32v(ram, aSlot16, 0x11223344u);
    wr32v(ram, aInfo23, 0x55667788u);

    const mh::Ranges offRanges{{0u, 0x1000u}};
    const mh::Ranges onRanges{{0u, 0x1000u}, {bf::kExtraSlots, bf::kPast16TablePageEnd}};
    const uint64_t baseTotal = 0x123456789ABCDEF0ull;

    // Flag off: past-16 range absent -> rangeHash is 0 and total is untouched
    const mh::Ram liveOff{ram.data(), &offRanges, false};
    CHECK(mh::rangeHash(liveOff, bf::kExtraSlots, bf::kPast16TablePageEnd) == 0u);
    CHECK(mh::foldRange(baseTotal, liveOff, bf::kExtraSlots, bf::kPast16TablePageEnd) == baseTotal);

    // Flag on: live RAM and compact paged bytes produce the exact same folded hash
    std::vector<uint8_t> compact;
    for (const auto &[a, b] : onRanges)
        compact.insert(compact.end(), ram.begin() + a, ram.begin() + b);
    const mh::Ram liveOn{ram.data(), &onRanges, false};
    const mh::Ram compactOn{compact.data(), &onRanges, true};
    const uint64_t hLive = mh::foldRange(baseTotal, liveOn, bf::kExtraSlots, bf::kPast16TablePageEnd);
    const uint64_t hCompact = mh::foldRange(baseTotal, compactOn, bf::kExtraSlots, bf::kPast16TablePageEnd);
    CHECK(hLive != baseTotal);
    CHECK(hLive == hCompact);

    // Flipping a byte in EnemyInfoWide or kExtraSlots changes the folded hash
    ram[aInfo23] ^= 1u;
    CHECK(mh::foldRange(baseTotal, liveOn, bf::kExtraSlots, bf::kPast16TablePageEnd) != hLive);
    ram[aInfo23] ^= 1u;
    ram[aSlot16] ^= 1u;
    CHECK(mh::foldRange(baseTotal, liveOn, bf::kExtraSlots, bf::kPast16TablePageEnd) != hLive);
    ram[aSlot16] ^= 1u;
    // the last slot (29), its EnemyInfo row and the widened highlights are hashed too (#475 review)
    for (const uint32_t a : {bf::kExtraSlots + 13u * bf::kSlotStride + 0x28u, bf::kExtraMonsters + 13u * 4u,
                             bf::EnemyInfoWide::infoAddr(29u, 28u) + 0x0Cu, bf::kExtraHighlights + 13u * 4u})
    {
        ram[a] ^= 1u;
        CHECK(mh::foldRange(baseTotal, liveOn, bf::kExtraSlots, bf::kPast16TablePageEnd) != hLive);
        ram[a] ^= 1u;
    }
}

// ---- seats 9 to 16: their pad read through the input library's port 7, borrowed around loadPadInputs (wotm_padports.hpp) ----

namespace pp = wotm::padports;

TEST(padports_a_seat_past_8_borrows_port_7_and_gives_it_back_byte_for_byte)
{
    auto ram = bigfightRam();
    uint8_t *r = ram.data();
    for (uint32_t i = 0; i < 0x400; ++i)   // every table of the library, ports 0 to 7, with recognisable bytes
        r[pp::kPadData + i] = static_cast<uint8_t>(i * 7 + 3);
    const std::vector<uint8_t> before(r + pp::kPadData, r + pp::kPadData + 0x400);
    pp::Seat seat = pp::Seat::fresh();
    CHECK(seat.latch == 0u && seat.count == 0u && seat.after == 300u);   // as inputSetInputMode(0) leaves a port
    seat.latch = 1;
    seat.count = 5;
    pp::Borrow b;
    b.begin(r, seat);
    CHECK(rd32v(ram, pp::kLatch + 4 * pp::kPort) == 1u);
    CHECK(rd32v(ram, pp::kRepeatCount + 4 * pp::kPort) == 5u);
    CHECK(rd32v(ram, pp::kRepeatAfter + 4 * pp::kPort) == 300u);
    // what loadPadInputs and the stub do meanwhile: the seat's pad data in port 7's buffer, the latch taken
    std::memset(r + pp::kPadData + 32 * pp::kPort, 0x5A, 32);
    wr32v(ram, pp::kLatch + 4 * pp::kPort, 0u);
    b.end(r, seat);
    CHECK(seat.latch == 0u && seat.count == 5u && seat.after == 300u);
    CHECK(std::memcmp(before.data(), r + pp::kPadData, before.size()) == 0);   // port 7 (and every other) as it was
}

TEST(padports_two_seats_keep_their_own_latch_through_port_7)
{
    auto ram = bigfightRam();
    uint8_t *r = ram.data();
    wr32v(ram, pp::kLatch + 4 * pp::kPort, 7u);   // port 7's own latch, which seat 8 uses
    pp::Seat nine = pp::Seat::fresh(), ten = pp::Seat::fresh();
    pp::Borrow b;
    b.begin(r, nine);
    wr32v(ram, pp::kLatch + 4 * pp::kPort, 1u);   // seat 9's read takes the latch
    b.end(r, nine);
    b.begin(r, ten);
    CHECK(rd32v(ram, pp::kLatch + 4 * pp::kPort) == 0u);   // seat 10 sees its own, not seat 9's
    b.end(r, ten);
    CHECK(nine.latch == 1u && ten.latch == 0u);
    CHECK(rd32v(ram, pp::kLatch + 4 * pp::kPort) == 7u);
}

// seats 9 to 30 on their own PC, or followed on the server's copy: their chase view's bars carry views 8 to 29, the view they are
// drawn for (Scene's mine(), and the thin frame that takes a seat's bars by barView == its slot)
TEST(hudedge_bar_view_reaches_seats_9_to_30)
{
    CHECK(wotm::hudedge::barView(-3) == 0);
    CHECK(wotm::hudedge::barView(7) == 7);
    CHECK(wotm::hudedge::barView(8) == 8);
    CHECK(wotm::hudedge::barView(15) == 15);
    CHECK(wotm::hudedge::barView(16) == 16);   // seat 17: its own, not seat 16's
    CHECK(wotm::hudedge::barView(29) == 29);   // seat 30
    CHECK(wotm::hudedge::barView(30) == 29);
    CHECK(wotm::hudedge::barView(4 + wotm::chasecam::kSeats - 1) == 4 + wotm::chasecam::kSeats - 1);
    CHECK(wotm::hudedge::barView(wotm_netstatus::localViewOf("16")) == wotm_netstatus::localViewOf("16"));
    CHECK(wotm::hudedge::barView(wotm_netstatus::localViewOf("30")) == wotm_netstatus::localViewOf("30"));
}

// a line clears only while it is still the one the caller set: another's (a stream-first "catching up") stays
TEST(netstatus_clears_a_message_only_while_it_is_that_one)
{
    wotm_netstatus::setMessage("Reconnecting to the server's drawing");
    wotm_netstatus::clearMessage("Reconnecting to the server's drawing");
    CHECK(wotm_netstatus::message().empty());
    wotm_netstatus::setMessage("Catching up with the fight");
    wotm_netstatus::clearMessage("Reconnecting to the server's drawing");
    CHECK(wotm_netstatus::message() == "Catching up with the fight");
    wotm_netstatus::setMessage("");
}

TEST(netstatus_local_view_reaches_seats_9_to_30)
{
    CHECK(wotm_netstatus::localViewOf(nullptr) == -1);
    CHECK(wotm_netstatus::localViewOf("0") == -1);
    CHECK(wotm_netstatus::localViewOf("1") == 0);
    CHECK(wotm_netstatus::localViewOf("8") == 7);
    CHECK(wotm_netstatus::localViewOf("9") == 8);     // seat 9: the chase camera on m_monsters[8]
    CHECK(wotm_netstatus::localViewOf("16") == 15);
    CHECK(wotm_netstatus::localViewOf("17") == 16);   // a big-map world's seats past 16 (WOTM_LOCALPLAYER from its MATCH)
    CHECK(wotm_netstatus::localViewOf("30") == 29);
    CHECK(wotm_netstatus::localViewOf("31") == -1);
}

TEST(padports_seats_and_ports)
{
    CHECK(pp::kPort == 7u && pp::kPadPort == 1u && pp::kPadSlot == 3u);   // library port = pad port + 2 x slot
    CHECK(pp::kPadData == 0x779D00u && pp::kLatch == 0x779F00u && pp::kRepeatCount == 0x779EE0u && pp::kRepeatAfter == 0x779EC0u);
    CHECK(!pp::borrows(4) && !pp::borrows(7) && pp::borrows(8) && pp::borrows(15));   // a pad seat past 8 (from 0) borrows port 7
}


// ---- an ordered worker (wotm_ordered_worker.hpp: the server copy's thin-stream recording thread)
namespace ordered_worker_test
{
    // a frame's snapshot stand-in that counts the ones alive; it takes a moment to go, so a job freed after the room was signaled
    // would still be alive when the producer looks
    struct Token
    {
        static std::atomic<int> &alive()
        {
            static std::atomic<int> n{0};
            return n;
        }
        Token() { ++alive(); }
        ~Token()
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            --alive();
        }
        Token(const Token &) = delete;
        Token &operator=(const Token &) = delete;
    };
    struct Job
    {
        int frame = 0;
        std::unique_ptr<Token> payload;   // stands for a frame's snapshot: released before the next job may come in
    };
}

// run(n, f) calls f once for each index 0 to n - 1, on the caller and the pool's threads, and returns when every call has returned;
// with no threads every call is on the caller. The pool takes run after run (the copy's chase cameras, once a frame)
TEST(parallel_for_runs_each_index_once_and_returns_when_all_are_done)
{
    for (unsigned threads : {0u, 1u, 3u})
    {
        wotm::ParallelFor pool(threads);
        CHECK(pool.threads() == threads);
        const std::thread::id caller = std::this_thread::get_id();
        for (int round = 0; round < 200; ++round)
        {
            const unsigned n = unsigned(round % 13);
            std::vector<std::atomic<int>> calls(n);
            std::atomic<int> offCaller{0};
            pool.run(n, [&](unsigned i) {
                if (round % 50 == 0)
                    std::this_thread::sleep_for(std::chrono::microseconds(200));   // a slow call: run still waits for it
                calls[i].fetch_add(1);
                if (std::this_thread::get_id() != caller)
                    offCaller.fetch_add(1);
            });
            bool once = true;
            for (unsigned i = 0; i < n; ++i)
                once = once && calls[i].load() == 1;
            CHECK(once);
            if (threads == 0)
                CHECK(offCaller.load() == 0);
        }
        // the pool's threads take some of the calls: with a pool, the caller's calls wait (10 s at most in all) until a call has run on
        // another thread, so a pool that never works fails here however busy the machine is
        std::atomic<int> offCaller{0};
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        pool.run(8, [&](unsigned) {
            if (std::this_thread::get_id() != caller)
                offCaller.fetch_add(1);
            else
                while (threads > 0 && offCaller.load() == 0 && std::chrono::steady_clock::now() < until)
                    std::this_thread::sleep_for(std::chrono::microseconds(100));
        });
        CHECK(threads == 0 ? offCaller.load() == 0 : offCaller.load() > 0);
    }
}

// A call that throws: run waits for the batch's other calls, then throws the first exception on the caller, whichever thread it was
// thrown on; the pool takes the next batch. With a pool, the call that throws is one on a pool thread (the caller's calls wait, 10 s at
// most in all, until one has thrown), so the exception crosses threads
TEST(parallel_for_rethrows_a_call_s_exception_on_the_caller_after_the_batch)
{
    for (unsigned threads : {0u, 3u})
    {
        wotm::ParallelFor pool(threads);
        std::vector<std::atomic<int>> calls(12);
        const std::thread::id caller = std::this_thread::get_id();
        std::atomic<bool> workerThrew{false};
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        bool thrown = false;
        try
        {
            pool.run(12, [&](unsigned i) {
                if (threads == 0 && i == 5)
                    throw std::runtime_error("call 5");
                if (threads > 0 && std::this_thread::get_id() != caller && !workerThrew.exchange(true))
                    throw std::runtime_error("a pool thread's call");
                while (threads > 0 && std::this_thread::get_id() == caller && !workerThrew.load() && std::chrono::steady_clock::now() < until)
                    std::this_thread::sleep_for(std::chrono::microseconds(100));
                calls[i].fetch_add(1);
            });
        }
        catch (const std::runtime_error &e)
        {
            thrown = std::string(e.what()) == (threads == 0 ? "call 5" : "a pool thread's call");
        }
        CHECK(thrown);
        int ran = 0;
        for (unsigned i = 0; i < 12; ++i)
            ran += calls[i].load();
        CHECK(threads == 0 ? ran == 5 : ran == 11);   // alone, the caller stops at the throw; with a pool every other call ran
        std::atomic<int> after{0};
        pool.run(6, [&](unsigned) { after.fetch_add(1); });
        CHECK(after.load() == 6);
    }
}

// The pool's default size: none on a machine of 2 cores or fewer (a 2-vCPU VM shares them with the recording thread) or off the
// headless copy; else one fewer than the cores, at most 4
TEST(parallel_for_default_threads)
{
    CHECK(wotm::ParallelFor::defaultThreads(1, true) == 0 && wotm::ParallelFor::defaultThreads(2, true) == 0);
    CHECK(wotm::ParallelFor::defaultThreads(3, true) == 2 && wotm::ParallelFor::defaultThreads(4, true) == 3);
    CHECK(wotm::ParallelFor::defaultThreads(10, true) == 4);
    CHECK(wotm::ParallelFor::defaultThreads(10, false) == 0 && wotm::ParallelFor::defaultThreads(0, true) == 0);
}

// Every job handed over runs once, in order, on the worker's thread; when finish() returns all of them have run and it is joined
TEST(ordered_worker_runs_every_job_in_order_and_finish_joins)
{
    using ordered_worker_test::Job;
    std::vector<int> ran;
    std::mutex ranM;
    std::thread::id main = std::this_thread::get_id(), on{};
    wotm::OrderedWorker<Job> w(
        [&](Job &j) {
            std::this_thread::sleep_for(std::chrono::microseconds(200));
            std::lock_guard<std::mutex> lk(ranM);
            ran.push_back(j.frame), on = std::this_thread::get_id();
        },
        2);
    for (int f = 1; f <= 100; ++f)
        w.push(static_cast<uint32_t>(f), Job{f, {}});
    w.finish();
    std::vector<int> atFinish;
    std::thread::id onAtFinish;
    {
        std::lock_guard<std::mutex> lk(ranM);
        atFinish = ran, onAtFinish = on;
    }
    CHECK(atFinish.size() == 100u && std::is_sorted(atFinish.begin(), atFinish.end()) && atFinish.front() == 1 && atFinish.back() == 100);
    CHECK(onAtFinish != main && onAtFinish != std::thread::id{});
    CHECK(w.done() == 100u && w.left() == 0u);
}

// The worker is never more than `behind` frames behind, the job it runs counted: while it runs frame f, the producer has handed over
// nothing past frame f + 1 (with behind 2)
TEST(ordered_worker_stays_within_its_frames_behind)
{
    using ordered_worker_test::Job;
    std::atomic<int> lastPushed{0}, worst{0};
    wotm::OrderedWorker<Job> w(
        [&](Job &j) {
            std::this_thread::sleep_for(std::chrono::microseconds(300));
            worst = std::max(worst.load(), lastPushed.load() - j.frame);   // the producer had the whole job's time to run ahead
        },
        2);
    for (int f = 1; f <= 60; ++f)
    {
        w.push(static_cast<uint32_t>(f), Job{f, {}});
        lastPushed = f;
    }
    w.finish();
    CHECK(worst == 1);
}

// Frame 0 is a frame like any other: with behind 1, nothing past the frame running is handed over, from frame 0 on
TEST(ordered_worker_holds_frame_0_like_any_other)
{
    using ordered_worker_test::Job;
    std::atomic<int> lastPushed{-1}, worst{0};
    wotm::OrderedWorker<Job> w(
        [&](Job &j) {
            std::this_thread::sleep_for(std::chrono::microseconds(300));
            worst = std::max(worst.load(), lastPushed.load() - j.frame);
        },
        1);
    for (int f = 0; f <= 20; ++f)
    {
        w.push(static_cast<uint32_t>(f), Job{f, {}});
        lastPushed = f;
    }
    w.finish();
    CHECK(worst == 0 && w.done() == 21u);
}

#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
// A second thread that hands a job over ends the process with a message, in a release build too (in a child process, its message read
// back through a pipe)
TEST(ordered_worker_ends_the_process_when_a_second_thread_uses_it)
{
    using ordered_worker_test::Job;
    int out[2];
    CHECK(pipe(out) == 0);
    const pid_t child = fork();
    if (child == 0)
    {
        dup2(out[1], 2);
        close(out[0]);
        wotm::OrderedWorker<Job> w([](Job &) {}, 2);
        w.push(1, Job{1, {}});
        std::thread other([&] { w.push(2, Job{2, {}}); });
        other.join();
        _exit(0);   // not reached: the push from `other` aborts
    }
    close(out[1]);
    std::string said;
    char buf[256];
    for (ssize_t n; (n = read(out[0], buf, sizeof buf)) > 0;)
        said.append(buf, static_cast<size_t>(n));
    close(out[0]);
    int status = 0;
    waitpid(child, &status, 0);
    CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT);
    CHECK(said.find("[OrderedWorker] push from a thread that is not its owner") != std::string::npos);
}
#endif

// A job's payload is gone before the producer may hand over the next frame: with behind 1, when a push returns only the job just
// handed over is alive
TEST(ordered_worker_frees_a_job_before_the_next_frame_comes_in)
{
    using ordered_worker_test::Job;
    using ordered_worker_test::Token;
    int worst = 0;
    {
        wotm::OrderedWorker<Job> w([&](Job &) { std::this_thread::sleep_for(std::chrono::microseconds(200)); }, 1);
        for (int f = 1; f <= 40; ++f)
        {
            w.push(static_cast<uint32_t>(f), Job{f, std::make_unique<Token>()});
            worst = std::max(worst, Token::alive().load());
        }
        w.finish();
    }
    CHECK(worst == 1 && Token::alive() == 0);
}

// After finish() a job handed over runs on the caller at once, in order after everything before it
TEST(ordered_worker_after_finish_runs_on_the_caller)
{
    using ordered_worker_test::Job;
    std::vector<int> ran;
    std::vector<std::thread::id> on;
    wotm::OrderedWorker<Job> w([&](Job &j) { ran.push_back(j.frame), on.push_back(std::this_thread::get_id()); }, 2);
    w.push(1, Job{1, {}});
    w.finish();
    w.push(2, Job{2, {}});
    CHECK((ran == std::vector<int>{1, 2}) && on.size() == 2u && on[1] == std::this_thread::get_id() && on[0] != on[1]);
    wotm::OrderedWorker<Job> never([&](Job &) {}, 2);
    never.finish();   // no job ever: nothing to join
    CHECK(never.done() == 0u);
}

TEST(bigfight_past16_costumes_play_and_load_layouts)
{
    bf::Past16Costumes c;
    CHECK(!c.active && !c.inLoadLayout && c.playCount == 0 && c.loadCount == 0);
    CHECK(bf::Past16Costumes::kMaxAiCostumes == 29);

    // 2 players + 18 AIs = 20 monsters (no split4 load shift)
    uint32_t ais18[18];
    for (uint32_t i = 0; i < 18u; ++i)
        ais18[i] = i % 4u;
    ais18[10] = 1u;   // slot where m_mode used to collide in CostumeLend
    c.setPlay(ais18, 18);
    CHECK(c.active && !c.inLoadLayout && c.playCount == 18);
    CHECK(c.playAt(10) == 1u && c.loadAt(10) == 1u);
    CHECK(c.playAt(17) == 1u && c.loadAt(17) == 1u);
    CHECK(c.playAt(18) == 0u && c.loadAt(18) == 0u);

    // 4 players + 16 AIs = 20 monsters (split4 shifts players 3 & 4 onto the front of the AI load path)
    uint32_t ais16[16];
    for (uint32_t i = 0; i < 16u; ++i)
        ais16[i] = (i + 1u) % 4u;
    c.setPlay(ais16, 16);
    const uint32_t extra2[2] = {3u, 2u};
    c.enterLoadLayout(2, extra2);
    CHECK(c.inLoadLayout && c.loadCount == 18);
    CHECK(c.loadAt(0) == 3u && c.loadAt(1) == 2u);
    for (int i = 0; i < 16; ++i)
        CHECK(c.loadAt(i + 2) == ais16[i]);
    c.leaveLoadLayout();
    CHECK(!c.inLoadLayout);
    for (int i = 0; i < 16; ++i)
        CHECK(c.playAt(i) == ais16[i] && c.loadAt(i) == ais16[i]);

    // 1 player + 23 AIs = 24 monsters
    uint32_t ais23[23];
    for (uint32_t i = 0; i < 23u; ++i)
        ais23[i] = (i * 3u) % 4u;
    c.setPlay(ais23, 23);
    CHECK(c.playCount == 23);
    CHECK(c.playAt(22) == ais23[22] && c.loadAt(22) == ais23[22]);

    // 4 players + 20 AIs = 24 monsters (22 load entries) + rematch re-entry
    c.setPlay(ais23, 20);
    c.enterLoadLayout(2, extra2);
    CHECK(c.loadCount == 22 && c.loadAt(0) == 3u && c.loadAt(1) == 2u && c.loadAt(21) == ais23[19]);
    c.leaveLoadLayout();
    c.enterLoadLayout(2, extra2);
    CHECK(c.loadCount == 22 && c.loadAt(21) == ais23[19]);
    c.leaveLoadLayout();

    // 4 players + 26 AIs = 30 monsters (28 load entries): the 29 AI-path entries hold it
    uint32_t ais26[26];
    for (uint32_t i = 0; i < 26u; ++i)
        ais26[i] = (i * 5u) % 7u;
    c.setPlay(ais26, 26);
    c.enterLoadLayout(2, extra2);
    CHECK(c.loadCount == 28 && c.loadAt(0) == 3u && c.loadAt(1) == 2u && c.loadAt(27) == ais26[25]);
    c.leaveLoadLayout();
    CHECK(c.playCount == 26 && c.loadAt(25) == ais26[25] && c.loadAt(26) == 0u);
    c.reset();
    CHECK(!c.active && !c.inLoadLayout && c.playCount == 0);
}

TEST(bigfight_extra_highlights_and_borrow_scope)
{
    std::vector<uint8_t> ram(bf::kPast16TablePageEnd, 0xA5u);
    bf::ExtraHighlights::clear(ram.data());
    CHECK(ram[bf::kExtraHighlights - 1u] == 0xA5u);
    for (uint32_t s = 16u; s < 30u; ++s)
        CHECK(bf::ExtraHighlights::get(ram.data(), s) == 0u);
    CHECK(ram[bf::kExtraHighlightsEnd] == 0xA5u);

    bf::ExtraHighlights::set(ram.data(), 16u, 0x00410010u);
    bf::ExtraHighlights::set(ram.data(), 19u, 0x00410020u);
    bf::ExtraHighlights::set(ram.data(), 23u, 0x00410010u);
    CHECK(bf::ExtraHighlights::get(ram.data(), 16u) == 0x00410010u);
    CHECK(bf::ExtraHighlights::get(ram.data(), 19u) == 0x00410020u);
    CHECK(bf::ExtraHighlights::get(ram.data(), 23u) == 0x00410010u);
    CHECK(bf::ExtraHighlights::get(ram.data(), 15u) == 0u);
    CHECK(bf::ExtraHighlights::get(ram.data(), 30u) == 0u);

    bf::ExtraHighlights::clearMatching(ram.data(), 0x00410010u);
    CHECK(bf::ExtraHighlights::get(ram.data(), 16u) == 0u);
    CHECK(bf::ExtraHighlights::get(ram.data(), 19u) == 0x00410020u);
    CHECK(bf::ExtraHighlights::get(ram.data(), 23u) == 0u);

    // HighlightBorrow swaps slot 19 into retail s_highlightPickup[15] without touching s_activeList (0x2AECA0)
    constexpr uint32_t kRetailHi = bf::kRetailHighlights;
    constexpr uint32_t kActiveList = kRetailHi + 0x40u;
    const uint32_t m19 = bf::slotAddr(0x2B35A0u, 19u);
    wr32v(ram, kRetailHi + 15u * 4u, 0x00405555u);
    wr32v(ram, kActiveList + 0u, 0x11111111u);
    wr32v(ram, kActiveList + 4u, 0x22222222u);
    wr32v(ram, m19 + 0x28u, 19u);

    {
        bf::HighlightBorrow b(ram.data(), m19, /*writeBack=*/true);
        CHECK(b.active);
        CHECK(rd32v(ram, m19 + 0x28u) == 15u);
        CHECK(rd32v(ram, kRetailHi + 15u * 4u) == 0x00410020u);
        // Simulate computeHighlight writing a new pickup node for slot 15
        wr32v(ram, kRetailHi + 15u * 4u, 0x00410099u);
    }
    CHECK(rd32v(ram, m19 + 0x28u) == 19u);
    CHECK(rd32v(ram, kRetailHi + 15u * 4u) == 0x00405555u);
    CHECK(bf::ExtraHighlights::get(ram.data(), 19u) == 0x00410099u);
    CHECK(rd32v(ram, kActiveList + 0u) == 0x11111111u);
    CHECK(rd32v(ram, kActiveList + 4u) == 0x22222222u);

    // Read-only borrow does not write back
    {
        bf::HighlightBorrow b(ram.data(), m19, /*writeBack=*/false);
        CHECK(b.active);
        CHECK(rd32v(ram, kRetailHi + 15u * 4u) == 0x00410099u);
        wr32v(ram, kRetailHi + 15u * 4u, 0xDEADBEEFu);
    }
    CHECK(rd32v(ram, m19 + 0x28u) == 19u);
    CHECK(rd32v(ram, kRetailHi + 15u * 4u) == 0x00405555u);
    CHECK(bf::ExtraHighlights::get(ram.data(), 19u) == 0x00410099u);
}

TEST(bigfight_progress_bar_never_writes_past_its_table_in_a_past16_fight)
{
    // initProgressBar(n) writes 2n, n + 1 and n + 10 floats into 20-entry phase arrays; the last phase ends 0x28 bytes before
    // the collision grid's node pool, so n + 10 floats from its start reach the pool's first node at n = 21
    CHECK(bf::kProgressBarPhase4 + 4u * uint32_t(bf::progressBarFiles(21, true) + 10) <= bf::kColGridNodePool);
    CHECK(bf::kProgressBarPhase4 + 4u * uint32_t(bf::progressBarFiles(24, true) + 10) <= bf::kColGridNodePool);
    CHECK(2 * bf::progressBarFiles(24, true) <= 20 && bf::progressBarFiles(24, true) + 1 <= 20);
    CHECK(bf::progressBarFiles(8, true) == 8);
    // flag off keeps the game's own count (fights up to 16 do not reach the pool)
    CHECK(bf::progressBarFiles(16, false) == 16);
    CHECK(bf::kProgressBarPhase4 + 4u * uint32_t(16 + 10) <= bf::kColGridNodePool);
    // in a past-16 fight the last phase stays inside its own 20 entries (it ends where the counts start, 0x7B3028)
    CHECK(bf::kProgressBarCounts == bf::kProgressBarPhase4 + 4u * 20u);
    CHECK(bf::kProgressBarPhase4 + 4u * uint32_t(bf::progressBarFiles(21, true) + 10) <= bf::kProgressBarCounts);
    CHECK(bf::kProgressBarPhase4 + 4u * uint32_t(bf::progressBarFiles(24, true) + 10) <= bf::kProgressBarCounts);
    CHECK(bf::progressBarFiles(10, true) == 10);
    CHECK(bf::progressBarFiles(11, true) == 10);
    CHECK(bf::progressBarFiles(21, false) == 21);
}

TEST(bigfight_progress_bar_hook_changes_a0_only_at_its_entry_in_an_armed_fight)
{
    constexpr uint32_t entry = 0x225EE8u, other = 0x225EECu;   // initProgressBar__Fiii and an address inside it
    CHECK(bf::progressBarArg(entry, entry, true, 21) == 10);
    CHECK(bf::progressBarArg(entry, entry, true, 8) == 8);
    CHECK(bf::progressBarArg(entry, entry, false, 21) == 21);   // past-16 not armed
    CHECK(bf::progressBarArg(other, entry, true, 21) == 21);    // resumed inside the function, not called
    CHECK(bf::progressBarArg(other, entry, false, 21) == 21);
}

TEST(bigfight_add_monster_cap_and_table_tail_bounds)
{
    CHECK(bf::canAddMonster(0u, true));
    CHECK(bf::canAddMonster(15u, true));
    CHECK(bf::canAddMonster(16u, true));
    CHECK(bf::canAddMonster(23u, true));
    CHECK(bf::canAddMonster(29u, true));
    CHECK(!bf::canAddMonster(30u, true));
    CHECK(!bf::canAddMonster(31u, true));
    // Flag off leaves retail behavior untouched
    CHECK(bf::canAddMonster(15u, false));
    CHECK(bf::canAddMonster(30u, false));
    CHECK(bf::kPast16ActiveEnd == bf::kExtraHighlightsEnd);
    CHECK(bf::kPast16ActiveEnd < bf::kPast16TablePageEnd);
}

TEST(bigfight_slot_of_addr_covers_retail_and_extra_slots)
{
    constexpr uint32_t kGame = 0x2B35A0u;
    CHECK(bf::slotOfAddr(kGame, bf::slotAddr(kGame, 0u), 20u, true) == 0);
    CHECK(bf::slotOfAddr(kGame, bf::slotAddr(kGame, 15u), 20u, true) == 15);
    CHECK(bf::slotOfAddr(kGame, bf::slotAddr(kGame, 16u), 20u, true) == 16);
    CHECK(bf::slotOfAddr(kGame, bf::slotAddr(kGame, 19u), 20u, true) == 19);
    CHECK(bf::slotOfAddr(kGame, bf::slotAddr(kGame, 20u), 20u, true) == -1);
    CHECK(bf::slotOfAddr(kGame, bf::slotAddr(kGame, 23u), 24u, true) == 23);
    CHECK(bf::slotOfAddr(kGame, bf::slotAddr(kGame, 29u), 30u, true) == 29);
    CHECK(bf::slotOfAddr(kGame, bf::slotAddr(kGame, 29u), 29u, true) == -1);
    CHECK(bf::slotOfAddr(kGame, bf::slotAddr(kGame, 16u) + 4u, 24u, true) == -1);
    CHECK(bf::slotOfAddr(kGame, bf::slotAddr(kGame, 16u), 24u, false) == -1);
    CHECK(bf::slotOfAddr(kGame, bf::slotAddr(kGame, 15u), 16u, false) == 15);
    CHECK(bf::slotOfAddr(kGame, 0u, 24u, true) == -1);
}

// The loaded NGP holding an address (a monster's model): retail fileStatus in a fight of 8 or fewer, the 32-file table past that
TEST(bigfight_ngp_holding_reads_the_table_in_use)
{
    std::vector<uint8_t> ram(0x4000000u, 0u);
    auto name = [&](uint32_t at, const char *s) { std::memcpy(ram.data() + at, s, std::strlen(s) + 1); };
    // retail: NGP 0 the stage, 1 LIZARD1 [0x2000000, 0x2100000), 2 AGAMO3 [0x2100000, 0x2200000), next at 0x2200000
    const uint32_t f = bf::kRetailFiles;
    wr32v(ram, f + 0x3C, 0x1000000u); wr32v(ram, f + 0x40, 0x2000000u); wr32v(ram, f + 0x44, 0x2100000u); wr32v(ram, f + 0x48, 0x2200000u);
    ram[f + 0x74] = 3;
    name(f + 0xB1 + 9, "LIZARD1"); name(f + 0xB1 + 18, "AGAMO3");
    CHECK(bf::ngpHolding(ram.data(), 0x2000040u) == "LIZARD1");
    CHECK(bf::ngpHolding(ram.data(), 0x2180000u) == "AGAMO3");
    CHECK(bf::ngpStartHolding(ram.data(), 0x2180000u) == 0x2100000u && bf::ngpStartHolding(ram.data(), 0x2200000u) == 0u);
    CHECK(bf::ngpHolding(ram.data(), 0x2200000u).empty());   // past the last file
    CHECK(bf::ngpHolding(ram.data(), 0x1000000u).empty());   // the stage is never a monster
    // big fight: file 20 lives only in the 32-file table
    bf::FileTable::activate(ram.data());
    for (uint32_t i = 3; i <= 21; ++i)
        wr32v(ram, bf::FileTable::arrayAt(bf::kNgp) + 4 * i, 0x2200000u + 0x100000u * (i - 2));
    wr32v(ram, bf::FileTable::countAt(bf::kNgp), 21u);
    name(bf::FileTable::nameAddr(20), "LIZARD7");
    CHECK(bf::ngpHolding(ram.data(), 0x2200000u + 0x100000u * 18 + 0x10u) == "LIZARD7");
    CHECK(bf::ngpStartHolding(ram.data(), 0x2200000u + 0x100000u * 18 + 0x10u) == 0x2200000u + 0x100000u * 18);
    CHECK(bf::ngpHolding(ram.data(), 0x2000040u) == "LIZARD1");   // the table took the retail entries over
    bf::FileTable::deactivate(ram.data());
}

TEST(bigfight_per_slot_array_fills_every_slot)
{
    constexpr auto unset = bf::perSlot(-1);
    static_assert(unset.size() == bf::kMaxSlots, "one entry per past-16 slot");
    for (int v : unset)
        CHECK(v == -1);
    CHECK(unset[bf::kMaxSlots - 1u] == -1);   // the tail too: an unset WOTM_MATCH entry is never monster 0
}

TEST(fightbook_and_body_scope_widen_to_the_past16_slots)
{
    CHECK(wotm::fightbook::kMaxSlots == int(bf::kMaxSlots));
    CHECK(wotm::modifiers::BodyScope::kMaxMonsters == int(bf::kMaxSlots));

    wotm::fightbook::Book b;
    b.reset(2, 30);
    CHECK(b.slots() == 30);
    b.recordDeath(19, 16);
    CHECK(b.deaths(19) == 1 && b.kills(16) == 1);
    CHECK(b.spendRespawn(29) && b.respawnsLeft(29) == 1);
    b.recordDeath(30, 16);   // out of range: ignored
    CHECK(b.kills(16) == 1 && b.deaths(30) == 0);
    b.reset(1, 99);
    CHECK(b.slots() == 30);

    // BodyScope scales all 30 monsters including kExtraSlots[0..13] on 128 MB RAM and puts exact bits back
    constexpr uint32_t kGame = 0x2B35A0u;
    std::vector<uint8_t> ram(bf::kPast16TablePageEnd, 0u);
    uint32_t addrs[30];
    int milli[30];
    for (int i = 0; i < 30; ++i)
    {
        addrs[i] = bf::slotAddr(kGame, uint32_t(i));
        milli[i] = 1500;
        for (uint32_t d = 0; d < wotm::modifiers::kBodyDims; ++d)
        {
            const float v = float(10 + i);
            uint32_t bits;
            std::memcpy(&bits, &v, 4);
            wr32v(ram, addrs[i] + wotm::modifiers::kBodyDimOffsets[d], bits);
        }
    }
    int depth = 0;
    {
        wotm::modifiers::BodyScope scope(ram.data(), uint32_t(ram.size()), depth, addrs, milli, 30);
        CHECK(scope.active());
        float scaled29 = 0.f;
        const uint32_t bits = rd32v(ram, addrs[29] + wotm::modifiers::kBodyDimOffsets[0]);
        std::memcpy(&scaled29, &bits, 4);
        CHECK(std::fabs(scaled29 - 58.5f) < 1e-4f);
    }
    CHECK(depth == 0);
    for (int i = 0; i < 30; ++i)
    {
        float restored = 0.f;
        const uint32_t bits = rd32v(ram, addrs[i] + wotm::modifiers::kBodyDimOffsets[0]);
        std::memcpy(&restored, &bits, 4);
        CHECK(std::fabs(restored - float(10 + i)) < 1e-4f);
    }
}

TEST(present_speedup_starts_after_last_stream_frame_and_skips_one_in_five)
{
    using Step = wotm::speedup::Queue<uint32_t>::Step;
    wotm::speedup::Queue<uint32_t> q;
    for (uint32_t g = 593u; g <= 600u; ++g)
        q.buffer(g, g);
    CHECK(q.buffered() == 8u);
    CHECK(q.start(true, 595u));
    CHECK(q.active() && !q.waitingPast());
    CHECK(q.stats().initialLag == 5u && q.stats().firstG == 596u && q.stats().liveG == 600u);

    std::vector<uint32_t> shown;
    bool done = false;
    for (uint32_t g = 601u; g <= 625u; ++g)
    {
        uint32_t out = 0u;
        CHECK(q.pushAndTake(g, g, out, &done) == Step::Present);
        shown.push_back(out);
        CHECK(done == (g == 625u));
    }
    const std::vector<uint32_t> expect = {
        596u, 597u, 598u, 599u, 601u,   // skipped 600
        602u, 603u, 604u, 605u, 607u,   // skipped 606
        608u, 609u, 610u, 611u, 613u,   // skipped 612
        614u, 615u, 616u, 617u, 619u,   // skipped 618
        620u, 621u, 622u, 623u, 625u,   // skipped 624, landed on live 625
    };
    CHECK(shown == expect);
    CHECK(!q.active() && q.buffered() == 0u);
    CHECK(q.stats().presented == 25u && q.stats().skipped == 5u);
    uint32_t extra = 0u;
    CHECK(q.pushAndTake(626u, 626u, extra, &done) == Step::Inactive);
}

TEST(present_speedup_handles_step_two_g_frame)
{
    using Step = wotm::speedup::Queue<uint32_t>::Step;
    wotm::speedup::Queue<uint32_t> q;
    for (uint32_t g = 590u; g <= 600u; g += 2u)
        q.buffer(g, g);
    CHECK(q.start(true, 594u));
    CHECK(q.stats().initialLag == 3u && q.stats().firstG == 596u && q.stats().liveG == 600u);
    bool done = false;
    uint32_t last = 0u;
    for (uint32_t i = 0u; i < 15u; ++i)
    {
        const uint32_t g = 602u + 2u * i;
        CHECK(q.pushAndTake(g, g, last, &done) == Step::Present);
        CHECK(done == (i == 14u));
    }
    CHECK(!q.active() && last == 630u && q.stats().presented == 15u && q.stats().skipped == 3u);
}

TEST(present_speedup_no_op_when_stream_at_live_or_missing_or_gap_too_large)
{
    wotm::speedup::Queue<uint32_t> q;
    q.buffer(100u, 100u);
    q.buffer(101u, 101u);
    CHECK(!q.start(false, 99u) && !q.active() && q.buffered() == 0u);

    q.buffer(100u, 100u);
    q.buffer(101u, 101u);
    CHECK(!q.start(true, 101u) && !q.active() && q.buffered() == 0u);

    q.buffer(500u, 500u);
    CHECK(!q.start(true, 100u) && !q.active() && q.buffered() == 0u);   // gap 400 > kMaxFrameGap

    q.buffer(100u, 100u);
    CHECK(!q.start(true, 500u) && !q.active() && q.buffered() == 0u);   // behind by 400 > kMaxFrameGap (round wrap)
}

TEST(present_speedup_holds_last_stream_frame_when_game_is_behind_stream)
{
    using Step = wotm::speedup::Queue<uint32_t>::Step;
    wotm::speedup::Queue<uint32_t> q;
    q.buffer(100u, 100u);
    q.buffer(101u, 101u);
    // Game at 101 is behind stream's 104: must hold last stream frame until live g_frame > 104
    CHECK(q.start(true, 104u) && q.active() && q.waitingPast() && q.buffered() == 0u);
    uint32_t out = 0u;
    bool done = false;
    CHECK(q.pushAndTake(102u, 102u, out, &done) == Step::Hold && !done && q.active());
    CHECK(q.pushAndTake(103u, 103u, out, &done) == Step::Hold && !done && q.active());
    CHECK(q.pushAndTake(104u, 104u, out, &done) == Step::Hold && !done && q.active());
    CHECK(q.pushAndTake(105u, 105u, out, &done) == Step::Present && out == 105u && done && !q.active());
    CHECK(q.stats().held == 3u);

    // Round wrap while waiting past stream: new round's frame 1 presents immediately
    q.buffer(498u, 498u);
    CHECK(q.start(true, 500u) && q.active() && q.waitingPast());
    CHECK(q.pushAndTake(1u, 1u, out, &done) == Step::Present && out == 1u && done && !q.active());
}

TEST(present_speedup_bounds_buffer_deduplicates_and_handles_round_reset)
{
    using Step = wotm::speedup::Queue<uint32_t>::Step;
    static_assert(wotm::speedup::Queue<uint32_t>::kMaxBuffered == 16u);
    wotm::speedup::Queue<uint32_t> q;
    for (uint32_t g = 1u; g <= 80u; ++g)
        q.buffer(g, g);
    CHECK(q.buffered() == wotm::speedup::Queue<uint32_t>::kMaxBuffered);
    q.buffer(80u, 999u);   // duplicate g replaces instead of growing
    CHECK(q.buffered() == wotm::speedup::Queue<uint32_t>::kMaxBuffered);
    CHECK(q.start(true, 79u));
    CHECK(q.stats().initialLag == 1u);
    uint32_t out = 0u;
    bool done = false;
    CHECK(q.pushAndTake(81u, 81u, out, &done) == Step::Present && out == 999u && !done);
    // round reset mid-speed-up (g drops to 1): flushes stale frames and presents new round's live frame immediately
    CHECK(q.pushAndTake(1u, 1234u, out, &done) == Step::Present && out == 1234u && done && !q.active());

    // round reset during Holding clears previous round frames
    q.buffer(400u, 400u);
    q.buffer(401u, 401u);
    q.buffer(2u, 2u);
    q.buffer(3u, 3u);
    CHECK(q.buffered() == 2u);
    CHECK(q.start(true, 1u) && q.stats().initialLag == 2u && q.stats().firstG == 2u);
}

TEST(present_speedup_compact_fx_round_trip_and_pool_safety)
{
    std::vector<uint8_t> src(4096, 0u);
    for (size_t i = 0; i < src.size(); ++i)
        src[i] = static_cast<uint8_t>((i * 37u + 13u) & 0xFFu);

    wotm::speedup::CompactFx fx;
    fx.add(src.data(), src.size(), 128u, 64u);
    fx.add(src.data(), src.size(), 4080u, 64u);   // clamped to 16 bytes at end
    fx.add(src.data(), src.size(), 8192u, 32u);   // out of range: ignored
    float mats[64];
    for (int i = 0; i < 64; ++i)
        mats[i] = static_cast<float>(i) * 0.5f;
    fx.setPrevMats(mats);
    CHECK(fx.bytes() == 80u && fx.hasPrevMats);

    std::vector<uint8_t> dst(4096, 0u);
    fx.unpack(dst.data(), dst.size());
    CHECK(std::memcmp(dst.data() + 128u, src.data() + 128u, 64u) == 0);
    CHECK(std::memcmp(dst.data() + 4080u, src.data() + 4080u, 16u) == 0);
    CHECK(dst[0] == 0u && dst[200] == 0u);
    for (int i = 0; i < 64; ++i)
        CHECK(fx.prevMats[i] == mats[i]);

    // Buffering 48 frames in Holding with CompactFx keeps each frame compact and unpacks cleanly on presentation
    wotm::speedup::Queue<wotm::speedup::CompactFx> q;
    for (uint32_t g = 1u; g <= 48u; ++g)
    {
        wotm::speedup::CompactFx c;
        src[128u] = static_cast<uint8_t>(g);
        c.add(src.data(), src.size(), 128u, 64u);
        c.setPrevMats(mats);
        q.buffer(g, std::move(c));
    }
    CHECK(q.buffered() == wotm::speedup::Queue<wotm::speedup::CompactFx>::kMaxBuffered);
    CHECK(q.start(true, 45u) && q.stats().initialLag == 3u);
    wotm::speedup::CompactFx outFx;
    bool done = false;
    wotm::speedup::CompactFx liveFx;
    src[128u] = 49u;
    liveFx.add(src.data(), src.size(), 128u, 64u);
    CHECK(q.pushAndTake(49u, std::move(liveFx), outFx, &done) == wotm::speedup::Queue<wotm::speedup::CompactFx>::Step::Present);
    std::fill(dst.begin(), dst.end(), 0u);
    outFx.unpack(dst.data(), dst.size());
    CHECK(dst[128u] == 46u && outFx.hasPrevMats);
}

TEST(levelreload_parse_and_offline_gate)
{
    namespace lr = wotm::levelreload;
    // Offline gate: only allowed when not online, not thin, not headless, and map editor is not enabled
    CHECK(lr::reloadAllowed(false, false, false, false));
    CHECK(!lr::reloadAllowed(true, false, false, false));
    CHECK(!lr::reloadAllowed(false, true, false, false));
    CHECK(!lr::reloadAllowed(false, false, true, false));
    CHECK(!lr::reloadAllowed(false, false, false, true));
    // F10 gate: also requires an active level patch or WOTM_LEVELRELOAD set so stray F10 never restarts stock fights
    CHECK(!lr::f10Allowed(false, false, false, false, false, false));
    CHECK(lr::f10Allowed(false, false, false, false, true, false));
    CHECK(lr::f10Allowed(false, false, false, false, false, true));
    CHECK(!lr::f10Allowed(true, false, false, false, true, true));
    CHECK(!lr::f10Allowed(false, false, false, true, true, true));

    // WOTM_SPAWN parsing: 4 or 5 comma-separated finite numbers
    lr::Spawn sp;
    CHECK(lr::parseSpawnEnv("100,-200,30.5,90", sp));
    CHECK(sp.on && sp.x == 100.f && sp.y == -200.f && sp.z == 30.5f && sp.heading == 90.f && sp.ring == 0.f);
    CHECK(lr::parseSpawnEnv("10,20,30,45,500", sp));
    CHECK(sp.on && sp.ring == 500.f);
    CHECK(lr::parseSpawnEnv("10,20,30,45,-50", sp));
    CHECK(sp.on && sp.ring == 0.f);
    CHECK(!lr::parseSpawnEnv(nullptr, sp) && !sp.on);
    CHECK(!lr::parseSpawnEnv("", sp));
    CHECK(!lr::parseSpawnEnv("1,2,3", sp));
    CHECK(!lr::parseSpawnEnv("1,2,3,4,5,6", sp));
    CHECK(!lr::parseSpawnEnv("1,nan,3,4", sp));
    CHECK(!lr::parseSpawnEnv("1,2,inf,4", sp));
    CHECK(!lr::parseSpawnEnv("1,2x,3,4", sp));

    // WOTM_LEVELRELOAD file contents: "<STAGE> <counter> [x y z heading [ring]]"
    std::string stage;
    CHECK(lr::parseReloadFile("  central 7\n", stage, sp));
    CHECK(stage == "CENTRAL" && !sp.on);
    CHECK(lr::parseReloadFile("mycity 12 100 -50 20 180 600\n", stage, sp));
    CHECK(stage == "MYCITY" && sp.on && sp.x == 100.f && sp.y == -50.f && sp.z == 20.f && sp.heading == 180.f && sp.ring == 600.f);
    CHECK(lr::parseReloadFile("airport 3 10 20 30 40\n", stage, sp));
    CHECK(stage == "AIRPORT" && sp.on && sp.ring == 0.f);
    CHECK(lr::parseReloadFile("airport 4 nan 20 30 40\n", stage, sp));
    CHECK(stage == "AIRPORT" && !sp.on);
    CHECK(!lr::parseReloadFile("   \n\t ", stage, sp));
}

int main()
{
    for (const Test &t : tests())
    {
        const int before = g_failures;
        t.run();
        std::printf("%s %s\n", g_failures == before ? "ok     " : "FAILED ", t.name);
        std::fflush(stdout);   // a crash then leaves the name of the last test that passed in the log
    }
    std::printf("%d checks, %d failure(s)\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}

TEST(shadowpkt_object_cost_and_room_per_blocker)
{
    namespace sp = wotm::shadowpkt;
    // psObjectCull appends 10 qwords for an object with no strips at +0x5A, and 11 + 3 per strip otherwise; it writes one qword past them
    CHECK(sp::objectQwords(0) == 10u);
    CHECK(sp::objectQwords(1) == 14u);
    CHECK(sp::objectQwords(100) == 311u);
    uint32_t idx[sp::kBlockers] = {};
    // empty packets: every active blocker keeps its bit, inactive ones stay clear
    CHECK(sp::roomMask(0x3u, idx, 0) == 0x3u);
    CHECK(sp::roomMask(0x0u, idx, 5) == 0x0u);
    // the last qword written (idx + cost) must be inside the blocker's 1024: 1013 + 10 = 1023 fits, 1014 + 10 does not
    idx[0] = 1013;
    idx[1] = 1014;
    CHECK(sp::roomMask(0x3u, idx, 0) == 0x1u);
    // one strip costs 14: 1009 + 14 = 1023 fits, 1010 + 14 does not
    idx[0] = 1009;
    idx[1] = 1010;
    CHECK(sp::roomMask(0x3u, idx, 1) == 0x1u);
    // an index already past the packet (a packet some other writer overran) never gets more
    idx[2] = 0xFFFFFFF0u;
    CHECK(sp::roomMask(0x4u, idx, 0) == 0x0u);
    // an object too big for any packet (65535 strips) is drawn into no shadow
    idx[0] = 0;
    CHECK(sp::roomMask(0x1u, idx, 65535) == 0x0u);
    // bits past the 10 blockers the game has are left as they are (psObjectCull never reads them)
    CHECK(sp::roomMask(0x400u, idx, 0) == 0x400u);
}

// Damage numbers over the monsters follow the DAMAGE NUMBERS option in training mode too: training never turns them on or off by
// itself (Yan Moura's upstream 1e09c5a7; the training damage panel is a separate option)
TEST(training_damage_numbers_follow_the_option)
{
    using wotm_training::damageNumbersShown;
    for (const bool training : {false, true})
    {
        CHECK(damageNumbersShown(training, true) == true);
        CHECK(damageNumbersShown(training, false) == false);
    }
}

// An online PC whose WOTM_MATCH stage is not in its mods/ can never play that fight: it refuses itself before joining, with a line that
// names the stage. Offline (no WOTM_NET), or with the stage found, nothing is refused
TEST(matchstage_an_online_pc_without_the_stage_refuses_itself)
{
    namespace ms = wotm::matchstage;
    using L = ms::Lookup;
    CHECK(ms::onlineRefusal(true, L::Found, "t1", false).empty());
    CHECK(ms::onlineRefusal(false, L::NotFound, "t1", false).empty());
    CHECK(ms::onlineRefusal(false, L::BaseNotStage, "t1", false).empty());
    const std::string map = ms::onlineRefusal(true, L::NotFound, "t1", false);
    CHECK(map == "This match is on the map \"t1\", which is not in your mods folder: you can't join it");
    const std::string custom = ms::onlineRefusal(true, L::NotFound, "bridge", true);
    CHECK(custom == "This match is on the custom stage \"bridge\", which is not in your mods folder: you can't join it");
    const std::string base = ms::onlineRefusal(true, L::BaseNotStage, "t1", false);
    CHECK(base == "This match is on the map \"t1\", whose base in your mods folder is not a stage: you can't join it");
}

// The network is on only with both WOTM_NET and WOTM_FIXEDSTEP set (without the fixed step wotm_sync.inc turns it off), so only then
// can a missing stage be a refusal
TEST(matchstage_the_network_is_on_with_an_address_and_the_fixed_step)
{
    namespace ms = wotm::matchstage;
    CHECK(ms::networkOn("127.0.0.1:7811", "1"));
    CHECK(!ms::networkOn("127.0.0.1:7811", nullptr) && !ms::networkOn("127.0.0.1:7811", ""));
    CHECK(!ms::networkOn(nullptr, "1") && !ms::networkOn("", "1"));
}
