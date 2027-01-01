"""Convert the 60 Hz Hard Training BVH directly to VIAN v4. Requires numpy and scipy."""
import argparse
import io
import struct
import sys
from pathlib import Path

import numpy as np
from scipy.spatial.transform import Rotation

sys.path.insert(0, str(Path(__file__).resolve().parent))
from vmd_to_vian import build_vian_v4_entries, joaat, K_CLIP_METRES


def load_bvh(path):
    hierarchy, motion = path.read_text(encoding="ascii").split("MOTION")
    count, period, rows = motion.strip().split("\n", 2)
    frames = int(count.split(":")[1])
    fps = round(1 / float(period.split(":")[1]), 6)
    values = np.loadtxt(io.StringIO(rows))
    if (frames, fps) != (8052, 60) or values.shape != (frames, 81) or not np.isfinite(values).all():
        raise ValueError("Expected the complete 26-joint 60 fps loop")
    stack, world, offset = [], {}, 0
    for line in hierarchy.splitlines():
        words = line.split()
        if words[0] in ("ROOT", "JOINT"):
            name = words[1]
        elif words[0] == "End":
            name = "End"
        elif words[0] == "{":
            stack.append(name)
        elif words[0] == "}":
            stack.pop()
        elif words[0] == "CHANNELS":
            if len(stack) == 1:
                if words[2:5] != ["Xposition", "Yposition", "Zposition"]:
                    raise ValueError("Expected XYZ translation in centimetres")
                offset = 3
            order = "".join(w[0] for w in words[-3:])
            r = Rotation.from_euler(order, values[:, offset:offset + 3], degrees=True)
            offset += 3
            world[name] = r if len(stack) == 1 else world[stack[-2]] * r
    if offset != values.shape[1] or stack:
        raise ValueError("Malformed hierarchy")
    return world, values[:, :3] * .01, fps


def convert(source, dest):
    joints, root, fps = load_bvh(source)
    # The supplied BVH uses a T pose. Its world-space rotations include limb twist.
    specs, index = build_vian_v4_entries(arm_apose_deg=0)
    world = {"Pelvis": joints["Hips"], "Spine_Root": joints["Hips"],
             "Neck0": joints["Neck"], "Neck2": joints["Neck"], "Head": joints["Head"]}
    for i in range(6):
        start, end = ("Hips", "Spine") if i < 3 else ("Spine", "Chest")
        delta = joints[start].inv() * joints[end]
        world["Spine" + str(i)] = joints[start] * Rotation.from_rotvec(
            delta.as_rotvec() * ((i % 3 + 1) / 3))
    for side, label, sign in (("Left", "L_", -1), ("Right", "R_", 1)):
        specs[index["SKEL_" + label + "Clavicle"]].dir_s = (sign, 0, 0)
        specs[index["SKEL_" + label + "Foot"]].dir_s = tuple(
            np.array([0, .145, -.085]) / np.hypot(.145, .085))
        for bone, node in (("Clavicle", "Shoulder"), ("UpperArm", "Arm"),
                           ("Forearm", "ForeArm"), ("Hand", "Hand"),
                           ("Thigh", "UpLeg"), ("Calf", "Leg"),
                           ("Foot", "Foot"), ("Toe0", "ToeBase")):
            world[label + bone] = joints[side + node]
    # BVH left/up/forward to VIAN right/forward/up. Preserve the 95.5 cm hip rest height.
    basis = np.array([[-1., 0., 0.], [0., 0., 1.], [0., 1., 0.]])
    payload = np.empty((len(root), 3 + 4 * len(specs)), dtype="<f4")
    payload[:, :3] = (root - [0., .955, 0.]) @ basis.T
    header = struct.pack("<4sIfIIIII9f", b"VIAN", 4, fps, len(root), len(specs), 1, 0,
                         K_CLIP_METRES, *np.eye(3).flat)
    table = bytearray()
    for i, entry in enumerate(specs):
        name = entry.gta_name.removeprefix("SKEL_")
        if "Finger" in name:
            name = name[:2] + "Hand"
        q = Rotation.from_matrix(basis @ world[name].as_matrix() @ basis.T).as_quat()
        q[1:] *= np.cumprod(np.where((q[1:] * q[:-1]).sum(axis=1) < 0, -1., 1.))[:, None]
        if np.min((q * np.roll(q, 1, axis=0)).sum(axis=1)) < .97:
            raise ValueError("Unexpected discontinuity in " + name)
        payload[:, 3 + 4*i:7 + 4*i] = q
        table += struct.pack("<IIiiI6f", joaat(entry.gta_name), 0, entry.parent_idx,
                             entry.child_idx, entry.flags, *entry.dir_s, *entry.palm_s)
    dest.parent.mkdir(exist_ok=True, parents=True)
    dest.write_bytes(header + table + payload.tobytes())
    print(f"{len(root)} frames / {fps:g} fps / {len(specs)} bones / {len(root)/fps:g} s")


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("bvh", type=Path)
    cli.add_argument("output", type=Path)
    args = cli.parse_args()
    convert(args.bvh, args.output)
