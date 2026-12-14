# Synchronous GL queries on the page: how many per redraw, who asks, and the first fix (2026-12-10 to 13)

The question: `GlTarget::current` (`native/wotm_gpupass.hpp`) reads the bound framebuffer and the viewport with `glGetIntegerv`, a
synchronous WebGL query, and a synchronous query can stall the GPU pipeline on phones. Should it cache that state instead? Counted every
synchronous WebGL call per redraw on the phone profile, found who makes them, and removed the biggest share.

## Method

- Same setup as `2026-12-08/phone-draw`: the installed Chrome, headless and muted, on the M1 Max (ANGLE Metal); a phone held sideways
  (844 x 390, DPR 3, touch, `isMobile`) with the page's main thread slowed 4x; an offline AI vs AI fight with 8 monsters at 30 Hz
  (`WOTM_MATCH=3,1,2,4,5,7,8,9,1`, `WOTM_FIXEDSTEP=2`), seed 7, 20 s warm-up and 30 s measured, builds alternating over 3 rounds under
  `heavy-run --exclusive`.
- `drawbench.mjs --gl-calls` (new, `lib/glcalls.mjs`): wraps WebGL2's synchronous methods (`getParameter`, `getError`, `readPixels`,
  `getBufferSubData`, `clientWaitSync`, `getQueryParameter`, ...) before the page loads, counts calls, time inside them and, for
  `getParameter`, the parameter asked; one call in 50 records its caller from the stack (a page built with wasm names). It prints the
  queries per redraw over the measured window. The wrapper's own cost is in its times, so its run is for counts, not timing.
- "Before" is the branch base (`runtime/web_dist_gl0`), "after" this branch (`runtime/web_dist_gl1`). Same sim id (the change is in
  `native/wotm_glad_web.cpp`, a presentation file).

## What asks (before)

Phone profile, 8 monsters, per redraw:

| `getParameter` of | calls | from |
|---|---|---|
| `ELEMENT_ARRAY_BUFFER_BINDING` | 1221.4 | Emscripten's `glBindVertexArray` (below): the native layer's binds (`meshDraw`, `drawList`, the GPU particles) and raylib's (`rlDrawRenderBatch`) |
| `VIEWPORT` | 2.0 | `GlTarget::current` |
| `FRAMEBUFFER_BINDING` | 2.0 | `GlTarget::current` |

1225.4 `getParameter` calls per redraw, 1151 us inside them (wrapper included). No other synchronous call was made during the fight.

`GlTarget::current` costs 4 queries per redraw: caching it saves nothing measurable, so it stays as it is. The cost is in Emscripten.
The page links with `-sFULL_ES3` (`tools/runtime_patch/wotm-runtime.patch`), which emulates GLES3's client-side vertex and index arrays.
To know whether an index draw reads a client-side array, its `glBindVertexArray` asks WebGL for the bound index buffer on every bind:

```js
_glBindVertexArray = vao => { GLctx.bindVertexArray(GL.vaos[vao]); var ibo = GLctx.getParameter(34965);
                              GLctx.currentElementArrayBufferBinding = ibo ? ibo.name | 0 : 0 }
```

## The fix

The native layer draws arrays only: none of its vertex arrays (VtxStream's, the mesh arenas', the GPU particles' and flares') has an
index buffer (no `GL_ELEMENT_ARRAY_BUFFER`, `glDrawElements` or index upload anywhere in `native/`). So its binds set the tracked index
binding to 0 themselves, through a small `EM_JS` function in `native/wotm_glad_web.cpp` that `glad_glBindVertexArray` points at.
Binding array 0 still goes through Emscripten's function (raylib may have bound an index buffer to the default array), and raylib's own
binds still ask, so its indexed draws read the right binding.

## Results

Query counts (`--gl-calls`, 1 round each):

| per redraw | before | after |
|---|---|---|
| `getParameter` calls | 1225.4 | 680.2 |
| of them `ELEMENT_ARRAY_BUFFER_BINDING` | 1221.4 | 676.2 |
| time inside (wrapper included) | 1151 us | 845 us |

The 676 left come from raylib's batch: `rlDrawRenderBatch` binds its array to upload the vertices and again to draw them, with array 0
after each, so 4 queries per flush that has vertices (about 169 flushes per redraw here).

Timing, 3 rounds each, medians (main-thread work per redraw; GPU time from the game's timer query):

| | before | after |
|---|---|---|
| phone profile, 8 monsters: work per redraw | 10.01 ms | 9.35 ms (-6.6%) |
| phone profile, 8 monsters: one drawn view | 7.91 ms | 7.46 ms |
| phone profile, 8 monsters: GPU per redraw | 2.82 ms | 2.80 ms |
| desktop, 8 monsters: work per redraw | 2.10 ms | 2.09 ms |

The phone rounds are noisy (before 9.95 to 10.42 ms, after 8.93 to 10.86 ms); the drop (0.66 ms) is twice
the time the wrapper measured inside the queries removed (0.31 ms), well within that noise.
At desktop speed the queries cost nothing measurable.

Other browsers (after, `WOTM_MESHCHECK=60`, `WOTM_MSAA=0`, phone context, 60 s; the page's WebGL warnings collected from its console):

| | views | GPU-only pixels over 8 levels per view: median | worst | WebGL warnings |
|---|---|---|---|---|
| WebKit | 72 | 5 | 329 | 1: `non-portable extension enabled: WEBGL_polygon_mode` (Emscripten turns on every extension WebGL offers) |
| Firefox | 75 | 3 | 3420 (view 36, where the CPU pass against the CPU pass before it already differs by 2022) | 4, the first `WEBGL_debug_renderer_info is deprecated` from the page's `diag.js` |

In line with the same check on #416, before this change (WebKit median 6, worst 519; Firefox median 5, worst 2573).

## What's left

The other 676 queries per redraw go away only by linking without `-sFULL_ES3`: then Emscripten's bind asks nothing. That changes the
link flags, so the sim id, and raylib's draws that use client-side arrays have to be checked on Chrome, Firefox and WebKit first. It is
its own change, shipped with the next release that changes the sim id anyway.
