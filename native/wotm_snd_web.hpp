// ABOUTME: The browser's output for the native sound engine: the game thread writes the mixed frames into a ring in the wasm memory and an
// ABOUTME: AudioWorklet (web/snd_worklet.js) plays them, so the browser's main thread never has to fill an audio buffer in time.
// Included at the end of wotm_snd.hpp (emscripten builds with raylib). A browser without AudioWorklet or SharedArrayBuffer gets raylib's
// audio instead (startWorklet returns false).
#pragma once

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#include <emscripten/threading.h>
#endif

namespace wotm::snd::web {

constexpr u32 kRingFrames = 16384;    // 0.34 s; a power of two (the counters wrap at 2^32)
constexpr u32 kPrebufferLocked = 1024;   // frames queued before the worklet starts playing, in an online match: a frame is 800, and every frame of head start is a frame of delay
constexpr u32 kPrebufferFree = 2400;     // offline (50 ms: about what two ScriptProcessor buffers held; the engine's own thread keeps 100 ms queued)
constexpr u32 kAheadFree = 4800;          // offline: what the engine's output thread keeps queued (100 ms); the worklet does not count it as excess
constexpr u32 kHeader = 64;           // where the frames start in the ring (web/snd_worklet.js RING_HEADER)

// Two counters that only go up (frames written by the game thread, frames read by the worklet), a status the page sets (0 starting, 1
// the worklet plays, 2 it could not start), then the frames: stereo s16. The game thread never waits for the worklet and never writes
// over frames it has not read: when the ring is full (a suspended context, a hidden tab) the new frames are dropped, and the worklet
// skips the stale ones when it reads again (snd_worklet.js), so it never reads a frame while it is being written.
struct Ring {
    std::atomic<u32> written{0}, read{0}, status{0};
    u8 pad[kHeader - 3 * sizeof(u32)] = {};
    s16 pcm[kRingFrames * 2] = {};

    void push(const s16 *frames, size_t n) {
        u32 w = written.load(std::memory_order_relaxed);
        n = std::min<size_t>(n, kRingFrames - (w - read.load(std::memory_order_acquire)));   // room only: the rest is dropped
        for (size_t i = 0; i < n; ++i, ++w) {
            pcm[2 * (w & (kRingFrames - 1))] = frames[2 * i];
            pcm[2 * (w & (kRingFrames - 1)) + 1] = frames[2 * i + 1];
        }
        written.store(w, std::memory_order_release);
    }
    bool failed() const { return status.load(std::memory_order_acquire) == 2; }
    // Frames written and not read yet
    size_t queued() const {
        const u32 n = written.load(std::memory_order_acquire) - read.load(std::memory_order_acquire);
        return std::min<size_t>(n, kRingFrames);
    }
};
static_assert(offsetof(Ring, status) == 8, "the page sets the status at ring + 8");
static_assert(offsetof(Ring, pcm) == kHeader, "web/snd_worklet.js reads the frames from RING_HEADER on");
static_assert(std::atomic<u32>::is_always_lock_free, "the worklet reads the counters with Atomics");

#ifdef __EMSCRIPTEN__
// Makes the audio context and the worklet node (both asynchronous: the ring is written meanwhile, and the worklet plays from where it
// finds it). 0 when this browser can't run the worklet on the game's memory. The page's `Module.wotmAudio` collects what the worklet
// reports (web/diag.js reads it): buffers it made, underruns, overruns, the loudness it played, the most frames it had queued.
EM_JS(int, wotm_snd_worklet_start, (int ring, int frames, int prebuffer, int ahead), {
    if (typeof AudioWorkletNode === 'undefined' || typeof SharedArrayBuffer === 'undefined' || !(HEAPU8.buffer instanceof SharedArrayBuffer)) return 0;
    const Context = typeof AudioContext !== 'undefined' ? AudioContext : webkitAudioContext;
    const status = (v) => Atomics.store(HEAP32, (ring + 8) >> 2, v);   // the ring's status word: the game thread reads it
    const ctx = new Context({ sampleRate: 48000, latencyHint: 'interactive' });
    if (ctx.sampleRate !== 48000) {   // the engine mixes at 48 kHz and the worklet does not resample: raylib's audio does
        console.warn('[snd] the audio context runs at', ctx.sampleRate, 'Hz, not 48000: using the fallback');
        ctx.close().catch(() => {});
        return 0;
    }
    const a = Module.wotmAudio = { state: 'loading', ctx, buffers: 0, underruns: 0, overruns: 0, sumSquares: 0, frames: 0, peak: 0, maxQueued: 0 };
    const gain = ctx.createGain();
    gain.connect(ctx.destination);
    a.gain = gain;
    const unlock = () => { if (ctx.state !== 'running' && ctx.state !== 'closed') ctx.resume().catch(() => {}); };   // suspended, or Safari's interrupted
    ctx.onstatechange = () => {
        a.state = ctx.state;
        if (ctx.state === 'running' && a.node) a.node.port.postMessage('resumed');   // the frame count stood still while it was suspended: the worklet cannot tell that what queued is old
    };
    for (const type of ['pointerdown', 'keydown', 'touchend']) document.addEventListener(type, unlock, { passive: true });
    ctx.audioWorklet.addModule(new URL('snd_worklet.js', document.baseURI).href).then(() => {
        const node = new AudioWorkletNode(ctx, 'wotm-sound', {
            numberOfInputs: 0, outputChannelCount: [2],
            processorOptions: { buffer: HEAPU8.buffer, ringPtr: ring, frames, prebuffer, ahead },
        });
        node.port.onmessage = (e) => {
            const m = e.data;
            a.buffers += m.buffers; a.underruns += m.underruns; a.overruns += m.overruns; a.sumSquares += m.sumSquares; a.frames += m.frames;
            a.peak = Math.max(a.peak, m.peak); a.maxQueued = Math.max(a.maxQueued, m.maxQueued);
        };
        node.connect(gain);
        a.node = node;
        a.state = ctx.state;
        status(1);
        unlock();
    }).catch((e) => { a.state = 'failed'; status(2); console.error('[snd] the audio worklet did not start:', e); });
    return 1;
});
EM_JS(void, wotm_snd_worklet_gain, (int milli), { if (Module.wotmAudio && Module.wotmAudio.gain) Module.wotmAudio.gain.gain.value = milli / 1000; });
// the game runs on a worker thread, where there is no AudioContext: both run on the page's main thread
inline void setGain(float g) { emscripten_async_run_in_main_runtime_thread(EM_FUNC_SIG_VI, wotm_snd_worklet_gain, int(g * 1000)); }

inline Ring &ring() { static Ring r; return r; }

inline bool startWorklet(Engine &e) {
    if (!emscripten_sync_run_in_main_runtime_thread(EM_FUNC_SIG_IIIII, wotm_snd_worklet_start, int(reinterpret_cast<size_t>(&ring())), int(kRingFrames),
                                                      int(e.frameLocked() ? kPrebufferLocked : kPrebufferFree), int(e.frameLocked() ? 0 : kAheadFree))) return false;
    e.setSink([](const s16 *frames, size_t n) { ring().push(frames, n); }, [] { return ring().queued(); }, [] { return ring().failed(); },
              [&e] { std::fprintf(stderr, "[snd] the audio worklet did not start: raylib's audio\n"); e.startRaylibOutput(); });
    return true;
}

#endif

}  // namespace wotm::snd::web
