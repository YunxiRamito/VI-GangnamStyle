#!/usr/bin/env python3
"""Extract Gangnam Style dance assets from VI-Emotes v2.0.1 using HTTP Range requests.

Only downloads the ZIP Central Directory and the 4 target members (~2-5 MB)
instead of the full 594 MB release archive. Also supports a local --zip fallback.

License: MITNC-1.1 (code); extracted assets originate from skicarver522/VI-Emotes (MIT).
"""

from __future__ import annotations

import argparse
import hashlib
import io
import json
import os
import sys
import urllib.request
import zipfile
from datetime import datetime, timezone
from pathlib import Path
from typing import Dict, Optional, Tuple

SOURCE_URL = (
    "https://github.com/skicarver522/VI-Emotes/releases/download/"
    "v2.0.1/VI-Emotes-v2.0.1.zip"
)
SOURCE_EXPECTED_SIZE = 594_091_764
SOURCE_EXPECTED_SHA256 = (
    "7812e1754d6a95b3b2e4d2173a0cd0e122dea43dd109e8db102c2d680005c652"
)

# (archive member path, local destination filename, validator kind)
TARGETS: Tuple[Tuple[str, str, str], ...] = (
    ("scripts/vi_emotes/poses/gangnamstyle.vian", "stand.dat", "vian"),
    ("scripts/vi_emotes/poses/gangnamstyle_move.vian", "move.dat", "vian"),
    ("scripts/vi_emotes/rdr/gangnamstyle/loop.wav", "loop.wav", "wav"),
    ("scripts/vi_emotes/rdr/gangnamstyle/icon.png", "icon.png", "png"),
)


class HttpRangeFile(io.RawIOBase):
    """Minimal seekable read-only binary file backed by HTTP Range requests."""

    def __init__(
        self,
        url: str,
        proxy: Optional[str] = None,
        timeout: float = 60.0,
        chunk_prefetch: int = 262_144,
    ) -> None:
        super().__init__()
        self._initial_url = url
        self._url = url
        self._timeout = timeout
        self._chunk_prefetch = chunk_prefetch
        self._pos = 0
        self._bytes_downloaded = 0
        self._request_count = 0
        self._tail_start: Optional[int] = None
        self._tail_buf: bytes = b""

        handlers = []
        if proxy:
            handlers.append(urllib.request.ProxyHandler({"http": proxy, "https": proxy}))
        self._opener = urllib.request.build_opener(*handlers)
        self._size = self._probe_size()

    @property
    def size(self) -> int:
        return self._size

    @property
    def bytes_downloaded(self) -> int:
        return self._bytes_downloaded

    @property
    def request_count(self) -> int:
        return self._request_count

    def _fetch_range(self, start: int, end_inclusive: int) -> bytes:
        req = urllib.request.Request(
            self._url,
            headers={
                "Range": f"bytes={start}-{end_inclusive}",
                "User-Agent": "VI-GangnamStyle-Extractor/1.0",
            },
        )
        with self._opener.open(req, timeout=self._timeout) as resp:
            status = getattr(resp, "status", resp.getcode())
            if status not in (200, 206):
                raise IOError(f"Unexpected HTTP status {status} for Range request")
            data = resp.read()
            self._bytes_downloaded += len(data)
            self._request_count += 1
            if status == 200 and start > 0:
                return data[start : end_inclusive + 1]
            return data

    def _probe_size(self) -> int:
        req = urllib.request.Request(
            self._initial_url,
            headers={
                "Range": "bytes=0-0",
                "User-Agent": "VI-GangnamStyle-Extractor/1.0",
            },
        )
        with self._opener.open(req, timeout=self._timeout) as resp:
            self._url = resp.geturl()
            content_range = resp.headers.get("Content-Range", "")
            body = resp.read()
            self._bytes_downloaded += len(body)
            self._request_count += 1
            if "/" in content_range:
                total_str = content_range.rsplit("/", 1)[1].strip()
                if total_str.isdigit():
                    return int(total_str)
            content_length = resp.headers.get("Content-Length", "")
            if content_length.isdigit():
                return int(content_length)
            raise IOError(
                f"Server did not return Content-Range or Content-Length "
                f"(status={getattr(resp, 'status', None)})"
            )

    def readable(self) -> bool:
        return True

    def seekable(self) -> bool:
        return True

    def writable(self) -> bool:
        return False

    def tell(self) -> int:
        return self._pos

    def seek(self, offset: int, whence: int = io.SEEK_SET) -> int:
        if whence == io.SEEK_SET:
            new_pos = offset
        elif whence == io.SEEK_CUR:
            new_pos = self._pos + offset
        elif whence == io.SEEK_END:
            new_pos = self._size + offset
        else:
            raise ValueError(f"Invalid whence: {whence}")
        if new_pos < 0:
            raise ValueError(f"Negative seek position: {new_pos}")
        self._pos = new_pos
        return self._pos

    def read(self, size: int = -1) -> bytes:
        if self._pos >= self._size:
            return b""
        if size is None or size < 0:
            end_exclusive = self._size
        else:
            end_exclusive = min(self._size, self._pos + size)
        if end_exclusive <= self._pos:
            return b""

        # Serve from tail cache when reading EOCD / Central Directory near EOF
        if self._tail_start is not None and self._pos >= self._tail_start:
            rel_start = self._pos - self._tail_start
            rel_end = end_exclusive - self._tail_start
            if rel_end <= len(self._tail_buf):
                chunk = self._tail_buf[rel_start:rel_end]
                self._pos += len(chunk)
                return chunk

        # Prefetch tail block on first read near EOF (typical for ZIP EOCD/CD)
        if (
            self._tail_start is None
            and self._size - self._pos <= self._chunk_prefetch
        ):
            tail_start = max(0, self._size - self._chunk_prefetch)
            self._tail_buf = self._fetch_range(tail_start, self._size - 1)
            self._tail_start = tail_start
            rel_start = self._pos - self._tail_start
            rel_end = end_exclusive - self._tail_start
            chunk = self._tail_buf[rel_start:rel_end]
            self._pos += len(chunk)
            return chunk

        data = self._fetch_range(self._pos, end_exclusive - 1)
        self._pos += len(data)
        return data


def validate_asset(filename: str, data: bytes, kind: str) -> None:
    if kind == "vian":
        if len(data) <= 1024:
            raise ValueError(f"{filename}: VIAN file too small ({len(data)} bytes <= 1024)")
        if not data.startswith(b"VIAN"):
            raise ValueError(f"{filename}: invalid VIAN magic {data[:4]!r}")
    elif kind == "wav":
        if len(data) < 44 or not data.startswith(b"RIFF") or data[8:12] != b"WAVE":
            raise ValueError(f"{filename}: invalid WAV header {data[:12]!r}")
    elif kind == "png":
        if not data.startswith(b"\x89PNG\r\n\x1a\n"):
            raise ValueError(f"{filename}: invalid PNG signature {data[:8]!r}")
    else:
        raise ValueError(f"Unknown asset validator kind: {kind}")


def resolve_proxy(cli_proxy: Optional[str]) -> Optional[str]:
    if cli_proxy is not None:
        return cli_proxy.strip() or None
    for env_key in ("HTTPS_PROXY", "https_proxy", "HTTP_PROXY", "http_proxy"):
        val = os.environ.get(env_key, "").strip()
        if val:
            return val
    return None


def extract_assets(
    out_dir: Path,
    url: str = SOURCE_URL,
    local_zip: Optional[Path] = None,
    proxy: Optional[str] = None,
) -> Dict[str, dict]:
    out_dir.mkdir(parents=True, exist_ok=True)
    remote_handle: Optional[HttpRangeFile] = None

    if local_zip is not None:
        if not local_zip.is_file():
            raise FileNotFoundError(f"Local ZIP not found: {local_zip}")
        zf_ctx = zipfile.ZipFile(local_zip, "r")
        source_mode = f"local:{local_zip}"
        source_size = local_zip.stat().st_size
    else:
        remote_handle = HttpRangeFile(url, proxy=proxy)
        source_size = remote_handle.size
        if source_size != SOURCE_EXPECTED_SIZE:
            print(
                f"[WARN] Remote archive size {source_size} != expected {SOURCE_EXPECTED_SIZE}",
                file=sys.stderr,
            )
        zf_ctx = zipfile.ZipFile(remote_handle, "r")
        source_mode = f"http-range:{url}"

    manifest_files: Dict[str, dict] = {}
    with zf_ctx as zf:
        for member_path, dest_name, kind in TARGETS:
            try:
                info = zf.getinfo(member_path)
            except KeyError as exc:
                raise FileNotFoundError(
                    f"Required member not found in archive: {member_path}"
                ) from exc

            data = zf.read(info)
            validate_asset(dest_name, data, kind)
            sha256_hex = hashlib.sha256(data).hexdigest()

            dest_path = out_dir / dest_name
            dest_path.write_bytes(data)

            manifest_files[dest_name] = {
                "source_member": member_path,
                "size_bytes": len(data),
                "sha256": sha256_hex,
                "format": kind,
            }
            print(f"  [OK] {dest_name:<10} {len(data):>10,} bytes  sha256={sha256_hex}")

    manifest = {
        "schema": 1,
        "source": {
            "url": url,
            "mode": source_mode,
            "expected_size_bytes": SOURCE_EXPECTED_SIZE,
            "actual_size_bytes": source_size,
            "expected_archive_sha256": SOURCE_EXPECTED_SHA256,
            "upstream_repo": "skicarver522/VI-Emotes",
            "upstream_release": "v2.0.1",
            "upstream_license": "MIT",
        },
        "extracted_at_utc": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "files": manifest_files,
    }
    manifest_path = out_dir / "manifest.sha256.json"
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")

    if remote_handle is not None:
        print(
            f"[INFO] Downloaded {remote_handle.bytes_downloaded:,} bytes "
            f"across {remote_handle.request_count} HTTP Range request(s) "
            f"(saved {source_size - remote_handle.bytes_downloaded:,} bytes)."
        )
    print(f"[INFO] Wrote manifest: {manifest_path}")
    return manifest


def main() -> int:
    repo_root = Path(__file__).resolve().parent.parent
    default_out = repo_root / "addons" / "gangnamstyle" / "assets"

    parser = argparse.ArgumentParser(
        description="Extract Gangnam Style assets from VI-Emotes v2.0.1 via HTTP Range requests."
    )
    parser.add_argument("--url", default=SOURCE_URL, help="Remote VI-Emotes release ZIP URL")
    parser.add_argument("--zip", type=Path, default=None, help="Fallback local VI-Emotes ZIP path")
    parser.add_argument(
        "--proxy",
        default=None,
        help="HTTP/HTTPS proxy URL (e.g. http://127.0.0.1:7890). Falls back to HTTPS_PROXY env.",
    )
    parser.add_argument(
        "--out",
        type=Path,
        default=default_out,
        help=f"Destination assets directory (default: {default_out})",
    )
    args = parser.parse_args()

    proxy = resolve_proxy(args.proxy)
    print(f"[INFO] Output directory: {args.out}")
    if args.zip:
        print(f"[INFO] Mode: local ZIP ({args.zip})")
    else:
        print(f"[INFO] Mode: HTTP Range ({args.url})")
        if proxy:
            print(f"[INFO] Proxy: {proxy}")

    extract_assets(args.out, url=args.url, local_zip=args.zip, proxy=proxy)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
