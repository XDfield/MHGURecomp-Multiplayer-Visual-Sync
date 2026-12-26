#!/usr/bin/env python3
"""Build the GitHub Release mod zip (same layout as other MHGURecomp Forge mods).

Output: dist/MHGURecomp-Multiplayer-Visual-Sync_v<VERSION>.zip
Contents:
  ModSync_Mirror/romfs/nativeNX/plugins/modsync_mirror.nro
  ModSync_Mirror/README.md
  ModSync_Mirror/LICENSE
"""
from pathlib import Path
from zipfile import ZIP_DEFLATED, ZipFile
import hashlib
import json

ROOT = Path(__file__).resolve().parent.parent
VERSION = "0.1.0"
NRO = ROOT / "release" / "modsync_mirror.nro"
EXPECTED = "d870c08f234730cd7ad0e5b8f12d1b06c037e8e87ea1f6b66fe5b45a4d282480"

def main():
    assert NRO.is_file(), "release/modsync_mirror.nro missing"
    got = hashlib.sha256(NRO.read_bytes()).hexdigest()
    assert got == EXPECTED, f"NRO hash mismatch: {got}"
    out = ROOT / "dist" / f"MHGURecomp-Multiplayer-Visual-Sync_v{VERSION}.zip"
    out.parent.mkdir(parents=True, exist_ok=True)
    entries = {
        "ModSync_Mirror/romfs/nativeNX/plugins/modsync_mirror.nro": NRO,
        "ModSync_Mirror/README.md": ROOT / "README.md",
        "ModSync_Mirror/LICENSE": ROOT / "LICENSE",
    }
    with ZipFile(out, "w", ZIP_DEFLATED) as z:
        for name, src in entries.items():
            z.write(src, name)
    with ZipFile(out) as z:
        assert z.testzip() is None
        assert set(z.namelist()) == set(entries)
        for name, src in entries.items():
            assert z.read(name) == src.read_bytes()
    report = {
        "zip": str(out),
        "bytes": out.stat().st_size,
        "sha256": hashlib.sha256(out.read_bytes()).hexdigest(),
        "nro_sha256": got,
        "entries": list(entries),
    }
    print(json.dumps(report, indent=2))

if __name__ == "__main__":
    main()
