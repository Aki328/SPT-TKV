"""External metadata dump step: run glitter-n-shine and verify its output.

The in-game metadata capture was removed from be_stage (the loader detour at
GameAssembly+0x5FA709 is what BattlEye's anti-tamper retaliates against). The
self-update loop now obtains a loadable global-metadata.dat from the external
glitter-n-shine tool instead of capturing it in-process.

glitter-n-shine is NOT a file-in/file-out CLI. `glitter` is an interactive
injector (a TaskDialog + folder picker, no command-line mode) and `shine` is the
payload it injects into BsgLauncher.exe. The decrypt is not offline: the
metadata's key material is split between the encrypted file and a live
`POST /client/metadata` response, which only the launcher's authenticated
session (Bearer + PHPSESSID) can fetch. So this step runs on a machine with a
logged-in Battlestate launcher, and it kills/restarts the game + launcher as part
of its flow -- which is exactly why it must not be spawned from inside the mapped
DLL (be_stage runs inside EscapeFromTarkov.exe, which glitter would terminate).

Usage:
    python tools/glitter_dump.py                 # print the exact steps (default)
    python tools/glitter_dump.py --build         # build glitter-n-shine (csc + MSBuild)
    python tools/glitter_dump.py --verify DIR    # check DIR/global-metadata.dat is decrypted

A loadable metadata blob starts with the magic 0xFAB11BAF and byte[4] == 107
(the native IL2CPP metadata version for Unity 6000.5.7 / build 1.3.5.1.48982).
"""

from __future__ import annotations

import subprocess
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
GNS_ROOT = REPO_ROOT / "glitter-n-shine"
GNS_BUILD_BAT = GNS_ROOT / "build.bat"
GNS_EXE = GNS_ROOT / "build" / "x64" / "Release" / "glitter&shine.exe"
GNS_SHINE_DLL = GNS_ROOT / "build" / "x64" / "Release" / "shine.dll"

MAGIC = 0xFAB11BAF
NATIVE_VERSION = 107


def _is_decrypted_metadata(path: Path) -> tuple[bool, str]:
    """Return (ok, why) for a global-metadata.dat at `path`."""
    if not path.is_file():
        return False, f"missing: {path}"
    try:
        head = path.read_bytes()[:8]
    except OSError as exc:
        return False, f"unreadable: {exc}"
    if len(head) < 8:
        return False, f"too small ({len(head)} bytes)"
    magic = int.from_bytes(head[:4], "little")
    version = int.from_bytes(head[4:8], "little")
    if magic != MAGIC:
        return False, f"sanity 0x{magic:08X} != 0x{MAGIC:08X} (still encrypted)"
    if version != NATIVE_VERSION:
        return False, f"version {version} != {NATIVE_VERSION}"
    return True, f"decrypted (sanity 0x{MAGIC:08X}, version {version})"


def print_steps() -> int:
    print(
        "glitter-n-shine external metadata dump\n"
        "=====================================\n"
        "\n"
        "Prerequisites (this machine):\n"
        "  * MSVC toolset v143 (VS 2022) OR retarget to v145. The vendored\n"
        "    glitter-n-shine pins <PlatformToolset>v143</PlatformToolset>; this\n"
        "    checkout's toolchain is v145, so a plain build.bat fails MSB8020.\n"
        "  * vcpkg with zlib (shine links zs.lib / zsd.lib, VcpkgUseStatic=true).\n"
        "\n"
        "1. Build it:\n"
        f"       {GNS_BUILD_BAT}\n"
        "   (on this machine pass /p:PlatformToolset=v145, or install VS2022 v143)\n"
        "\n"
        "2. Run it -- interactive, on the host, with the game + launcher CLOSED:\n"
        f"       {GNS_EXE}\n"
        "   Choose Steam or BSG launcher, then the output folder. It kills the\n"
        "   game + launcher, starts the launcher, injects shine, and writes a\n"
        "   decrypted global-metadata.dat plus GameAssembly.dll, UnityPlayer.dll,\n"
        "   EscapeFromTarkov.exe, baselib.dll and globalgamemanagers into the\n"
        "   chosen folder (with .ci sidecars).\n"
        "\n"
        "3. Verify the metadata is loadable:\n"
        "       python tools/glitter_dump.py --verify <output-folder>\n"
        "\n"
        "4. Move the output into the per-build dump directory and derive the\n"
        "   compatibility profile per compatibility/REFRESH_RUNBOOK.md:\n"
        "       TarkovAddons/GameDump/<build>/global-metadata.dat  (decrypted)\n"
        "       TarkovAddons/GameDump/<build>/GameAssembly.dll etc.\n"
    )
    return 0


def build() -> int:
    if not GNS_BUILD_BAT.is_file():
        print(f"error: not a glitter-n-shine checkout: {GNS_ROOT}", file=sys.stderr)
        return 1
    print(f"Running {GNS_BUILD_BAT}")
    code = subprocess.call(["cmd", "/c", str(GNS_BUILD_BAT)], cwd=str(GNS_ROOT))
    if code != 0:
        print(
            "\n"
            "The C++ half of glitter-n-shine pins v143 (VS 2022). On this machine\n"
            "(toolset v145) that is MSB8020. Either install the VS2022 v143 build\n"
            "tools, or retarget on the command line:\n\n"
            '    msbuild "glitter-n-shine\\glitter&shine.sln" /t:Rebuild '
            "/p:Configuration=Release /p:Platform=x64 /p:PlatformToolset=v145\n\n"
            "and provide vcpkg zlib for shine (links zs.lib).",
            file=sys.stderr,
        )
    return code


def verify(output_dir: str) -> int:
    path = Path(output_dir).expanduser() / "global-metadata.dat"
    ok, why = _is_decrypted_metadata(path)
    print(f"{'PASS' if ok else 'FAIL'}  {path}\n      {why}")
    return 0 if ok else 1


def main(argv: list[str]) -> int:
    if "--build" in argv:
        return build()
    if "--verify" in argv:
        idx = argv.index("--verify")
        if idx + 1 >= len(argv):
            print("error: --verify needs an output folder", file=sys.stderr)
            return 2
        return verify(argv[idx + 1])
    return print_steps()


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
