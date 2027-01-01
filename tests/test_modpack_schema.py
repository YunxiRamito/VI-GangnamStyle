#!/usr/bin/env python3
"""Unit tests for VI-GangnamStyle emote.json, mod-pack packaging, and ZIP/schema verification.

Uses an isolated temporary workspace inside the repository directory and removes it on exit.

License: MITNC-1.1
"""

from __future__ import annotations

import json
import shutil
import sys
import unittest
import zipfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
TOOLS_DIR = REPO_ROOT / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import extract_gangnam  # noqa: E402
import pack_modpack  # noqa: E402
import verify_modpack  # noqa: E402
import vmd_to_vian  # noqa: E402

TMP_ROOT = REPO_ROOT / ".tmp_test_modpack"
DEFAULT_ADDONS = (
    "gangnamstyle",
    "hardtraining",
    "californiagurls",
    "specialist",
    "drunkenbutterfly",
    "superidol105",
    "loligodrequiem",
)


class TestModpackSchema(unittest.TestCase):
    def setUp(self) -> None:
        if TMP_ROOT.exists():
            shutil.rmtree(TMP_ROOT)
        TMP_ROOT.mkdir(parents=True, exist_ok=True)
        self.dummy_dll = TMP_ROOT / "vi_dance_core.dll"
        # Minimal valid PE-like placeholder bytes (non-empty)
        self.dummy_dll.write_bytes(b"MZ" + b"\x00" * 510)
        self.dist_dir = TMP_ROOT / "dist"

    def tearDown(self) -> None:
        if TMP_ROOT.exists():
            shutil.rmtree(TMP_ROOT)

    def test_emote_json_and_extracted_assets(self) -> None:
        emote_path = REPO_ROOT / "addons" / "gangnamstyle" / "emote.json"
        self.assertTrue(emote_path.is_file(), f"Missing {emote_path}")
        emote = json.loads(emote_path.read_text(encoding="utf-8"))

        self.assertEqual(emote["schema"], 1)
        self.assertEqual(emote["id"], "gangnamstyle")
        self.assertEqual(emote["version"], "1.0.0")
        self.assertEqual(emote["loop_s"], 7.233)
        self.assertEqual(emote["move_speed"], 1.066)
        self.assertTrue(emote["loops"])
        self.assertTrue(emote["walk"])
        self.assertTrue(emote["forward_only"])
        self.assertEqual(emote["default_slot"], 1)

        for lang in ("zh-CN", "zh-TW", "en", "ja"):
            self.assertIn(lang, emote["titles"])
            self.assertTrue(emote["titles"][lang].strip())

        assets_dir = REPO_ROOT / "addons" / "gangnamstyle" / "assets"
        if not assets_dir.is_dir():
            return  # Source-only checkouts have no third-party media.
        files = emote["files"]
        extract_gangnam.validate_asset(files["stand"], (assets_dir / files["stand"]).read_bytes(), "vian")
        extract_gangnam.validate_asset(files["move"], (assets_dir / files["move"]).read_bytes(), "vian")
        extract_gangnam.validate_asset(
            files["loop_audio"], (assets_dir / files["loop_audio"]).read_bytes(), "wav"
        )
        extract_gangnam.validate_asset(files["icon"], (assets_dir / files["icon"]).read_bytes(), "png")
        self.assertTrue((assets_dir / "manifest.sha256.json").is_file())

    def test_slot_order_and_menu(self) -> None:
        root = REPO_ROOT / "addons"
        addons = pack_modpack.discover_addons(root)
        self.assertEqual([p.name for p in addons], list(DEFAULT_ADDONS))
        for slot, addon in enumerate(addons, 1):
            emote = json.loads((addon / "emote.json").read_text(encoding="utf-8"))
            self.assertEqual(emote["id"], addon.name)
            self.assertEqual(emote["default_slot"], slot, addon.name)

        menu = json.loads((root / "core" / "community.vi-gangnamstyle.vi-menu.json").read_text(encoding="utf-8"))
        fields = next(f["fields"] for f in menu["fields"] if f["key"] == "hotkeys")
        keys = {f["key"]: f for f in fields}
        training = json.loads((root / "hardtraining" / "emote.json").read_text(encoding="utf-8"))
        for lang, menu_lang in (("zh-CN", "zh-CN"), ("zh-TW", "zh-Hant"), ("en", "en"), ("ja", "ja")):
            self.assertIn(training["titles"][lang], keys["slot2_key"]["label"][menu_lang])
        for i in range(1, 9):
            field = keys[f"slot{i}_key"]
            self.assertEqual(field["default"], f"Ctrl+{i}")
            self.assertEqual(field["binding"]["key"], f"slot{i}_key")
        self.assertEqual(keys["npc_toggle"]["default"], "Ctrl+9")

    def test_slot_conflicts_and_unassigned_addons(self) -> None:
        root = TMP_ROOT / "addons"
        for name, slot in (("last", 0), ("auto", 0), ("two", 2), ("one", 1)):
            folder = root / name
            folder.mkdir(parents=True)
            (folder / "emote.json").write_text(json.dumps({"default_slot": slot}), encoding="utf-8")
        self.assertEqual([p.name for p in pack_modpack.discover_addons(root)],
                         ["one", "two", "auto", "last"])
        path = root / "auto" / "emote.json"
        path.write_text('{"default_slot": 2}', encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "Duplicate default_slot 2"):
            pack_modpack.discover_addons(root)
        for invalid in (-1, 9, True, 1.5, "2"):
            path.write_text(json.dumps({"default_slot": invalid}), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "default_slot must be"):
                pack_modpack.discover_addons(root)

    def test_pack_and_verify_end_to_end(self) -> None:
        # Exercise all seven component manifests offline, even in a source-only checkout.
        root = TMP_ROOT / "addons"
        for name in DEFAULT_ADDONS:
            src = REPO_ROOT / "addons" / name / "emote.json"
            assets = root / name / "assets"
            assets.mkdir(parents=True)
            shutil.copyfile(src, assets.parent / "emote.json")
            for filename in json.loads(src.read_text(encoding="utf-8"))["files"].values():
                if filename:
                    (assets / filename).write_bytes(b"packaging fixture")
        draft_path = pack_modpack.pack_modpack(
            repo_root=REPO_ROOT,
            core_dll=self.dummy_dll,
            out_dir=self.dist_dir,
            addons_dir=root,
            skip_missing_assets=True,
        )
        self.assertTrue(draft_path.is_file())
        self.assertTrue((self.dist_dir / "00_core.zip").is_file())
        self.assertTrue((self.dist_dir / "01_gangnamstyle.zip").is_file())
        self.assertTrue((self.dist_dir / "previews" / "gangnamstyle.png").is_file())

        present_optional = DEFAULT_ADDONS[1:]
        for idx, name in enumerate(present_optional, start=2):
            self.assertTrue((self.dist_dir / f"{idx:02d}_{name}.zip").is_file())
            self.assertTrue((self.dist_dir / "previews" / f"{name}.png").is_file())

        has_validator = (
            verify_modpack.DEFAULT_VALIDATOR_JS is not None
            and verify_modpack.DEFAULT_VALIDATOR_JS.is_file()
        )
        errors = verify_modpack.verify_modpack(
            self.dist_dir,
            validator_js=verify_modpack.DEFAULT_VALIDATOR_JS,
            require_node_validator=has_validator,
        )
        self.assertEqual(errors, [], f"Unexpected verification errors: {errors}")

        draft = json.loads(draft_path.read_text(encoding="utf-8"))
        self.assertEqual(draft["id"], "community.vi-gangnamstyle")
        self.assertEqual(draft["kind"], "mod")
        self.assertEqual(draft["packageMode"], "mod-pack")
        self.assertEqual(draft["installLayout"], "mods-dir")
        self.assertIsNone(draft["package"])
        self.assertEqual(draft["minLauncherVersion"], "1.9.1.0")
        self.assertEqual(draft["version"], pack_modpack.DEFAULT_VERSION)
        repos = draft["targetRepos"]
        self.assertEqual(len(repos), len(set(repos)))
        self.assertTrue({"recklessfish/cnf-v2", "gimzzy/GimzzyLarp", "kodachromez/nerr-kodachrome",
                         "MishuMocha/LarpSandwich", "SavageCore/EngineHook"}.issubset(repos))
        self.assertTrue(all("CNF v2" in text for text in draft["description"].values()))
        components = draft["pack"]["components"]
        self.assertEqual([c["id"] for c in components], ["core", "gangnamstyle", *present_optional])
        self.assertTrue(components[0]["required"])
        for comp in components[1:]:
            self.assertFalse(comp["required"])
            expected_core = "1.1.0" if comp["id"] == "hardtraining" else "1.0.0"
            self.assertEqual(comp["minCoreVersion"], expected_core)

    def test_vmd_to_vian_synthetic_and_coordinate_signs(self) -> None:
        # Verify MMD LH -> VIAN v4 RH knee bend sign: negative qx bends shin backward (-Y_S)
        q_knee_mmd = (-0.5, 0.0, 0.0, 0.8660254)
        q_knee_s = vmd_to_vian.mmd_quat_to_s(q_knee_mmd)
        bent_shin = vmd_to_vian.q_rot(q_knee_s, (0.0, 0.0, -1.0))
        self.assertLess(bent_shin[1], -0.5, f"Knee should bend backward (-Y_S), got {bent_shin}")

        # Build a minimal valid 2-frame VMD and convert to VIAN v4
        import struct
        header = b"Vocaloid Motion Data 0002".ljust(30, b"\x00") + b"TestModel".ljust(20, b"\x00")
        linear_interp = bytes([20, 20, 20, 20, 20, 20, 20, 20, 107, 107, 107, 107, 107, 107, 107, 107] * 4)
        recs = bytearray()
        for fnum, dy, qx in ((0, 0.0, 0.0), (5, -2.0, -0.45)):
            recs += "センター".encode("cp932").ljust(15, b"\x00")
            recs += struct.pack("<I7f", fnum, 0.0, dy, 0.0, 0.0, 0.0, 0.0, 1.0) + linear_interp
            recs += "左ひざ".encode("cp932").ljust(15, b"\x00")
            recs += struct.pack("<I7f", fnum, 0.0, 0.0, 0.0, qx, 0.0, 0.0, (1.0 - qx * qx) ** 0.5) + linear_interp
        vmd_raw = header + struct.pack("<I", 4) + bytes(recs)
        out_dat = TMP_ROOT / "synth.dat"
        info = vmd_to_vian.convert_vmd_to_vian(
            vmd_raw, out_dat, recenter_xy_sigma_s=1.0, max_xy_m=0.55
        )
        self.assertEqual(info["frames"], 6)
        self.assertEqual(info["leg_mode"], "baked_fk")
        extract_gangnam.validate_asset("synth.dat", out_dat.read_bytes(), "vian")

    def test_rejects_symlink_and_path_traversal_and_bad_ext(self) -> None:
        bad_zip = TMP_ROOT / "bad_addon.zip"
        with zipfile.ZipFile(bad_zip, "w") as zf:
            # 1. Symlink entry
            sym = zipfile.ZipInfo("mods/vi_dance/addons/bad/link.txt")
            sym.external_attr = 0o120777 << 16
            zf.writestr(sym, b"target")
            # 2. Path traversal
            zf.writestr("mods/vi_dance/../../evil.txt", b"boom")
            # 3. Disallowed DLL in addon
            zf.writestr("mods/vi_dance/addons/bad/evil.dll", b"MZ1234")

        errors = verify_modpack.verify_zip_archive(
            bad_zip, is_core=False, global_seen_paths=set()
        )
        joined = "\n".join(errors)
        self.assertIn("symlink", joined)
        self.assertIn("unsafe relative path", joined)
        self.assertIn("disallowed extension", joined)

    def test_rejects_duplicate_paths_across_components(self) -> None:
        zip_a = TMP_ROOT / "a.zip"
        zip_b = TMP_ROOT / "b.zip"
        with zipfile.ZipFile(zip_a, "w") as zf:
            zf.writestr("mods/vi_dance/addons/x/emote.json", b"{}")
        with zipfile.ZipFile(zip_b, "w") as zf:
            zf.writestr("mods/vi_dance/addons/x/emote.json", b"{}")

        seen = set()
        self.assertEqual(verify_modpack.verify_zip_archive(zip_a, is_core=False, global_seen_paths=seen), [])
        errs_b = verify_modpack.verify_zip_archive(zip_b, is_core=False, global_seen_paths=seen)
        self.assertTrue(any("duplicate file path" in e for e in errs_b), errs_b)


if __name__ == "__main__":
    unittest.main(verbosity=2)
