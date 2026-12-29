#!/usr/bin/env python3
"""Verify Launcher VI mod-pack ZIP safety, checksums, and dashboard schema rules.

License: MITNC-1.1
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import posixpath
import shutil
import subprocess
import sys
import zipfile
from pathlib import Path
from typing import Dict, List, Optional, Set, Tuple

# Matches LauncherWorkshopStore.Packs.cs PackDataExtensions
PACK_DATA_EXTENSIONS = frozenset(
    {
        ".zft", ".zmt", ".zdr", ".ztd", ".zdd", ".zbn", ".zcd", ".ztx",
        ".ymap", ".ytyp", ".yft", ".ytd", ".ydr", ".ydd", ".ybn", ".meta",
        ".dat", ".json", ".xml", ".ini", ".cfg", ".toml", ".txt",
        ".png", ".jpg", ".jpeg", ".webp", ".dds", ".wav", ".ogg",
    }
)

DEFAULT_VALIDATOR_JS: Optional[Path] = (
    Path(os.environ["GTAVI_DASHBOARD_VALIDATOR"])
    if os.environ.get("GTAVI_DASHBOARD_VALIDATOR")
    else None
)


def sha256_file(path: Path) -> Tuple[int, str]:
    h = hashlib.sha256()
    size = 0
    with path.open("rb") as f:
        while True:
            chunk = f.read(1 << 20)
            if not chunk:
                break
            h.update(chunk)
            size += len(chunk)
    return size, h.hexdigest()


def is_safe_relative(rel: str) -> bool:
    if not rel or rel.startswith("/") or rel.startswith("\\") or "\\" in rel:
        return False
    if ":" in rel:
        return False
    parts = rel.split("/")
    if any(p in ("", ".", "..") for p in parts):
        return False
    return posixpath.normpath(rel) == rel


def verify_zip_archive(
    zip_path: Path,
    *,
    is_core: bool,
    global_seen_paths: Set[str],
) -> List[str]:
    errors: List[str] = []
    if not zip_path.is_file():
        return [f"Missing archive: {zip_path}"]

    file_count = 0
    has_core_dll = False
    with zipfile.ZipFile(zip_path, "r") as zf:
        for info in zf.infolist():
            raw_name = info.filename
            norm = raw_name.replace("\\", "/")
            is_dir = norm.endswith("/")

            # Reject Unix symlink (0o120000 -> 0xa000) and Windows reparse point (0x0400)
            if ((info.external_attr >> 16) & 0xF000) == 0xA000:
                errors.append(f"{zip_path.name}: symlink entry forbidden: {raw_name!r}")
                continue
            if (info.external_attr & 0x0400) != 0:
                errors.append(f"{zip_path.name}: reparse point entry forbidden: {raw_name!r}")
                continue

            if "\\" in raw_name:
                errors.append(f"{zip_path.name}: backslash in entry path: {raw_name!r}")
                continue

            check_rel = norm[:-1] if is_dir else norm
            if not is_safe_relative(check_rel):
                errors.append(f"{zip_path.name}: unsafe relative path: {raw_name!r}")
                continue

            if is_dir:
                if info.file_size != 0:
                    errors.append(f"{zip_path.name}: non-empty directory entry: {raw_name!r}")
                continue

            if info.file_size <= 0:
                errors.append(f"{zip_path.name}: empty file entry forbidden: {raw_name!r}")
                continue

            lower_rel = norm.lower()
            if lower_rel in global_seen_paths:
                errors.append(f"{zip_path.name}: duplicate file path across pack: {raw_name!r}")
                continue
            global_seen_paths.add(lower_rel)

            if not lower_rel.startswith("mods/"):
                errors.append(f"{zip_path.name}: path outside mods/: {raw_name!r}")
                continue

            ext = Path(norm).suffix.lower()
            if is_core:
                if lower_rel == "mods/vi_dance_core.dll":
                    has_core_dll = True
                elif ext not in PACK_DATA_EXTENSIONS:
                    errors.append(
                        f"{zip_path.name}: core entry {raw_name!r} uses disallowed extension {ext!r}"
                    )
            else:
                if ext not in PACK_DATA_EXTENSIONS:
                    errors.append(
                        f"{zip_path.name}: addon entry {raw_name!r} uses disallowed extension {ext!r}"
                    )
            file_count += 1

    if file_count == 0:
        errors.append(f"{zip_path.name}: archive contains no files")
    if is_core and not has_core_dll:
        errors.append(f"{zip_path.name}: core archive missing mods/vi_dance_core.dll")
    return errors


def run_node_validator(draft_path: Path, validator_js: Path) -> Tuple[bool, str]:
    if not validator_js.is_file():
        return True, f"SKIP (validator JS not found: {validator_js})"
    node = shutil.which("node")
    if not node:
        return True, "SKIP (node executable not found on PATH)"

    js_snippet = (
        "const fs = require('fs');"
        "const { invalidPackField } = require(process.argv[1]);"
        "const item = JSON.parse(fs.readFileSync(process.argv[2], 'utf8'));"
        "const err = invalidPackField(item);"
        "if (err !== '') { console.error('invalidPackField -> ' + err); process.exit(2); }"
        "console.log('invalidPackField -> OK (empty string)');"
    )
    proc = subprocess.run(
        [node, "-e", js_snippet, str(validator_js), str(draft_path)],
        capture_output=True,
        text=True,
        check=False,
    )
    out = (proc.stdout + proc.stderr).strip()
    return proc.returncode == 0, out


def verify_modpack(
    dist_dir: Path,
    validator_js: Optional[Path] = DEFAULT_VALIDATOR_JS,
    require_node_validator: bool = False,
) -> List[str]:
    errors: List[str] = []
    draft_path = dist_dir / "workshop-mod-pack.draft.json"
    if not draft_path.is_file():
        return [f"Missing draft manifest: {draft_path}"]

    draft = json.loads(draft_path.read_text(encoding="utf-8"))
    pack = draft.get("pack") or {}
    components = pack.get("components") or []
    if not components:
        return ["workshop-mod-pack.draft.json: pack.components is empty"]

    # Map local ZIP files by index naming (00_core.zip, 01_<id>.zip, ...) or sha256
    zip_candidates: Dict[str, Path] = {}
    for p in dist_dir.glob("*.zip"):
        zip_candidates[p.name.lower()] = p

    global_seen_paths: Set[str] = set()
    for idx, comp in enumerate(components):
        comp_id = comp.get("id", "")
        expected_name = f"{idx:02d}_{comp_id}.zip".lower()
        zip_path = zip_candidates.get(expected_name)
        if zip_path is None:
            sha_name = f"{comp.get('sha256', '').lower()}.zip"
            zip_path = zip_candidates.get(sha_name)
        if zip_path is None:
            errors.append(
                f"Component {comp_id!r}: could not locate local ZIP ({expected_name} or {comp.get('sha256')}.zip)"
            )
            continue

        actual_size, actual_sha = sha256_file(zip_path)
        if actual_size != comp.get("sizeBytes"):
            errors.append(
                f"{zip_path.name}: sizeBytes mismatch (actual={actual_size}, manifest={comp.get('sizeBytes')})"
            )
        if actual_sha.lower() != str(comp.get("sha256", "")).lower():
            errors.append(
                f"{zip_path.name}: sha256 mismatch (actual={actual_sha}, manifest={comp.get('sha256')})"
            )
        expected_url_suffix = f"/{actual_sha}.zip"
        if not str(comp.get("packageUrl", "")).lower().endswith(expected_url_suffix):
            errors.append(
                f"{zip_path.name}: packageUrl {comp.get('packageUrl')!r} does not end with {expected_url_suffix!r}"
            )

        errors.extend(
            verify_zip_archive(
                zip_path,
                is_core=(idx == 0),
                global_seen_paths=global_seen_paths,
            )
        )

        image_url = comp.get("imageUrl")
        if image_url:
            preview_name = image_url.rsplit("/", 1)[-1]
            preview_path = dist_dir / "previews" / preview_name
            if not preview_path.is_file() or preview_path.stat().st_size == 0:
                errors.append(f"Component {comp_id!r}: missing preview image {preview_path}")

    if validator_js is not None:
        ok, msg = run_node_validator(draft_path, validator_js)
        print(f"[NODE] {msg}")
        if not ok:
            errors.append(f"Dashboard _workshop-mod-pack.js validation failed: {msg}")
        elif require_node_validator and msg.startswith("SKIP"):
            errors.append(f"Node validator required but skipped: {msg}")

    return errors


def main() -> int:
    repo_root = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(description="Verify Launcher VI mod-pack artifacts.")
    parser.add_argument("--dist", type=Path, default=repo_root / "dist", help="Dist directory")
    parser.add_argument(
        "--validator-js",
        type=Path,
        default=DEFAULT_VALIDATOR_JS,
        help="Path to _workshop-mod-pack.js for Node.js validation",
    )
    parser.add_argument(
        "--require-node",
        action="store_true",
        help="Fail if Node.js or _workshop-mod-pack.js is unavailable",
    )
    args = parser.parse_args()

    errors = verify_modpack(
        args.dist,
        validator_js=args.validator_js,
        require_node_validator=args.require_node,
    )
    if errors:
        for err in errors:
            print(f"[FAIL] {err}", file=sys.stderr)
        return 1
    print(f"[PASS] Mod-pack verification succeeded for {args.dist}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
