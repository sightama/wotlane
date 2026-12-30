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
    lp.apply({"objects": [entry(car, copies=copies)]})
    assert not lp.stats["skipped"], lp.log
    assert lp.pickups() == 118, lp.pickups()
    assert pickups_line(lp) == ["pickups: 115 before the patch, 118 after (each takes one of the game's 1024 scene objects at load)"], lp.log
    print("ok    three copies of a car add three pickups, and the log says so")

    lp = fresh(disc)
    lp.apply({"objects": [entry(car, delete=True)]})
    assert lp.pickups() == 114 and pickups_line(lp) == [
        "pickups: 115 before the patch, 114 after (each takes one of the game's 1024 scene objects at load)"], lp.log
    print("ok    a deleted car gives its pickup back")

    lp = fresh(disc)
    b = next(o for o in objs if o["kind"] == "destr" and o["handle"] and not o["nested"] and lp.weights([o["handle"]])[o["handle"]][2] == 0)
    lp.apply({"objects": [entry(b, copies=[{"pos": [b["pos"][0] + 900, b["pos"][1], b["pos"][2]]}])]})
    assert not lp.stats["skipped"] and lp.pickups() == 115, (lp.pickups(), lp.log)
    print("ok    a copied building with no pickup on it adds none (its debris comes during the fight)")


def check_warning():
    reserve, per = lvl.CS_FIGHT_RESERVE, lvl.CS_PER_MONSTER
    assert lvl.cs_room_warning("CENTRAL", "m", reserve, 16, 0, 0) is None
    assert lvl.cs_room_warning("CENTRAL", "m", reserve + 300, 30, 0, 600) is None
    print("ok    no warning while a fight keeps its %d scene objects" % reserve)

    w = lvl.cs_room_warning("CENTRAL", "bigmap_dense", 0, 30, 2, 682)
    assert w == ("CENTRAL (bigmap_dense): this map uses too many of the game's 1024 scene objects. With its 30 monsters 0 are left "
                 "for the fight, and a fight needs about %d for debris, thrown cars, weapons and pickups; 2 monsters got none, so "
                 "they are not drawn and nothing hits them. The patch adds 682 pickups (cars, tanks, crates...), one scene object "
                 "each: remove about %d of them." % (reserve, reserve + 2 * per)), w
    print("ok    the warning names the map, its monsters, what is left, what a fight needs and how many pickups to remove")

    w = lvl.cs_room_warning("CENTRAL", "m", reserve, 30, 1, 5)
    assert w == ("CENTRAL (m): this map uses too many of the game's 1024 scene objects. With its 30 monsters %d are left for the "
                 "fight, and a fight needs about %d for debris, thrown cars, weapons and pickups; 1 monster got none, so it is not "
                 "drawn and nothing hits it. The patch adds 5 pickups (cars, tanks, crates...), one scene object each: remove about "
                 "%d of them." % (reserve, reserve, per)), w
    print("ok    one monster without one: said in the singular")

    w = lvl.cs_room_warning("VEGAS", "m", reserve - 10, 16, 0, 0)
    assert w == ("VEGAS (m): this map uses too many of the game's 1024 scene objects. With its 16 monsters %d are left for the "
                 "fight, and a fight needs about %d for debris, thrown cars, weapons and pickups. The patch adds no pickup: "
                 "remove about 10 objects that move or break." % (reserve - 10, reserve)), w
    print("ok    with no pickup added it asks for objects to remove")


def check_estimate(disc):
    lp = fresh(disc)
    est = lp.cs_free_estimate(16)
    assert est == lvl.STAGE_CS_FREE["CENTRAL"], est
    assert lvl.LevelPatch(lvl.Stage("CENTRAL", disc), False).cs_free_estimate(30) == est - 14 * lvl.CS_PER_MONSTER
    car = next(o for o in lp.st.objects() if o["kind"] == "pickup" and o["handle"] and lp.st.ident(o["node"]) - lvl.PICKUP_BASE in lvl.CAR_TYPES)
    lp.apply({"objects": [entry(car, copies=[{"pos": [car["pos"][0] + 40, car["pos"][1], car["pos"][2]]}])]})
    assert lp.cs_free_estimate(16) == est - 1, lp.cs_free_estimate(16)
    print("ok    the estimate: the stock stage's room at the first fight frame, less each pickup added and %d per monster past 16"
          % lvl.CS_PER_MONSTER)
    assert set(lvl.STAGE_CS_FREE) == set(lvl.FIGHT_STAGES), sorted(lvl.STAGE_CS_FREE)
    print("ok    every fight stage has its measured room")


def check_patch_command(disc):
    """lvl.py patch: an error line with the warning for the dense big map (30 monsters, a big-map patch), none for a small patch."""
    dense = os.path.join(os.path.dirname(HERE), "mods", "_bigmap_dense", "levels", "CENTRAL.json")
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        status = lvl.cmd_patch(disc, "CENTRAL", dense)
    errors = [x for x in out.getvalue().splitlines() if x.startswith("error: ")]
    assert status == 1 and len(errors) == 1 and errors[0].startswith(
        "error: CENTRAL (_bigmap_dense): this map uses too many of the game's 1024 scene objects. With its 30 monsters "), out.getvalue()[-2000:]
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
