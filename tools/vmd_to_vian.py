#!/usr/bin/env python3
"""Convert MMD Vocaloid Motion Data (.vmd) into VI-Emotes / VI-GangnamStyle VIAN v4 (.dat).

Coordinate conventions (verified algebraically and kinematically against pose_core.hpp):
  - MMD space: DirectX left-handed Y-up (+X = char left, +Y = up, -Z = char forward).
    A VMD quaternion q_mmd = (qx, qy, qz, qw) rotates vectors via Hamilton q * v * conj(q).
  - VIAN v4 clip model space S (body = Identity): right-handed Z-up
    (+X = char right, +Y = char forward, +Z = up).
  - Vector map M (det = -1): (x_s, y_s, z_s) = (-x_m, -z_m, +y_m) * scale_m
  - Quaternion map (conjugation M * R(q) * M^T): q_s = (+qx, +qz, -qy, +qw)

Features:
  - Exact VMD cubic Bezier curve interpolation for X, Y, Z, and Rotation channels.
  - Supports both baked FK leg bones and IK-only VMDs (automatic 2-bone analytical leg IK
    from 左足ＩＫ / 右足ＩＫ when FK thigh/knee angles are near-identity).
  - Maps full humanoid hierarchy: Pelvis, Spine, Chest, Neck, Head, Clavicles, Arms, Hands,
    all 30 finger bones, Thighs, Calves, Feet, and Toes.
  - Emits VIAN v4 with source Tda Miku Append A-pose rest directions and palm normals so
    pose_core.hpp automatically retargets onto any GTA VI ped skeleton without arm droop.

License: MITNC-1.1
"""

from __future__ import annotations

import argparse
import bisect
import math
import struct
import zipfile
from dataclasses import dataclass
from pathlib import Path
from typing import Dict, List, Optional, Sequence, Tuple

Vec3 = Tuple[float, float, float]
Quat = Tuple[float, float, float, float]  # (x, y, z, w)

# VIAN flags (matching third_party/vi_emotes/pose_core.hpp)
K_ALIGN_NONE = 0
K_ALIGN_CHILD = 1
K_ALIGN_PARENT = 2
K_ALIGN_AXIS = 3
K_PELVIS = 4
K_CLIP_METRES = 1


def joaat(text: str) -> int:
    h = 0
    for b in text.lower().encode("ascii"):
        h = (h + b) & 0xFFFFFFFF
        h = (h + (h << 10)) & 0xFFFFFFFF
        h ^= (h >> 6)
    h = (h + (h << 3)) & 0xFFFFFFFF
    h ^= (h >> 11)
    h = (h + (h << 15)) & 0xFFFFFFFF
    return h


# ---- Vector & Quaternion Math ---------------------------------------------------------------

def v_add(a: Vec3, b: Vec3) -> Vec3:
    return (a[0] + b[0], a[1] + b[1], a[2] + b[2])


def v_sub(a: Vec3, b: Vec3) -> Vec3:
    return (a[0] - b[0], a[1] - b[1], a[2] - b[2])


def v_mul(a: Vec3, s: float) -> Vec3:
    return (a[0] * s, a[1] * s, a[2] * s)


def v_dot(a: Vec3, b: Vec3) -> float:
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def v_cross(a: Vec3, b: Vec3) -> Vec3:
    return (
        a[1] * b[2] - a[2] * b[1],
        a[2] * b[0] - a[0] * b[2],
        a[0] * b[1] - a[1] * b[0],
    )


def v_len(a: Vec3) -> float:
    return math.sqrt(v_dot(a, a))


def v_norm(a: Vec3) -> Vec3:
    l = v_len(a)
    return (a[0] / l, a[1] / l, a[2] / l) if l > 1e-8 else (0.0, 0.0, 0.0)


def q_norm(q: Quat) -> Quat:
    l = math.sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3])
    if l < 1e-8:
        return (0.0, 0.0, 0.0, 1.0)
    inv = 1.0 / l
    return (q[0] * inv, q[1] * inv, q[2] * inv, q[3] * inv)


def q_mul(a: Quat, b: Quat) -> Quat:
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    return (
        aw * bx + ax * bw + ay * bz - az * by,
        aw * by - ax * bz + ay * bw + az * bx,
        aw * bz + ax * by - ay * bx + az * bw,
        aw * bw - ax * bx - ay * by - az * bz,
    )


def q_conj(q: Quat) -> Quat:
    return (-q[0], -q[1], -q[2], q[3])


def q_rot(q: Quat, v: Vec3) -> Vec3:
    x, y, z, w = q
    vx, vy, vz = v
    tx = 2.0 * (y * vz - z * vy)
    ty = 2.0 * (z * vx - x * vz)
    tz = 2.0 * (x * vy - y * vx)
    return (
        vx + w * tx + (y * tz - z * ty),
        vy + w * ty + (z * tx - x * tz),
        vz + w * tz + (x * ty - y * tx),
    )


def q_slerp(a: Quat, b: Quat, t: float) -> Quat:
    d = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]
    if d < 0.0:
        b = (-b[0], -b[1], -b[2], -b[3])
        d = -d
    if d > 0.9995:
        return q_norm((
            a[0] + (b[0] - a[0]) * t,
            a[1] + (b[1] - a[1]) * t,
            a[2] + (b[2] - a[2]) * t,
            a[3] + (b[3] - a[3]) * t,
        ))
    th = math.acos(min(1.0, max(-1.0, d)))
    s = math.sin(th)
    wa = math.sin((1.0 - t) * th) / s
    wb = math.sin(t * th) / s
    return q_norm((
        a[0] * wa + b[0] * wb,
        a[1] * wa + b[1] * wb,
        a[2] * wa + b[2] * wb,
        a[3] * wa + b[3] * wb,
    ))


def q_from_to(a: Vec3, b: Vec3) -> Quat:
    a = v_norm(a)
    b = v_norm(b)
    d = v_dot(a, b)
    if d < -0.9999:
        axis = v_cross(a, (1.0, 0.0, 0.0))
        if v_len(axis) < 1e-3:
            axis = v_cross(a, (0.0, 1.0, 0.0))
        axis = v_norm(axis)
        return (axis[0], axis[1], axis[2], 0.0)
    c = v_cross(a, b)
    return q_norm((c[0], c[1], c[2], 1.0 + d))


def q_axis_angle(axis: Vec3, rad: float) -> Quat:
    ax = v_norm(axis)
    h = 0.5 * rad
    s = math.sin(h)
    return q_norm((ax[0] * s, ax[1] * s, ax[2] * s, math.cos(h)))


def mmd_pos_to_s(p: Vec3, scale_m: float) -> Vec3:
    return (-p[0] * scale_m, -p[2] * scale_m, p[1] * scale_m)


def mmd_quat_to_s(q: Quat) -> Quat:
    # M * R_mmd(q) * M^T for M = [[-1,0,0],[0,0,-1],[0,1,0]] (det = -1)
    return q_norm((q[0], q[2], -q[1], q[3]))


# ---- VMD Parser & Cubic Bezier Evaluator ----------------------------------------------------

@dataclass
class VmdKey:
    frame: int
    pos: Vec3
    rot: Quat
    # Bezier control points (x1, y1, x2, y2) normalized [0..1] for X, Y, Z, R
    bz_x: Tuple[float, float, float, float]
    bz_y: Tuple[float, float, float, float]
    bz_z: Tuple[float, float, float, float]
    bz_r: Tuple[float, float, float, float]


def eval_vmd_bezier(x: float, x1: float, y1: float, x2: float, y2: float) -> float:
    if x <= 0.0:
        return 0.0
    if x >= 1.0:
        return 1.0
    if abs(x1 - y1) < 1e-4 and abs(x2 - y2) < 1e-4:
        return x
    # Solve cubic Bezier X(t) = 3(1-t)^2*t*x1 + 3(1-t)*t^2*x2 + t^3 = x via Newton-Raphson + bisection
    lo, hi = 0.0, 1.0
    t = x
    for _ in range(12):
        mt = 1.0 - t
        bx = 3.0 * mt * mt * t * x1 + 3.0 * mt * t * t * x2 + t * t * t
        err = bx - x
        if abs(err) < 1e-5:
            break
        if err < 0.0:
            lo = t
        else:
            hi = t
        dbx = 3.0 * mt * mt * x1 + 6.0 * mt * t * (x2 - x1) + 3.0 * t * t * (1.0 - x2)
        if dbx > 1e-5:
            nt = t - err / dbx
            t = nt if lo < nt < hi else 0.5 * (lo + hi)
        else:
            t = 0.5 * (lo + hi)
    mt = 1.0 - t
    return 3.0 * mt * mt * t * y1 + 3.0 * mt * t * t * y2 + t * t * t


def parse_vmd(raw: bytes) -> Tuple[str, Dict[str, List[VmdKey]], int]:
    if len(raw) < 54 or not raw[:25].startswith(b"Vocaloid Motion Data"):
        raise ValueError("Not a valid MMD VMD file")
    model = raw[30:50].split(b"\x00", 1)[0].decode("cp932", "replace")
    count = struct.unpack_from("<I", raw, 50)[0]
    expected_end = 54 + count * 111
    if len(raw) < expected_end:
        raise ValueError(f"Truncated VMD: need {expected_end} bytes, got {len(raw)}")

    tracks: Dict[str, List[VmdKey]] = {}
    max_frame = 0
    off = 54
    for _ in range(count):
        name = raw[off : off + 15].split(b"\x00", 1)[0].decode("cp932", "replace")
        fnum, px, py, pz, qx, qy, qz, qw = struct.unpack_from("<I7f", raw, off + 15)
        interp = raw[off + 47 : off + 111]
        off += 111

        # VMD 64-byte interpolation table layout (row-major 4 channels x 4 corners):
        # X: (0, 4, 8, 12), Y: (1, 5, 9, 13), Z: (2, 6, 10, 14), R: (3, 7, 11, 15)
        def bz(ch: int) -> Tuple[float, float, float, float]:
            return (
                interp[ch] / 127.0,
                interp[ch + 4] / 127.0,
                interp[ch + 8] / 127.0,
                interp[ch + 12] / 127.0,
            )

        key = VmdKey(
            frame=fnum,
            pos=(px, py, pz),
            rot=q_norm((qx, qy, qz, qw)),
            bz_x=bz(0),
            bz_y=bz(1),
            bz_z=bz(2),
            bz_r=bz(3),
        )
        tracks.setdefault(name, []).append(key)
        if fnum > max_frame:
            max_frame = fnum

    # Sort and deduplicate frames per bone track
    for name, keys in tracks.items():
        keys.sort(key=lambda k: k.frame)
        dedup: List[VmdKey] = []
        for k in keys:
            if dedup and dedup[-1].frame == k.frame:
                dedup[-1] = k
            else:
                dedup.append(k)
        tracks[name] = dedup

    return model, tracks, max_frame


class TrackSampler:
    def __init__(self, tracks: Dict[str, List[VmdKey]]) -> None:
        self.tracks = tracks
        self.frames: Dict[str, List[int]] = {
            name: [k.frame for k in keys] for name, keys in tracks.items()
        }

    def sample(self, name: str, frame: int) -> Tuple[Vec3, Quat]:
        keys = self.tracks.get(name)
        if not keys:
            return (0.0, 0.0, 0.0), (0.0, 0.0, 0.0, 1.0)
        flist = self.frames[name]
        if frame <= flist[0]:
            return keys[0].pos, keys[0].rot
        if frame >= flist[-1]:
            return keys[-1].pos, keys[-1].rot
        idx = bisect.bisect_right(flist, frame) - 1
        k0 = keys[idx]
        if k0.frame == frame:
            return k0.pos, k0.rot
        k1 = keys[idx + 1]
        u = (frame - k0.frame) / float(k1.frame - k0.frame)
        tx = eval_vmd_bezier(u, *k1.bz_x)
        ty = eval_vmd_bezier(u, *k1.bz_y)
        tz = eval_vmd_bezier(u, *k1.bz_z)
        tr = eval_vmd_bezier(u, *k1.bz_r)
        pos = (
            k0.pos[0] + (k1.pos[0] - k0.pos[0]) * tx,
            k0.pos[1] + (k1.pos[1] - k0.pos[1]) * ty,
            k0.pos[2] + (k1.pos[2] - k0.pos[2]) * tz,
        )
        rot = q_slerp(k0.rot, k1.rot, tr)
        return pos, rot

    def max_angle_deg(self, name: str) -> float:
        keys = self.tracks.get(name)
        if not keys:
            return 0.0
        mx = 0.0
        for k in keys:
            ang = 2.0 * math.degrees(math.acos(min(1.0, abs(k.rot[3]))))
            if ang > mx:
                mx = ang
        return mx


# ---- Optional 2-bone Analytical Leg IK Solver (for IK-only VMDs) ----------------------------

def solve_leg_ik_mmd(
    hip_pos: Vec3,
    target_ankle: Vec3,
    l_thigh: float,
    l_shin: float,
    pole_hint_fwd: Vec3,
) -> Tuple[Quat, Quat]:
    """Returns (q_thigh_world, q_knee_world) in MMD space for a straight-down (-Y) rest leg."""
    vec = v_sub(target_ankle, hip_pos)
    dist = v_len(vec)
    max_reach = (l_thigh + l_shin) * 0.999
    min_reach = abs(l_thigh - l_shin) + 0.05
    d = max(min_reach, min(max_reach, dist))
    dir_ht = v_norm(vec) if dist > 1e-5 else (0.0, -1.0, 0.0)

    cos_a = (l_thigh * l_thigh + d * d - l_shin * l_shin) / (2.0 * l_thigh * d)
    cos_a = max(-1.0, min(1.0, cos_a))
    sin_a = math.sqrt(max(0.0, 1.0 - cos_a * cos_a))

    # Project pole_hint perpendicular to hip->ankle direction
    pole = v_sub(pole_hint_fwd, v_mul(dir_ht, v_dot(pole_hint_fwd, dir_ht)))
    if v_len(pole) < 1e-4:
        pole = (0.0, 0.0, -1.0)
    else:
        pole = v_norm(pole)

    thigh_dir = v_norm(v_add(v_mul(dir_ht, cos_a), v_mul(pole, sin_a)))
    knee_pos = v_add(hip_pos, v_mul(thigh_dir, l_thigh))
    shin_dir = v_norm(v_sub(v_add(hip_pos, v_mul(dir_ht, d)), knee_pos))

    q_thigh = q_from_to((0.0, -1.0, 0.0), thigh_dir)
    # Twist thigh around thigh_dir so local +X aligns with the sagittal knee-hinge axis
    # cross(dir_ht, pole) — stays smooth and singularity-free even when leg is fully straight
    # during 180-degree pelvis spins.
    knee_axis_rest = q_rot(q_thigh, (1.0, 0.0, 0.0))
    desired_axis = v_norm(v_cross(dir_ht, pole))
    if v_len(desired_axis) > 1e-4:
        p0 = v_norm(v_sub(knee_axis_rest, v_mul(thigh_dir, v_dot(knee_axis_rest, thigh_dir))))
        p1 = v_norm(v_sub(desired_axis, v_mul(thigh_dir, v_dot(desired_axis, thigh_dir))))
        if v_len(p0) > 1e-4 and v_len(p1) > 1e-4:
            tw = math.atan2(v_dot(v_cross(p0, p1), thigh_dir), v_dot(p0, p1))
            q_thigh = q_norm(q_mul(q_axis_angle(thigh_dir, tw), q_thigh))

    # Knee bend relative to thigh
    shin_in_thigh = q_rot(q_conj(q_thigh), shin_dir)
    q_knee_local = q_from_to((0.0, -1.0, 0.0), shin_in_thigh)
    q_knee = q_norm(q_mul(q_thigh, q_knee_local))
    return q_thigh, q_knee


# ---- VIAN v4 Skeleton Entry Layout (GTA VI RAGE9 SKEL_* <-> MMD Tda Miku Append) ------------

@dataclass
class BoneEntrySpec:
    gta_name: str
    parent_idx: int
    child_idx: int
    flags: int
    dir_s: Vec3
    palm_s: Vec3


def build_vian_v4_entries(arm_apose_deg: float = 36.0) -> Tuple[List[BoneEntrySpec], Dict[str, int]]:
    """Builds the ordered VIAN v4 entry table matching GTA VI's SKEL_* skeleton & Tda Miku A-pose."""
    rad = math.radians(arm_apose_deg)
    ca, sa = math.cos(rad), math.sin(rad)

    dir_l_arm: Vec3 = (-ca, 0.0, -sa)
    dir_r_arm: Vec3 = (ca, 0.0, -sa)
    # Match pose_core.hpp line 930: cross(index - pinky, middle - hand) == cross(fwd_S, dir_hand)
    palm_l: Vec3 = v_norm(v_cross((0.0, 1.0, 0.0), dir_l_arm))
    palm_r: Vec3 = v_norm(v_cross((0.0, 1.0, 0.0), dir_r_arm))

    dir_l_clav: Vec3 = v_norm((-0.98, 0.0, -0.18))
    dir_r_clav: Vec3 = v_norm((0.98, 0.0, -0.18))
    dir_l_foot: Vec3 = v_norm((0.0, 0.90, -0.44))
    dir_r_foot: Vec3 = v_norm((0.0, 0.90, -0.44))
    dir_down: Vec3 = (0.0, 0.0, -1.0)
    zero: Vec3 = (0.0, 0.0, 0.0)

    specs: List[BoneEntrySpec] = []
    idx: Dict[str, int] = {}

    def add(name: str, parent: Optional[str], flags: int, dir_s: Vec3 = zero, palm_s: Vec3 = zero) -> int:
        p = idx[parent] if parent is not None else -1
        i = len(specs)
        specs.append(BoneEntrySpec(name, p, -1, flags, dir_s, palm_s))
        idx[name] = i
        return i

    # Spine & Head (0..10)
    add("SKEL_Pelvis", None, K_PELVIS)
    add("SKEL_Spine_Root", None, K_PELVIS)
    add("SKEL_Spine0", "SKEL_Spine_Root", K_ALIGN_NONE)
    add("SKEL_Spine1", "SKEL_Spine0", K_ALIGN_NONE)
    add("SKEL_Spine2", "SKEL_Spine1", K_ALIGN_NONE)
    add("SKEL_Spine3", "SKEL_Spine2", K_ALIGN_NONE)
    add("SKEL_Spine4", "SKEL_Spine3", K_ALIGN_NONE)
    add("SKEL_Spine5", "SKEL_Spine4", K_ALIGN_NONE)
    add("SKEL_Neck0", "SKEL_Spine5", K_ALIGN_NONE)
    add("SKEL_Neck2", "SKEL_Neck0", K_ALIGN_NONE)
    add("SKEL_Head", "SKEL_Neck2", K_ALIGN_NONE)

    # Left Arm & Fingers
    add("SKEL_L_Clavicle", "SKEL_Spine5", K_ALIGN_AXIS, dir_l_clav)
    add("SKEL_L_UpperArm", "SKEL_L_Clavicle", K_ALIGN_AXIS, dir_l_arm)
    add("SKEL_L_Forearm", "SKEL_L_UpperArm", K_ALIGN_AXIS, dir_l_arm)
    add("SKEL_L_Hand", "SKEL_L_Forearm", K_ALIGN_AXIS, dir_l_arm, palm_l)
    for fi, jcount in ((0, 3), (1, 3), (2, 3), (3, 3), (4, 3)):
        parent_f = "SKEL_L_Hand"
        for ji in range(jcount):
            fname = f"SKEL_L_Finger{fi}{ji if fi == 0 else ji + 1}"
            add(fname, parent_f, K_ALIGN_PARENT)
            parent_f = fname

    # Right Arm & Fingers
    add("SKEL_R_Clavicle", "SKEL_Spine5", K_ALIGN_AXIS, dir_r_clav)
    add("SKEL_R_UpperArm", "SKEL_R_Clavicle", K_ALIGN_AXIS, dir_r_arm)
    add("SKEL_R_Forearm", "SKEL_R_UpperArm", K_ALIGN_AXIS, dir_r_arm)
    add("SKEL_R_Hand", "SKEL_R_Forearm", K_ALIGN_AXIS, dir_r_arm, palm_r)
    for fi, jcount in ((0, 3), (1, 3), (2, 3), (3, 3), (4, 3)):
        parent_f = "SKEL_R_Hand"
        for ji in range(jcount):
            fname = f"SKEL_R_Finger{fi}{ji if fi == 0 else ji + 1}"
            add(fname, parent_f, K_ALIGN_PARENT)
            parent_f = fname

    # Left Leg
    add("SKEL_L_Thigh", "SKEL_Pelvis", K_ALIGN_AXIS, dir_down)
    add("SKEL_L_Calf", "SKEL_L_Thigh", K_ALIGN_AXIS, dir_down)
    add("SKEL_L_Foot", "SKEL_L_Calf", K_ALIGN_AXIS, dir_l_foot)
    add("SKEL_L_Toe0", "SKEL_L_Foot", K_ALIGN_PARENT)

    # Right Leg
    add("SKEL_R_Thigh", "SKEL_Pelvis", K_ALIGN_AXIS, dir_down)
    add("SKEL_R_Calf", "SKEL_R_Thigh", K_ALIGN_AXIS, dir_down)
    add("SKEL_R_Foot", "SKEL_R_Calf", K_ALIGN_AXIS, dir_r_foot)
    add("SKEL_R_Toe0", "SKEL_R_Foot", K_ALIGN_PARENT)

    # Wire child_entry links for kAlignAxis entries
    child_links = {
        "SKEL_L_Clavicle": "SKEL_L_UpperArm",
        "SKEL_L_UpperArm": "SKEL_L_Forearm",
        "SKEL_L_Forearm": "SKEL_L_Hand",
        "SKEL_L_Hand": "SKEL_L_Finger21",
        "SKEL_R_Clavicle": "SKEL_R_UpperArm",
        "SKEL_R_UpperArm": "SKEL_R_Forearm",
        "SKEL_R_Forearm": "SKEL_R_Hand",
        "SKEL_R_Hand": "SKEL_R_Finger21",
        "SKEL_L_Thigh": "SKEL_L_Calf",
        "SKEL_L_Calf": "SKEL_L_Foot",
        "SKEL_L_Foot": "SKEL_L_Toe0",
        "SKEL_R_Thigh": "SKEL_R_Calf",
        "SKEL_R_Calf": "SKEL_R_Foot",
        "SKEL_R_Foot": "SKEL_R_Toe0",
    }
    for parent_name, child_name in child_links.items():
        specs[idx[parent_name]].child_idx = idx[child_name]

    return specs, idx


def convert_vmd_to_vian(
    vmd_bytes: bytes,
    out_path: Path,
    *,
    fps: float = 30.0,
    start_frame: int = 0,
    end_frame: Optional[int] = None,
    loop_start: int = 0,
    loops: bool = True,
    scale_m: float = 0.085,
    arm_apose_deg: float = 36.0,
    force_leg_ik: bool = False,
    recenter_xy_sigma_s: float = 0.0,
    max_xy_m: float = 0.0,
) -> dict:
    model, tracks, max_frame = parse_vmd(vmd_bytes)
    sampler = TrackSampler(tracks)

    last_frame = max_frame if end_frame is None else min(max_frame, end_frame)
    if last_frame <= start_frame:
        raise ValueError(f"Invalid frame range [{start_frame}, {last_frame}] (max={max_frame})")
    num_frames = last_frame - start_frame + 1

    # Auto-detect whether legs have baked knee FK or require 2-bone Foot IK solver
    # (many IK-driven MMD dances still keyframe small FK thigh pole hints on 左足/右足 while
    # keeping 左ひざ/右ひざ at 0 deg and driving legs via 左足ＩＫ/右足ＩＫ).
    l_knee_fk = sampler.max_angle_deg("左ひざ")
    r_knee_fk = sampler.max_angle_deg("右ひざ")
    ik_disp = max(
        max((v_len(k.pos) for k in tracks.get(n, [])), default=0.0)
        for n in ("左足ＩＫ", "右足ＩＫ")
    )
    use_leg_ik = force_leg_ik or (l_knee_fk < 2.0 and r_knee_fk < 2.0 and ik_disp > 0.1)

    specs, idx = build_vian_v4_entries(arm_apose_deg=arm_apose_deg)
    nb = len(specs)

    # Finger mapping: (GTA name, MMD name, parent GTA name)
    finger_chains: List[Tuple[str, str, str]] = []
    for side_g, side_m in (("L", "左"), ("R", "右")):
        finger_map = [
            (0, "親指", ("０", "１", "２"), (0, 1, 2)),
            (1, "人指", ("１", "２", "３"), (1, 2, 3)),
            (2, "中指", ("１", "２", "３"), (1, 2, 3)),
            (3, "薬指", ("１", "２", "３"), (1, 2, 3)),
            (4, "小指", ("１", "２", "３"), (1, 2, 3)),
        ]
        for fi, m_prefix, m_nums, g_nums in finger_map:
            parent_g = f"SKEL_{side_g}_Hand"
            for mn, gn in zip(m_nums, g_nums):
                g_name = f"SKEL_{side_g}_Finger{fi}{gn}"
                m_name = f"{side_m}{m_prefix}{mn}"
                finger_chains.append((g_name, m_name, parent_g))
                parent_g = g_name

    # First pass: compute raw frame offsets and world-space bone deltas
    frame_payloads: List[Tuple[Vec3, List[Quat]]] = []
    ident: Quat = (0.0, 0.0, 0.0, 1.0)

    for f in range(start_frame, last_frame + 1):
        root_p, root_q = sampler.sample("全ての親", f)
        center_p, center_q = sampler.sample("センター", f)
        groove_p, groove_q = sampler.sample("グルーブ", f)
        _, waist_q = sampler.sample("腰", f)
        _, lower_q = sampler.sample("下半身", f)
        _, upper_q = sampler.sample("上半身", f)
        _, upper1_q = sampler.sample("上半身1", f)
        _, upper2_q = sampler.sample("上半身2", f)
        _, neck_q = sampler.sample("首", f)
        _, head_q = sampler.sample("頭", f)

        # World root / pelvis rotation & translation in MMD space
        q_cg = q_norm(q_mul(root_q, q_mul(center_q, groove_q)))
        q_root = q_norm(q_mul(q_cg, waist_q))
        p_center_mmd = v_add(root_p, v_add(q_rot(root_q, center_p), q_rot(q_mul(root_q, center_q), groove_p)))
        off_s = mmd_pos_to_s(p_center_mmd, scale_m)

        # Lower body (Pelvis) and Upper body (Spine chain: 上半身 -> optional 上半身1 -> 上半身2)
        # In MMD, 下半身 and 上半身 are siblings under グルーブ. When a VMD turns the dancer 180°
        # by rotating both 下半身 and 上半身 together (leaving センター/グルーブ at 0°), interpolating
        # from q_root to q_upper would wring Spine0..3 by 180°! Computing the relative twist
        # between Pelvis (q_root * lower_q) and UpperBody (q_root * upper_q * upper1_q) keeps the
        # spine completely twist-free during spins while preserving exact MMD world torso orientation.
        q_pelvis = q_norm(q_mul(q_root, lower_q))
        q_spine_root = q_pelvis
        q_upper_comb = q_norm(q_mul(upper_q, upper1_q))
        q_rel_upper = q_norm(q_mul(q_conj(lower_q), q_upper_comb))
        q_spine0 = q_norm(q_mul(q_pelvis, q_slerp(ident, q_rel_upper, 0.25)))
        q_spine1 = q_norm(q_mul(q_pelvis, q_slerp(ident, q_rel_upper, 0.50)))
        q_spine2 = q_norm(q_mul(q_pelvis, q_slerp(ident, q_rel_upper, 0.75)))
        q_spine3 = q_norm(q_mul(q_pelvis, q_rel_upper))
        q_spine4 = q_norm(q_mul(q_spine3, q_slerp(ident, upper2_q, 0.5)))
        q_spine5 = q_norm(q_mul(q_spine3, upper2_q))
        q_neck0 = q_norm(q_mul(q_spine5, q_slerp(ident, neck_q, 0.5)))
        q_neck2 = q_norm(q_mul(q_spine5, neck_q))
        q_head = q_norm(q_mul(q_neck2, head_q))

        world_mmd: Dict[str, Quat] = {
            "SKEL_Pelvis": q_pelvis,
            "SKEL_Spine_Root": q_spine_root,
            "SKEL_Spine0": q_spine0,
            "SKEL_Spine1": q_spine1,
            "SKEL_Spine2": q_spine2,
            "SKEL_Spine3": q_spine3,
            "SKEL_Spine4": q_spine4,
            "SKEL_Spine5": q_spine5,
            "SKEL_Neck0": q_neck0,
            "SKEL_Neck2": q_neck2,
            "SKEL_Head": q_head,
        }

        # Arms (ShoulderP -> Clavicle -> ShoulderC[-ShoulderP] -> UpperArm -> ArmTwist -> Forearm -> HandTwist -> Hand)
        # In MMD semi-standard rigs, 肩P shrugs the clavicle while 肩C auto-cancels 肩P (-1.0 append)
        # so the upper arm translates with the shrugged shoulder without inheriting extra arm pitch.
        for side_g, side_m in (("L", "左"), ("R", "右")):
            _, q_clav_p = sampler.sample(f"{side_m}肩P", f)
            _, q_clav = sampler.sample(f"{side_m}肩", f)
            _, q_clav_c = sampler.sample(f"{side_m}肩C", f)
            _, q_arm = sampler.sample(f"{side_m}腕", f)
            _, q_arm_tw = sampler.sample(f"{side_m}腕捩", f)
            _, q_elbow = sampler.sample(f"{side_m}ひじ", f)
            _, q_hand_tw = sampler.sample(f"{side_m}手捩", f)
            _, q_wrist = sampler.sample(f"{side_m}手首", f)
            w_clav = q_norm(q_mul(q_spine5, q_mul(q_clav_p, q_clav)))
            w_arm_base = q_norm(q_mul(q_spine5, q_mul(q_clav, q_clav_c)))
            w_arm = q_norm(q_mul(q_norm(q_mul(w_arm_base, q_arm)), q_arm_tw))
            w_elbow = q_norm(q_mul(w_arm, q_elbow))
            w_hand = q_norm(q_mul(q_norm(q_mul(w_elbow, q_hand_tw)), q_wrist))
            world_mmd[f"SKEL_{side_g}_Clavicle"] = w_clav
            world_mmd[f"SKEL_{side_g}_UpperArm"] = w_arm
            world_mmd[f"SKEL_{side_g}_Forearm"] = w_elbow
            world_mmd[f"SKEL_{side_g}_Hand"] = w_hand

        # Fingers
        for g_name, m_name, parent_g in finger_chains:
            _, q_f = sampler.sample(m_name, f)
            world_mmd[g_name] = q_norm(q_mul(world_mmd[parent_g], q_f))

        # Legs (Baked FK or Analytical 2-bone IK fallback with Tda Miku proportions)
        for side_g, side_m, hip_x in (("L", "左", 0.95), ("R", "右", -0.95)):
            if not use_leg_ik:
                _, q_thigh = sampler.sample(f"{side_m}足", f)
                _, q_knee = sampler.sample(f"{side_m}ひざ", f)
                _, q_ankle = sampler.sample(f"{side_m}足首", f)
                _, q_toe = sampler.sample(f"{side_m}つま先", f)
                w_thigh = q_norm(q_mul(q_pelvis, q_thigh))
                w_knee = q_norm(q_mul(w_thigh, q_knee))
                w_ankle = q_norm(q_mul(w_knee, q_ankle))
                w_toe = q_norm(q_mul(w_ankle, q_toe))
            else:
                _, q_thigh_hint = sampler.sample(f"{side_m}足", f)
                ik_p, ik_q = sampler.sample(f"{side_m}足ＩＫ", f)
                _, q_ankle = sampler.sample(f"{side_m}足首", f)
                _, q_toe = sampler.sample(f"{side_m}つま先", f)
                # Tda Miku standard leg geometry: hip Y ≈ 10.7, ankle Y ≈ 1.0, thigh 4.95 + shin 4.75 = 9.70
                hip_w = v_add(v_add(p_center_mmd, (0.0, 11.4, 0.0)), q_rot(q_pelvis, (hip_x, -0.7, 0.0)))
                ank_target = v_add(root_p, q_rot(root_q, v_add((hip_x, 1.0, 0.0), ik_p)))
                pole_fwd = q_rot(q_norm(q_mul(q_pelvis, q_thigh_hint)), (0.0, 0.0, -1.0))
                w_thigh, w_knee = solve_leg_ik_mmd(hip_w, ank_target, 4.95, 4.75, pole_fwd)
                w_ankle = q_norm(q_mul(root_q, q_mul(ik_q, q_ankle)))
                w_toe = q_norm(q_mul(w_ankle, q_toe))
            world_mmd[f"SKEL_{side_g}_Thigh"] = w_thigh
            world_mmd[f"SKEL_{side_g}_Calf"] = w_knee
            world_mmd[f"SKEL_{side_g}_Foot"] = w_ankle
            world_mmd[f"SKEL_{side_g}_Toe0"] = w_toe

        # Convert every bone's world delta rotation from MMD LH -> VIAN v4 S-space RH
        quats_s: List[Quat] = [mmd_quat_to_s(world_mmd[spec.gta_name]) for spec in specs]
        frame_payloads.append((off_s, quats_s))

    # Optional horizontal slow-drift recentering (removes stage travel >0.75m while preserving
    # crisp step/sway offsets and keeping vertical Z height completely intact).
    if recenter_xy_sigma_s > 0.0 and num_frames > 1:
        sig_f = max(1.0, recenter_xy_sigma_s * fps)
        rad = min(num_frames - 1, max(1, int(round(3.0 * sig_f))))
        weights = [math.exp(-0.5 * (d / sig_f) ** 2) for d in range(-rad, rad + 1)]
        xs = [p[0][0] for p in frame_payloads]
        ys = [p[0][1] for p in frame_payloads]
        new_payloads: List[Tuple[Vec3, List[Quat]]] = []
        for i in range(num_frames):
            sx = 0.0
            sy = 0.0
            ws = 0.0
            for wi, d in enumerate(range(-rad, rad + 1)):
                j = i + d
                if j < 0:
                    j = 0
                elif j >= num_frames:
                    j = num_frames - 1
                w = weights[wi]
                sx += xs[j] * w
                sy += ys[j] * w
                ws += w
            nx = xs[i] - sx / ws
            ny = ys[i] - sy / ws
            if max_xy_m > 0.0:
                r = math.hypot(nx, ny)
                if r > 1e-6:
                    scale_r = (max_xy_m * math.tanh(r / max_xy_m)) / r
                    nx *= scale_r
                    ny *= scale_r
            old_off, quats_s = frame_payloads[i]
            new_payloads.append(((nx, ny, old_off[2]), quats_s))
        frame_payloads = new_payloads
    elif max_xy_m > 0.0:
        new_payloads = []
        for (ox, oy, oz), quats_s in frame_payloads:
            r = math.hypot(ox, oy)
            if r > 1e-6:
                scale_r = (max_xy_m * math.tanh(r / max_xy_m)) / r
                ox *= scale_r
                oy *= scale_r
            new_payloads.append(((ox, oy, oz), quats_s))
        frame_payloads = new_payloads

    # Write VIAN v4 binary file
    out_path.parent.mkdir(parents=True, exist_ok=True)
    buf = bytearray()
    # Header (32 bytes): magic, version=4, fps, frames, nb, loop, loop_start, flags
    buf += struct.pack(
        "<4sIfIIIII",
        b"VIAN",
        4,
        float(fps),
        num_frames,
        nb,
        1 if loops else 0,
        int(loop_start),
        K_CLIP_METRES,
    )
    # Body frame 3x3 columns: right=(1,0,0), fwd=(0,1,0), up=(0,0,1)
    buf += struct.pack("<9f", 1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0)
    # Entries (44 bytes each)
    for spec in specs:
        buf += struct.pack(
            "<IIiiI6f",
            joaat(spec.gta_name),
            0,  # alt_tag
            spec.parent_idx,
            spec.child_idx,
            spec.flags,
            spec.dir_s[0],
            spec.dir_s[1],
            spec.dir_s[2],
            spec.palm_s[0],
            spec.palm_s[1],
            spec.palm_s[2],
        )
    # Frame data: 3 offset floats + 4 floats per entry
    for off_s, quats_s in frame_payloads:
        buf += struct.pack("<3f", off_s[0], off_s[1], off_s[2])
        for q in quats_s:
            buf += struct.pack("<4f", q[0], q[1], q[2], q[3])

    out_path.write_bytes(buf)
    return {
        "model": model,
        "frames": num_frames,
        "duration_s": round(num_frames / fps, 3),
        "bones": nb,
        "leg_mode": "ik" if use_leg_ik else "baked_fk",
        "bytes": len(buf),
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="Convert MMD .vmd to VI-GangnamStyle VIAN v4 .dat.")
    parser.add_argument("input", type=Path, help="Input .vmd file (or .zip containing a .vmd)")
    parser.add_argument("output", type=Path, help="Output .dat (VIAN v4) path")
    parser.add_argument("--fps", type=float, default=30.0)
    parser.add_argument("--start-frame", type=int, default=0)
    parser.add_argument("--end-frame", type=int, default=None)
    parser.add_argument("--loop-start", type=int, default=0)
    parser.add_argument("--no-loop", action="store_true")
    parser.add_argument("--scale-m", type=float, default=0.085, help="Metres per MMD unit (default: 0.085)")
    parser.add_argument("--arm-apose-deg", type=float, default=36.0, help="MMD rest arm angle below horizontal")
    parser.add_argument("--force-leg-ik", action="store_true")
    parser.add_argument(
        "--recenter-xy-sigma",
        type=float,
        default=0.0,
        help="Gaussian low-pass sigma (seconds) to remove slow horizontal stage drift (0 = off)",
    )
    parser.add_argument(
        "--max-xy",
        type=float,
        default=0.0,
        help="Smooth radial tanh cap (metres) for horizontal root offset (0 = off)",
    )
    args = parser.parse_args()

    if args.input.suffix.lower() == ".zip":
        with zipfile.ZipFile(args.input, "r") as zf:
            vmds = [n for n in zf.namelist() if n.lower().endswith(".vmd")]
            if not vmds:
                raise FileNotFoundError(f"No .vmd file inside {args.input}")
            vmd_bytes = zf.read(vmds[0])
    else:
        vmd_bytes = args.input.read_bytes()

    info = convert_vmd_to_vian(
        vmd_bytes,
        args.output,
        fps=args.fps,
        start_frame=args.start_frame,
        end_frame=args.end_frame,
        loop_start=args.loop_start,
        loops=not args.no_loop,
        scale_m=args.scale_m,
        arm_apose_deg=args.arm_apose_deg,
        force_leg_ik=args.force_leg_ik,
        recenter_xy_sigma_s=args.recenter_xy_sigma,
        max_xy_m=args.max_xy,
    )
    print(f"[OK] Converted {args.input.name} -> {args.output} ({info})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
