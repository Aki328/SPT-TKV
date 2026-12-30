"""Camera resolution, standalone header inclusion and shared cross-TU state.

WHY A TEXT TEST, AND WHY THAT IS NOT A COMPROMISE
-------------------------------------------------
The thing being asserted is a *call-site placement*: that
`resolve_esp_camera_frame` is called outside the candidate loop and its result
passed in, rather than `world_to_screen_prefer_optic` being called per iteration.
There is no way to observe that without loading the DLL, standing up a Unity
camera list and racing the game thread -- which is flaky, needs the game, and
cannot distinguish the two shapes from outside anyway. The invariant is entirely
about where one statement sits relative to a loop, so reading the source is the
right tool. `test_tracy_start_order.py` in this directory does the same for the
same reason and states the argument at length.

WHAT MAKES IT HONEST
--------------------
  * comments and string literals are blanked before anything is matched, so this
    file's own prose -- which names every symbol -- cannot satisfy an assertion
    by being matched as text;
  * the anchor for "outside the loop" is the LOOP'S OWN BODY, found by brace
    matching from `for (const auto &target_object`, so a resolve call that merely
    appears earlier in the function but still inside some other loop cannot pass;
  * a negative control re-runs every assertion against a reverted copy. If the
    control passes, the test is vacuous and fails loudly.

THE NUMBER THAT PROMPTED IT
---------------------------
2026-10-04, `next_next_next_day+crash.tracy`:

    eft_api::w2s_prefer_optic:resolve_camera
        154,544 calls   6.33 s self   41.0 us mean   15.71 ms max
    aimbot::project_to_screen    153,725 calls   incl max 55.72 ms
    aimbot::candidate_pick        22,431 calls   incl 16.81 s

154,544 resolutions for 22,431 picks is 6.9x redundancy, and 15.52 s of
candidate_pick's 16.81 s inclusive -- 92% of the whole pick cost -- was camera
resolution. The two identical 55.72 ms maxima place that frame's stall inside a
single resolve call.

`pick_esp_fps_camera` is reached through `unity::find_camera_if_best`, which is
backed by Unity's `Camera.all`: a FRESH MANAGED ARRAY ALLOCATION per call plus a
GetName per camera in the scene. So the redundancy is an allocation per projected
bone, not a cheap redundant read.

And the resolution is not adaptive, so there is nothing to amortise:
`cam-choice: resolves=25696 named=25696 fallback=0 none=0 | named_multi=0 far=0
far_refused=0`. Every call succeeded by name.
"""

from __future__ import annotations

import re
import subprocess
import tempfile
from pathlib import Path

import pytest

AIMBOT = (
    Path(__file__).resolve().parents[2]
    / "TarkovAddons"
    / "module"
    / "impl"
    / "AimbotModule.cpp"
)
API = (
    Path(__file__).resolve().parents[2]
    / "TarkovAddons"
    / "module"
    / "eft_camera.h"
)

_COMMENTS_AND_LITERALS = re.compile(
    r'"(?:\\.|[^"\\])*"'
    r"|'(?:\\.|[^'\\])*'"
    r"|/\*.*?\*/"
    r"|//[^\n]*",
    re.DOTALL,
)


def code_only(text: str) -> str:
    out, pos = [], 0
    for m in _COMMENTS_AND_LITERALS.finditer(text):
        out.append(text[pos:m.start()])
        out.append(" " * (m.end() - m.start()))
        pos = m.end()
    out.append(text[pos:])
    return "".join(out)


def brace_body(code: str, anchor: str, opener: str = "{") -> tuple[str, int]:
    """Brace-matched body starting at `anchor`'s first `opener`.

    Returns (body_without_braces, line_of_opener). Fails loudly if the anchor is
    absent or the braces do not balance, rather than returning something a test
    could quietly assert against.
    """
    i = code.find(anchor)
    assert i != -1, f"anchor not found: {anchor!r}"
    start = code.index(opener, i)
    depth = 0
    for j in range(start, len(code)):
        if code[j] == "{":
            depth += 1
        elif code[j] == "}":
            depth -= 1
            if depth == 0:
                return code[start + 1:j], code.count("\n", 0, start) + 1
    pytest.fail(f"braces unbalanced after {anchor!r}")


def assert_camera_resolved_once(src: str, api_src: str) -> None:
    code = code_only(src)

    loop_body, _ = brace_body(code, "for (const auto &target_entry")

    # 1. The per-bone path must NOT resolve. This is the assertion the whole change
    #    exists for, so it is checked first and phrased as the thing that regressed.
    assert "world_to_screen_prefer_optic" not in loop_body, (
        "the candidate loop projects with world_to_screen_prefer_optic again -- that "
        "wrapper resolves the camera internally, once per candidate"
    )
    assert not re.search(r"resolve_esp_camera\s*\(", loop_body), (
        "the candidate loop calls resolve_esp_camera directly again"
    )

    # 2. It must use the hoisted frame.
    assert "world_to_screen_with_frame" in loop_body, (
        "the loop does not project through world_to_screen_with_frame"
    )

    # 3. The resolve happens BEFORE the loop and is held in a variable.
    #    `before` is everything preceding the loop; this is what makes "once per
    #    pass" a claim about placement rather than about the loop body alone.
    before = code[: code.find("for (const auto &target_entry")]
    assert "resolve_esp_camera_frame" in before, (
        "resolve_esp_camera_frame is not called before the candidate loop"
    )
    assert not re.search(r"resolve_esp_camera_frame", loop_body), (
        "resolve_esp_camera_frame is called INSIDE the loop -- that is per candidate "
        "again, which is the redundancy this was meant to remove"
    )
    # Held, not discarded: the value has to reach the projection.
    assert re.search(
        r"(?:const\s+)?(?:auto|eft_api::esp_camera_frame)\s+\w+\s*=\s*"
        r".*resolve_esp_camera_frame",
        before,
    ), "the resolved frame is not stored in a variable"

    # 4. The frame is passed, not reconstructed, at the projection site.
    m = re.search(
        r"world_to_screen_with_frame\s*\(\s*(\w+)\s*,\s*(\w+)", loop_body
    )
    assert m, "world_to_screen_with_frame is not called with two arguments"
    stored = re.search(
        r"(?:const\s+)?(?:auto|eft_api::esp_camera_frame)\s+(\w+)\s*=\s*"
        r".*resolve_esp_camera_frame",
        before,
    )
    assert stored, "could not identify the stored frame's name"
    assert m.group(2) == stored.group(1), (
        f"the projection is passed '{m.group(2)}' but the resolved frame is stored in "
        f"'{stored.group(1)}' -- the hoisted value is not the one being used"
    )

    # 5. The wrapper still exists and still resolves, because world_to_screen_aim_marker
    #    and the ESP call it. Deleting it would be a behaviour change, not a cleanup.
    api = code_only(api_src)
    assert "world_to_screen_prefer_optic" in api, (
        "world_to_screen_prefer_optic was removed -- it still has other callers"
    )

    # 6. The new helpers exist with the properties that make the hoist safe.
    assert re.search(r"struct\s+esp_camera_frame", api), "esp_camera_frame missing"
    assert re.search(r"resolve_esp_camera_frame\s*\(", api), (
        "resolve_esp_camera_frame missing"
    )
    assert re.search(r"world_to_screen_with_frame\s*\(", api), (
        "world_to_screen_with_frame missing"
    )

    # 7. scope_zoom is carried EXPLICITLY, because resolve_esp_camera rewrites its
    #    out_zoom to 1.f when the optic camera wins. Collapsing the two into one
    #    field would silently change the FPS projection path -- the kind of bug that
    #    shows up as "ESP is offset when not ADS" and nothing else.
    frame_body, _ = brace_body(api, "struct esp_camera_frame")
    assert "scope_zoom" in frame_body, (
        "esp_camera_frame does not carry scope_zoom; the projection cannot tell the "
        "calibration zoom from the mutated out_zoom without it"
    )

    # 8. A NEW zone name, not the old one. world_to_screen_prefer_optic keeps
    #    `w2s_prefer_optic:resolve_camera`, so sharing a name would merge
    #    "once per pass" with "once per point" -- exactly the averaging the split
    #    was added to prevent.
    assert 'TA_ZONE_N("eft_api::resolve_esp_camera_frame")' in api_src, (
        "resolve_esp_camera_frame has no zone, or shares the wrapper's -- the moved "
        "cost would be invisible or averaged with the per-call path"
    )


def test_camera_is_resolved_once_per_pass_not_once_per_candidate():
    assert_camera_resolved_once(
        AIMBOT.read_text(encoding="utf-8", errors="replace"),
        API.read_text(encoding="utf-8", errors="replace"),
    )


def test_negative_control_loop_resolve_fails():
    """Hoisting the resolve back INTO the loop must fail the test."""
    src = AIMBOT.read_text(encoding="utf-8", errors="replace")

    src = src.replace(
        """        const eft_api::esp_camera_frame cam_frame =
            eft_api::resolve_esp_camera_frame(true, game_state::current_zoom);

        for (const auto &target_entry : target_registry_.targets())
        {
            Il2CppObject *target_object = static_cast<Il2CppObject *>(target_entry.object);
            unity::vector3 bone_pos{};""",
        """        for (const auto &target_entry : target_registry_.targets())
        {
            Il2CppObject *target_object = static_cast<Il2CppObject *>(target_entry.object);
            const eft_api::esp_camera_frame cam_frame =
                eft_api::resolve_esp_camera_frame(true, game_state::current_zoom);
            unity::vector3 bone_pos{};""",
    )

    with pytest.raises(AssertionError):
        assert_camera_resolved_once(
            src, API.read_text(encoding="utf-8", errors="replace")
        )


def test_negative_control_reverting_to_the_wrapper_fails():
    """Going back to world_to_screen_prefer_optic per bone must fail the test."""
    src = AIMBOT.read_text(encoding="utf-8", errors="replace")
    src = src.replace(
        "eft_api::world_to_screen_with_frame(bone_pos, cam_frame)",
        "eft_api::world_to_screen_prefer_optic(\n"
        "                bone_pos, game_state::current_zoom)",
    )

    with pytest.raises(AssertionError):
        assert_camera_resolved_once(
            src, API.read_text(encoding="utf-8", errors="replace")
        )


def test_frame_carries_both_cameras_and_the_zoom():
    """The struct's fields, asserted individually.

    Each exists for a specific reason, and dropping one is a silent behaviour
    change rather than a compile error:
      cam          -- null means the pass projects nothing
      fps          -- the calibrator must not be handed the optic camera as its
                      own FPS reference
      scope_zoom   -- the calibration input, which is NOT resolve_esp_camera's
                      mutated out_zoom
      using_optic  -- selects the projection branch
    """
    api = code_only(API.read_text(encoding="utf-8", errors="replace"))
    body, _ = brace_body(api, "struct esp_camera_frame")
    for field in ("cam", "fps", "scope_zoom", "using_optic"):
        assert re.search(rf"\b{field}\b", body), f"esp_camera_frame lacks `{field}`"

    # The fps==cam normalisation must happen, or the calibrator self-calibrates.
    resolver, _ = brace_body(api, "resolve_esp_camera_frame")
    assert re.search(r"if\s*\(\s*f\.fps\s*==\s*f\.cam\s*\)\s*f\.fps\s*=\s*nullptr", resolver), (
        "resolve_esp_camera_frame does not null fps when it equals cam -- the optic "
        "calibrator would be handed the optic camera as its own FPS reference"
    )


_CAMERA_WRITER = r'''
#include "__CAMERA__"

void publish_camera_state(Il2CppObject* player, Il2CppObject* camera) {
    eft_api::optic_lens_note_local_player(player);
    eft_api::note_esp_fps_camera(camera);
    eft_api::eye_proj_no_screen_size().fetch_add(7);
    eft_api::g_pkt_pool[0].valid = true;
    eft_api::g_pkt_published.store(0, std::memory_order_release);
}
const void* camera_store_address() { return &eft_api::g_esp_fps_cam; }
const void* camera_mutex_address() { return &eft_api::g_optic_refresh_mutex; }
const void* camera_packet_address() { return eft_api::g_pkt_pool; }
'''

_CAMERA_READER = r'''
#include "__UMBRELLA__"
#include "__CAMERA__"
static_assert(eft_api::kPacketPoolSize > 0);
#include <cstdio>

namespace logger { void warn(std::string) {} }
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

void publish_camera_state(Il2CppObject*, Il2CppObject*);
const void* camera_store_address();
const void* camera_mutex_address();
const void* camera_packet_address();

int main() {
    int failures = 0;
    const auto check = [&](bool good, const char* name) {
        if (!good) { std::printf("FAIL %s\n", name); ++failures; }
    };
    check(eft_api::optic_lens_published() == nullptr, "no packet before publication");
    check(camera_store_address() == &eft_api::g_esp_fps_cam,
        "camera store shared across translation units");
    check(camera_mutex_address() == &eft_api::g_optic_refresh_mutex,
        "refresh mutex shared across translation units");
    check(camera_packet_address() == eft_api::g_pkt_pool,
        "packet pool shared across translation units");
    Il2CppObject player{}, camera{};
    eft_api::eye_proj_no_screen_size().store(0);
    publish_camera_state(&player, &camera);
    check(eft_api::g_local_player.load() == &player, "player publication visible");
    check(eft_api::g_esp_fps_cam.load() == &camera, "camera publication visible");
    check(eft_api::eye_proj_no_screen_size().load() == 7, "counter shared across translation units");
    check(eft_api::optic_lens_published() == &eft_api::g_pkt_pool[0], "packet publication visible");
    eft_api::g_pkt_pool[0].valid = false;
    check(eft_api::optic_lens_published() == nullptr, "invalid packet refused");
    return failures ? 1 : 0;
}
'''


@pytest.fixture(scope="module")
def camera_compiler():
    from tools.tests.test_zone_site_expansion import find_cl, find_vcvars64, msvc_env

    env = msvc_env(find_vcvars64())
    return find_cl(env), env


def _run_camera_probe(directory, camera, umbrella, compiler):
    root = Path(__file__).resolve().parents[2]
    writer = directory / "writer.cpp"
    reader = directory / "reader.cpp"
    writer.write_text(_CAMERA_WRITER.replace("__CAMERA__", camera.as_posix()), encoding="utf-8")
    reader.write_text(
        _CAMERA_READER.replace("__CAMERA__", camera.as_posix())
        .replace("__UMBRELLA__", umbrella.as_posix()), encoding="utf-8")
    exe = directory / "camera.exe"
    cl, env = compiler
    include_dirs = (
        root / "TarkovAddons", root / "TarkovAddons/include",
        root / "TarkovAddons/external", root / "TarkovAddons/external/imgui",
        root / "TarkovAddons/external/tracy", root / "shared", root, root / "external",
    )
    build = subprocess.run(
        [cl, "/nologo", "/std:c++latest", "/EHsc", "/W3", "/O2", "/MT",
         *(f"/I{path}" for path in include_dirs),
         str(writer), str(reader), f"/Fe:{exe}"],
        cwd=directory, env=env, capture_output=True, text=True, timeout=180,
    )
    assert build.returncode == 0, build.stdout + build.stderr
    return subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)


@pytest.fixture
def camera_probe_directory():
    parent = Path(__file__).resolve().parents[2] / "build" / "camera-tests"
    parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=parent) as tmp:
        yield Path(tmp)


def test_camera_header_compiles_without_pch_and_shares_state(camera_compiler, camera_probe_directory):
    result = _run_camera_probe(camera_probe_directory, API, API.with_name("eft_api.h"), camera_compiler)
    assert result.returncode == 0, result.stdout + result.stderr


def test_camera_probe_rejects_per_translation_unit_state(camera_compiler, camera_probe_directory):
    original = API.read_text(encoding="utf-8")
    shared = "inline il2cpp::atomic_weak_link g_esp_fps_cam;"
    assert original.count(shared) == 1
    mutated = original.replace(shared, shared.replace("inline", "static", 1), 1)
    umbrella = API.with_name("eft_api.h")
    camera_copy = camera_probe_directory / API.name
    umbrella_copy = camera_probe_directory / umbrella.name

    def relocate_includes(source):
        def replace(match):
            path = API.parent / match.group(1)
            if path.resolve() == API:
                path = camera_copy
            return f'#include "{path.resolve().as_posix()}"'
        return re.sub(r'^\s*#include\s*"([^"]+)"', replace, source, flags=re.M)

    camera_copy.write_text(relocate_includes(mutated), encoding="utf-8")
    umbrella_copy.write_text(
        relocate_includes(umbrella.read_text(encoding="utf-8")), encoding="utf-8")
    result = _run_camera_probe(camera_probe_directory, camera_copy, umbrella_copy, camera_compiler)
    assert result.returncode == 1, result.stdout + result.stderr
    assert "FAIL camera store shared across translation units" in result.stdout


# The FixedUpdate hook that refreshes the camera cache now lives on the always-on side
# (always_on.h), not in PlayerModule.h: the cache is shared ESP/optics infrastructure and
# must keep refreshing even when TA_DISABLE_MODULES=Player is set. The Player module only
# registers a speed step via always_on::register_player_speed_step().
ALWAYS_ON = (
    Path(__file__).resolve().parents[2]
    / "TarkovAddons"
    / "module"
    / "always_on.h"
)
_COMMENTS = re.compile(r"/\*.*?\*/|//[^\n]*", re.DOTALL)


def without_comments(text: str) -> str:
    return _COMMENTS.sub(
        lambda m: "".join("\n" if c == "\n" else " " for c in m.group()), text
    )


def assert_camera_cache_contract(player_src: str, api_src: str) -> None:
    player = code_only(player_src)
    hook, _ = brace_body(player, "inline void hk_player_camera_controller_fixed_update")
    assert re.search(
        r"using\s+fixed_update_sig\s*=\s*void\s*\(\s*\*\s*\)\s*"
        r"\(\s*Il2CppObject\s*\*\s*,\s*const\s+MethodInfo\s*\*\s*\)\s*;",
        player,
    ), "the FixedUpdate hook/trampoline ABI omits the hidden MethodInfo argument"
    original = re.search(
        r"o_player_camera_controller_fixed_update\s*\(\s*instance\s*,\s*method_info\s*\)",
        hook,
    )
    assert original, "the original FixedUpdate does not receive the callback's MethodInfo"
    assert hook.lstrip().startswith(original.group()), (
        "the game's FixedUpdate must run before any mod camera or movement work"
    )
    refresh = re.search(r"refresh_camera_cache_on_main_thread\s*\(\s*instance\s*\)", hook)
    assert refresh, "the camera cache is not refreshed from the ready controller"
    assert original.start() < refresh.start(), "camera refresh still precedes the game's FixedUpdate"

    api = code_only(api_src)
    ready, _ = brace_body(api, "inline bool player_camera_controller_ready")
    resolve_body, _ = brace_body(api, "inline Il2CppObject* resolve_local_player_once")
    assert "player_camera_controller_ready(controller)" in resolve_body, (
        "camera resolution does not require a ready PlayerCameraController"
    )
    refresh_body, _ = brace_body(api, "inline void refresh_camera_cache_on_main_thread")
    assert refresh_body.index("resolve_local_player_once(controller)") < refresh_body.index(
        "try_get_optic_camera()"
    ), "the CameraManager-backed optic fallback runs before the player/readiness resolution"

    ready_with_literals, _ = brace_body(
        without_comments(api_src), "inline bool player_camera_controller_ready"
    )
    assert '"_currentCameraState"' in ready_with_literals, (
        "readiness is not proven by PlayerCameraController._currentCameraState"
    )
    assert "state->klass" in ready, "a non-null but uninitialised camera state is accepted as ready"


def test_camera_cache_runs_after_game_fixed_update_and_requires_ready_controller():
    assert_camera_cache_contract(
        ALWAYS_ON.read_text(encoding="utf-8", errors="replace"),
        API.read_text(encoding="utf-8", errors="replace"),
    )


def test_negative_control_camera_cache_before_game_fixed_update_fails():
    src = ALWAYS_ON.read_text(encoding="utf-8", errors="replace")
    src = src.replace("    o_player_camera_controller_fixed_update(instance, method_info);\n", "", 1)
    src = src.replace(
        "    eft_api::refresh_camera_cache_on_main_thread(instance);",
        "    o_player_camera_controller_fixed_update(instance, method_info);\n"
        "    eft_api::refresh_camera_cache_on_main_thread(instance);",
        1,
    )
    with pytest.raises(AssertionError):
        assert_camera_cache_contract(src, API.read_text(encoding="utf-8", errors="replace"))


def test_negative_control_unready_controller_cannot_use_camera_manager():
    api = API.read_text(encoding="utf-8", errors="replace")
    api = api.replace("if (player_camera_controller_ready(controller))", "if (true)", 1)
    with pytest.raises(AssertionError):
        assert_camera_cache_contract(
            ALWAYS_ON.read_text(encoding="utf-8", errors="replace"), api
        )


# ---- exfil eligibility: camera-resolve edge (+2s one-shot re-take) -----------
#
# The exfil eligibility snapshot (eft_api.h, refresh_exfil_eligibility) re-takes the
# regular eligible list on a 1 Hz poll while have_regular is false, and event-driven on
# set_Status. The camera-resolve edge adds a MORE reliable signal: force exactly ONE
# re-take at +2000 ms after the first successful FPS camera resolve (the "camera is
# alive" instant, implying the player is alive and in-raid and the game has populated
# the exfils). It is recorded in eft_camera.h and consumed in eft_api.h, keyed on
# game_state::world_epoch so it is idempotent across world/raid changes.

UMBRELLA = (
    Path(__file__).resolve().parents[2]
    / "TarkovAddons"
    / "module"
    / "eft_api.h"
)
GAME_STATE = (
    Path(__file__).resolve().parents[2]
    / "TarkovAddons"
    / "module"
    / "game_state.h"
)
CONSTANTS = (
    Path(__file__).resolve().parents[2]
    / "TarkovAddons"
    / "module"
    / "constants.h"
)


def _camera_edge_sources() -> tuple[str, str, str]:
    return (
        API.read_text(encoding="utf-8", errors="replace"),
        UMBRELLA.read_text(encoding="utf-8", errors="replace"),
        GAME_STATE.read_text(encoding="utf-8", errors="replace"),
    )


def assert_camera_edge_wiring(camera_src: str, umbrella_src: str, state_src: str) -> None:
    camera = code_only(camera_src)
    umbrella = code_only(umbrella_src)
    state = code_only(state_src)
    constants = code_only(CONSTANTS.read_text(encoding="utf-8", errors="replace"))

    # 1. The shared, epoch-keyed state lives in the leaf header as inline atomics.
    assert re.search(
        r"inline\s+std::atomic<unsigned long long>\s+camera_resolved_epoch", state
    ), "camera_resolved_epoch is not an inline atomic in game_state.h"
    assert re.search(
        r"inline\s+std::atomic<long long>\s+camera_resolved_ms", state
    ), "camera_resolved_ms is not an inline atomic in game_state.h"

    # 2. The note is armed inside the camera-cache RE-PICK branch -- the only path that
    #    transitions the cache from no-camera to a valid camera -- so it arms once per
    #    world_epoch, never per PlayerCameraController.FixedUpdate.
    repick, _ = brace_body(
        camera, "g_camera_cache_epoch.load(std::memory_order_acquire) != epoch"
    )
    assert "pick_esp_fps_camera(local_player)" in repick
    assert "note_esp_fps_camera_resolved(epoch)" in repick, (
        "the camera-resolve edge is not armed inside the re-pick branch -- it would "
        "arm every FixedUpdate instead of once per raid"
    )

    # 3. The consume is +2s-gated and clears the armed epoch (one-shot, not per frame).
    consume, _ = brace_body(umbrella, "inline bool consume_exfil_camera_edge_due")
    assert "now - resolved_ms < constants::exfil::camera_edge_delay_ms" in consume, (
        "consume_exfil_camera_edge_due is not gated on the +2000 ms window"
    )
    assert re.search(
        r"inline\s+constexpr\s+long long\s+camera_edge_delay_ms\s*=\s*2000\s*;",
        constants,
    ), "constants::exfil::camera_edge_delay_ms is not 2000 -- the +2s window moved"
    assert "compare_exchange_strong" in consume, (
        "consume_exfil_camera_edge_due does not clear the armed epoch -- it would fire "
        "every frame"
    )

    # 4. refresh_exfil_eligibility consumes it and ORs it into the per-raid freeze.
    refresh, _ = brace_body(umbrella, "inline bool refresh_exfil_eligibility")
    assert "consume_exfil_camera_edge_due()" in refresh
    assert "&& !camera_edge_due" in refresh, (
        "the freeze condition does not force a re-take on the camera edge"
    )


def test_exfil_camera_edge_is_armed_once_per_epoch_and_consumed_at_2s():
    assert_camera_edge_wiring(*_camera_edge_sources())


def test_negative_control_camera_edge_moved_out_of_repick_fails():
    """Arming the edge at the refresh-body level (every FixedUpdate) must fail."""
    camera, umbrella, state = _camera_edge_sources()
    camera = camera.replace(
        """            if (!camera_ptr_invalid(fps))
                note_esp_fps_camera_resolved(epoch);
        }
        cached_fps_pin = fps;""",
        """        }
        cached_fps_pin = fps;
        if (!camera_ptr_invalid(fps))
            note_esp_fps_camera_resolved(epoch);""",
        1,
    )
    with pytest.raises(AssertionError):
        assert_camera_edge_wiring(camera, umbrella, state)


def test_negative_control_camera_edge_not_oneshot_fails():
    """A consume that does not clear the armed epoch would fire every frame."""
    camera, umbrella, state = _camera_edge_sources()
    umbrella = umbrella.replace("compare_exchange_strong", "load", 1)
    with pytest.raises(AssertionError):
        assert_camera_edge_wiring(camera, umbrella, state)


def test_negative_control_camera_edge_not_in_freeze_fails():
    """Dropping the camera-edge override from the freeze condition must fail."""
    camera, umbrella, state = _camera_edge_sources()
    umbrella = umbrella.replace(" && !camera_edge_due", "", 1)
    with pytest.raises(AssertionError):
        assert_camera_edge_wiring(camera, umbrella, state)
