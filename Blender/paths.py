import os
import re

import bpy

PROJECT = os.path.normpath(os.environ["RENDAVIA_PROJECT"])
FILE_COLLECTIONS = ("libraries", "images", "movieclips", "sounds", "volumes", "cache_files", "fonts")
LAST_DIGITS = re.compile(r"(\d+)(?!\D*\d)")


def project_files():
    files = {}
    for folder, _, names in os.walk(PROJECT):
        for name in names:
            full = os.path.join(folder, name)
            files.setdefault(os.path.relpath(full, PROJECT).lower(), []).append(full)
    return files


def parts(path):
    return [part for part in re.split(r"[\\/]+", path) if part not in ("", ".", "..") and not part.endswith(":")]


def frame_pattern(name):
    match = LAST_DIGITS.search(name)
    if not match:
        return None
    return re.compile(re.escape(name[:match.start(1)]) + r"\d{%d}" % len(match.group(1)) + re.escape(name[match.end(1):]) + "$")


#! Finds the file by the longest end of its path that names one file of the project, ignoring the letter case and the slashes of Windows.
def find(files, path, sequence):
    names = [part.lower() for part in parts(path)]
    for start in range(len(names)):
        tail = "/".join(names[start:])
        found = [full for key, fulls in files.items() if key == tail or key.endswith("/" + tail) for full in fulls]
        if len(found) == 1:
            return found[0]
        if len(found) > 1:
            return None
    if sequence and names:
        pattern = frame_pattern(names[-1])
        folder = find(files, "/".join(names[:-1]) + "/x", False) if len(names) > 1 else None
        if pattern and folder:
            frames = sorted(full for fulls in files.values() for full in fulls
                            if os.path.dirname(full) == os.path.dirname(folder) and pattern.match(os.path.basename(full).lower()))
            return frames[0] if frames else None
    return None


#! Finds a bundled asset file of any Blender install, such as the node essentials, in the datafiles of the Blender that renders.
def bundled(path):
    names = parts(path)
    lowered = [part.lower() for part in names]
    for start in range(len(lowered) - 1):
        if lowered[start] == "datafiles" and lowered[start + 1] == "assets":
            found = os.path.join(bpy.utils.system_resource("DATAFILES"), "assets", *names[start + 2:])
            return found if os.path.isfile(found) else None
    return None


def lookup_path(block):
    path = block.filepath
    if isinstance(block, bpy.types.Image) and block.source == "TILED" and block.tiles:
        return path.replace("<UDIM>", str(block.tiles[0].number)), str(block.tiles[0].number)
    return path, None


def repair():
    files = None
    for collection in FILE_COLLECTIONS:
        for block in getattr(bpy.data, collection):
            if not block.filepath or block.filepath == "<builtin>" or getattr(block, "packed_file", None):
                continue
            path, tile = lookup_path(block)
            if os.path.exists(bpy.path.abspath(path, library=block.library)):
                continue
            found = bundled(path)
            if found:
                print(f"Rendavia: {block.filepath} is {found} of this Blender", flush=True)
                block.filepath = found
                if isinstance(block, bpy.types.Library):
                    block.reload()
                continue
            if files is None:
                files = project_files()
            sequence = getattr(block, "source", "") == "SEQUENCE" or getattr(block, "is_sequence", False)
            found = find(files, path, sequence)
            if not found:
                continue
            if tile:
                found = os.path.join(os.path.dirname(found), os.path.basename(found).replace(tile, "<UDIM>"))
            print(f"Rendavia: {block.filepath} is {os.path.relpath(found, PROJECT)} in the project", flush=True)
            block.filepath = found
            if isinstance(block, bpy.types.Library):
                block.reload()


repair()
