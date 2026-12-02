"""Convert Exact Maker exports for Cissia, Velina, or Jane Doe into a playable compAInion GLB."""

import argparse
import json
import struct
from collections import defaultdict
from pathlib import Path

import numpy as np

from apply_zzz_tail import add_accessor, read_glb, write_glb


CHARACTERS = {"cissia": "Cissia", "velina-m": "Velina", "janedoe": "JaneDoe"}

# These controls belong to Jane's default outfit and have no counterpart in Nocturne of Light.
JANE_DEFAULT_OUTFIT_CONTROLS = {
    *(f"Ctr_{side}_Boots_{i:02}" for side in "LR" for i in range(1, 6)),
    *(f"Skn_{side}_Elbow{i:02}" for side in "LR" for i in range(1, 3)),
    *(f"Ctr_{side}{i}_Jac_01" for side in "LR" for i in range(1, 4)),
    *(f"Ctr_{side}_Collar_{i:02}" for side in "LR" for i in (1, 3)),
    *(f"Ctr_M_Tie_{i:02}" for i in range(1, 4)),
    *(f"Skn_{side}_Tie_{i:02}" for side in "LR" for i in range(1, 3)),
    "Ctr_M_Jac_01", "Ctr_Mouse", "Ctr_Cam_01",
}

TRANSFORMS = (
    ("position", "translation", "VEC3", 3),
    ("quaternion", "rotation", "VEC4", 4),
    ("scale", "scale", "VEC3", 3),
)


def frame_nodes(frame):
    rig = frame["pose"]["exactRig"]
    if rig["version"] != 1 or not rig["nodes"]:
        raise ValueError("Expected a version 1 Exact rig on every keyframe")
    nodes = {tuple(node["path"]): node for node in rig["nodes"]}
    if len(nodes) != len(rig["nodes"]):
        raise ValueError("Duplicate node path in Exact rig")
    return nodes


def samples(frames, path, field, width):
    values = np.asarray([frame[path][field] for frame in frames], dtype=np.float32)
    if values.shape != (len(frames), width) or not np.isfinite(values).all():
        raise ValueError(f"Invalid {field} samples for {frames[0][path]['name']}")
    return values


def convert(project, doc, binary):
    character = CHARACTERS.get(project["sourceCharacterId"])
    if project["version"] != 1 or character is None:
        raise ValueError("Expected a Cissia, Velina, or Jane Doe Animation Maker project")
    keys = project["keyframes"]
    times = np.asarray([key["time"] for key in keys], dtype=np.float32)
    if (len(times) < 2 or not np.isfinite(times).all() or times[0] != 0
            or np.any(np.diff(times) <= 0)
            or not np.isclose(times[-1], float(project["duration"]), rtol=0, atol=1e-5)):
        raise ValueError("Expected increasing key times covering the project's full duration")

    frames = [frame_nodes(key) for key in keys]
    first = frames[0]
    if any(frame.keys() != first.keys() or any(node["name"] != first[path]["name"]
                                               for path, node in frame.items()) for frame in frames):
        raise ValueError("Exact rig paths or names changed between keyframes")

    targets = defaultdict(list)
    parents = {}
    nodes = doc["nodes"]
    for index, node in enumerate(nodes):
        targets[node.get("name")].append(index)
        parents.update((child, index) for child in node.get("children", []))

    face = f"{character}_Face"
    brow = f"{character}_Eyebrow"
    if face not in targets or (character != "JaneDoe" and brow not in targets):
        raise ValueError(f"Expected a base GLB for {character}")

    def target_index(name):
        candidates = targets[name]
        if len(candidates) != 1:
            raise ValueError(f"Expected exactly one matching {character} GLB node for {name}")
        return candidates[0]

    joints = {}
    for path, node in first.items():
        if "quaternion" in node:
            name = node["name"]
            if (character == "JaneDoe" and project["name"].startswith("JaneDoe_Default_Ani_")
                    and name in JANE_DEFAULT_OUTFIT_CONTROLS and name not in targets):
                continue
            joints[path] = target_index(name.replace("_", " ") if name.startswith("Bip001_") else name)
    if not joints or len(set(joints.values())) != len(joints):
        raise ValueError("Expected distinct target joints for the captured bones")
    for path, target in joints.items():
        source_parent = next((joints[path[:depth]] for depth in range(len(path) - 1, 0, -1)
                              if path[:depth] in joints), None)
        if (source_parent is not None and parents.get(target) != source_parent) or "matrix" in nodes[target]:
            raise ValueError(f"Incompatible transform hierarchy for {nodes[target]['name']}")

    animation = dict(name=project["name"], extras="WaifuAI exact rig v1", channels=[], samplers=[])
    time_accessor = add_accessor(doc, binary, times, "SCALAR")

    def add_track(target, field, values, kind):
        data = values.ravel() if kind == "SCALAR" else values
        output = add_accessor(doc, binary, data, kind)
        sampler = len(animation["samplers"])
        animation["samplers"].append(dict(input=time_accessor, output=output, interpolation="LINEAR"))
        animation["channels"].append(dict(sampler=sampler, target=dict(node=target, path=field)))
        # Use the first clip's opening pose as the model's default pose.
        if not doc["animations"]:
            nodes[target][field] = values[0].tolist()

    for path, target in joints.items():
        for field, dest, kind, width in TRANSFORMS:
            values = samples(frames, path, field, width)
            if field == "quaternion":
                lengths = np.linalg.norm(values, axis=1)
                if np.any(lengths < 1e-6):
                    raise ValueError(f"Invalid quaternion for {nodes[target]['name']}")
                values /= lengths[:, None]
                for i in range(1, len(values)):
                    if np.dot(values[i - 1], values[i]) < 0:
                        values[i] *= -1
            add_track(target, dest, values, kind)

    # The viewer GLB uses one face mesh with three primitives. Maker stores
    # each primitive as a separate mesh with a copy of the same morph weights.
    morph_paths = defaultdict(list)
    for path, node in first.items():
        if "weights" in node:
            morph_paths[node["name"]].append(path)
    morph_groups = [(face, tuple(f"{face}_{i}" for i in range(1, 4)))]
    if brow in targets:
        morph_groups.append((brow, (brow,)))
    for name, source_names in morph_groups:
        target = target_index(name)
        mesh = doc["meshes"][nodes[target]["mesh"]]
        width = len(mesh["primitives"][0]["targets"])
        if not width or any(len(primitive["targets"]) != width for primitive in mesh["primitives"]):
            raise ValueError(f"Incompatible morph target counts for {name}")
        if any(len(morph_paths[entry]) != 1 for entry in source_names):
            raise ValueError(f"Expected one captured morph source for each part of {name}")
        values, *copies = [samples(frames, morph_paths[entry][0], "weights", width) for entry in source_names]
        if any(not np.array_equal(values, copy) for copy in copies):
            raise ValueError(f"The split source meshes have different morph samples for {name}")
        add_track(target, "weights", values, "SCALAR")

    doc["animations"].append(animation)
    return len(keys), len(joints)


def configure_scene(doc, hide_items, multiple_clips):
    nodes = doc["nodes"]
    names = {node.get("name"): index for index, node in enumerate(nodes)}
    if multiple_clips:
        nodes[names["Bip001"]]["extras"] = "WaifuAI follow root v1"
    if not hide_items and not multiple_clips:
        return
    parents = {child: index for index, node in enumerate(nodes) for child in node.get("children", [])}
    for name in ("Cissia_Item_1", "Cissia_Item_2"):
        if name not in names:
            continue
        item = names[name]
        if hide_items:
            nodes[parents[item]]["children"].remove(item)
        else:
            # Some clips park loose items far away from the character.
            nodes[item]["extras"] = "WaifuAI exclude from framing v1"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("base_glb", type=Path)
    parser.add_argument("maker_json", type=Path)
    parser.add_argument("output_glb", type=Path)
    parser.add_argument("--clip", action="append", type=Path, default=[], help="Add another Exact JSON clip")
    parser.add_argument("--hide-items", action="store_true", help="Omit Cissia's two loose prop meshes")
    args = parser.parse_args()
    if args.output_glb.exists():
        parser.error("Choose a new output GLB path.")
    try:
        doc, binary = read_glb(args.base_glb)
        doc["animations"] = []
        sources = [args.maker_json, *args.clip]
        names = set()
        for source in sources:
            try:
                project = json.loads(source.read_text(encoding="utf-8-sig"))
                name = project["name"]
                if not isinstance(name, str) or not name.strip() or name in names:
                    raise ValueError("Expected a nonempty, unique clip name")
                frames, joints = convert(project, doc, binary)
                names.add(name)
            except (OSError, ValueError, KeyError, TypeError) as error:
                raise ValueError(f"{source.name}: {error}") from error
            print(f"{name}: {frames} frames, {joints} bones, and facial morph tracks.")
        configure_scene(doc, args.hide_items, len(sources) > 1)
        write_glb(args.output_glb, doc, binary)
    except (OSError, ValueError, KeyError, TypeError, struct.error) as error:
        parser.error(str(error))
    print(f"Imported {len(sources)} clip(s) into {args.output_glb}.")


if __name__ == "__main__":
    main()
