# raylib's audio device opens when something needs it (2026-12-07)

Leftover of `docs/investigacoes/2026-12-03/sound-state/README.md`: with the worklet playing the sound, raylib's audio device was still
opened at startup (the narrator needs it), and in the browser that is a ScriptProcessorNode that nothing plays: the console warning of the
deprecated API and a callback on the main thread every 21 ms.

## What changed

- The PS2Recomp seam skips `InitAudioDevice` in the browser when the worklet can run (`wotmWebAudioWorkletUsable`, on the main thread).
- `ensureAudioDevice` (`native/wotm_snd.hpp`, a `lazydevice::Lazy`: opened once, a failed open is not retried) opens it on the main thread
  the first time the narrator plays an MP3 or the engine falls back to raylib's stream (the worklet failed, or the context is not 48 kHz).
  `WOTM_MUTE` mutes it when it opens. The unit test is `lazy_device_opens_on_first_use_once`.

## Measured (headless, muted, `tools/browser_mp_test/audio_glitches.mjs`, before = the build with the device at startup, interleaved A B)

| | before | after |
|---|---|---|
| Chrome, nothing blocked, 3 runs of 30 s: main thread in raylib's audio callback | 0.57, 0.50, 0.56 ms per second (23 callbacks per second) | 0.00 (no callback) |
| Chrome, main thread blocked 30 ms every 250 ms | 0.53, 0.52, 0.52 ms per second | 0.00 |
| worklet dropouts, both cases | 0 | 0 |
| Firefox: raylib's device at startup | "AUDIO: Device initialized successfully" in the log | not in the log |
| worklet broken on purpose (`--break-worklet`), Chrome | | the fallback line, then "Device initialized", then raylib mixes the engine (16 ms per second on the main thread, the cost of mixing there) |
| the same in Firefox | | the fallback line, then "Device initialized"; the context stays suspended (no user gesture in a headless Firefox), as before |

The saving is small, about 0.5 ms of every second on this Mac (0.05 %), and the deprecated API no longer shows in the console. Firefox
headless starts every AudioContext suspended (no gesture), so its audio cannot be measured here: only that the device is not opened.
The worklet's own dropout counts were 0 in every run of both builds, so no regression there.
