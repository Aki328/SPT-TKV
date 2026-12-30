#!/usr/bin/env python3
"""Generate a GUID-correct GameAssembly.pdb from a decrypted GameAssembly.dll.

The "self-contained" half of a Unity 6 game-update refresh: instead of the
manual two-step (run Cpp2IL by hand, then hand-patch the PDB GUID), this script
runs the vendored Cpp2IL PdbOutputPlugin against the decrypted GameAssembly.dll
and global-metadata.dat, patches the PDB GUID to match the DLL's CodeView debug
directory, and prints the three hashes the compatibility manifest pins
(oracle_sha256 for the DLL and PDB, and modules.GameAssembly.dll.text_sha256).

Prerequisites (one-time, see D:\\il2cpp-pdb\\pdbgen_recipe.md):
  - a Cpp2IL self-contained build with the PdbOutputPlugin in a Plugins\\ folder
    (the run dir referenced by --cpp2il-dir)
  - `pip install purelypdb`

Usage:
    python tools/make_gameassembly_pdb.py \
        --ga TarkovAddons/GameDump/<build>/GameAssembly.dll \
        --metadata TarkovAddons/GameDump/<build>/.../global-metadata.dat \
        --out TarkovAddons/GameDump/<build> \
        --cpp2il-dir D:/il2cpp-pdb/pdbgen_run \
        --unity-version 6000.5.7f1
"""
from __future__ import annotations

import argparse
import hashlib
import struct
import subprocess
import sys
import uuid
from pathlib import Path


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def text_sha256(path: Path) -> str:
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "verify"))
    from verify_manifest import PE  # noqa: E402

    return PE(path).text_sha256()


def patch_guid(pdb_path: Path) -> None:
    import purelypdb

    # The CodeView GUID of the DLL the PDB must match. Read it from the raw RSDS
    # record the same way tools/verify/unityplayer_il2cpp_resolver.py does.
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "verify"))
    from verify_manifest import PE  # noqa: E402

    pe = PE(pdb_path.with_name("GameAssembly.dll"))
    off = pe.data.find(b"RSDS")
    target = None
    while off >= 0:
        if off + 24 <= len(pe.data):
            end = pe.data.find(b"\0", off + 24)
            if end >= 0 and pe.data[off + 24:end].decode("ascii", "replace").replace("\\", "/").rsplit("/", 1)[-1] == "GameAssembly.pdb":
                target = str(uuid.UUID(bytes_le=pe.data[off + 4:off + 20])).upper()
                break
        off = pe.data.find(b"RSDS", off + 1)
    if target is None:
        raise SystemExit("GameAssembly.dll has no GameAssembly.pdb RSDS CodeView record")

    pdb = purelypdb.parse(str(pdb_path))
    wrong = None
    for s in pdb.streams:
        if isinstance(s, purelypdb.PDBInfoStream):
            wrong = s.GUID
            break
    # CodeView / RSDS mixed-endian order == .NET Guid bytes_le == Data1..3 LE + Data4
    wrong_bytes = struct.pack("<IHH", wrong.Data1, wrong.Data2, wrong.Data3) + bytes(wrong.Data4)
    target_bytes = uuid.UUID(target).bytes_le

    data = pdb_path.read_bytes()
    positions = []
    start = 0
    while True:
        i = data.find(wrong_bytes, start)
        if i < 0:
            break
        positions.append(i)
        start = i + 1
    if not positions:
        raise SystemExit(f"assigned GUID {uuid.UUID(bytes_le=wrong_bytes)} not found in the PDB")

    patched = bytearray(data)
    for p in positions:
        patched[p:p + 16] = target_bytes
    pdb_path.write_bytes(bytes(patched))
    print(f"patched {len(positions)} GUID occurrence(s) to {target}")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ga", required=True, type=Path, help="decrypted GameAssembly.dll")
    parser.add_argument("--metadata", required=True, type=Path, help="decrypted global-metadata.dat")
    parser.add_argument("--out", required=True, type=Path, help="output directory (receives GameAssembly.pdb)")
    parser.add_argument("--cpp2il-dir", required=True, type=Path, help="Cpp2IL run dir containing Cpp2IL.exe and Plugins/")
    parser.add_argument("--unity-version", default="6000.5.7f1")
    args = parser.parse_args(argv)

    exe = args.cpp2il_dir / "Cpp2IL.exe"
    if not exe.is_file():
        raise SystemExit(f"Cpp2IL.exe not found under {args.cpp2il_dir} (see the recipe)")
    args.out.mkdir(parents=True, exist_ok=True)
    pdb_path = args.out / "GameAssembly.pdb"
    pdb_path.unlink(missing_ok=True)  # mspdbcore misbehaves on an existing file

    cmd = [
        str(exe),
        "--force-binary-path", str(args.ga),
        "--force-metadata-path", str(args.metadata),
        "--force-unity-version", args.unity_version,
        "--output-as", "pdb_windows",
        "--output-to", str(args.out),
    ]
    print("running:", " ".join(cmd))
    proc = subprocess.run(cmd, cwd=str(args.cpp2il_dir))
    # The PdbOutputPlugin exits nonzero at its (removed) in-place GUID patch; the
    # PDB is already written and correct except for the GUID. Treat only a
    # missing PDB as a hard failure.
    if not pdb_path.is_file():
        return proc.returncode or 1

    patch_guid(pdb_path)

    print(f"GameAssembly.pdb -> {pdb_path}")
    print("manifest pins:")
    print(f'  oracle_sha256["GameAssembly.dll"] = {sha256(args.ga)}')
    print(f'  oracle_sha256["GameAssembly.pdb"] = {sha256(pdb_path)}')
    print(f'  modules["GameAssembly.dll"]["text_sha256"] = {text_sha256(args.ga)}')
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
