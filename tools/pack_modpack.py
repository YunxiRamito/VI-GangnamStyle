#!/usr/bin/env python3
"""Build Launcher VI mod-pack artifacts (ZIPs, previews, workshop-mod-pack.draft.json).

License: MITNC-1.1
"""

from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import zipfile
from pathlib import Path
from typing import Dict, List, Optional, Tuple

PACK_DATA_EXTENSIONS = frozenset(
    {
        ".dat",
        ".json",
        ".wav",
        ".ogg",
        ".png",
        ".ini",
        ".txt",
    }
)

TARGET_REPOS: List[str] = [
    "skuza-oss/vodka",
    "ClemEsBot1/vodka-continued",
    "VGLALALA/vodka-rdna",
    "recompdev/tequila",
    "gamingwithhomie/larp",
    "larp-more-better/larp-more-better",
    "TrustNo1/Darner",
    "ka1qux/clancy-larp",
    "cgz12345/larp-nomesh-patch",
    "Decbuan/Larp-D",
    "RedLightDOWN/VIvidia",
    "DKSus17/Suspect",
    "recklessfish/cnf-v2",
    "gimzzy/GimzzyLarp",
    "kodachromez/nerr-kodachrome",
    "MishuMocha/LarpSandwich",
    "SavageCore/EngineHook",
]

REQUIRED_LANGUAGES = ("zh-CN", "zh-TW", "en", "ja")
DEFAULT_VERSION = "1.2.0"
DETERMINISTIC_ZIP_TIME = (2026, 1, 1, 0, 0, 0)

DEFAULT_CONFIG_INI = """\
# VI-GangnamStyle Dance Pack Configuration
# All slot keys and npc_toggle support single keys (e.g. F9, G, NumPad1)
# or combos (e.g. Ctrl+F1, Alt+G, Ctrl+Shift+F1). Leave empty to unbind.

[slots]
slot1=gangnamstyle
slot2=
slot3=
slot4=
slot5=
slot6=
slot7=
slot8=

[hotkeys]
slot1_key=Ctrl+1
slot2_key=Ctrl+2
slot3_key=Ctrl+3
slot4_key=Ctrl+4
slot5_key=Ctrl+5
slot6_key=Ctrl+6
slot7_key=Ctrl+7
slot8_key=Ctrl+8
npc_toggle=Ctrl+9

[party]
npc_dance_default=false
npc_radius=45
npc_max=64

[audio]
music_enabled=true
music_volume=0.85
feedback_beep=true

[gameplay]
allow_in_cutscene=true
allow_move_while_dancing=true
allow_walk_switch=true
limit_move_speed=false
lock_rotation=false
"""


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


def write_deterministic_zip(zip_path: Path, entries: List[Tuple[str, bytes]]) -> Tuple[int, str]:
    """Write a deterministic, symlink-free ZIP archive with sorted entries."""
    zip_path.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as zf:
        for arcname, payload in sorted(entries, key=lambda item: item[0]):
            norm = arcname.replace("\\", "/")
            if norm.startswith("/") or ".." in norm.split("/"):
                raise ValueError(f"Unsafe archive entry path: {arcname!r}")
            if not payload:
                raise ValueError(f"Refusing to pack empty file: {arcname!r}")
            info = zipfile.ZipInfo(filename=norm, date_time=DETERMINISTIC_ZIP_TIME)
            info.compress_type = zipfile.ZIP_DEFLATED
            # Regular file 0644 in Unix upper 16 bits, no symlink/reparse bits
            info.external_attr = 0o100644 << 16
            zf.writestr(info, payload)
    return sha256_file(zip_path)


def discover_addons(addons_dir: Path, *, skip_missing_assets: bool = False) -> List[Path]:
    if not addons_dir.is_dir():
        raise FileNotFoundError(f"Addons directory not found: {addons_dir}")
    # Mirror the runtime catalog's order. A zero or missing slot means automatic placement.
    slots: Dict[int, Path] = {}
    order: Dict[Path, int] = {}
    for p in addons_dir.iterdir():
        emote_path = p / "emote.json"
        if not (p.is_dir() and emote_path.is_file()):
            continue
        emote = json.loads(emote_path.read_text(encoding="utf-8"))
        if skip_missing_assets:
            stand = (emote.get("files") or {}).get("stand", "")
            if not stand or not (p / "assets" / stand).is_file():
                continue
        slot = emote.get("default_slot", 0)
        if type(slot) is not int or not 0 <= slot <= 8:
            raise ValueError(f"{emote_path}: default_slot must be an integer from 0 to 8")
        if slot:
            if slot in slots:
                raise ValueError(f"Duplicate default_slot {slot}: {slots[slot].name} and {p.name}")
            slots[slot] = p
        order[p] = slot or 99
    dirs = sorted(order, key=lambda p: (order[p], p.name))
    if not dirs:
        raise RuntimeError(f"No valid addon directories with emote.json found in {addons_dir}")
    return dirs


def build_core_zip(
    repo_root: Path,
    core_dll: Path,
    out_zip: Path,
) -> Tuple[int, str]:
    if not core_dll.is_file():
        raise FileNotFoundError(f"Core DLL not found: {core_dll}")
    dll_bytes = core_dll.read_bytes()
    if not dll_bytes:
        raise ValueError(f"Core DLL is empty: {core_dll}")

    license_path = repo_root / "LICENSE"
    notices_path = repo_root / "THIRD-PARTY-NOTICES.md"
    if not license_path.is_file():
        raise FileNotFoundError(f"LICENSE not found: {license_path}")
    if not notices_path.is_file():
        raise FileNotFoundError(f"THIRD-PARTY-NOTICES.md not found: {notices_path}")

    entries: List[Tuple[str, bytes]] = [
        ("mods/vi_dance_core.dll", dll_bytes),
        ("mods/vi_dance/config.ini", DEFAULT_CONFIG_INI.encode("utf-8")),
        ("mods/vi_dance/LICENSE.txt", license_path.read_bytes()),
        ("mods/vi_dance/THIRD-PARTY-NOTICES.txt", notices_path.read_bytes()),
    ]
    vi_menu_path = repo_root / "addons" / "core" / "community.vi-gangnamstyle.vi-menu.json"
    if vi_menu_path.is_file():
        entries.append(("mods/vi_dance/community.vi-gangnamstyle.vi-menu.json", vi_menu_path.read_bytes()))
    return write_deterministic_zip(out_zip, entries)


def build_addon_zip(
    addon_dir: Path,
    out_zip: Path,
    previews_dir: Path,
) -> Tuple[dict, int, str, Optional[str]]:
    emote_path = addon_dir / "emote.json"
    emote = json.loads(emote_path.read_text(encoding="utf-8"))

    addon_id = emote.get("id", "")
    if not addon_id or addon_id != addon_dir.name:
        raise ValueError(
            f"{emote_path}: emote id {addon_id!r} must match directory name {addon_dir.name!r}"
        )

    titles = emote.get("titles", {})
    for lang in REQUIRED_LANGUAGES:
        if not isinstance(titles.get(lang), str) or not titles[lang].strip():
            raise ValueError(f"{emote_path}: missing required title for {lang}")

    assets_dir = addon_dir / "assets"
    files_map: Dict[str, str] = emote.get("files", {})
    entries: List[Tuple[str, bytes]] = [
        (f"mods/vi_dance/addons/{addon_id}/emote.json", emote_path.read_bytes())
    ]

    preview_filename: Optional[str] = None
    seen_files = {"emote.json"}
    for key in ("stand", "move", "loop_audio", "intro_audio", "icon"):
        rel_name = files_map.get(key, "")
        if not rel_name:
            continue
        if "/" in rel_name or "\\" in rel_name or rel_name in (".", ".."):
            raise ValueError(f"{emote_path}: invalid asset filename {rel_name!r}")
        ext = Path(rel_name).suffix.lower()
        if ext not in PACK_DATA_EXTENSIONS:
            raise ValueError(
                f"{emote_path}: asset {rel_name!r} extension {ext!r} not in PackDataExtensions"
            )
        if rel_name in seen_files:
            continue
        seen_files.add(rel_name)

        src_file = assets_dir / rel_name
        if not src_file.is_file():
            raise FileNotFoundError(
                f"Missing asset file {src_file} (run tools/extract_gangnam.py first)"
            )
        entries.append((f"mods/vi_dance/addons/{addon_id}/{rel_name}", src_file.read_bytes()))

        if key == "icon":
            previews_dir.mkdir(parents=True, exist_ok=True)
            preview_filename = f"{addon_id}{ext}"
            shutil.copy2(src_file, previews_dir / preview_filename)

    size_bytes, sha256_hex = write_deterministic_zip(out_zip, entries)
    return emote, size_bytes, sha256_hex, preview_filename


def pack_modpack(
    repo_root: Path,
    core_dll: Path,
    out_dir: Path,
    addons_dir: Path,
    version: str = DEFAULT_VERSION,
    base_url: str = "https://dl.ramirinko.top/workshop/mods/community.vi-gangnamstyle",
    skip_missing_assets: bool = False,
) -> Path:
    out_dir.mkdir(parents=True, exist_ok=True)
    previews_dir = out_dir / "previews"
    base_url = base_url.rstrip("/")

    # 1. Core component
    core_zip = out_dir / "00_core.zip"
    core_size, core_sha = build_core_zip(repo_root, core_dll, core_zip)
    print(f"  [PACK] {core_zip.name:<24} {core_size:>10,} bytes  sha256={core_sha}")

    components: List[dict] = [
        {
            "id": "core",
            "version": version,
            "titles": {
                "zh-CN": "核心舞蹈引擎 (vi_dance_core)",
                "zh-TW": "核心舞蹈引擎 (vi_dance_core)",
                "en": "Core Dance Engine (vi_dance_core)",
                "ja": "コアダンスエンジン (vi_dance_core)",
            },
            "required": True,
            "packageUrl": f"{base_url}/{version}/{core_sha}.zip",
            "sizeBytes": core_size,
            "sha256": core_sha,
        }
    ]

    # 2. Addon components
    for idx, addon_dir in enumerate(
        discover_addons(addons_dir, skip_missing_assets=skip_missing_assets), start=1
    ):
        addon_zip = out_dir / f"{idx:02d}_{addon_dir.name}.zip"
        emote, size_bytes, sha256_hex, preview_name = build_addon_zip(
            addon_dir, addon_zip, previews_dir
        )
        print(f"  [PACK] {addon_zip.name:<24} {size_bytes:>10,} bytes  sha256={sha256_hex}")

        addon_ver = emote.get("version", "1.0.0")
        comp: dict = {
            "id": emote["id"],
            "version": addon_ver,
            "titles": {lang: emote["titles"][lang] for lang in REQUIRED_LANGUAGES},
            "required": False,
            "group": "Dances",
            "requires": ["core"],
            # The new slot-2 label ships with this core menu.
            "minCoreVersion": "1.1.0" if emote["id"] == "hardtraining" else "1.0.0",
            "packageUrl": f"{base_url}/{addon_ver}/{sha256_hex}.zip",
            "sizeBytes": size_bytes,
            "sha256": sha256_hex,
        }
        if preview_name:
            # 1.0.1 changes slot metadata only. Reuse the original immutable previews.
            moved = {"californiagurls", "specialist", "drunkenbutterfly", "superidol105", "loligodrequiem"}
            image_ver = "1.0.0" if addon_ver == "1.0.1" and emote["id"] in moved else addon_ver
            comp["imageUrl"] = f"{base_url}/{image_ver}/previews/{preview_name}"
        components.append(comp)

    draft = {
        "id": "community.vi-gangnamstyle",
        "kind": "mod",
        "packageMode": "mod-pack",
        "installLayout": "mods-dir",
        "package": None,
        "version": version,
        "minLauncherVersion": "1.9.1.0",
        "targetRepos": list(TARGET_REPOS),
        "title": {
            "zh-CN": "随时随地江南Style",
            "zh-TW": "隨時隨地江南Style",
            "en": "Gangnam Style Everywhere",
            "ja": "いつでも江南Style",
        },
        "description": {
            "zh-CN": "GTA VI模型舞蹈Add-on，支持8个自定义按键槽位（默认Ctrl+1-8），Ctrl+9可控制附近NPC共同起舞。CNF v2 需另装「江南 Style · CNF v2 加载器」，其他仓库无需安装。",
            "zh-TW": "GTA VI模型舞蹈Add-on，支援8個自訂按鍵槽位（預設Ctrl+1-8），Ctrl+9可控制附近NPC共同起舞。CNF v2 需另裝「江南 Style · CNF v2 載入器」，其他倉庫無需安裝。",
            "en": "GTA VI model dance add-on with 8 customizable hotkey slots (default Ctrl+1–8); press Ctrl+9 to make nearby NPCs dance along. CNF v2 also needs the Gangnam Style CNF v2 Loader. Other ports do not need it.",
            "ja": "GTA VI向けモデルダンスAdd-on。8つのカスタムホットキー枠（既定 Ctrl+1〜8）に対応し、Ctrl+9で付近のNPCと一緒に踊れます。CNF v2 のみ「江南スタイル・CNF v2 ローダー」も導入してください。",
        },
        "pack": {
            "schema": 1,
            "layout": "mods-dir",
            "components": components,
        },
    }

    draft_path = out_dir / "workshop-mod-pack.draft.json"
    draft_path.write_text(json.dumps(draft, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(f"[INFO] Wrote draft manifest: {draft_path}")
    return draft_path


def main() -> int:
    repo_root = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(
        description="Build Launcher VI mod-pack ZIPs and workshop-mod-pack.draft.json."
    )
    parser.add_argument(
        "--core-dll",
        type=Path,
        required=True,
        help="Path to compiled vi_dance_core.dll",
    )
    parser.add_argument(
        "--out",
        type=Path,
        default=repo_root / "dist",
        help="Output directory (default: dist/)",
    )
    parser.add_argument(
        "--addons-dir",
        type=Path,
        default=repo_root / "addons",
        help="Addons source directory (default: addons/)",
    )
    parser.add_argument(
        "--version",
        default=DEFAULT_VERSION,
        help="Mod-pack release version (default: %(default)s)",
    )
    parser.add_argument(
        "--base-url",
        default="https://dl.ramirinko.top/workshop/mods/community.vi-gangnamstyle",
        help="Workshop CDN base URL for packageUrl/imageUrl",
    )
    parser.add_argument(
        "--skip-missing-assets",
        action="store_true",
        help="Skip addon folders whose assets/ binaries have not been extracted/converted yet",
    )
    args = parser.parse_args()

    pack_modpack(
        repo_root=repo_root,
        core_dll=args.core_dll,
        out_dir=args.out,
        addons_dir=args.addons_dir,
        version=args.version,
        base_url=args.base_url,
        skip_missing_assets=args.skip_missing_assets,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
