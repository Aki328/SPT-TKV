"""Compile and run the automatic PvE selection policy."""

from pathlib import Path
import json
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import deploy


def main() -> int:
    negative = "--negative-control" in sys.argv
    output = ROOT / "build" / "auto-pve" / ("negative" if negative else "current")
    output.mkdir(parents=True, exist_ok=True)

    required_keys = {
        "auto_pve_startup_cb",
        "auto_pve_startup_tip",
        "auto_pve_unavailable_inf",
    }
    locale_files = sorted((ROOT / "TarkovAddons" / "lang").glob("*.json"))
    if len(locale_files) != 19:
        raise RuntimeError(f"expected 19 locale files, found {len(locale_files)}")
    for locale_file in locale_files:
        locale = json.loads(locale_file.read_text(encoding="utf-8"))
        missing = sorted(key for key in required_keys if not locale.get(key, "").strip())
        if missing:
            raise RuntimeError(f"{locale_file.name} is missing {missing}")

    include_dir = ROOT / "TarkovAddons" / "module"
    if negative:
        source = (include_dir / "auto_pve_policy.h").read_text(encoding="utf-8")
        replacements = {
            "return enabled && startup_flow && usable(status);": "return false;",
            "return enabled ? GameMode::Pve : requested;": "return requested;",
            "return !enabled || usable(pve_status);": "return true;",
        }
        for target in replacements:
            if source.count(target) != 1:
                raise RuntimeError(f"negative control no longer targets: {target}")
        for target, replacement in replacements.items():
            source = source.replace(target, replacement)
        (output / "auto_pve_policy.h").write_text(
            source, encoding="utf-8")
        include_dir = output

    env = {key.upper(): value for key, value in
           deploy.vcvars_environment(deploy.find_vcvars()).items()}
    compiler = shutil.which("cl.exe", path=env["PATH"])
    if not compiler:
        raise RuntimeError("MSVC is unavailable")

    executable = output / "auto_pve.exe"
    source_file = ROOT / "tools" / "harness" / "test_auto_pve.cpp"
    compile_result = subprocess.run([
        compiler, "/nologo", "/std:c++20", "/EHsc", "/W4",
        "/I" + str(include_dir), "/Fe:" + str(executable), str(source_file)
    ], cwd=output, env=env)
    if compile_result.returncode:
        return compile_result.returncode

    result = subprocess.run([str(executable)], cwd=output)
    if not negative:
        return result.returncode
    if result.returncode != 1:
        raise RuntimeError("the disabled selection decision was not detected")
    print("Negative control detected the disabled PvE startup and lock decisions.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
