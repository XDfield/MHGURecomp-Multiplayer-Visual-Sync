#!/usr/bin/env python3
"""Build the GitHub Release mod zip (same layout as other MHGURecomp Forge mods).

Output: dist/MHGURecomp-Multiplayer-Visual-Sync_v<VERSION>.zip
Contents:
  MHGURecomp-Multiplayer-Visual-Sync/romfs/nativeNX/plugins/mhgu_multiplayer_visual_sync.nro
  MHGURecomp-Multiplayer-Visual-Sync/README.md
  MHGURecomp-Multiplayer-Visual-Sync/LICENSE
"""
from pathlib import Path
from zipfile import ZIP_DEFLATED, ZipFile
import hashlib
import json

ROOT = Path(__file__).resolve().parent.parent
VERSION = "0.1.0"
NRO = ROOT / "release" / "mhgu_multiplayer_visual_sync.nro"
EXPECTED = "3b82b704e7e2796903c1f75ebf00cf1241a693009b578253056052b0a9f4fa1c"
MOD_DIR = "MHGURecomp-Multiplayer-Visual-Sync"

def main():
    assert NRO.is_file(), "release/modsync_mirror.nro missing"
    got = hashlib.sha256(NRO.read_bytes()).hexdigest()
    assert got == EXPECTED, f"NRO hash mismatch: {got}"
    out = ROOT / "dist" / f"MHGURecomp-Multiplayer-Visual-Sync_v{VERSION}.zip"
    out.parent.mkdir(parents=True, exist_ok=True)
    entries = {
        MOD_DIR + "/romfs/nativeNX/plugins/mhgu_multiplayer_visual_sync.nro": NRO,
        MOD_DIR + "/README.md": ROOT / "README.md",
        MOD_DIR + "/LICENSE": ROOT / "LICENSE",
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
