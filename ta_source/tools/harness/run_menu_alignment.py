"""Check production ImGui widget geometry without launching the game."""
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import deploy


def main():
    negative = "--negative-control" in sys.argv
    negative_cursor = "--negative-cursor" in sys.argv
    output = ROOT / "build" / "menu-alignment" / ("negative" if negative else "current")
    output.mkdir(parents=True, exist_ok=True)
    env = {key.upper(): value for key, value in
           deploy.vcvars_environment(deploy.find_vcvars()).items()}
    compiler = shutil.which("cl.exe", path=env["PATH"])
    if not compiler:
        raise RuntimeError("MSVC is unavailable")
    imgui = ROOT / "TarkovAddons/external/imgui"
    widgets = ROOT / "TarkovAddons/gui/menu/imgui_addons.cpp"
    if negative:
        source = widgets.read_text(encoding="utf-8")
        original = "label_col, txt.c_str(), nullptr, text_width)"
        assert source.count(original) == 1, "negative control no longer targets the label"
        # Reintroduce the original unwrapped checkbox label in a build-only copy.
        widgets = output / "imgui_addons.cpp"
        widgets.write_text(source.replace(original, "label_col, txt.c_str(), nullptr, 0.f)"),
                           encoding="utf-8")
    sources = [ROOT / "tools/harness/test_menu_alignment.cpp", widgets]
    sources += [imgui / name for name in
                ("imgui.cpp", "imgui_draw.cpp", "imgui_tables.cpp", "imgui_widgets.cpp", "imgui_stdlib.cpp")]
    executable = output / "alignment.exe"
    args = [compiler, "/nologo", "/std:c++20", "/EHsc", "/utf-8", "/W3",
            "/I" + str(imgui), "/I" + str(ROOT / "TarkovAddons/include"),
            "/I" + str(ROOT / "TarkovAddons/gui/menu"), "/I" + str(ROOT / "external"),
            "/Fe:" + str(executable)]
    compiled = subprocess.run(args + [str(path) for path in sources], cwd=output, env=env)
    if compiled.returncode:
        return compiled.returncode
    result = subprocess.run([str(executable)] + (["--negative-cursor"] if negative_cursor else []), cwd=output)
    if negative_cursor:
        if result.returncode != 1:
            raise RuntimeError("The unregistered cursor restoration was not detected")
        print("Negative control detected the ImGui cursor boundary error.")
        return 0
    if negative:
        if result.returncode != 1:
            raise RuntimeError("The planted label overlap was not detected")
        print("Negative control detected the unwrapped label.")
        return 0
    return result.returncode


if __name__ == "__main__":
    sys.exit(main())
