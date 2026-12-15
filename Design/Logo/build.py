import bpy, math, sys
from mathutils import Vector

EDGE_PROFILE = 2.0
COAT = 0.6
COAT_ROUGHNESS = 0.3
TILE_COAT = 1.0
TILE_COAT_ROUGHNESS = 0.25
KEY_STRENGTH = 1.5
BOUNCE_STRENGTH = 0.3
KEY_ANGLE = 0.0
GRAZE = 0.6
GLOSS_AMBIENT = 1.0

argv = sys.argv[sys.argv.index("--") + 1:]
for a in [a for a in argv if "=" in a]:
    k, v = a.split("=")
    globals()[k] = float(v)
argv = [a for a in argv if "=" not in a]
OUT = argv[0]
RENDER = argv[1] if len(argv) > 1 else None

bpy.ops.wm.read_factory_settings(use_empty=True)
scene = bpy.context.scene


class Ctx:
    tree = None
    rows = {}


def place(n, depth):
    row = Ctx.rows.get(depth, 0)
    Ctx.rows[depth] = row + 1
    n.location = (depth * 190, -row * 150)


def node(ty, ins=(), **props):
    n = Ctx.tree.nodes.new(ty)
    for k, v in props.items():
        setattr(n, k, v)
    depth = 0
    for i, a in ins:
        if isinstance(a, F):
            Ctx.tree.links.new(a.s, n.inputs[i])
            depth = max(depth, a.d + 1)
        elif a is not None:
            n.inputs[i].default_value = a
    place(n, depth)
    return n, depth


class F:
    def __init__(s, sock, d=0):
        s.s, s.d = sock, d

    def __add__(s, o): return M("ADD", s, o)
    def __radd__(s, o): return M("ADD", o, s)
    def __sub__(s, o): return M("SUBTRACT", s, o)
    def __rsub__(s, o): return M("SUBTRACT", o, s)
    def __mul__(s, o): return M("MULTIPLY", s, o)
    def __rmul__(s, o): return M("MULTIPLY", o, s)
    def __truediv__(s, o): return M("DIVIDE", s, o)
    def __rtruediv__(s, o): return M("DIVIDE", o, s)
    def __neg__(s): return M("MULTIPLY", s, -1.0)


def M(op, a, b=None, clamp=False):
    n, d = node("ShaderNodeMath", [(0, a), (1, b)], operation=op, use_clamp=clamp)
    return F(n.outputs[0], d)


fmax = lambda a, b: M("MAXIMUM", a, b)
fmin = lambda a, b: M("MINIMUM", a, b)
fabs = lambda a: M("ABSOLUTE", a)
sqrt = lambda a: M("SQRT", a)
pw = lambda a, b: M("POWER", a, b)
length = lambda x, y: sqrt(x * x + y * y)


def group(name, ins, outs, body):
    t = bpy.data.node_groups.new(name, "GeometryNodeTree")
    for nm in ins:
        t.interface.new_socket(nm, in_out="INPUT", socket_type="NodeSocketFloat")
    for nm in outs:
        t.interface.new_socket(nm, in_out="OUTPUT", socket_type="NodeSocketFloat")
    saved = Ctx.tree, Ctx.rows
    Ctx.tree, Ctx.rows = t, {}
    gi = t.nodes.new("NodeGroupInput")
    gi.location = (-250, 0)
    res = body(*[F(gi.outputs[i], 0) for i in range(len(ins))])
    res = res if isinstance(res, tuple) else (res,)
    go = t.nodes.new("NodeGroupOutput")
    go.location = ((max(r.d for r in res) + 1) * 190, 0)
    for i, r in enumerate(res):
        t.links.new(r.s, go.inputs[i])
    Ctx.tree, Ctx.rows = saved

    def call(*args):
        n, d = node("GeometryNodeGroup", list(enumerate(args)), node_tree=t)
        o = tuple(F(n.outputs[i], d) for i in range(len(outs)))
        return o if len(o) > 1 else o[0]
    return call


def _smin(a, b, k):
    kk = fmax(k, 1e-4)
    h = fmax(kk - fabs(a - b), 0.0) / kk
    return fmin(a, b) - h * h * kk * 0.25


smooth_union = group("SDF Smooth Union", ["A", "B", "Radius"], ["Distance"], _smin)


def _capsule(px, py, ax, ay, bx, by, r):
    pax, pay, bax, bay = px - ax, py - ay, bx - ax, by - ay
    h = M("DIVIDE", pax * bax + pay * bay, bax * bax + bay * bay, clamp=True)
    return length(pax - bax * h, pay - bay * h) - r


capsule = group("SDF Capsule", ["X", "Y", "Ax", "Ay", "Bx", "By", "Radius"], ["Distance"], _capsule)


def _rbox(px, py, cx, cy, hx, hy, c):
    qx = fabs(px - cx) - hx + c
    qy = fabs(py - cy) - hy + c
    return length(fmax(qx, 0.0), fmax(qy, 0.0)) + fmin(fmax(qx, qy), 0.0) - c


def _tlbox(px, py, cx, cy, hx, hy, r):
    c = r * M("LESS_THAN", px, cx) * M("GREATER_THAN", py, cy)
    return _rbox(px, py, cx, cy, hx, hy, c)


corner_box = group("SDF Box Top Left Round", ["X", "Y", "Center X", "Center Y", "Half X", "Half Y", "Corner"], ["Distance"], _tlbox)
rounded_box = group("SDF Rounded Box", ["X", "Y", "Center X", "Center Y", "Half X", "Half Y", "Corner"], ["Distance"], _rbox)


def _ellipse(px, py, cx, cy, a, b):
    return (length((px - cx) / a, (py - cy) / b) - 1.0) * fmin(a, b)


ellipse = group("SDF Ellipse", ["X", "Y", "Center X", "Center Y", "Radius X", "Radius Y"], ["Distance"], _ellipse)


def _foot(dleg, ground, r):
    a, b = dleg, ground + r
    return length(fmax(a, 0.0), fmax(b, 0.0)) + fmin(fmax(a, b), 0.0) - r


foot = group("SDF Rounded Intersection", ["Leg", "Ground", "Corner"], ["Distance"], _foot)


def _extrude(d, z, half, r, n):
    r2 = fmin(fmax(r, 0.0), half * 0.98)
    qx = d + r2
    qz = fabs(z) - half + r2
    a, b = fmax(qx, 0.0), fmax(qz, 0.0)
    nn = fmax(n, 0.5)
    outside = pw(pw(a, nn) + pw(b, nn), 1.0 / nn)
    return outside + fmin(fmax(qx, qz), 0.0) - r2


extrude = group("SDF Extrude Rounded", ["Distance 2D", "Z", "Half Depth", "Edge Radius", "Profile"], ["Distance"], _extrude)


def lin(h):
    c = [int(h[i:i + 2], 16) / 255 for i in (0, 2, 4)]
    return tuple(x / 12.92 if x <= 0.04045 else ((x + 0.055) / 1.055) ** 2.4 for x in c) + (1,)


def gradient_material(name, bottom, top, roughness, coat):
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    p = nt.nodes["Principled BSDF"]
    p.inputs["Roughness"].default_value = roughness
    p.inputs["Coat Weight"].default_value = coat
    p.inputs["Coat Roughness"].default_value = COAT_ROUGHNESS
    p.inputs["Coat IOR"].default_value = 1.6
    attr = nt.nodes.new("ShaderNodeAttribute")
    attr.attribute_name = "gradient"
    attr.location = (-700, 300)
    ramp = nt.nodes.new("ShaderNodeValToRGB")
    ramp.location = (-450, 300)
    ramp.color_ramp.elements[0].color = lin(bottom)
    ramp.color_ramp.elements[1].color = lin(top)
    nt.links.new(attr.outputs["Fac"], ramp.inputs["Fac"])
    nt.links.new(ramp.outputs["Color"], p.inputs["Base Color"])
    nt.links.new(ramp.outputs["Color"], p.inputs["Emission Color"])
    p.inputs["Emission Strength"].default_value = 0.35
    return m


def glass_rim(nt, strength, floor=0.06, back=0.45):
    out = nt.nodes["Material Output"]
    surface = out.inputs["Surface"].links[0].from_socket
    lw = nt.nodes.new("ShaderNodeLayerWeight")
    lw.inputs["Blend"].default_value = 0.5
    rim = nt.nodes.new("ShaderNodeMapRange")
    rim.inputs["From Min"].default_value, rim.inputs["From Max"].default_value = 0.12, 0.8
    nt.links.new(lw.outputs["Facing"], rim.inputs["Value"])
    geo = nt.nodes.new("ShaderNodeNewGeometry")
    dot = nt.nodes.new("ShaderNodeVectorMath")
    dot.operation = "DOT_PRODUCT"
    dot.inputs[1].default_value = (-0.7071, 0.0, 0.7071)
    nt.links.new(geo.outputs["Normal"], dot.inputs[0])

    def math(op, a, b=None):
        n = nt.nodes.new("ShaderNodeMath")
        n.operation = op
        for i, v in enumerate((a, b)):
            if v is None:
                continue
            if isinstance(v, (int, float)):
                n.inputs[i].default_value = v
            else:
                nt.links.new(v, n.inputs[i])
        return n.outputs[0]

    d = dot.outputs["Value"]
    mask = math("ADD", math("MAXIMUM", d, 0.0), math("MULTIPLY", math("MAXIMUM", math("MULTIPLY", d, -1.0), 0.0), back))
    mask = math("MAXIMUM", mask, floor)
    em = nt.nodes.new("ShaderNodeEmission")
    em.inputs["Color"].default_value = (1, 1, 1, 1)
    nt.links.new(math("MULTIPLY", math("MULTIPLY", rim.outputs[0], mask), strength), em.inputs["Strength"])
    add = nt.nodes.new("ShaderNodeAddShader")
    nt.links.new(surface, add.inputs[0])
    nt.links.new(em.outputs[0], add.inputs[1])
    nt.links.new(add.outputs[0], out.inputs["Surface"])


mat_body = gradient_material("Rendavia Orange", "F36F1A", "FAAE20", 0.45, COAT)
mat_dot = gradient_material("Rendavia Blue", "1C9AF5", "20C2FA", 0.35, COAT)


tree = bpy.data.node_groups.new("Rendavia Logo", "GeometryNodeTree")
Ctx.tree, Ctx.rows = tree, {}
iface = tree.interface
iface.new_socket("Geometry", in_out="OUTPUT", socket_type="NodeSocketGeometry")

PARAMS = [
    ("Shape", [
        ("Slant", 5.0, -30.0, 30.0, "Forward lean in degrees (italic). Handles keep working on the slanted shape"),
        ("Foot Arc Radius", 2.5, 0.3, 50.0, "Curve of the foot bottom; large = flat"),
        ("Edge Profile", EDGE_PROFILE, 0.5, 8.0, "1 = chamfer, 2 = round, higher = squarer"),
    ]),
    ("Dot", [
        ("Dot Depth", 0.32, 0.02, 2.0, "Thickness of the dot"),
        ("Dot Edge Radius", 0.14, 0.0, 0.5, ""),
        ("Dot Edge Profile", 2.0, 0.5, 8.0, ""),
    ]),
    ("Quality", [
        ("Voxel Size", 0.01, 0.002, 0.1, "Smaller = smoother and slower"),
    ]),
]

HANDLES = [
    ("Eye Size", (0.62, 0.53, 0.0), "CIRCLE", 0.08, 1.0, "z", None, "Corner of the eye hole: half width and half height"),
    ("Bowl Edge", (0.999, 0.0, 0.0), "SINGLE_ARROW", 0.25, 1.0, "yz", None, "Outer right edge of the bowl"),
    ("Stem Edge", (-0.499, -1.4, 0.0), "SINGLE_ARROW", 0.25, 1.0, "yz", None, "Right edge of the left leg: sets leg thickness"),
    ("Leg Start", (0.0999, -0.549, 0.0), "PLAIN_AXES", 0.15, 1.0, "z", None, "Where the diagonal leg leaves the bowl"),
    ("Leg Foot", (1.013, -1.799, 0.0), "ARROWS", 0.2, 1.0, "z", None, "Where the diagonal leg meets the ground: sets leg length and spread. Rotate (R Z) to angle the foot"),
    ("Stem Foot", (-0.736, -1.799, 0.0), "ARROWS", 0.2, 1.0, "xyz", None, "Rotate (R Z) to angle the bottom of the left leg"),
    ("Dot", (0.0125, 0.017, 0.0), "PLAIN_AXES", 0.12, 1.0, "", None, "Center of the blue dot; move along depth to push it forward"),
    ("Dot Size", (0.40, 0.335, 0.0), "CIRCLE", 0.06, 1.0, "z", "Dot", "Corner of the blue dot: half width and half height"),
    ("Depth", (1.2, 0.8, 0.18), "SINGLE_ARROW", 0.25, 1.0, "xy", None, "Front face of the R: half the thickness"),
    ("Top Corner", (-0.749, 0.749, 0.0), "SPHERE", 1.0, 0.25, "", None, "Scale = rounding of the top-left corner"),
    ("Junction Fillet", (-0.25, -1.12, 0.0), "SPHERE", 1.0, 0.12, "", None, "Scale = rounding where the legs meet the bowl"),
    ("Stem Foot Left", (-0.969, -1.919, 0.0), "SPHERE", 1.0, 0.03, "", None, "Scale = rounding of the outer corner of the left foot"),
    ("Stem Foot Right", (-0.679, -1.769, 0.0), "SPHERE", 1.0, 0.18, "", None, "Scale = rounding of the inner corner of the left foot"),
    ("Leg Foot Left", (0.88, -1.769, 0.0), "SPHERE", 1.0, 0.18, "", None, "Scale = rounding of the inner corner of the right foot"),
    ("Leg Foot Right", (1.26, -1.919, 0.0), "SPHERE", 1.0, 0.03, "", None, "Scale = rounding of the outer corner of the right foot"),
    ("Edge Radius", (-0.3, 0.95, 0.13), "SPHERE", 1.0, 0.14, "", None, "Scale = roundness of the front and back edges"),
]

gi = tree.nodes.new("NodeGroupInput")
gi.location = (-400, 0)
P = {}
for panel_name, items in PARAMS:
    panel = iface.new_panel(panel_name)
    for nm, default, lo, hi, desc in items:
        s = iface.new_socket(nm, description=desc, in_out="INPUT", socket_type="NodeSocketFloat", parent=panel)
        s.default_value, s.min_value, s.max_value = default, lo, hi
        if nm == "Dot Depth":
            show = iface.new_socket("Show Dot", in_out="INPUT", socket_type="NodeSocketBool", parent=panel)
            show.default_value = True
hpanel = iface.new_panel("Handles")
for h in HANDLES:
    iface.new_socket(h[0], description=h[7], in_out="INPUT", socket_type="NodeSocketObject", parent=hpanel)
for s in gi.outputs:
    if s.name:
        P[s.name] = F(s, 0)

TN = M("TANGENT", M("RADIANS", P["Slant"]))
H = {}
for h in HANDLES:
    oi, d = node("GeometryNodeObjectInfo", [(0, P[h[0]])], transform_space="RELATIVE")
    loc, dl = node("ShaderNodeSeparateXYZ", [(0, F(oi.outputs["Location"], d))])
    sc, ds = node("ShaderNodeSeparateXYZ", [(0, F(oi.outputs["Scale"], d))])
    eu, de = node("FunctionNodeRotationToEuler", [(0, F(oi.outputs["Rotation"], d))])
    rot, dr = node("ShaderNodeSeparateXYZ", [(0, F(eu.outputs[0], de))])
    hy = F(loc.outputs[1], dl)
    hx = F(loc.outputs[0], dl) - hy * TN
    H[h[0]] = (hx, hy, F(loc.outputs[2], dl), F(sc.outputs[0], ds), F(rot.outputs[2], dr))

pos, d0 = node("GeometryNodeInputPosition")
sep, d1 = node("ShaderNodeSeparateXYZ", [(0, F(pos.outputs[0], d0))])
X, Y, Z = (F(sep.outputs[i], d1) for i in range(3))
X = X - Y * TN

EW = fmax(fabs(H["Eye Size"][0]), 0.05)
EH = fmax(fabs(H["Eye Size"][1]), 0.05)
R = fmax(H["Bowl Edge"][0], EW + 0.02)
T = fmax((H["Stem Edge"][0] + R) * 0.5, 0.02)
RY = R - EW + EH
BOT = fmin(H["Leg Foot"][1], RY * -0.5)
SX = T - R
AC = P["Foot Arc Radius"]
HALF = fmax(H["Depth"][2], 0.01)

ring = ellipse(X, Y, 0.0, 0.0, R, RY)
top = corner_box(X, Y, R * -0.5, RY * 0.5, R * 0.5, RY * 0.5, fmin(fmax(H["Top Corner"][3], 0.0), RY * 0.5))
BX0 = SX + T - 0.05
bottom = rounded_box(X, Y, BX0 * 0.5, RY * -0.5, BX0 * -0.5, RY * 0.5, 0.0)


def ground(fx, angle):
    dx, dy = X - fx, Y - BOT
    c, s = M("COSINE", angle), M("SINE", angle)
    rx, ry = c * dx + s * dy, c * dy - s * dx
    return fmin(length(rx, ry - AC) - AC, AC - ry)


def leg_shape(ax, ay, bx, by, fx, angle, r_left, r_right):
    side = M("GREATER_THAN", (bx - ax) * (Y - ay) - (by - ay) * (X - ax), 0.0)
    rl = fmin(fmax(r_left, 0.0), T * 0.98)
    rr = fmin(fmax(r_right, 0.0), T * 0.98)
    r = rl + (rr - rl) * side
    return foot(capsule(X, Y, ax, ay, bx, by, T - r), ground(fx, angle), r)


stem = leg_shape(SX, 0.0, SX, BOT - 1.0, SX, H["Stem Foot"][4], H["Stem Foot Left"][3], H["Stem Foot Right"][3])
LSX, LSY = H["Leg Start"][0], H["Leg Start"][1]
LFX = H["Leg Foot"][0]
leg = leg_shape(LSX, LSY, LSX + (LFX - LSX) * 1.6, LSY + (BOT - LSY) * 1.6, LFX, H["Leg Foot"][4],
                H["Leg Foot Left"][3], H["Leg Foot Right"][3])

k = fmax(H["Junction Fillet"][3], 0.0)
left = fmin(top, stem)
body2d = smooth_union(fmin(smooth_union(left, bottom, k), ring), leg, k)
body2d = fmax(body2d, -ellipse(X, Y, 0.0, 0.0, EW, EH))

DX, DY, DZ = H["Dot"][0], H["Dot"][1], H["Dot"][2]
DW = fmax(fabs(H["Dot Size"][0] - DX), 0.02)
DH = fmax(fabs(H["Dot Size"][1] - DY), 0.02)
DHALF = P["Dot Depth"] * 0.5
dot3d = extrude(ellipse(X, Y, DX, DY, DW, DH), Z - DZ, DHALF, P["Dot Edge Radius"], P["Dot Edge Profile"])

VOX = P["Voxel Size"]


def combine(x, y, z):
    n, d = node("ShaderNodeCombineXYZ", [(0, x), (1, y), (2, z)])
    return F(n.outputs[0], d)


def volume_mesh(sdf, x0, y0, z0, x1, y1, z1, smooth=True):
    res = [(b - a) / VOX + 1.0 for a, b in ((x0, x1), (y0, y1), (z0, z1))]
    cube, d = node("GeometryNodeVolumeCube", [
        (0, -sdf), (1, -1.0), (2, combine(x0, y0, z0)), (3, combine(x1, y1, z1)),
        (4, res[0]), (5, res[1]), (6, res[2])])
    v2m, d = node("GeometryNodeVolumeToMesh", [(0, F(cube.outputs[0], d)), (4, 0.0), (5, 0.0)])
    if not smooth:
        return F(v2m.outputs[0], d)
    sm, d = node("GeometryNodeSetShadeSmooth", [(0, F(v2m.outputs[0], d))])
    return F(sm.outputs[0], d)


def exact_outline_distance(d2, x0, y0, x1, y1, deepest):
    slab = volume_mesh(fmax(d2, fabs(Z) - deepest), x0, y0, -deepest - 0.05, x1, y1, deepest + 0.05, smooth=False)
    p, dp = node("GeometryNodeInputPosition")
    ps, dps = node("ShaderNodeSeparateXYZ", [(0, F(p.outputs[0], dp))])
    upright, du = node("GeometryNodeSetPosition", [(0, slab), (3, combine(-F(ps.outputs[1], dps) * TN, 0.0, 0.0))])
    band = M("CEIL", deepest / VOX) + 3.0
    grid, dg = node("GeometryNodeMeshToSDFGrid", [(0, F(upright.outputs[0], du)), (1, VOX), (2, band)])
    smp, d = node("GeometryNodeSampleGrid", [(0, F(grid.outputs[0], dg)), (1, combine(X, Y, 0.0))], data_type="FLOAT")
    return F(smp.outputs[0], d)


def with_gradient(geo, mat):
    bb, d = node("GeometryNodeBoundBox", [(0, geo)])
    smin, d1 = node("ShaderNodeSeparateXYZ", [(0, F(bb.outputs["Min"], d))])
    smax, d2 = node("ShaderNodeSeparateXYZ", [(0, F(bb.outputs["Max"], d))])
    p, dp = node("GeometryNodeInputPosition")
    ps, dps = node("ShaderNodeSeparateXYZ", [(0, F(p.outputs[0], dp))])
    ylo, yhi = F(smin.outputs[1], d1), F(smax.outputs[1], d2)
    g = M("DIVIDE", F(ps.outputs[1], dps) - ylo, fmax(yhi - ylo, 1e-4), clamp=True)
    st, d = node("GeometryNodeStoreNamedAttribute", [(0, geo), (2, "gradient"), (3, g)], data_type="FLOAT", domain="POINT")
    sm, d = node("GeometryNodeSetMaterial", [(0, F(st.outputs[0], d)), (2, mat)])
    return F(sm.outputs[0], d)


M_ = 0.15
right = fmax(R, LFX + T * 2.0)
ER = fmax(H["Edge Radius"][3], 0.0)
body2d_exact = exact_outline_distance(body2d, -R - M_ + fmin(BOT * TN, R * TN), BOT - M_,
                                      right + M_ + fmax(BOT * TN, R * TN), R + M_, fmin(ER, HALF) + 0.05)
body3d = extrude(body2d_exact, Z, HALF, ER, P["Edge Profile"])
body = volume_mesh(body3d, -R - M_ + fmin(BOT * TN, R * TN), BOT - M_, -HALF - M_,
                   right + M_ + fmax(BOT * TN, R * TN), R + M_, HALF + M_)
body = with_gradient(body, mat_body)
dot = volume_mesh(dot3d, DX - DW - M_ - fabs(TN) * (fabs(DY) + DH), DY - DH - M_, DZ - DHALF - M_,
                  DX + DW + M_ + fabs(TN) * (fabs(DY) + DH), DY + DH + M_, DZ + DHALF + M_)
dot = with_gradient(dot, mat_dot)
sw, d = node("GeometryNodeSwitch", [(0, P["Show Dot"]), (2, dot)], input_type="GEOMETRY")
join, dj = node("GeometryNodeJoinGeometry")
tree.links.new(body.s, join.inputs[0])
tree.links.new(sw.outputs[0], join.inputs[0])
place(join, max(body.d, d) + 1)

go = tree.nodes.new("NodeGroupOutput")
go.location = (join.location.x + 250, join.location.y)
tree.links.new(join.outputs[0], go.inputs[0])

mesh = bpy.data.meshes.new("Rendavia Logo")
obj = bpy.data.objects.new("Rendavia Logo", mesh)
scene.collection.objects.link(obj)
obj.rotation_euler = (math.radians(90), 0, 0)
mod = obj.modifiers.new("Rendavia Logo", "NODES")
mod.node_group = tree

handles = bpy.data.collections.new("Handles")
scene.collection.children.link(handles)
made = {}
for name, loc, disp, size, sc, lock, parent, desc in HANDLES:
    e = bpy.data.objects.new(name, None)
    handles.objects.link(e)
    e.empty_display_type, e.empty_display_size = disp, size
    e.parent = made[parent] if parent else obj
    e.location = loc
    e.location.x += loc[1] * math.tan(math.radians(5.0))
    e.scale = (sc, sc, sc)
    e.show_in_front = True
    e.hide_render = True
    e.lock_location = tuple(ax in lock for ax in "xyz")
    e.lock_rotation = (True, True, name not in ("Stem Foot", "Leg Foot"))
    if name == "Stem Foot":
        e.rotation_euler.z = math.radians(12)
    if disp != "SPHERE":
        e.lock_scale = (True, True, True)
    made[name] = e
    sid = next(i.identifier for i in tree.interface.items_tree if i.item_type == "SOCKET" and i.in_out == "INPUT" and i.name == name)
    getattr(mod.properties.inputs, sid).value = e

dg = bpy.context.evaluated_depsgraph_get()
ev = obj.evaluated_get(dg)
corners = [obj.matrix_world @ Vector(c) for c in ev.bound_box]
cx = (min(c.x for c in corners) + max(c.x for c in corners)) / 2
cz = (min(c.z for c in corners) + max(c.z for c in corners)) / 2
height = max(max(c.z for c in corners) - min(c.z for c in corners), max(c.x for c in corners) - min(c.x for c in corners))
TILE = height / 0.72
center = Vector((cx, 0.0, cz))

tile_mesh = bpy.data.meshes.new("Icon Tile")
h = TILE / 2
tile_mesh.from_pydata([(-h, 0, -h), (h, 0, -h), (h, 0, h), (-h, 0, h)], [], [(0, 1, 2, 3)])
tile = bpy.data.objects.new("Icon Tile", tile_mesh)
scene.collection.objects.link(tile)
tile.location = (cx, 0.5, cz)
bev = tile.modifiers.new("Rounded corners", "BEVEL")
bev.affect = "VERTICES"
bev.width = TILE * 13.0 / 56.0
bev.segments = 24
tile_mesh.polygons[0].use_smooth = True
DEPTH = TILE * 0.045
sol = tile.modifiers.new("Thickness", "SOLIDIFY")
sol.thickness = DEPTH
sol.offset = -1.0
rim_bev = tile.modifiers.new("Glass rim", "BEVEL")
rim_bev.limit_method = "ANGLE"
rim_bev.angle_limit = math.radians(30)
rim_bev.width = DEPTH * 0.49
rim_bev.segments = 8
rim_bev.harden_normals = True
tm = bpy.data.materials.new("Icon Tile")
tm.use_nodes = True
nt = tm.node_tree
p = nt.nodes["Principled BSDF"]
p.inputs["Roughness"].default_value = 0.6
tc = nt.nodes.new("ShaderNodeTexCoord")
sep = nt.nodes.new("ShaderNodeSeparateXYZ")
mr = nt.nodes.new("ShaderNodeMapRange")
mr.inputs["From Min"].default_value, mr.inputs["From Max"].default_value = -h, h
ramp = nt.nodes.new("ShaderNodeValToRGB")
ramp.color_ramp.elements[0].color = lin("F1EFEB")
ramp.color_ramp.elements[1].color = lin("FDFCFC")
nt.links.new(tc.outputs["Object"], sep.inputs[0])
nt.links.new(sep.outputs["Z"], mr.inputs["Value"])
nt.links.new(mr.outputs["Result"], ramp.inputs["Fac"])
nt.links.new(ramp.outputs["Color"], p.inputs["Base Color"])
emit = nt.nodes.new("ShaderNodeEmission")
emit.inputs["Strength"].default_value = 0.8
add = nt.nodes.new("ShaderNodeAddShader")
nt.links.new(ramp.outputs["Color"], emit.inputs["Color"])
nt.links.new(emit.outputs[0], add.inputs[0])
nt.links.new(p.outputs[0], add.inputs[1])
nt.links.new(add.outputs[0], nt.nodes["Material Output"].inputs["Surface"])
p.inputs["Base Color"].default_value = (1, 1, 1, 1)
nt.links.remove(next(l for l in nt.links if l.to_socket == p.inputs["Base Color"]))
diff_tint = nt.nodes.new("ShaderNodeMixRGB")
diff_tint.blend_type = "MULTIPLY"
diff_tint.inputs[0].default_value = 1.0
diff_tint.inputs[2].default_value = (0.2, 0.2, 0.2, 1)
nt.links.new(ramp.outputs["Color"], diff_tint.inputs[1])
nt.links.new(diff_tint.outputs[0], p.inputs["Base Color"])
tile.data.materials.append(tm)
p.inputs["Coat Weight"].default_value = TILE_COAT
p.inputs["Coat Roughness"].default_value = TILE_COAT_ROUGHNESS
p.inputs["Coat IOR"].default_value = 1.6
obj.visible_diffuse = False
tile.visible_glossy = False

catcher_mesh = bpy.data.meshes.new("Icon Shadow")
c = TILE * 1.5
catcher_mesh.from_pydata([(-c, 0, -c), (c, 0, -c), (c, 0, c), (-c, 0, c)], [], [(0, 1, 2, 3)])
catcher = bpy.data.objects.new("Icon Shadow", catcher_mesh)
scene.collection.objects.link(catcher)
catcher.location = (cx, 0.5 + DEPTH + TILE * 0.07, cz)
catcher.is_shadow_catcher = True
cam_data = bpy.data.cameras.new("Camera")
cam_data.type = "ORTHO"
cam_data.ortho_scale = TILE * 64.0 / 56.0
cam = bpy.data.objects.new("Camera", cam_data)
scene.collection.objects.link(cam)
cam.location = (cx, -20, cz)
cam.rotation_euler = (math.radians(90), 0, 0)
scene.camera = cam


def area(name, loc, energy, size, color=(1, 1, 1)):
    d = bpy.data.lights.new(name, "AREA")
    d.energy, d.size, d.shape, d.color = energy, size, "DISK", color
    o = bpy.data.objects.new(name, d)
    o.visible_glossy = False
    o.location = center + Vector(loc)
    o.rotation_euler = (center - o.location).to_track_quat("-Z", "Y").to_euler()
    scene.collection.objects.link(o)


k = TILE / 4.0
area("Front", (0.0, -8.0 * k, 0.0), 160 * k * k, 10.0 * k)
area("Top", (0.0, -3.0 * k, 6.0 * k), 170 * k * k, 7.0 * k)
world = bpy.data.worlds.new("World")
world.use_nodes = True
wt = world.node_tree
bg = wt.nodes["Background"]


def wmath(op, a, b=None):
    n = wt.nodes.new("ShaderNodeMath")
    n.operation = op
    for i, v in enumerate((a, b)):
        if v is None:
            continue
        if isinstance(v, (int, float)):
            n.inputs[i].default_value = v
        else:
            wt.links.new(v, n.inputs[i])
    return n.outputs[0]


def wmap(v, lo, hi, smooth=True):
    n = wt.nodes.new("ShaderNodeMapRange")
    n.interpolation_type = "SMOOTHSTEP" if smooth else "LINEAR"
    n.inputs["From Min"].default_value, n.inputs["From Max"].default_value = lo, hi
    wt.links.new(v, n.inputs["Value"])
    return n.outputs[0]


wtc = wt.nodes.new("ShaderNodeTexCoord")
wsep = wt.nodes.new("ShaderNodeSeparateXYZ")
wt.links.new(wtc.outputs["Generated"], wsep.inputs[0])
wx, wy, wz = wsep.outputs
graze = wmap(wy, -GRAZE, 0.1)
ka = math.radians(KEY_ANGLE)
diag = wmath("SUBTRACT", wmath("MULTIPLY", wz, math.cos(ka)), wmath("MULTIPLY", wx, math.sin(ka)))
key = wmap(diag, 0.0, 0.9)
bounce = wmap(diag, -0.2, -0.9)
studio = wmath("MULTIPLY", graze, wmath("ADD", wmath("MULTIPLY", key, KEY_STRENGTH), wmath("MULTIPLY", bounce, BOUNCE_STRENGTH)))
wlp = wt.nodes.new("ShaderNodeLightPath")
studio = wmath("ADD", wmath("MULTIPLY", wmath("ADD", studio, GLOSS_AMBIENT), wlp.outputs["Is Glossy Ray"]), 0.2)
wt.links.new(studio, bg.inputs["Strength"])
bg.inputs["Color"].default_value = lin("FFFFFF")
scene.world = world

scene.render.engine = "CYCLES"
scene.cycles.device = "GPU"
scene.cycles.samples = 192
scene.render.resolution_x = scene.render.resolution_y = 1024
scene.render.film_transparent = True
scene.view_settings.view_transform = "Standard"

assert not bpy.data.texts, "no scripts in the file"
bpy.ops.wm.save_as_mainfile(filepath=OUT)

if RENDER:
    prefs = bpy.context.preferences.addons["cycles"].preferences
    prefs.compute_device_type = "OPTIX"
    prefs.get_devices()
    for dev in prefs.devices:
        dev.use = dev.type == "OPTIX"
    import time
    t0 = time.time()
    dg = bpy.context.evaluated_depsgraph_get()
    ev = obj.evaluated_get(dg)
    print("EVAL", round(time.time() - t0, 2), "s, verts", len(ev.data.vertices), "dims", tuple(round(v, 3) for v in ev.dimensions))
    scene.render.filepath = RENDER
    bpy.ops.render.render(write_still=True)
