"""Speed-hack boost Move must not be able to commit a NaN position.

player_speed_step applies its extra displacement through
ICharacterController.Move. For the local player the runtime implementation is
PlayerCharacterController, whose Move forwards the motion to the NATIVE
UnityEngine.CharacterController.Move_Injected (GameAssembly 0x1D70000,
49322): the native solver depenetrates/steps internally and commits the
native transform directly. That output is covered by NONE of the NaN guards:

  * motion_nan_guard checks the game's DirectApplyMotion motion INPUT,
  * sc_position_guard hooks SimpleCharacterController.SingleMove's
    _currentPosition store -- a different ICharacterController
    implementation that the local player's boost Move never enters,
  * the transform_position guards hook the MANAGED Transform.set_position /
    set_localPosition wrappers, which native CharacterController.Move does
    not pass through.

So a FINITE boost motion can still land as -nan(ind) when the native solver
depenetrates against a slight height difference (step edge), and the NaN
native position then persists (every later finite Move integrates from it)
until something re-commits a finite managed set_position. The fix pins the
output instead of the input: capture the position before the boost Move,
and if the position after it is non-finite, restore the captured one.

The same call also declared the wrong signature: Move(Vector3, float) was
invoked through a 1-arg function-pointer type, so deltaTime arrived as
whatever the caller left in xmm2 and the trailing MethodInfo* landed in r8
instead of r9. PlayerCharacterController.Move ignores deltaTime, but the
SimpleCharacterController implementation divides by it (velocity store and
CheckSpeedLimit's _currentPosition rewrite), so the declaration must carry
the float.

And sc_position_guard's last-finite cache is one global shared by every
SimpleCharacterController instance (player + bots, any thread, across
raids): on a non-finite store it rewrites THIS instance's _currentPosition
with whichever other entity wrote last. The store hook runs before the
store, so the instance's own previous _currentPosition at [this+0xC0] is
still there to prefer; the global cache stays only as the fallback for when
that field is itself non-finite.

Structural checks (comments stripped first, order pinned):
  * player_speed_step captures the movement position BEFORE the Move,
    checks it after, and restores it on non-finite;
  * the Move call declares (Il2CppObject*, vector3*, float) with argc 2;
  * sc_position_guard's handler reads the per-instance field at +0xC0.
"""

from __future__ import annotations

import re
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
HDR = REPO / "TarkovAddons" / "module" / "impl" / "PlayerModule.h"
SC_GUARD = REPO / "TarkovAddons" / "module" / "sc_position_guard.h"


def _strip_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.DOTALL)
    return re.sub(r"//[^\n]*", " ", text)


def _body(src: str, start_marker: str, end_marker: str) -> str:
    start = src.index(start_marker)
    end = src.index(end_marker, start + len(start_marker))
    return src[start:end]


def _speed_step_body() -> str:
    return _body(
        _strip_comments(HDR.read_text(encoding="utf-8")),
        "inline void player_speed_step(Il2CppObject* instance) {",
        "\nusing local_game_stop_sig",
    )


def test_speed_step_captures_position_before_boost_move() -> None:
    body = _speed_step_body()
    # The restore source must be read before the Move commits anything:
    # after the Move the position may already be NaN.
    assert body.index("try_get_movement_position(") < body.index('"Move"')


def test_speed_step_restores_pre_move_position_on_non_finite_output() -> None:
    body = _speed_step_body()
    move_at = body.index('"Move"')
    # The output check and the restore both sit AFTER the Move.
    assert body.index("try_set_movement_position(", move_at) > move_at
    assert "std::isfinite" in body[move_at:]
    # The restore writes the captured pre-move position, not a constant.
    assert "pre_move_position" in body


def test_speed_move_declares_delta_time_argument() -> None:
    body = _speed_step_body()
    assert re.search(
        r"int \(\*\)\(Il2CppObject\*, unity::vector3\*, float\)",
        body,
    ), "Move must be declared (this, motion, deltaTime) -- ICharacterController.Move(Vector3, float)"
    assert '"Move", 2,' in body
    assert '"Move", 1,' not in body


def test_sc_guard_prefers_per_instance_position() -> None:
    src = _strip_comments(SC_GUARD.read_text(encoding="utf-8"))
    handler = _body(
        src,
        "inline void hk_sc_position_write(safetyhook::Context& ctx) {",
        "\n    inline void install() {",
    )
    # Previous _currentPosition of THIS instance (field still holds it at
    # the store hook) is read as the preferred fallback.
    assert "0xC0" in handler
    assert "0xC8" in handler
    # The global cache remains as fallback, not the only source.
    assert "g_sc_position_last" in handler
