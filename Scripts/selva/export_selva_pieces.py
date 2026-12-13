# Selva Esmeralda for Unreal: the set pieces of the ten sectors, which the landscape cannot carry (2026-12-13: the build
# had only the ground, the water and the plants, "a build está incompleta"):
#   - the bridges of the forks (Ponte_*: the Pontes da Copa, the palafitas, the iron bridge), driven on;
#   - the cave of S5 (CaveRoof, the ceiling; CaveRoots, the root pillars and curtains);
#   - the falls (Falls*), seen but never hit.
# Each piece is written in the world's frame (metres from the world centre, as export_selva_unreal.py writes the plants),
# so Unreal imports it with its place (transform_vertex_to_absolute) and EXDesertBuilder sets it at the origin. The list
# goes to <root>/ue/pieces/pieces.json, which export_selva_unreal.py puts in canyon_field.json and import_selva.py reads.
#   blender -b -P Scripts/selva/export_selva_pieces.py -- C:/rdd/selva
import json
import os
import re
import sys

import bpy
from mathutils import Matrix

argv = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else sys.argv[1:]
ROOT = argv[0] if argv else "C:/rdd/selva"
HERE = os.path.dirname(os.path.abspath(__file__))
plan = json.load(open(os.path.join(HERE, "selva_plano.json"), encoding="utf-8"))
RES = 3.0   # as export_selva_unreal.py: the world's size, and so its centre
WX, WY = plan["world_m"]
SX, SY = (int(round(WX / RES))) * RES, (int(round(WY / RES))) * RES
OUT = os.path.join(ROOT, "ue", "pieces")
os.makedirs(OUT, exist_ok=True)


def kind_of(name):
    if name.startswith("Ponte_"):
        return "bridge"
    if name.startswith(("CaveRoof", "CaveRoots")):
        return "cave"
    if name.startswith("Falls"):
        return "falls"
    return None


pieces = []
for n in range(1, 11):
    folder = os.path.join(ROOT, "S%d" % n)
    blend = os.path.join(folder, "selva_S%d.blend" % n)
    if not os.path.exists(blend):
        print("SELVAPIECES S%d: no %s" % (n, blend))
        continue
    meta = json.load(open(os.path.join(folder, "selva_S%d.json" % n), encoding="utf-8"))
    x0, y0, x1, y1 = meta["box"]
    # the sector's scene is centred on its box (sculpt_selva.py); the world's frame is centred on the world
    shift = Matrix.Translation((0.5 * (x0 + x1) - SX / 2.0, 0.5 * (y0 + y1) - SY / 2.0, 0.0))
    bpy.ops.wm.open_mainfile(filepath=blend)
    scene = bpy.context.scene
    depsgraph = bpy.context.evaluated_depsgraph_get()
    found = [o for o in scene.objects if o.type == "MESH" and kind_of(o.name)]
    for o in found:
        name = "SV_S%d_%s" % (n, re.sub(r"[^A-Za-z0-9_]", "_", o.name))
        mesh = bpy.data.meshes.new_from_object(o.evaluated_get(depsgraph))   # with its modifiers
        mesh.transform(shift @ o.matrix_world)
        piece = bpy.data.objects.new(name, mesh)
        scene.collection.objects.link(piece)
        for other in bpy.context.view_layer.objects:
            other.select_set(False)
        piece.select_set(True)
        bpy.context.view_layer.objects.active = piece
        bpy.ops.export_scene.fbx(filepath=os.path.join(OUT, name + ".fbx"), use_selection=True, object_types={"MESH"})
        pieces.append({"name": name, "kind": kind_of(o.name), "sector": "S%d" % n})
    print("SELVAPIECES S%d: %d pieces" % (n, len(found)))
json.dump(pieces, open(os.path.join(OUT, "pieces.json"), "w", encoding="utf-8"), indent=1)
print("SELVAPIECES %d pieces (%d bridges, %d cave, %d falls) in %s" % (len(pieces), sum(p["kind"] == "bridge" for p in pieces),
      sum(p["kind"] == "cave" for p in pieces), sum(p["kind"] == "falls" for p in pieces), OUT))
