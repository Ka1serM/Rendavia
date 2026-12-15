import glob
import json
import os
import re

import bpy

PROJECT = os.path.normpath(os.environ["RENDAVIA_PROJECT"])
ENGINES = {"CYCLES": "Cycles", "BLENDER_EEVEE": "Eevee", "BLENDER_EEVEE_NEXT": "Eevee",
           "BLENDER_WORKBENCH": "Workbench", "NOORRAY": "NoorRay"}
FILE_COLLECTIONS = ("libraries", "images", "movieclips", "sounds", "volumes", "cache_files", "fonts")
LAST_DIGITS = re.compile(r"(\d+)(?!.*\d)")


def frame_path(path, frame):
    match = LAST_DIGITS.search(os.path.basename(path))
    if not match:
        return path
    folder = os.path.dirname(path)
    name = os.path.basename(path)
    digits = str(frame).zfill(len(match.group(1)))
    return os.path.join(folder, name[:match.start(1)] + digits + name[match.end(1):])


def any_frame_path(path):
    match = LAST_DIGITS.search(os.path.basename(path))
    if not match:
        return [path]
    name = os.path.basename(path)
    pattern = glob.escape(name[:match.start(1)]) + "[0-9]" * len(match.group(1)) + "*" + glob.escape(name[match.end(1):])
    found = glob.glob(os.path.join(glob.escape(os.path.dirname(path)), pattern))
    return found[:1] or [path]


def volume_frames(volume, scene):
    for scene_frame in range(scene.frame_start, scene.frame_end + 1, scene.frame_step):
        frame = scene_frame - volume.frame_start + 1
        if volume.sequence_mode == "CLIP" and not 1 <= frame <= volume.frame_duration:
            continue
        if volume.sequence_mode == "EXTEND":
            frame = min(max(frame, 1), volume.frame_duration)
        elif volume.sequence_mode == "REPEAT":
            frame = (frame - 1) % volume.frame_duration + 1
        elif volume.sequence_mode == "PING_PONG":
            period = max(2 * volume.frame_duration - 2, 1)
            frame = (frame - 1) % period + 1
            if frame > volume.frame_duration:
                frame = period - frame + 2
        yield frame + volume.frame_offset


def needed_files(block, scene):
    path = bpy.path.abspath(block.filepath, library=block.library)
    if isinstance(block, bpy.types.Volume) and block.is_sequence:
        return [frame_path(path, frame) for frame in volume_frames(block, scene)]
    if isinstance(block, bpy.types.Image) and block.source == "TILED":
        return [path.replace("<UDIM>", str(tile.number)) for tile in block.tiles]
    if getattr(block, "source", "") == "SEQUENCE":
        return any_frame_path(path)
    return [path]


def missing_paths(scene):
    missing = {}
    for collection in FILE_COLLECTIONS:
        for block in getattr(bpy.data, collection):
            if not block.filepath or block.filepath == "<builtin>" or getattr(block, "packed_file", None):
                continue
            if isinstance(block, bpy.types.Image) and block.source not in {"FILE", "SEQUENCE", "TILED", "MOVIE"}:
                continue
            absolute = not block.filepath.startswith("//")
            for path in needed_files(block, scene):
                path = os.path.normpath(path)
                if os.path.exists(path):
                    continue
                inside = path.startswith(PROJECT + os.sep)
                shown = os.path.relpath(path, PROJECT) if inside else path
                missing[shown] = {"path": shown, "absolute": absolute, "outsideProject": not inside}
    return list(missing.values())


def report():
    scene = bpy.context.scene
    render = scene.render
    scale = render.resolution_percentage / 100
    return {
        "blendPath": os.path.relpath(bpy.data.filepath, PROJECT),
        "engine": ENGINES.get(render.engine, "Other"),
        "frameStart": scene.frame_start,
        "frameEnd": scene.frame_end,
        "frameStep": scene.frame_step,
        "width": int(render.resolution_x * scale),
        "height": int(render.resolution_y * scale),
        "outputFormat": render.image_settings.file_format,
        "video": render.is_movie_format,
        "missing": missing_paths(scene),
    }


print("RENDAVIA_REPORT " + json.dumps(report(), separators=(",", ":")), flush=True)
