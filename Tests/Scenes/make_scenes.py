import bpy, os, shutil, sys, glob
#! Makes the test scenes of the blend reader: blender -b --factory-startup --python make_scenes.py -- <folder>
T = sys.argv[sys.argv.index("--") + 1]
P = T + "/proj"
shutil.rmtree(T + "/proj", ignore_errors=True); shutil.rmtree(T + "/fmt", ignore_errors=True); shutil.rmtree(T + "/outside", ignore_errors=True)
os.makedirs(T + "/fmt")
gone = []

def reset():
    bpy.ops.wm.read_factory_settings(use_empty=True)

def png(path):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    img = bpy.data.images.new("tmp", 4, 4); img.filepath_raw = path; img.file_format = "PNG"; img.save(); bpy.data.images.remove(img)

def image(name, rel, source="FILE"):
    img = bpy.data.images.new(name, 4, 4)
    img.source = source
    img.filepath = rel
    img.use_fake_user = True
    return img

#! A blend file for each output format, with other engines, sizes and frames.
reset()
engines = ["CYCLES", "BLENDER_EEVEE", "BLENDER_WORKBENCH"]
formats = [item.identifier for item in bpy.types.ImageFormatSettings.bl_rna.properties["file_format"].enum_items]
for index, fmt in enumerate(formats):
    reset()
    s = bpy.context.scene
    s.render.engine = engines[index % 3]
    s.render.resolution_x = 1921 + index; s.render.resolution_y = 1081; s.render.resolution_percentage = 33 + index
    s.frame_start = index; s.frame_end = 100 + index; s.frame_step = 1 + index % 3
    try:
        s.render.image_settings.file_format = fmt
    except Exception as e:
        print("skip", fmt, e); continue
    bpy.ops.wm.save_as_mainfile(filepath=f"{T}/fmt/{fmt}.blend")
for media in ("MULTI_LAYER_IMAGE", "VIDEO"):
    reset()
    s = bpy.context.scene
    s.render.image_settings.media_type = media
    print("MEDIA", media, s.render.image_settings.file_format, s.render.is_movie_format)
    bpy.ops.wm.save_as_mainfile(filepath=f"{T}/fmt/{media}.blend")

#! The second library has an image that the first library uses through a node group.
reset()
png(P + "/lib2/img2.png"); gone.append(P + "/lib2/img2.png")
g = bpy.data.node_groups.new("Group2", "ShaderNodeTree")
n = g.nodes.new("ShaderNodeTexImage"); n.image = image("Img2", "//img2.png"); n.image.use_fake_user = False
g.use_fake_user = True
bpy.ops.wm.save_as_mainfile(filepath=P + "/lib2/lib2.blend")

#! The first library has a used material with a texture and a linked group, and an unused image.
reset()
png(P + "/lib/libtex.png"); gone.append(P + "/lib/libtex.png")
png(P + "/lib/unused.png"); gone.append(P + "/lib/unused.png")
with bpy.data.libraries.load(P + "/lib2/lib2.blend", link=True, relative=True) as (src, dst):
    dst.node_groups = ["Group2"]
m = bpy.data.materials.new("LibMat"); m.use_nodes = True
t = m.node_tree.nodes.new("ShaderNodeTexImage"); t.image = image("LibTex", "//libtex.png"); t.image.use_fake_user = False
gn = m.node_tree.nodes.new("ShaderNodeGroup"); gn.node_tree = bpy.data.node_groups["Group2"]
m.use_fake_user = True
image("Unused", "//unused.png")
bpy.ops.wm.save_as_mainfile(filepath=P + "/lib/lib.blend")

#! The main scene links the material and has one data-block of each kind with a file; the files in gone are removed after the save.
reset()
s = bpy.data.scenes.new("Main")
s.render.engine = "CYCLES"; s.frame_start = 3; s.frame_end = 7; s.frame_step = 2
png(P + "/tex/wood.png")
image("present", "//tex/wood.png")
image("missing", "//tex/missing.png")
p = bpy.data.images.new("packed", 4, 4); p.pack(); p.use_fake_user = True
g = bpy.data.images.new("generated", 4, 4); g.use_fake_user = True
png(P + "/seq/frame_0002.png")
image("seq", "//seq/frame_0001.png", "SEQUENCE")
image("seqmissing", "//seqm/f_0001.png", "SEQUENCE")
png(P + "/udim/t.1001.png"); png(P + "/udim/t.1002.png"); gone.append(P + "/udim/t.1002.png")
u = image("udim", "//udim/t.<UDIM>.png", "TILED"); u.tiles.new(1002); u.tiles.new(1011)
image("movie", "//movie/clip.mp4", "MOVIE")
image("backslash", "//tex\\wood.png")
image("abstail", "/home/someone/proj/tex/wood.png")
image("absmissing", "C:\\Users\\someone\\nothing.png")
image("outside", "//../outside/o.png")
assets = glob.glob(bpy.utils.system_resource("DATAFILES") + "/assets/**/*.blend", recursive=True)
image("asset", "/opt/other-blender/5.0/datafiles/assets/" + os.path.relpath(assets[0], bpy.utils.system_resource("DATAFILES") + "/assets"))
os.makedirs(P + "/snd", exist_ok=True)
import wave
for name in ("a.wav",):
    w = wave.open(P + "/snd/" + name, "w"); w.setnchannels(1); w.setsampwidth(2); w.setframerate(8000); w.writeframes(b"\0\0" * 100); w.close()
snd = bpy.data.sounds.load(P + "/snd/a.wav"); snd.filepath = "//snd/a.wav"; snd.use_fake_user = True; gone.append(P + "/snd/a.wav")
png(P + "/clip/c_0001.png"); png(P + "/clip/c_0002.png"); gone += [P + "/clip/c_0001.png", P + "/clip/c_0002.png"]
c = bpy.data.movieclips.load(P + "/clip/c_0001.png"); c.filepath = "//clip/c_0001.png"; c.use_fake_user = True
font = sorted(glob.glob(bpy.utils.system_resource("DATAFILES") + "/fonts/*"))[0]
os.makedirs(P + "/font", exist_ok=True); shutil.copy(font, P + "/font/f.ttf"); print("FONT", font); gone.append(P + "/font/f.ttf")
f = bpy.data.fonts.load(P + "/font/f.ttf"); f.filepath = "//font/f.ttf"; f.use_fake_user = True
v = bpy.data.volumes.new("vol"); v.filepath = "//vdb/v_0001.vdb"; v.is_sequence = True; v.frame_duration = 4; v.frame_start = 2; v.sequence_mode = "REPEAT"; v.use_fake_user = True
v2 = bpy.data.volumes.new("vol2"); v2.filepath = "//vdb2/w_010.vdb"; v2.is_sequence = True; v2.frame_duration = 3; v2.sequence_mode = "PING_PONG"; v2.frame_offset = 5; v2.use_fake_user = True
with bpy.data.libraries.load(P + "/lib/lib.blend", link=True, relative=True) as (src, dst):
    dst.materials = ["LibMat"]
me = bpy.data.meshes.new("M"); me.materials.append(bpy.data.materials["LibMat"])
ob = bpy.data.objects.new("O", me); s.collection.objects.link(ob)
for sc in list(bpy.data.scenes):
    if sc != s: bpy.data.scenes.remove(sc)
bpy.context.window.scene = s
bpy.ops.wm.save_as_mainfile(filepath=P + "/main.blend", relative_remap=False)
for path in gone:
    os.remove(path)
print("GEN DONE", formats)
