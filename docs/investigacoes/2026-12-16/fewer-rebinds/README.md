# Fewer rebinds around raylib's batch flushes (2026-12-15 and 16)

The question (from the 16-seat profile, PR #463, `docs/investigacoes/2026-12-14/w16-profile/README.md`): a 16-seat redraw binds about 870 programs
and 840 vertex arrays for about 530 draws. Where do the extra binds come from, and can the presentation drop them?

## Method

The same 16-seat offline fight as the profile: `--match 3,1,2,4,5,7,8,10,11,3,1,2,4,5,7,8,9 --step 2`, `WOTM_PLAYERS=16`,
`WOTM_LOCALPLAYER=1`, `WOTM_AIVSAI=1`; wip/browser 3db52c31 against it with the change, both built with wasm names. GL calls per redraw
with `drawbench.mjs --gl-calls-all` (counts only), drawing checked with `WOTM_MESHCHECK=60 WOTM_MSAA=0` and a screenshot, timing with
`heavy-run --exclusive`, 6 rounds a build, alternating.

## Cause

raylib's `rlDrawRenderBatch` ends with `glBindVertexArray(0)` and `glUseProgram(0)` outside its `vertexCounter > 0` check
(rlgl.h, after the draw loop): a flush of an empty batch still unbinds the program and the vertex array, and Emscripten's
`glBindVertexArray` asks `getParameter(ELEMENT_ARRAY_BUFFER_BINDING)` on each. `rlSetBlendMode` flushes the batch on every blend
change, and `Scene::drawList` changes the blend between items, so inside a `VtxStream` flush each queued blend change unbound
everything and the next draw (a GPU mesh draw or the stream's own) bound its program, vertex array, unit and texture again. About 460
of these empty flushes a redraw on the phone profile.

The call-site sampling in Chrome credited these binds to `rlDrawRenderBatch` but showed far fewer of its uniform calls than binds,
which looked like a wrong frame name; reading the function settled it.

## Change

- Inside a `VtxStream` flush, a blend goes straight to GL (`VtxStream::blend`, `glBlendFunc`/`glBlendEquation` or their `Separate`
  forms through glad) and rlgl is told the last one when the flush ends (`rlBlend`: rlgl sets it again or finds it already set).
  Outside a flush, blends go through rlgl as before.
- Blend and depth-mask changes in the queue keep the draws' bindings (`gpumesh::FlushBindings`, test-first): the next GPU mesh draw is
  not `fresh` and the stream's next draw does not bind its program again. Every other queued change (the alpha-test uniform, a
  texture's wrap) still makes them bind again.

Presentation only: the simulation id is unchanged (wl-aecc73e08df2dbca with and without it).

## Tried first: keep the bindings across blend changes that still went through rlgl

The first version only marked blend and depth-mask changes as keeping the bindings. The mesh check caught it: median 12325 GPU-only
pixels a view (base: 0), the sea and the HUD's bars missing in the screenshots, because each blend change still unbound the program
and the vertex array (the cause above).

## Results

GL calls per redraw, phone profile:

| | base | change |
|---|---|---|
| `useProgram` | 892 | 300 |
| `bindVertexArray` | 857 | 266 |
| `getParameter` (synchronous) | 516 | 211 |
| `bindTexture` | 542 | 313 |
| `activeTexture` | 348 | 63 |
| `disable` (culling) | 336 | 58 |

About 2280 fewer calls a redraw, of about 5600.

Drawing: the mesh check (75 views each) gives a median of 0 GPU-only pixels a view on both builds; the screenshots match.

Work per redraw, median of 6 rounds:

| | base | change |
|---|---|---|
| phone profile (Chrome, 4x) | 6.06 ms | 5.23 ms |
| Firefox, first run | 2.07 ms | 1.87 ms |
| Firefox, second run | 2.03 ms | 1.74 ms |

On the phone profile every round of the change (4.93 to 5.42 ms) was under every round of the base (5.67 to 6.10 ms). In Firefox's
first run 3 rounds of the change and 1 of the base redrew fewer than 120 times a second (53 to 87), which raises the work per redraw
of a round; the second run, to see whether that follows the build, had every round of the change at 120 (1.72 to 1.75 ms) and one
round of the base at 38, the others 1.99 to 2.04 ms. The dips don't follow the build.

## What's left

- The remaining 211 `getParameter` a redraw: raylib's own vertex array binds through Emscripten's `-sFULL_ES3` glue (on hold for a
  sim-id-changing release).
- The alpha-test uniform (`setAlphaRef`) and texture-wrap changes still end a run of mesh draws: `SetShaderValue` binds the alpha
  shader's program and `rlTextureParameters` binds the texture.
