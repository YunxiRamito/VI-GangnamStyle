"""Build the core alone, optionally with the separate CNF v2 Workshop loader."""
import argparse
import hashlib
import sys
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from pack_modpack import build_core_zip, write_deterministic_zip

ROOT = Path(__file__).resolve().parents[1]
# ThirteenAG/Ultimate-ASI-Loader v10.1.4, Ultimate-ASI-Loader-NoPDB_x64.zip
UAL_SHA256 = "d16e0fccf13b92c07baf41ef5b3394a085a03027f07186a1fc44085c574ca461"


def pack_loader(archive: Path, output: Path):
    with archive.open("rb") as source:
        if hashlib.file_digest(source, "sha256").hexdigest() != UAL_SHA256:
            raise ValueError("Expected the official v10.1.4 NoPDB x64 archive")
        with zipfile.ZipFile(source) as z:
            dll = z.read("dinput8.dll")
    # The Workshop flat proxy-root layout places these next to cnf.exe.
    return write_deterministic_zip(output, [
        ("winmm.dll", dll),
        ("winmm.ini", (ROOT / "cnf/winmm.ini").read_bytes()),
        ("vi_dance_loader/UAL-LICENSE.txt", (ROOT / "cnf/UAL-LICENSE.txt").read_bytes()),
    ])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--core-dll", required=True, type=Path)
    parser.add_argument("--out", type=Path, default=ROOT / "dist")
    parser.add_argument("--ual-zip", type=Path)
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    print("00_core.zip", build_core_zip(ROOT, args.core_dll, args.out / "00_core.zip"))
    if args.ual_zip:
        print("CNF-v2-loader.zip", pack_loader(args.ual_zip, args.out / "CNF-v2-loader.zip"))


if __name__ == "__main__":
    main()
