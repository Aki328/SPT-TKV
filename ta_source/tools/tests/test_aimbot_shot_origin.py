"""The shot must be solved from the origin the game fires from.

THE DEFECT THIS EXISTS TO KEEP FIXED
====================================

The aimbot's aim point is the point on the bullet's PATH at the target's own
range, and that path was solved from the fireport the FRAME path read. That
read is CACHED, with a 500 ms TTL -- and the TTL's own comment says "a muzzle
does not move 24x/second", which is true of a standing shooter and false of
a moving one.

The 2026-10-21 raid log shows the muzzle moving 4-5 m every 250 ms, so the
solve could be anchored to an origin five metres from where the bullet
actually left. The bullet leaves the game's own shot position, so the
trajectory landed metres from the target -- which is what "it shot somewhere
else" is.

The fix is to solve AGAIN, at the moment of the shot, from the origin the
game hands the hook -- `shot_position`, the argument `Shot.Init` starts the
bullet from: no managed read, no cache, no hitch. The frame path's solve is
not thrown away -- it is the reachability check and the lead's time of flight.

`fireport_position` is the OTHER position on the same call, and it is not the
origin: it is the muzzle the tracer and the shot report use, 0.3-0.5 m ahead of
where the bullet starts. Solving from it put a constant 0.1-0.25 m parallax on
every shot. The 2026-11-07 log measured it: 41 stopped shots had the target
within 0.25 m of the aim ray and the impact 2-30 m PAST it, which is a ray
that passed beside a head instead of through it. The same log settles which
argument is the origin -- the game's time of flight equals the model integrated
from `shot_position` to 0.000 ms over 461 shots at 5-15 m, while a fireport
start would make the model 0.4/v = 0.4-0.6 ms long.

And the log has to be able to show it: the frame path's line prints the
INTENDED direction, so a miss could not be judged against it. The per-shot
line prints the direction the bullet actually leaves with.
"""

import re
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
AIMBOT_H = REPO / "TarkovAddons" / "module" / "impl" / "AimbotModule.h"
AIMBOT_CPP = REPO / "TarkovAddons" / "module" / "impl" / "AimbotModule.cpp"
VIS_H = REPO / "TarkovAddons" / "module" / "skeleton_visibility.h"
ESP_CPP = REPO / "TarkovAddons" / "module" / "impl" / "EspModule.cpp"


def read(path: Path) -> str:
    return path.read_text(encoding="utf-8")


def strip_comments(text: str) -> str:
    """Comments removed, so a check cannot pass on its own explanation.

    The repo's own rule: "a checker that can pass on a comment is not a
    checker". `test_profile_path.py` exists because v1 matched its own fix's
    comment and passed against deliberately reverted code.
    """
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    return text


def _hook_body(header: str) -> str:
    """The body of the shot hook, comments stripped."""
    code = strip_comments(header)
    start = code.find("void hk_initiate_shot")
    if start < 0:
        return ""
    end = code.find("o_initiate_shot(instance", start)
    return code[start:end if end > 0 else len(code)]


def check_the_shot_resolves_from_the_games_origin(header: str) -> bool:
    """The hook re-solves the trajectory from `shot_position`.

    Not from `fireport_position`: the two arguments are 0.3-0.5 m apart, `Shot`
    starts the bullet at `shot_position`, and a solve from the fireport puts a
    constant 0.1-0.25 m parallax on every shot (measured 2026-11-07: 41 stopped
    shots with the target within 0.25 m of the aim ray and the impact 2-30 m
    past it).

    Not from our own fireport read either: that read is cached, and the cache
    is what made the origin five metres wrong.
    """
    body = _hook_body(header)
    if not body:
        return False
    # The call, with its parenthesis: "ballistics::solve" is a prefix of
    # "ballistics::solve_disabled", and a check that matches a prefix
    # matches a function that does not exist.
    if "ballistics::solve(" not in body:
        return False
    # The muzzle of the re-solve is the game's own shot origin.
    return bool(re.search(
        r"muzzle\{[^}]*shot_position\.\w+\s*,\s*shot_position\.\w+\s*,"
        r"\s*shot_position\.\w+\}", body))


def check_the_fallback_direction_uses_the_same_origin(header: str) -> bool:
    """The direction that stands when the solve fails starts at `shot_position`.

    The solve overwrites it on the normal path, but `shot_aim_valid == false`
    or a missing G1 table leaves this answer standing, and it is the same ray:
    built from the fireport it would carry the same 0.1-0.25 m parallax the
    solve just stopped carrying.
    """
    body = _hook_body(header)
    if not body:
        return False
    return bool(re.search(
        r"to_target\s*=\s*aim_at\s*-\s*shot_position\s*;", body))


def check_the_frame_path_publishes_the_solve_inputs(cpp: str) -> bool:
    """The frame path publishes what the re-solve needs.

    The hook runs on a different tick, on a different call path, so a
    published value is the only thing that can cross that.
    """
    code = strip_comments(cpp)
    for field in ("aim.shot_tof", "aim.muzzle_velocity", "aim.bullet_bc"):
        if field not in code:
            return False
    return True


def check_the_per_shot_line_prints_the_actual_direction(header: str) -> bool:
    """The per-shot log line prints the direction the bullet leaves with.

    The frame path's line prints the INTENDED direction, from the frame's
    fireport. A log that only prints the intention cannot show a miss.
    """
    body = _hook_body(header)
    if not body:
        return False
    if "shot: origin=" not in body:
        return False
    return bool(re.search(r"dir=\(\{:\.4f\}", body))


def check_the_re_solve_keeps_a_fallback(header: str) -> bool:
    """The re-solve cannot leave the shot with no direction.

    If the solve fails the previous direction stands, so a failed re-solve
    is the old behaviour and not a shot with no direction at all.
    """
    body = _hook_body(header)
    if not body:
        return False
    # The re-solve only overwrites the direction when it is valid.
    return bool(re.search(r"if\s*\(sol\.valid\)", body))


def check_the_shot_gate_resolves_the_live_player(header: str) -> bool:
    """The redirect gate must not trust the per-frame local-player cache.

    `local_player_store` is a raw pointer written every tick and never bound to
    the world it came from. Across a raid/transit boundary the game tears the old
    world down and the GC frees the old MainPlayer while `is_in_raid` can still
    read true, so a shot landing in that window compared a live NPC's `_player`
    against the stale -- or recycled -- pointer and redirected the NPC's shot.
    The gate must instead resolve the game's own MainPlayer from the live world
    and fail closed (null live player == no redirect). A recycled pointer can
    still coincide with MainPlayer, so the gate also confirms the stable
    server-assigned raid id when it is resolvable.
    """
    body = _hook_body(header)
    if not body:
        return False
    # The identity must come from the live resolver, not the raw cache.
    if "live_local_player()" not in body:
        return False
    if "player_obj == local_player_store" in body:
        return False
    # Fail closed: the live player must be non-null before it is compared.
    if not re.search(
        r"player_obj\s*!=\s*nullptr\s*&&\s*live_player\s*!=\s*nullptr"
        r"\s*&&\s*player_obj\s*==\s*live_player", body):
        return False
    # The stable identity field backs the pointer so a recycled pointer that
    # coincides with MainPlayer cannot redirect an NPC's shot.
    if "player_raid_id" not in body or "local_player_raid_id" not in body:
        return False
    return True


def _live_player_body(header: str) -> str:
    """The body of live_local_player(), comments stripped."""
    code = strip_comments(header)
    start = code.find("inline Il2CppObject *live_local_player()")
    if start < 0:
        return ""
    end = code.find("inline void hk_initiate_shot", start)
    return code[start:end if end > 0 else len(code)]


def check_live_player_reads_the_live_world(header: str) -> bool:
    """live_local_player() must read MainPlayer from the world being ticked.

    The cached `local_player_world` + epoch pair was not enough: gameworld_update
    republished the OLD world with the NEW world_epoch before the old world was
    torn down, so the epoch check passed while MainPlayer was read from a freed
    (and later recycled) world -- an NPC's Player -- and NPC shots redirected.
    The fix reads MainPlayer from game_state::live_game_world (the world the
    CURRENT tick belongs to, published at the top of hk_game_world_do_world_tick)
    and proves both the world and MainPlayer live (weak link + is_live_object).
    """
    body = _live_player_body(header)
    if not body:
        return False
    # MainPlayer must come from the live world being ticked, not a cached world.
    if "game_state::live_game_world" not in body:
        return False
    if "local_player_world" in body:
        return False
    if "local_player_epoch" in body:
        return False
    # Fail closed: the world and the player must be provably live, with the weak
    # link (live_local_player_link) and the observe-only klass probe both applied.
    if "is_live_object(world)" not in body:
        return False
    if "live_local_player_link" not in body:
        return False
    return 'get_field<Il2CppObject *>("MainPlayer")' in body


def _call_windows(code: str, needle: str, span: int = 900) -> list[str]:
    """The text of every call of `needle`, from its name into its arguments.

    The calls are multi-line and their arguments contain calls of their own,
    so a regex to the first `);` stops inside the argument list.
    """
    out = []
    start = 0
    while True:
        i = code.find(needle, start)
        if i < 0:
            return out
        out.append(code[i:i + span])
        start = i + len(needle)


def _asks_for_fresh(window: str) -> bool:
    """Does this call pass a zero age, i.e. ask for a FRESH muzzle?"""
    return bool(re.search(r"\b0L\b", window))


def check_the_wall_check_asks_for_a_fresh_muzzle(cpp: str) -> bool:
    """The wall check's origin must be a FRESH muzzle.

    The wall check traces a ray from the shooter's muzzle to the target's
    bone and reads CLEAR or BLOCKED off it. The bullet leaves the game's
    fireport position, so the ray has to start where the bullet will start,
    and a muzzle that is up to half a second old is metres from there when
    the shooter is moving.
    """
    code = strip_comments(cpp)
    windows = _call_windows(code, "try_get_visibility_origin(")
    if not windows:
        return False
    # The call must pass a zero age -- "as old as zero" -- to ask for a
    # fresh read rather than the cached one.
    return any(_asks_for_fresh(w) for w in windows)


def check_the_fresh_read_needs_a_healthy_rig(header: str) -> bool:
    """The fresh read must be honoured only while the rig is healthy.

    The fireport read is bimodal: ~1 us with a populated rig and ~40 ms
    with an unpopulated one, which is the loading screen. So a caller that
    asks for a fresh muzzle every frame can only afford it in the fast
    regime, and the rig's health is what says which regime is in force.
    """
    code = strip_comments(header)
    if "const long long max_age_ms = kVisOriginFireportTtlMs" not in code:
        return False
    return bool(re.search(
        r"has_rig\s*\?\s*max_age_ms\s*:\s*kVisOriginFireportTtlMs", code))


def check_the_esp_keeps_the_cache(cpp: str) -> bool:
    """The ESP's visibility origin keeps the cached muzzle.

    The ESP's call is on the render thread and the cache is thread-local, so
    a freshness request from the aimbot's game thread would not touch it --
    but the ESP must also not start asking for fresh ones itself.
    """
    code = strip_comments(cpp)
    for w in _call_windows(code, "try_get_visibility_origin("):
        if _asks_for_fresh(w):
            return False
    return True


class ShotOrigin(unittest.TestCase):
    def test_the_shot_resolves_from_the_games_origin(self):
        self.assertTrue(
            check_the_shot_resolves_from_the_games_origin(read(AIMBOT_H)),
            "the shot hook must re-solve the trajectory from `shot_position`, "
            "where `Shot.Init` starts the bullet; the fireport is 0.3-0.5 m "
            "ahead of it and a solve from there misses by that parallax")

    def test_the_fallback_direction_uses_the_same_origin(self):
        self.assertTrue(
            check_the_fallback_direction_uses_the_same_origin(read(AIMBOT_H)),
            "the direction used when the solve does not run must start at "
            "`shot_position`, or it reintroduces the fireport parallax")

    def test_the_wall_check_traces_from_a_fresh_muzzle(self):
        self.assertTrue(
            check_the_wall_check_asks_for_a_fresh_muzzle(read(AIMBOT_CPP)),
            "the wall check's origin must be a FRESH muzzle, because the ray it "
            "traces has to start where the bullet will start, and a cached one "
            "is metres away when the shooter is moving")

    def test_the_fresh_read_is_gated_on_a_healthy_rig(self):
        self.assertTrue(
            check_the_fresh_read_needs_a_healthy_rig(read(VIS_H)),
            "the fresh read must be honoured only while the rig is healthy, "
            "because the read is ~1 us with a populated rig and ~40 ms with an "
            "unpopulated one, which is the loading screen")

    def test_the_esp_keeps_the_cached_muzzle(self):
        self.assertTrue(
            check_the_esp_keeps_the_cache(read(ESP_CPP)),
            "the ESP's visibility origin must keep the cached muzzle, so the "
            "render thread's read rate does not change")


    def test_the_frame_path_publishes_the_solve_inputs(self):
        self.assertTrue(
            check_the_frame_path_publishes_the_solve_inputs(read(AIMBOT_CPP)),
            "the frame path must publish the flight time, the muzzle velocity "
            "and the ballistic coefficient, or the re-solve has nothing to "
            "work with")

    def test_the_per_shot_line_prints_the_actual_direction(self):
        self.assertTrue(
            check_the_per_shot_line_prints_the_actual_direction(read(AIMBOT_H)),
            "the per-shot log line must print the direction the bullet "
            "actually leaves with, or a miss cannot be judged against the log")

    def test_the_re_solve_keeps_a_fallback(self):
        self.assertTrue(
            check_the_re_solve_keeps_a_fallback(read(AIMBOT_H)),
            "a failed re-solve must leave the previous direction standing")

    def test_the_shot_gate_resolves_the_live_player(self):
        self.assertTrue(
            check_the_shot_gate_resolves_the_live_player(read(AIMBOT_H)),
            "the redirect gate must compare the FirearmController's _player against "
            "the live MainPlayer, not the world-unbound local_player_store cache")

    def test_live_player_reads_the_live_world(self):
        self.assertTrue(
            check_live_player_reads_the_live_world(read(AIMBOT_H)),
            "live_local_player() must read MainPlayer from game_state::live_game_world "
            "(the world being ticked) and prove it live, not re-read from a cached "
            "world whose address may have been recycled into an NPC")


class NegativeControl(unittest.TestCase):
    """Every check must go red on a doctored copy of the same text."""

    def test_a_shot_solved_from_the_fireport_is_caught(self):
        broken = read(AIMBOT_H).replace(
            "shot_position.x, shot_position.y, shot_position.z",
            "fireport_position.x, fireport_position.y, fireport_position.z")
        self.assertFalse(check_the_shot_resolves_from_the_games_origin(broken))

    def test_a_fallback_solved_from_the_fireport_is_caught(self):
        broken = read(AIMBOT_H).replace(
            "to_target = aim_at - shot_position;",
            "to_target = aim_at - fireport_position;")
        self.assertFalse(check_the_fallback_direction_uses_the_same_origin(broken))

    def test_no_re_solve_at_all_is_caught(self):
        broken = read(AIMBOT_H).replace(
            "const auto sol = ballistics::solve(", "const auto sol = ballistics::solve_disabled(")
        self.assertFalse(check_the_shot_resolves_from_the_games_origin(broken))

    def test_unpublished_inputs_are_caught(self):
        broken = read(AIMBOT_CPP).replace(
            "aim.muzzle_velocity = cached_.muzzle_velocity;", "")
        self.assertFalse(check_the_frame_path_publishes_the_solve_inputs(broken))

    def test_a_log_line_without_the_direction_is_caught(self):
        broken = read(AIMBOT_H).replace("dir=({:.4f}, {:.4f}, {:.4f})", "dir=(?)")
        self.assertFalse(check_the_per_shot_line_prints_the_actual_direction(broken))

    def test_a_re_solve_that_always_overwrites_is_caught(self):
        broken = read(AIMBOT_H).replace("if (sol.valid)", "if (true)")
        self.assertFalse(check_the_re_solve_keeps_a_fallback(broken))

    def test_a_cached_wall_check_origin_is_caught(self):
        broken = read(AIMBOT_CPP).replace("                0L);", "                500L);")
        self.assertFalse(check_the_wall_check_asks_for_a_fresh_muzzle(broken))

    def test_an_ungated_fresh_read_is_caught(self):
        broken = read(VIS_H).replace(
            "const long long age = has_rig ? max_age_ms : kVisOriginFireportTtlMs;",
            "const long long age = max_age_ms;")
        self.assertFalse(check_the_fresh_read_needs_a_healthy_rig(broken))

    def test_an_esp_that_asks_for_fresh_reads_is_caught(self):
        # The ESP's call asks for the cached muzzle; make it ask for a fresh
        # one and the check must notice.
        broken = read(ESP_CPP).replace(
            "skeleton_vis::vis_origin_preference::camera_first, nullptr,",
            "skeleton_vis::vis_origin_preference::camera_first, nullptr, 0L,")
        self.assertFalse(check_the_esp_keeps_the_cache(broken))

    def test_a_gate_that_trusts_the_cache_is_caught(self):
        broken = read(AIMBOT_H).replace(
            "Il2CppObject *live_player = live_local_player();",
            "Il2CppObject *live_player = local_player_store;")
        self.assertFalse(check_the_shot_gate_resolves_the_live_player(broken))

    def test_a_gate_that_does_not_fail_closed_is_caught(self):
        broken = read(AIMBOT_H).replace(
            "live_player != nullptr", "true")
        self.assertFalse(check_the_shot_gate_resolves_the_live_player(broken))

    def test_a_live_player_that_reads_a_cached_world_is_caught(self):
        # Restore the old behaviour: read MainPlayer from the cached world instead
        # of game_state::live_game_world. The check must notice.
        broken = read(AIMBOT_H).replace(
            "game_state::live_game_world", "local_player_world")
        self.assertFalse(check_live_player_reads_the_live_world(broken))

    def test_a_gate_that_skips_the_raid_id_is_caught(self):
        # Drop the stable raid-id confirmation; a pointer-only gate must be caught.
        broken = read(AIMBOT_H).replace("player_raid_id", "no_raid_id")
        self.assertFalse(check_the_shot_gate_resolves_the_live_player(broken))


if __name__ == "__main__":
    unittest.main()
