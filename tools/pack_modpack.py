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
]

REQUIRED_LANGUAGES = ("zh-CN", "zh-TW", "en", "ja")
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
slot1_key=Ctrl+F1
slot2_key=Ctrl+F2
slot3_key=Ctrl+F3
slot4_key=Ctrl+F4
slot5_key=Ctrl+F5
slot6_key=Ctrl+F6
slot7_key=Ctrl+F7
slot8_key=Ctrl+F8
npc_toggle=F9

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
    dirs: List[Path] = []
    for p in addons_dir.iterdir():
        if not (p.is_dir() and (p / "emote.json").is_file()):
            continue
        if skip_missing_assets:
            emote = json.loads((p / "emote.json").read_text(encoding="utf-8"))
            stand = (emote.get("files") or {}).get("stand", "")
            if not stand or not (p / "assets" / stand).is_file():
                continue
        dirs.append(p)
    # Keep gangnamstyle first (01), californiagurls second (02), then alphabetical
    order = {"gangnamstyle": 0, "californiagurls": 1}
    dirs.sort(key=lambda p: (order.get(p.name, 99), p.name.lower()))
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
    version: str = "1.0.0",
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

        comp: dict = {
            "id": emote["id"],
            "version": emote.get("version", version),
            "titles": {lang: emote["titles"][lang] for lang in REQUIRED_LANGUAGES},
            "required": False,
            "group": "Dances",
            "requires": ["core"],
            "minCoreVersion": version,
            "packageUrl": f"{base_url}/{version}/{sha256_hex}.zip",
            "sizeBytes": size_bytes,
            "sha256": sha256_hex,
        }
        if preview_name:
            comp["imageUrl"] = f"{base_url}/{version}/previews/{preview_name}"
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
            "zh-CN": "随时随地江南 Style 舞蹈包（免 VISE）",
            "zh-TW": "隨時隨地江南 Style 舞蹈包（免 VISE）",
            "en": "Gangnam Style Everywhere Dance Pack (No-VISE)",
            "ja": "いつでも江南スタイル ダンスパック（VISE不要）",
        },
        "description": {
            "zh-CN": "免 VISE 的 GTA VI 独立舞蹈扩展包，内含核心引擎、江南 Style 与加州女孩两个可选舞蹈组件。支持 8 个可自定义单键/组合键槽位（默认 Ctrl+F1~F8）、F9 控制附近 NPC 与剧情全员共舞、边走/跑/跳边跳及剧情过场内随时起舞，并在启动器内提供可视化配置菜单。",
            "zh-TW": "免 VISE 的 GTA VI 獨立舞蹈擴充包，內含核心引擎、江南 Style 與加州女孩兩個可選舞蹈元件。支援 8 個可自訂單鍵／組合鍵槽位（預設 Ctrl+F1~F8）、F9 控制附近 NPC 與劇情全員共舞、邊走／跑／跳邊跳及劇情過場內隨時起舞，並在啟動器內提供視覺化設定選單。",
            "en": "Standalone no-VISE GTA VI dance mod-pack with the core engine plus optional Gangnam Style and California Gurls dance add-ons. Supports 8 customizable single/combo hotkey slots (default Ctrl+F1–F8), F9 nearby NPC & full-cutscene cast dance toggle, walking/running/jumping while dancing, cutscene playback, and a built-in Launcher VI settings menu.",
            "ja": "VISE不要のGTA VI独立ダンスModパック。コアエンジンに加え、江南スタイルとカリフォルニア・ガールズの追加ダンスを収録。8つの単体・組み合わせホットキー枠（既定 Ctrl+F1〜F8）、F9での周辺NPC・カットシーン全員同期、移動・ダッシュ・ジャンプ中のダンス継続、ランチャー内設定メニューに対応。",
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
        default="1.0.0",
        help="Mod-pack release version (default: 1.0.0)",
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
