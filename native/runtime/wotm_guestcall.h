// Call to game code from inside a hook of ours (ra = 0): finishes the call that came back midway.
// The generated code checks the scheduler on every call and loop head; in ps2EntryRunner.exe, with an event pending (vblank,
// interrupt) the function returns at once, with pc at the resume point, expecting the scheduler loop to continue it (lookupFunction(pc)).
// A hook that restored the context right after lost the rest of the function (viewSetFov of the co-op's rebuilt screen left the
// frustum planes half done: the monster and pieces of the level were cut off). Here the scheduler's same dispatch continues until pc reaches ra 0.
// Only for functions that don't wait for frames (those go as a tail: NATIVO.md, "host hooks end with pc = $ra").
#pragma once
#include <cstdint>
#include <cstdio>

// until: the call's ra (0 in the helpers that call with ra 0; the caller's ra in a hook that swaps state during the call of the
// original and undoes it afterwards, so the swap holds to the end even with the function paused midway)
inline void wotmFinishGuestCall(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t until = 0u)
{
    for (uint32_t n = 0; ctx->pc != until; ++n)
    {
        const PS2Runtime::RecompiledFunction f = n < 1000000u ? runtime->lookupFunction(ctx->pc) : nullptr;
        if (!f)
        {
            std::fprintf(stderr, "[guest] hook call stopped at pc %x (%u resumes)\n", ctx->pc, n);
            return;
        }
        f(rdram, ctx, runtime);
    }
}
