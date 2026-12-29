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

TMP_ROOT = REPO_ROOT / ".tmp_test_modpack"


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
        files = emote["files"]
        extract_gangnam.validate_asset(files["stand"], (assets_dir / files["stand"]).read_bytes(), "vian")
        extract_gangnam.validate_asset(files["move"], (assets_dir / files["move"]).read_bytes(), "vian")
        extract_gangnam.validate_asset(
            files["loop_audio"], (assets_dir / files["loop_audio"]).read_bytes(), "wav"
        )
        extract_gangnam.validate_asset(files["icon"], (assets_dir / files["icon"]).read_bytes(), "png")
        self.assertTrue((assets_dir / "manifest.sha256.json").is_file())

    def test_pack_and_verify_end_to_end(self) -> None:
        draft_path = pack_modpack.pack_modpack(
            repo_root=REPO_ROOT,
            core_dll=self.dummy_dll,
            out_dir=self.dist_dir,
            addons_dir=REPO_ROOT / "addons",
            version="1.0.0",
        )
        self.assertTrue(draft_path.is_file())
        self.assertTrue((self.dist_dir / "00_core.zip").is_file())
        self.assertTrue((self.dist_dir / "01_gangnamstyle.zip").is_file())
        self.assertTrue((self.dist_dir / "previews" / "gangnamstyle.png").is_file())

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
        self.assertEqual(draft["minLauncherVersion"], "1.9.0.2")
        self.assertEqual(len(draft["pack"]["components"]), 2)
        self.assertTrue(draft["pack"]["components"][0]["required"])
        self.assertFalse(draft["pack"]["components"][1]["required"])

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
