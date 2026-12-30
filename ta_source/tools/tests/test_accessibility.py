"""Compile the scale guard and palette, including deliberately broken controls."""
import os
from pathlib import Path
import subprocess

import pytest

ROOT = Path(__file__).resolve().parents[2]
MENU = ROOT / 'TarkovAddons/gui/menu'


@pytest.fixture(scope='module')
def compiler(tmp_path_factory):
    work = tmp_path_factory.mktemp('accessibility_compiler')
    vswhere = Path(r'C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe')
    if not vswhere.exists():
        pytest.skip('MSVC unavailable')
    found = subprocess.check_output([str(vswhere), '-latest', '-products', '*',
                                    '-find', r'VC\Auxiliary\Build\vcvars64.bat'], text=True).splitlines()
    if not found:
        pytest.skip('vcvars64 unavailable')
    bat = work / 'env.bat'
    bat.write_text(f'@call "{found[0]}" >nul\n@set\n')
    output = subprocess.check_output(['cmd', '/c', str(bat)], text=True)
    env = dict(line.split('=', 1) for line in output.splitlines() if '=' in line and not line.startswith('='))
    path = next(v for k, v in env.items() if k.upper() == 'PATH')
    cl = next(Path(p) / 'cl.exe' for p in path.split(os.pathsep) if (Path(p) / 'cl.exe').exists())
    return str(cl), env


@pytest.mark.parametrize('mutation', ['none', 'unbounded', 'nonfinite', 'contrast_restore'])
def test_display_policy(compiler, tmp_path, mutation):
    scale = (MENU / 'accessibility.h').read_text()
    palette = (MENU / 'menu_style.h').read_text()
    if mutation == 'unbounded':
        scale = scale.replace('value < 0.75f ? 0.75f : (value > 1.5f ? 1.5f : value)', 'value')
    if mutation == 'nonfinite':
        scale = scale.replace('if (!std::isfinite(value)) return 1.f;', '')
    if mutation == 'contrast_restore':
        palette = palette.replace('inline void set_high_contrast(bool enabled) {',
                                  'inline void set_high_contrast(bool enabled) { if (!enabled) return;')
    (tmp_path / 'accessibility.h').write_text(scale)
    (tmp_path / 'menu_style.h').write_text(palette)
    (tmp_path / 'probe.cpp').write_text(r'''
#include "accessibility.h"
#include "menu_style.h"
#include <limits>
int main() {
    using accessibility::bounded_scale;
    if (bounded_scale(-5.f) != .75f || bounded_scale(9.f) != 1.5f) return 1;
    if (bounded_scale(1.25f) != 1.25f) return 2;
    if (bounded_scale(std::numeric_limits<float>::quiet_NaN()) != 1.f) return 3;
    if (bounded_scale(std::numeric_limits<float>::infinity()) != 1.f) return 4;
    const auto original = menu::palette::muted;
    for (int i = 0; i < 10; ++i) {
        menu::palette::set_high_contrast(true);
        if (menu::palette::muted.x <= original.x || menu::palette::bg.w != 1.f) return 5;
        menu::palette::set_high_contrast(false);
        if (menu::palette::muted.x != original.x) return 6;
    }
}
''')
    cl, env = compiler
    built = subprocess.run([cl, '/nologo', '/std:c++17', '/EHsc',
                            '/I' + str(ROOT / 'TarkovAddons/external/imgui'),
                            'probe.cpp', '/Fe:probe.exe'], cwd=tmp_path, env=env,
                           capture_output=True, text=True, timeout=60)
    assert built.returncode == 0, built.stdout + built.stderr
    result = subprocess.run([str(tmp_path / 'probe.exe')], cwd=tmp_path, timeout=10)
    assert result.returncode == {'none': 0, 'unbounded': 1, 'nonfinite': 3,
                                 'contrast_restore': 6}[mutation]
