"""Bake saved Cissia tail poses into a matching compAInion animated GLB."""

import argparse
import json
import struct
from pathlib import Path

import numpy as np
from scipy.spatial.transform import Rotation, Slerp


TAIL_NAMES = tuple(f"Skn_Tail_{index:02d}" for index in range(1, 14))


def read_glb(path):
    raw = path.read_bytes()
    magic, version, total, size, kind = struct.unpack_from("<4sIII4s", raw)
    if (magic, version, total, kind) != (b"glTF", 2, len(raw), b"JSON"):
        raise ValueError("Expected a standard glTF 2.0 binary file")
    doc = json.loads(raw[20:20 + size])
    length, kind = struct.unpack_from("<I4s", raw, 20 + size)
    if kind != b"BIN\0" or len(doc["buffers"]) != 1 or length != len(raw) - 28 - size:
        raise ValueError("Expected one embedded GLB buffer")
    return doc, bytearray(raw[28 + size:])


def add_accessor(doc, binary, values, kind):
    data = np.asarray(values, dtype="<f4")
    binary.extend(bytes(-len(binary) % 4))
    view = len(doc["bufferViews"])
    doc["bufferViews"].append(dict(buffer=0, byteOffset=len(binary), byteLength=data.nbytes))
    binary.extend(data.tobytes())
    index = len(doc["accessors"])
    accessor = dict(bufferView=view, componentType=5126, count=len(data), type=kind)
    if kind == "SCALAR":
        accessor.update(min=[float(data.min())], max=[float(data.max())])
    doc["accessors"].append(accessor)
    return index


def write_glb(path, doc, binary):
    doc["buffers"][0]["byteLength"] = len(binary)
    meta = json.dumps(doc, separators=(",", ":"), ensure_ascii=False).encode("utf-8")
    meta += b" " * (-len(meta) % 4)
    with path.open("xb") as out:
        out.write(struct.pack("<4sIII4s", b"glTF", 2, 28 + len(meta) + len(binary), len(meta), b"JSON"))
        out.write(meta)
        out.write(struct.pack("<I4s", len(binary), b"BIN\0"))
        out.write(binary)


def build_samples(project, duration):
    frames = sorted(project.get("waifuTailKeyframes", []), key=lambda frame: frame["time"])
    if not frames or not any(frame["extraBoneAngles"] for frame in frames):
        raise ValueError("The project has no saved tail poses")
    times = np.asarray([frame["time"] for frame in frames], dtype=float)
    if not np.isfinite(times).all() or times[0] < 0 or times[-1] > duration + 1e-4:
        raise ValueError("Tail keys must have unique times within the animation")
    times[-1] = min(times[-1], duration)
    if np.any(np.diff(times) <= 0):
        raise ValueError("Tail keys must have unique times within the animation")
    angles = np.zeros((len(frames), len(TAIL_NAMES), 3))
    for i, frame in enumerate(frames):
        edits = dict(frame["extraBoneAngles"])
        if len(edits) != len(frame["extraBoneAngles"]) or edits.keys() - set(TAIL_NAMES):
            raise ValueError("Unexpected or duplicate Cissia tail bone")
        for name, rotation in edits.items():
            angles[i, TAIL_NAMES.index(name)] = [rotation["bend"], rotation["swing"], rotation["twist"]]
    if not np.isfinite(angles).all() or np.any(np.abs(angles) > 180):
        raise ValueError("Invalid tail angles")

    fps = float(project["fps"])
    if not np.isfinite(fps) or not 1 <= fps <= 120:
        raise ValueError("Expected an animation frame rate between 1 and 120 fps")
    output_times = np.unique(np.asarray([0, duration, *times, *np.arange(0, duration, 1 / fps)], dtype=np.float32))
    sampled = []
    for i in range(len(TAIL_NAMES)):
        rotations = Rotation.from_euler("ZYX", angles[:, i], degrees=True)
        if len(times) == 1:
            sampled.append(Rotation.from_quat(np.repeat(rotations.as_quat(), len(output_times), axis=0)))
            continue
        if project.get("loop") and (times[0] > 0 or times[-1] < duration):
            # Bridge the first and last authored poses across the loop boundary.
            key_times = list(times)
            keys = list(rotations.as_quat())
            if times[0] > 0:
                key_times.insert(0, times[-1] - duration)
                keys.insert(0, keys[-1])
            if times[-1] < duration:
                key_times.append(times[0] + duration)
                keys.append(rotations.as_quat()[0])
            evaluate = np.clip(output_times.astype(float), key_times[0], key_times[-1])
            sampled.append(Slerp(key_times, Rotation.from_quat(keys))(evaluate))
        else:
            evaluate = np.clip(output_times.astype(float), times[0], times[-1])
            sampled.append(Slerp(times, rotations)(evaluate))
    return output_times, sampled


def bake_tail(doc, binary, animation, times, offsets):
    names = {node.get("name"): index for index, node in enumerate(doc["nodes"])}
    tail = [names[name] for name in TAIL_NAMES]
    parents = {child: index for index, node in enumerate(doc["nodes"]) for child in node.get("children", [])}
    if len({parents[i] for i in tail}) != 1:
        raise ValueError("Expected Cissia's sibling tail controls")
    rest = [doc["nodes"][index] for index in tail]
    points = np.asarray([node["translation"] for node in rest])
    posed = np.repeat(points[:1], len(times), axis=0)
    rest_rotations = Rotation.from_quat([node["rotation"] for node in rest])
    tail_set = set(tail)
    old_samplers = animation["samplers"]
    kept = [channel for channel in animation["channels"] if
            channel["target"]["node"] not in tail_set or channel["target"]["path"] not in {"rotation", "translation"}]
    sampler_map = {old: new for new, old in enumerate(sorted({channel["sampler"] for channel in kept}))}
    animation["samplers"] = [old_samplers[old] for old in sampler_map]
    for channel in kept:
        channel["sampler"] = sampler_map[channel["sampler"]]
    animation["channels"] = kept

    input_accessor = add_accessor(doc, binary, times, "SCALAR")
    for part, index in enumerate(tail):
        rotation = rest_rotations[part] * offsets[part]
        for path, values, kind in (("rotation", rotation.as_quat(), "VEC4"), ("translation", posed, "VEC3")):
            output = add_accessor(doc, binary, values, kind)
            sampler = len(animation["samplers"])
            animation["samplers"].append(dict(input=input_accessor, output=output, interpolation="LINEAR"))
            animation["channels"].append(dict(sampler=sampler, target=dict(node=index, path=path)))
        if part + 1 < len(tail):
            # The rig uses sibling joints. Carry each segment with its
            # controller so the edited tail bends without stretching.
            delta = rotation * rest_rotations[part].inv()
            posed = posed + delta.apply(points[part + 1] - points[part])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("animation_glb", type=Path)
    parser.add_argument("merged_tail_json", type=Path)
    parser.add_argument("output_glb", type=Path)
    args = parser.parse_args()
    if args.output_glb.exists():
        parser.error("Choose a new output GLB path.")
    try:
        project = json.loads(args.merged_tail_json.read_text(encoding="utf-8-sig"))
        if project.get("version") != 1 or project.get("sourceCharacterId") != "cissia":
            raise ValueError("Expected a merged Cissia Animation Maker export")
        doc, binary = read_glb(args.animation_glb)
        animation = next((a for a in doc.get("animations", []) if a.get("name") == project.get("name")), None)
        if animation is None:
            raise ValueError("Convert the matching body animation to GLB first. No clip with the same name was found.")
        duration = max(doc["accessors"][sampler["input"]]["max"][0] for sampler in animation["samplers"])
        if not np.isfinite(duration) or abs(duration - project["duration"]) > 0.04:
            raise ValueError("The GLB clip and Maker project have different durations")
        times, offsets = build_samples(project, duration)
        bake_tail(doc, binary, animation, times, offsets)

        write_glb(args.output_glb, doc, binary)
    except (OSError, ValueError, KeyError, TypeError, struct.error) as error:
        parser.error(str(error))
    print(f"Baked {len(project['waifuTailKeyframes'])} authored poses into {len(TAIL_NAMES)} tail joints.")


if __name__ == "__main__":
    main()
