// ABOUTME: Deterministic float sinf/cosf/atanf/atan2f for native code whose results reach the game (the orbit camera writes its pose
// ABOUTME: into guest RAM): the same bits on every compiler and CPU, unlike the system libm (Microsoft's and Apple's differ).
#pragma once

// Defined in wotm_detmath.cpp, compiled on its own with the strict float rules: as inline functions, a caller built with fast math
// (ps2_runtime.cpp includes wotm_freecam.h) could hand the linker a contracted copy that every other caller would then share.
// sinf/cosf equal the retail game's values bit for bit (wotm_trig_goldens.hpp); all four stay within 1 ulp of the exact result.
namespace wotm::detmath
{
    float sinf(float x);
    float cosf(float x);
    float atanf(float x);
    float atan2f(float y, float x);
    // Double versions (newlib's double fdlibm: s_sin.c, s_cos.c, k_sin.c, k_cos.c, e_rem_pio2.c, s_atan.c, e_atan2.c), within 1 ulp
    // of the exact result. sin/cos reduce |x| up to 2^19 * pi/2 the way fdlibm does; a larger x is first taken modulo 2 pi (exact).
    double sin(double x);
    double cos(double x);
    double atan(double x);
    double atan2(double y, double x);
}
