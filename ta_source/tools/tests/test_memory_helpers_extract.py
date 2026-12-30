"""Compile the real memory helpers standalone and through the umbrella; reject per-TU state."""

from __future__ import annotations

import re
import subprocess
import tempfile
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
MEMORY = ROOT / "TarkovAddons" / "module" / "eft_memory.h"
UMBRELLA = ROOT / "TarkovAddons" / "module" / "eft_api.h"


_MEMORY_WRITER = r'''
#include "__MEMORY__"

void note_probe_state() {
    eft_api::g_probe_calls.fetch_add(5, std::memory_order_relaxed);
    eft_api::g_probe_ticks.fetch_add(11, std::memory_order_relaxed);
    auto& slot = eft_api::probe_region_slots()[3];
    slot.base = 0x1000;
    slot.size = 0x2000;
    eft_api::probe_memo_stats().hits = 7;
}
const void* probe_calls_address() { return &eft_api::g_probe_calls; }
const void* region_table_address() { return eft_api::probe_region_slots(); }
const void* memo_stats_address() { return &eft_api::probe_memo_stats(); }
bool standalone_default_probe() { return eft_api::is_readable_address_cached(nullptr); }
'''

_ORDER_WRITER = r'''
#include "__MEMORY__"
#include "__UMBRELLA__"

// A TU that includes the extracted header FIRST and the umbrella SECOND. This is the
// order that catches a default argument moved back onto a declaration in eft_api.h:
// the definition already carries it, so the second spelling is a redefinition rather
// than a harmless repeat, and the translation unit stops compiling.
bool order_default_probe() { return eft_api::is_readable_address_cached(nullptr); }
'''

_MEMORY_READER = r'''
#include "__UMBRELLA__"
#include "util/linalg.h"   // mat4's constructor is defined below; the umbrella no longer re-exports it
#include <cstdio>

namespace logger {
    bool debug_enabled() { return false; }
    void debug(std::string) {}
    void warn(std::string) {}
    void warn(const char*) {}
}
namespace safetyhook {
    InlineHook::~InlineHook() {}
    Allocation::~Allocation() {}
}
namespace unity {
    vector2::vector2() : x(0.f), y(0.f) {}
    vector3::vector3() : x(0.f), y(0.f), z(0.f) {}
    vector4::vector4() : x(0.f), y(0.f), z(0.f), w(0.f) {}
}
namespace linalg { mat4::mat4() : m{} {} }

void note_probe_state();
const void* probe_calls_address();
const void* region_table_address();
const void* memo_stats_address();
bool standalone_default_probe();
bool order_default_probe();

int main() {
    int failures = 0;
    const auto check = [&](bool good, const char* name) {
        if (!good) { std::printf("FAIL %s\n", name); ++failures; }
    };
    check(probe_calls_address() == &eft_api::g_probe_calls,
        "probe counter shared across translation units");
    check(region_table_address() == eft_api::probe_region_slots(),
        "region table shared across translation units");
    check(memo_stats_address() == &eft_api::probe_memo_stats(),
        "memo counters shared across translation units");

    eft_api::g_probe_calls.store(0);
    eft_api::g_probe_ticks.store(0);
    eft_api::clear_probe_region_memo();
    note_probe_state();
    check(eft_api::g_probe_calls.load() == 5, "probe counter publication visible");
    check(eft_api::g_probe_ticks.load() == 11, "probe ticks publication visible");
    check(eft_api::probe_region_slots()[3].base == 0x1000, "region write visible");
    check(eft_api::probe_memo_stats().hits == 7, "memo counter publication visible");

    // The default argument must survive the move: a one-argument call compiles
    // only if `size = 8` is still on a visible declaration.
    check(eft_api::is_readable_address_cached(nullptr) == false, "default arg preserved");
    check(standalone_default_probe() == false,
        "header-only translation unit keeps the one-argument call");
    check(order_default_probe() == false,
        "memory-first include order keeps the default argument");
    const auto stats = eft_api::drain_probe_stats();
    check(stats.calls == 5, "drain reads the shared counter");
    return failures ? 1 : 0;
}
'''


@pytest.fixture(scope="module")
def memory_compiler():
    from tools.tests.test_zone_site_expansion import find_cl, find_vcvars64, msvc_env

    env = msvc_env(find_vcvars64())
    return find_cl(env), env


def _run_memory_probe(directory, memory, umbrella, compiler):
    writer = directory / "writer.cpp"
    order = directory / "order.cpp"
    reader = directory / "reader.cpp"
    writer.write_text(_MEMORY_WRITER.replace("__MEMORY__", memory.as_posix()), encoding="utf-8")
    order.write_text(
        _ORDER_WRITER.replace("__MEMORY__", memory.as_posix())
        .replace("__UMBRELLA__", umbrella.as_posix()), encoding="utf-8")
    reader.write_text(
        _MEMORY_READER.replace("__UMBRELLA__", umbrella.as_posix()), encoding="utf-8")
    exe = directory / "memory.exe"
    cl, env = compiler
    include_dirs = (
        ROOT / "TarkovAddons", ROOT / "TarkovAddons/include",
        ROOT / "TarkovAddons/external", ROOT / "TarkovAddons/external/imgui",
        ROOT / "TarkovAddons/external/tracy", ROOT / "shared", ROOT, ROOT / "external",
    )
    build = subprocess.run(
        [cl, "/nologo", "/std:c++latest", "/EHsc", "/W3", "/O2", "/MT",
         *(f"/I{path}" for path in include_dirs),
         str(writer), str(order), str(reader), f"/Fe:{exe}"],
        cwd=directory, env=env, capture_output=True, text=True, timeout=180,
    )
    assert build.returncode == 0, build.stdout + build.stderr
    return subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)


@pytest.fixture
def memory_probe_directory():
    parent = ROOT / "build" / "memory-tests"
    parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=parent) as tmp:
        yield Path(tmp)


def test_memory_header_compiles_without_pch_and_shares_state(memory_compiler, memory_probe_directory):
    result = _run_memory_probe(memory_probe_directory, MEMORY, UMBRELLA, memory_compiler)
    assert result.returncode == 0, result.stdout + result.stderr


def test_memory_probe_rejects_per_translation_unit_state(memory_compiler, memory_probe_directory):
    original = MEMORY.read_text(encoding="utf-8")
    shared = "inline std::atomic<unsigned long long> g_probe_calls{0};"
    assert original.count(shared) == 1
    mutated = original.replace(shared, shared.replace("inline", "static", 1), 1)
    memory_copy = memory_probe_directory / MEMORY.name
    umbrella_copy = memory_probe_directory / UMBRELLA.name

    def relocate_includes(source):
        def replace(match):
            path = MEMORY.parent / match.group(1)
            if path.resolve() == MEMORY:
                path = memory_copy
            return f'#include "{path.resolve().as_posix()}"'
        return re.sub(r'^\s*#include\s*"([^"]+)"', replace, source, flags=re.M)

    memory_copy.write_text(relocate_includes(mutated), encoding="utf-8")
    umbrella_copy.write_text(
        relocate_includes(UMBRELLA.read_text(encoding="utf-8")), encoding="utf-8")
    result = _run_memory_probe(memory_probe_directory, memory_copy, umbrella_copy, memory_compiler)
    assert result.returncode == 1, result.stdout + result.stderr
    assert "FAIL probe counter shared across translation units" in result.stdout