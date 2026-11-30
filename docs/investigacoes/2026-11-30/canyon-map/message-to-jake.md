# Draft message for Jake (Lane sends it; nobody posts it as Lane)

Hey Jake, quick one about maps. I had a worker design an original custom stage, a long box canyon with a base at each end, a central
mesa that splits the valley into two lanes, ledges up the walls and boulder cover (name picked: Ironmaw Canyon). It is all our own
layout and terrain, built on CANYON1's own pieces at runtime, nothing copied from any other game.

It turned out to need more than the stage.json editor can do (new ground, our own spawn points and CPU routes), so it is written in
upstream's level-patch format and checked with tools/lvl.py patch against the real CANYON1 image. The loader for that format is your
B0.3, so none of it runs in the game yet and I did not touch your loader or creator code.

What we would need from the loader when you get to it:
1. Read levels/<ID>.json (clear, objects with delete, props) as upstream's loader does.
2. A custom stage entry on a base stage that reads its own SPT, PUP and AIP, with a name and a selection slot (and the
   stages/<id>/stage.json name collision settled between your schema and upstream's).
3. The terrain prop built on each player's machine from a recipe (heightmap + numbers), since its .NGP is derived from the disc.

Everything is in docs/investigacoes/2026-11-30/canyon-map/ on wip/browser (README, plan picture, data, generator and tests). If it
helps, we can coordinate: you take the loader, we keep authoring maps against it and send you test stages, or we help with the
spike. No pressure on timing, your call on the approach. Happy to hop on a call.
