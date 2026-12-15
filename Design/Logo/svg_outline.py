import bpy, bmesh, json, sys
from mathutils import Vector
out = sys.argv[sys.argv.index("--") + 1]
obj = bpy.data.objects["Rendavia Logo"]
cam = bpy.data.objects["Camera"]
S = cam.data.ortho_scale
cx, cz = cam.location.x, cam.location.z
dg = bpy.context.evaluated_depsgraph_get()
ev = obj.evaluated_get(dg)
me = ev.to_mesh()
mats = [m.name if m else "" for m in me.materials]
mw = obj.matrix_world.copy()

def to_icon(p):
    w = mw @ p
    return ((w.x - cx) / S * 64 + 32, 32 - (w.z - cz) / S * 64)

res = {}
for key, matname in (("body", "Rendavia Orange"), ("dot", "Rendavia Blue")):
    bm = bmesh.new()
    bm.from_mesh(me)
    mi = mats.index(matname)
    bmesh.ops.delete(bm, geom=[f for f in bm.faces if f.material_index != mi], context="FACES")
    zs = [v.co.z for v in bm.verts]
    zmid = (min(zs) + max(zs)) / 2
    cut = bmesh.ops.bisect_plane(bm, geom=bm.verts[:] + bm.edges[:] + bm.faces[:], plane_co=(0, 0, zmid), plane_no=(0, 0, 1), dist=1e-6)
    edges = [e for e in cut["geom_cut"] if isinstance(e, bmesh.types.BMEdge)]
    adj = {}
    for e in edges:
        a, b = e.verts
        adj.setdefault(a.index, []).append(b.index)
        adj.setdefault(b.index, []).append(a.index)
    bm.verts.ensure_lookup_table()
    seen, loops = set(), []
    for start in adj:
        if start in seen:
            continue
        loop, prev, cur = [], None, start
        while cur not in seen:
            seen.add(cur)
            loop.append(to_icon(bm.verts[cur].co))
            nxt = [n for n in adj[cur] if n != prev and n not in seen]
            if not nxt:
                break
            prev, cur = cur, nxt[0]
        if len(loop) > 8:
            loops.append(loop)
    res[key] = {"loops": loops}
    bm.free()
tile = bpy.data.objects["Icon Tile"]
res["tile_size"] = tile.dimensions.x / S * 64
for key, matname in (("body", "Rendavia Orange"), ("dot", "Rendavia Blue")):
    mi = mats.index(matname)
    vs = set(i for p in me.polygons if p.material_index == mi for i in p.vertices)
    ys = [to_icon(me.vertices[i].co)[1] for i in vs]
    res[key]["y_top"], res[key]["y_bottom"] = min(ys), max(ys)
json.dump(res, open(out, "w"))
print("LOOPS", {k: [len(l) for l in res[k]["loops"]] for k in ("body", "dot")}, "tile", res["tile_size"])
