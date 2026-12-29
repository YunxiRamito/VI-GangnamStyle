# Gangnam Style Dance Addon (`gangnamstyle`)

Standalone dance addon pack for `VI-GangnamStyle` (`vi_dance_core.dll`), formatted for Launcher VI `mod-pack` (`mods-dir`) distribution.

## Contents

- `emote.json` — Dance metadata, loop timing (`7.233s`), movement parameters (`move_speed: 1.066`), and relative asset bindings.
- `assets/` (extracted locally via `tools/extract_gangnam.py`, gitignored):
  - `stand.dat` — Standing Gangnam Style skeletal clip (`VIAN` binary format, extracted from `gangnamstyle.vian`).
  - `move.dat` — Walking/moving Gangnam Style skeletal clip (`VIAN` binary format, extracted from `gangnamstyle_move.vian`).
  - `loop.wav` — Looping dance audio track (`RIFF`/`WAVE`).
  - `icon.png` — Workshop / HUD preview icon (`PNG`).
  - `manifest.sha256.json` — Extraction provenance and SHA-256 checksums.

## Attribution & License

- **Animation, audio, and icon assets**: Extracted from [`skicarver522/VI-Emotes`](https://github.com/skicarver522/VI-Emotes) (`v2.0.1`), licensed under the **MIT License**.
- **Addon metadata & packaging (`emote.json`, `README.md`)**: Licensed under **MITNC-1.1** (see repository root `LICENSE` and `THIRD-PARTY-NOTICES.md`).
