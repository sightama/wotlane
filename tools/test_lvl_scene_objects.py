# ABOUTME: Tests lvl.py's count of the game's scene objects a level patch takes (one per pickup), its estimate per stage and the
# ABOUTME: warning (the same words as the game's) when a fight would have too few left.
"""Test: the game's 1024 scene objects (_cs) and a level patch in lvl.py: the pickups a patch adds (one scene object each at load,
LevelPickups::createPickup), the log line that counts them, the estimate of what a fight has left and the warning when too few remain.

Needs the game disc (configured in the level editor). Reads only; writes nothing.
Run: python tools/test_lvl_scene_objects.py
"""
import contextlib
import io
import json
import os
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "level_editor"))
import editor   # noqa: E402
import lvl      # noqa: E402


def fresh(disc, name="CENTRAL"):
    return lvl.LevelPatch(lvl.Stage(name, disc), False)


def entry(o, **kw):
    return dict({"handle": "0x%X" % o["handle"], "from": [round(x, 1) for x in o["pos"]]}, **kw)


def pickups_line(lp):
    return [x for x in lp.log if x.startswith("pickups:")]


def check_counts(disc):
    lp = fresh(disc)
    objs = lp.st.objects()
    listed = [o for o in objs if o["kind"] == "pickup"]
    assert lp.pickups() == len(listed) == 115, (lp.pickups(), len(listed))
    print("ok    CENTRAL holds 115 pickups, as lvl.py objects lists them")

    car = next(o for o in listed if o["handle"] and lp.st.ident(o["node"]) - lvl.PICKUP_BASE in lvl.CAR_TYPES)
    copies = [{"pos": [car["pos"][0] + 40 * k, car["pos"][1], car["pos"][2]]} for k in range(1, 4)]
    patch = {"objects": [entry(car, copies=copies)]}
    lp.apply(patch)
    assert not pickups_line(lp), lp.log   # logged once, after every section
    lp.log_pickups(patch)
    assert not lp.stats["skipped"], lp.log
    assert lp.pickups() == 118, lp.pickups()
    assert pickups_line(lp) == ["pickups: 115 before the patch, 118 after (each takes one of the game's 1024 scene objects at load)"], lp.log
    print("ok    three copies of a car add three pickups, and the log says so")

    lp = fresh(disc)
    patch = {"objects": [entry(car, delete=True)]}
    lp.apply(patch)
    lp.log_pickups(patch)
    assert lp.pickups() == 114 and pickups_line(lp) == [
        "pickups: 115 before the patch, 114 after (each takes one of the game's 1024 scene objects at load)"], lp.log
    print("ok    a deleted car gives its pickup back")
    lp = fresh(disc)
    lp.log_pickups({"walls": "off"})
    assert not pickups_line(lp), lp.log
    print("ok    a patch without objects logs no pickups line")

    lp = fresh(disc)
    b = next(o for o in objs if o["kind"] == "destr" and o["handle"] and not o["nested"] and lp.weights([o["handle"]])[o["handle"]][2] == 0)
    lp.apply({"objects": [entry(b, copies=[{"pos": [b["pos"][0] + 900, b["pos"][1], b["pos"][2]]}])]})
    assert not lp.stats["skipped"] and lp.pickups() == 115, (lp.pickups(), lp.log)
    print("ok    a copied building with no pickup on it adds none (its debris comes during the fight)")


STOCK_FIGHT_STAGES = {"CENTRAL", "VEGAS", "CANYON2", "METRO", "AIRPORT", "3-MILE", "SANFRAN", "ISLAND", "TOKYO", "UFO", "CAPITOL",
                      "CANYON1", "MINISF", "VOLCANO", "TOKYODM"}


def check_warning():
    """The same cases and words as native/tests levelpatch_scene_object_warning."""
    assert lvl.cs_fight_reserve(700, 587) == 600 and lvl.cs_fight_reserve(581, 516) == 550
    assert lvl.cs_fight_reserve(837, 3) == 50 and lvl.cs_fight_reserve(600, 590) == 600 and lvl.cs_fight_reserve(600, 600) == 600
    print("ok    a stage's reserve: its peak rounded up to 50, never past what the stock stage leaves free")
    assert set(lvl.STAGE_SCENE) == STOCK_FIGHT_STAGES, sorted(lvl.STAGE_SCENE)
    assert lvl.STAGE_SCENE["CENTRAL"] == (689, 587), lvl.STAGE_SCENE["CENTRAL"]
    print("ok    native/wotm_scene_objects.hpp: a row for each of the 15 stock fight stages")
    for stage, (free, _) in lvl.STAGE_SCENE.items():
        assert lvl.cs_room_warning(stage, "m", free, 16, 0, 0) is None, stage
    assert lvl.cs_room_warning("CENTRAL", "m", 600, 30, 0, 89) is None
    print("ok    every stock stage, as measured, is silent with 16 monsters")

    w = lvl.cs_room_warning("CENTRAL", "m", 550, 16, 0, 40)
    assert w == ("CENTRAL (m): with its 16 monsters this map leaves 550 of the game's 1024 scene objects for the fight, and a fight on "
                 "CENTRAL takes up to 600 for debris, thrown cars, weapons and pickups. The patch adds 40 pickups (cars, tanks, "
                 "crates...), one scene object each: remove about 50 of them."), w
    w = lvl.cs_room_warning("VEGAS", "m", 490, 16, 0, 0)
    assert w == ("VEGAS (m): with its 16 monsters this map leaves 490 of the game's 1024 scene objects for the fight, and a fight on "
                 "VEGAS takes up to 500 for debris, thrown cars, weapons and pickups. The patch adds no pickup: remove about 10 "
                 "objects that move or break."), w
    w = lvl.cs_room_warning("CENTRAL", "m", -100, 30, 0, 682)
    assert w == ("CENTRAL (m): with its 30 monsters this map leaves none of the game's 1024 scene objects for the fight, and a fight "
                 "on CENTRAL takes up to 600 for debris, thrown cars, weapons and pickups. The patch adds 682 pickups (cars, tanks, "
                 "crates...), one scene object each: remove about 700 of them."), w
    print("ok    the warning names the map, its monsters, what is left, what a fight on that stage takes and what to remove")

    w = lvl.cs_room_warning("CENTRAL", "bigmap_dense", 0, 30, 2, 682)
    assert w == ("CENTRAL (bigmap_dense): 2 of its 30 monsters got none of the game's 1024 scene objects, so they are not drawn and "
                 "nothing hits them. 0 are left for the fight, and a fight on CENTRAL takes up to 600 for debris, thrown cars, weapons "
                 "and pickups. The patch adds 682 pickups (cars, tanks, crates...), one scene object each: remove about 616 of them."), w
    w = lvl.cs_room_warning("CENTRAL", "m", 0, 30, 1, 5)
    assert w == ("CENTRAL (m): 1 of its 30 monsters got none of the game's 1024 scene objects, so it is not drawn and nothing hits it. "
                 "0 are left for the fight, and a fight on CENTRAL takes up to 600 for debris, thrown cars, weapons and pickups. The "
                 "patch adds 5 pickups (cars, tanks, crates...), one scene object each: remove about 608 of them."), w
    print("ok    monsters with none: the harder line first, each counted at %.1f" % lvl.CS_PER_MONSTER)

    assert lvl.cs_room_warning("MYSTAGE", "m", 3, 30, 0, 900) is None and lvl.cs_room_warning("MYSTAGE", "m", -10, 30, 0, 100) is None
    w = lvl.cs_room_warning("MYSTAGE", "m", 0, 30, 1, 900)
    assert w == ("MYSTAGE (m): 1 of its 30 monsters got none of the game's 1024 scene objects, so it is not drawn and nothing hits it. "
                 "The patch adds 900 pickups (cars, tanks, crates...), one scene object each: remove about 8 of them."), w
    print("ok    a stage with no measurement: only monsters with none are named")


def check_estimate(disc):
    lp = fresh(disc)
    est = lp.cs_free_estimate(16)
    assert est == lvl.STAGE_SCENE["CENTRAL"][0], est
    assert lvl.LevelPatch(lvl.Stage("CENTRAL", disc), False).cs_free_estimate(30) == est - 107   # 14 more monsters at 7.6, rounded up
    car = next(o for o in lp.st.objects() if o["kind"] == "pickup" and o["handle"] and lp.st.ident(o["node"]) - lvl.PICKUP_BASE in lvl.CAR_TYPES)
    lp.apply({"objects": [entry(car, copies=[{"pos": [car["pos"][0] + 40, car["pos"][1], car["pos"][2]]}])]})
    assert lp.cs_free_estimate(16) == est - 1, lp.cs_free_estimate(16)
    print("ok    the estimate: the stock stage's room at the first fight frame, less each pickup added and %.1f per monster past 16"
          % lvl.CS_PER_MONSTER)


def check_patch_command(disc):
    """lvl.py patch: an error line with the warning for the dense big map (30 monsters, a big-map patch), none for a small patch."""
    dense = os.path.join(os.path.dirname(HERE), "mods", "_bigmap_dense", "levels", "CENTRAL.json")
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        status = lvl.cmd_patch(disc, "CENTRAL", dense)
    errors = [x for x in out.getvalue().splitlines() if x.startswith("error: ")]
    assert status == 1 and len(errors) == 1 and errors[0].startswith(
        "error: CENTRAL (_bigmap_dense): with its 30 monsters this map leaves none of the game's 1024 scene objects") and errors[0].endswith(
        " (lvl.py's estimate for 30 monsters, from the stock stage's measured room; the game logs its own count at the fight's first frame)"), \
        out.getvalue()[-2000:]
    print("ok    lvl.py patch: the dense big map gets one error line and exit status 1")
    with tempfile.TemporaryDirectory() as tmp:
        small = os.path.join(tmp, "levels", "CENTRAL.json")
        os.makedirs(os.path.dirname(small))
        lp = fresh(disc)
        car = next(o for o in lp.st.objects() if o["kind"] == "pickup" and o["handle"] and lp.st.ident(o["node"]) - lvl.PICKUP_BASE in lvl.CAR_TYPES)
        with open(small, "w", encoding="utf-8") as f:
            json.dump({"objects": [entry(car, copies=[{"pos": [car["pos"][0] + 40, car["pos"][1], car["pos"][2]]}])]}, f)
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            status = lvl.cmd_patch(disc, "CENTRAL", small)
        assert status == 0 and "error: " not in out.getvalue(), out.getvalue()[-2000:]
    print("ok    lvl.py patch: one more car leaves room, no error")


def main():
    disc = editor.load_config()["disc"]
    check_counts(disc)
    check_warning()
    check_estimate(disc)
    check_patch_command(disc)


if __name__ == "__main__":
    main()
