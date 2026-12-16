// ABOUTME: The Mecha's turret camera (MODS.md, "Mecha"): a player's laser is aimed with the sticks, and their view moves above the
// ABOUTME: cannon looking along the aim, with a reticle. Included by wotm_overrides.cpp after wotm_orbit.inc; the rules are wotm_mecha.hpp's.
//
// Ported from Yan Moura's (upstream yanm1103). While a player's Mecha is in its special's state (StateUltraTazer, from the charge to the
// shut down) the aim comes only from that player's input, so every PC aims it alike: both analog sticks (GamePad 0x0C..0x13, which
// then reach the game and the orbit zeroed, so the Mecha stands still) with the sensitivity and invert that travel in the player's
// per-frame input (orbit::camSettingsFor). The aim, the camera's weight and the gun's radius are in the "custom: mechas" rollback
// piece. The beam goes from the camera's eye along the aim (wotm_custom.inc, mechaLaser), so the screen's center is where it lands.
namespace
{
    namespace mechacam
    {
        namespace mc = wotm::mecha;
        using wotm_custom::g_mechas;

        // The slot of Mecha `m` already set up (wotm_custom::mechaSlot), or -1
        int mechaOf(uint8_t *rdram, uint32_t m)
        {
            for (int i = 0; i < mc::kMaxMechas; ++i)
                if (m && g_mechas[i].m == m && wotm_custom::isMecha(rdram, m))
                    return i;
            return -1;
        }
        // A player's Mecha (not a CPU in a player's seat) in its special's state; `player` gets its seat (0..3)
        bool laserAiming(uint8_t *rdram, uint32_t m, int &player)
        {
            return FAST_READ32(m + wotm_custom::kCurState) == m + wotm_custom::kTazer && FAST_READ32(m + wotm_custom::kPlayerNum) != 2u &&
                   isPlayerMonster(rdram, m, &player) && player >= 0 && player < 4;
        }

        // On entry to PadFlags::interpretInputs (pf = PadFlags, gp = its GamePad): a player's Mecha in the laser turns its aim with both
        // sticks, which reach the game zeroed
        void input(uint8_t *rdram, uint32_t pf, uint32_t gp)
        {
            if (pf < 0x1000u || pf + orbit::kPfOwner + 4u > PS2_RAM_SIZE || gp < 0x1000u || gp + 0x14u > PS2_RAM_SIZE)
                return;
            const uint32_t m = FAST_READ32(pf + orbit::kPfOwner) & 0x1FFFFFFFu;
            const int i = mechaOf(rdram, m);
            int player = -1;
            if (i < 0 || !laserAiming(rdram, m, player))
                return;
            mc::Mecha &s = g_mechas[i];
            if (!s.aiming)   // from where the player's game camera looks, or the body's heading without one
            {
                const uint32_t view = FAST_READ32(m + orbit::kMonCameraView);
                const uint32_t cs = view < 4u ? FAST_READ32(orbit::kCameras + orbit::kCamStride * view + orbit::kCamCs) & 0x1FFFFFFFu : 0u;
                float fwd[3] = {0.f, 1.f, 0.f};
                if (cs >= 0x1000u && cs + 0x40u <= PS2_RAM_SIZE)
                    std::memcpy(fwd, rdram + cs + 0x30, 12);
                else if (const uint32_t mcs = FAST_READ32(m + orbit::kMonCs) & 0x1FFFFFFFu; mcs >= 0x1000u)
                {
                    float h;
                    std::memcpy(&h, rdram + mcs + wotm_custom::kHeading, 4);
                    fwd[0] = wotm::detmath::sinf(h);
                    fwd[1] = wotm::detmath::cosf(h);
                }
                mc::aimStart(s, fwd);
                std::fprintf(stderr, "[custom] Mecha: turret camera (player %d, aim %.0f degrees, %.0f down)\n", player + 1, s.aimHead * 57.3f,
                             -s.aimPitch * 57.3f);
            }
            const uint8_t *b = rdram + gp;   // read only: the sticks are zeroed through guestmem below
            float lx, ly, rx, ry;
            mc::stickAxis((float(b[0xD]) - float(b[0xC])) / 255.f, (float(b[0xE]) - float(b[0xF])) / 255.f, lx, ly);
            mc::stickAxis((float(b[0x11]) - float(b[0x10])) / 255.f, (float(b[0x12]) - float(b[0x13])) / 255.f, rx, ry);
            wotm::guestmem::fill(rdram, gp + 0xC, 0, 8);
            float sx = std::fmin(1.f, std::fmax(-1.f, lx + rx)), sy = std::fmin(1.f, std::fmax(-1.f, ly + ry));
            if (wotm_custom::mechaTest())   // no controller: the aim sweeps by itself, from the Mecha's own frame count
            {
                sx = 0.7f * wotm::detmath::sinf(float(s.tick % 100000u) * 0.02f);
                sy = 0.4f * wotm::detmath::sinf(float(s.tick % 100000u) * 0.013f);
            }
            const wotm::camsettings::Settings cam = orbit::camSettingsFor(player);
            const float sens = wotm::orbitturn::sensitivity(cam), vsens = wotm::orbitturn::verticalSensitivity(cam);
            mc::aimStick(s, sx, sy, sens, vsens);
            // the mouse (wotm_mouse.hpp), as the orbit camera takes it: with the fixed step the player's own motion on this frame, from their
            // input (recorded, replayed and sent over the network); without it, the keyboard player's live motion. The orbit leaves it alone
            // while the Mecha aims (wotm_custom::mechaAiming)
            float mx = 0.f, my = 0.f;
            const bool kb = player == wotm::mouse::g_kbPlayer.load(std::memory_order_relaxed);
            if (kb && FAST_READ32(wotm::sym::isPaused) == 0u)
                wotm::mouse::want();
            if (wotm_sync::g_fixedStep)
            {
                const wotm_net::PadState p = wotm_sync::inputFor(player, wotm_sync::g_index);
                mx = p.mouseX;
                my = p.mouseY;
            }
            else if (kb)
                wotm::mouse::take(mx, my);
            mc::aimMouse(s, mx, my, sens, vsens);
        }

        // After Cameras::Update (and the orbit): each Mecha's turret camera, blended with the game's pose by its weight, into the
        // player's view; the reticle each view shows (wotm_present.inc draws the one on screen)
        void camera(uint8_t *rdram)
        {
            float reticle[4] = {};
            for (int i = 0; i < mc::kMaxMechas; ++i)
            {
                mc::Mecha &s = g_mechas[i];
                const uint32_t m = s.m;
                if (!m || !wotm_custom::isMecha(rdram, m))
                    continue;
                const uint32_t view = FAST_READ32(m + orbit::kMonCameraView), mcs = FAST_READ32(m + orbit::kMonCs) & 0x1FFFFFFFu;
                const uint32_t c = orbit::kCameras + orbit::kCamStride * view;
                const uint32_t cs = view < 4u ? FAST_READ32(c + orbit::kCamCs) & 0x1FFFFFFFu : 0u;
                const bool ok = cs >= 0x1000u && cs + 0x70u <= PS2_RAM_SIZE && mcs >= 0x1000u;
                mc::camStep(s, s.aiming && ok && (FAST_READ32(c + orbit::kCamMonster) & 0x1FFFFFFFu) == m);
                if (s.camW <= 0.f || !ok)
                    continue;
                float body[3], mouth[3], eye[3];
                std::memcpy(body, rdram + mcs + wotm_custom::kTrans, 12);
                std::memcpy(mouth, rdram + m + wotm_custom::kLocMuzzle, 12);
                mc::gunRadius(s, body, mouth);
                mc::laserEye(s, body, mouth, eye);
                const float w = mc::camWeight(s);
                reticle[view] = std::fmax(reticle[view], mc::reticle(s));
                // the game's pose (its forward row and position) toward the turret's by the weight
                float gf[3], gp[3];
                std::memcpy(gf, rdram + cs + 0x30, 12);
                std::memcpy(gp, rdram + cs + 0x10, 12);
                const float gHead = wotm::detmath::atan2f(gf[0], gf[1]), gPitch = wotm::detmath::atan2f(gf[2], std::sqrt(gf[0] * gf[0] + gf[1] * gf[1]));
                float dh = s.aimHead - gHead;
                while (dh > mc::kPi)
                    dh -= 2.f * mc::kPi;
                while (dh < -mc::kPi)
                    dh += 2.f * mc::kPi;
                WotmFreeCamPose p;
                p.heading = gHead + dh * w;
                p.pitch = gPitch + (s.aimPitch - gPitch) * w;
                for (int k = 0; k < 3; ++k)
                    p.pos[k] = gp[k] + (eye[k] - gp[k]) * w;
                float ax[3][3];
                wotmFreeCamAxes(p, ax[0], ax[1], ax[2]);
                float row[4];
                wotm::guestmem::copy(rdram, cs + 0x10, p.pos, 12);
                for (int r = 0; r < 3; ++r)
                {
                    row[0] = ax[r][0], row[1] = ax[r][1], row[2] = ax[r][2], row[3] = 0.f;
                    wotm::guestmem::copy(rdram, cs + 0x20 + 0x10 * r, row, 16);
                }
                const float rot[3] = {p.pitch, 0.f, p.heading};   // rot (RPH): the game camera starts from here when the turret's lets go
                wotm::guestmem::copy(rdram, cs + 0x60, rot, 12);
            }
            for (int v = 0; v < 4; ++v)
                g_wotmMechaReticle[v].store(reticle[v], std::memory_order_relaxed);
        }
    }
}
