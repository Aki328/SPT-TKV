"""tools/dup_scan.py -- the clone detector must actually detect clones.

Every case here has a negative control in the same file, because the failure
mode this tool has is not crashing, it is reporting a clean bill of health
because it lexed nothing. `audit_config_pointers.py` exits 2 for exactly that
reason and so does this.

The controls are written as *pairs*: a near-identical pair that must match and
a pair that differs in one token and must not. If the normalizer ever gets
looser, the "must not match" case is what catches it, and if it gets stricter,
the "must match" case is.
"""

import json
import subprocess
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import dup_scan  # noqa: E402

REPO = Path(__file__).resolve().parents[2]


def run(tmp_path, *args):
    """Invoke the CLI on `tmp_path`.

    tmp_path is bound as a named parameter and MUST be spliced back into the
    argument list. The first version of this helper took `tmp_path` and then
    built the command from `*args` alone, so every case silently scanned the
    REPOSITORY instead of its fixture -- and three of them still passed, one of
    them `test_exit_2_when_nothing_was_checked`, which was asserting "exit 2
    means I checked nothing" against a run that had checked 174 files and found
    365 clones. A test that passes for the wrong reason is worse than no test.
    """
    cmd = [
        sys.executable,
        str(REPO / "tools" / "dup_scan.py"),
        str(tmp_path),
        *[str(a) for a in args],
    ]
    return subprocess.run(cmd, capture_output=True, text=True)


# ---------------------------------------------------------------------------
# Tokenizer
# ---------------------------------------------------------------------------


def test_comments_are_dropped():
    a = dup_scan.tokenize("int x = 1; // trailing\n")
    b = dup_scan.tokenize("int /* inline */ x = 1; /* block\nspans lines */\n")
    assert [t for t, _ in a] == [t for t, _ in b]


def test_literals_normalize_but_identifiers_do_not():
    toks = [t for t, _ in dup_scan.tokenize('const char* s = "hello";')]
    assert "STR" in toks and "hello" not in toks
    assert "s" in toks


def test_numeric_literal_forms_collapse_together():
    forms = ["0x40", "64", "64.0f", "0b1000000"]
    sets = [[t for t, _ in dup_scan.tokenize(f"auto v = {f};")] for f in forms]
    assert all(s == sets[0] for s in sets), dict(zip(forms, sets))


def test_renamed_mode_erases_identifiers_but_keeps_keywords():
    a = [t for t, _ in dup_scan.tokenize("int alpha = 1; return alpha;", renamed=True)]
    b = [t for t, _ in dup_scan.tokenize("int beta = 1; return beta;", renamed=True)]
    c = [t for t, _ in dup_scan.tokenize("int alpha = 1; return alpha;", renamed=False)]
    assert a == b
    assert a.count("ID") == 2, a
    assert c != [t for t, _ in dup_scan.tokenize("int beta = 1; return beta;")]


def test_directive_condition_is_dropped_but_directive_name_kept():
    a = [t for t, _ in dup_scan.tokenize("#ifdef ALPHA\nint x;\n#endif\n")]
    b = [t for t, _ in dup_scan.tokenize("#ifdef BETA\nint x;\n#endif\n")]
    assert a == b, a
    assert a == ["#PP:IFDEF", "int", "x", ";", "#PP:ENDIF"], a


def test_multiline_directive_is_one_token():
    """`#define FOO(a) \\` + continuation must not leak the body as identifiers."""
    toks = [t for t, _ in dup_scan.tokenize("#define FOO(a) \\\n  do { a; } while (0)\nint y;\n")]
    assert toks == ["#PP:DEFINE", "int", "y", ";"], toks


def test_a_hash_that_does_not_open_a_line_is_not_a_directive():
    toks = [t for t, _ in dup_scan.tokenize("int x = 1; # 42\n")]
    assert "#PP:" not in "".join(toks)
    assert "#" in toks


# ---------------------------------------------------------------------------
# Detection -- each pair is a positive and its own negative control
# ---------------------------------------------------------------------------

BODY = """
    Il2CppObject* obj = list->m_p_list_array;
    if (!obj) { return 0; }
    int total = 0;
    for (int i = 0; i < static_cast<int>(obj->max_length); ++i) {
        Il2CppObject* e = reinterpret_cast<Il2CppObject**>(&obj->data)[i];
        if (!e) { continue; }
        Il2CppInstance inst(e);
        total += inst.get_field<int>("value");
    }
    return total;
"""


def write(tmp_path, name, text):
    p = tmp_path / name
    p.write_text(text, encoding="utf-8")
    return p


def _body_tokens(tmp_path):
    return {
        "a.cpp": dup_scan.tokenize(write(tmp_path, "a.cpp", "int f_a(){" + BODY + "}").read_text()),
        "b.cpp": dup_scan.tokenize(write(tmp_path, "b.cpp", "int f_b(){" + BODY + "}").read_text()),
    }


def test_identical_bodies_are_found(tmp_path):
    clones, oversized = dup_scan.find_clones(_body_tokens(tmp_path), window=25)
    assert clones, "identical bodies were not detected"
    assert oversized == []
    assert clones[0][4] >= 25


def test_one_changed_token_breaks_the_clone(tmp_path):
    """The negative control for the case above.

    A single `++i` -> `--i` must not be *inside* any reported run. Asserting
    "no clone at all" is the wrong control: the body is longer than the window,
    so the parts either side of the change legitimately still match. What must
    not happen is a reported run that spans the difference -- which is exactly
    what a matcher coarser than tokens, or a hash never verified, would produce.
    """
    a_src = "int f_a(){" + BODY + "}"
    b_src = "int f_b(){" + BODY.replace("++i", "--i") + "}"
    toks = {
        "a.cpp": dup_scan.tokenize(a_src),
        "b.cpp": dup_scan.tokenize(b_src),
    }
    changed_a = next(i for i, (t, _) in enumerate(toks["a.cpp"]) if t == "++")
    changed_b = next(i for i, (t, _) in enumerate(toks["b.cpp"]) if t == "--")

    clones, _ = dup_scan.find_clones(toks, window=25)
    assert clones, "positive control failed -- this test would pass vacuously"
    for fa, sa, fb, sb, ln in clones:
        if fa == "a.cpp":
            spans_a, spans_b = sa <= changed_a < sa + ln, sb <= changed_b < sb + ln
        else:
            spans_a, spans_b = sa <= changed_b < sa + ln, sb <= changed_a < sb + ln
        assert not (spans_a and spans_b), (
            "a reported clone covers the one token that differs; the matcher is "
            "coarser than tokens or the hash was never verified"
        )


def _recheck(per_file, clone):
    """Independently confirm a reported clone. Does not call the tool's own code."""
    fa, sa, fb, sb, ln = clone
    ta = [t for t, _ in per_file[fa]]
    tb = [t for t, _ in per_file[fb]]
    return ta[sa : sa + ln] == tb[sb : sb + ln]


def test_every_reported_clone_is_token_equal(tmp_path):
    """The invariant the whole tool rests on: nothing is reported that was not
    re-read and found equal.

    Verified here from the token lists directly rather than by calling the
    tool's comparison helper, so the check cannot be satisfied by the same
    buggy line it is meant to police.
    """
    per_file = _body_tokens(tmp_path)
    clones, _ = dup_scan.find_clones(per_file, window=25)
    assert clones, "positive control failed -- this would pass vacuously"
    for c in clones:
        assert _recheck(per_file, c), f"reported a clone that is not equal: {c}"


def test_forced_hash_collision_cannot_invent_a_clone(tmp_path):
    """A hash is a bucket key, never evidence.

    `_MASK` is shrunk to 2**8 so that nearly every window shares a bucket. With
    the exact re-check in place the result must be byte-identical to the
    un-collided run. An earlier version of this test asserted only that, and it
    PASSED with the verification deleted -- the spurious short clones were all
    absorbed by the overlap filter, so equality of the output proved nothing.
    This version asserts the property that actually distinguishes the two: the
    colliding run's clones must still all be genuinely token-equal.

    The fixture is deliberately arranged so spurious matches cannot hide
    behind the real one -- one short duplicated region, pushed to opposite
    ends of two files that differ everywhere else.
    """
    dup = "".join(f"int shared_{i} = value_{i} + {i};\n" for i in range(12))
    uniq_a = "".join(f"int only_in_alpha_{i} = alpha_{i} * 2;\n" for i in range(40))
    uniq_b = "".join(f"int only_in_beta_{i} = beta_{i} * 3;\n" for i in range(40))
    per_file = {
        "a.cpp": dup_scan.tokenize(write(tmp_path, "a.cpp", uniq_a + dup).read_text()),
        "b.cpp": dup_scan.tokenize(write(tmp_path, "b.cpp", uniq_b + dup).read_text()),
    }

    exact, _ = dup_scan.find_clones(per_file, window=25)
    assert exact, "positive control failed"

    saved_mask, saved_poly = dup_scan._MASK, dup_scan._POLY
    try:
        dup_scan._MASK = (1 << 8) - 1
        dup_scan._POLY = 3
        collided, _ = dup_scan.find_clones(per_file, window=25)
    finally:
        dup_scan._MASK, dup_scan._POLY = saved_mask, saved_poly

    assert collided, "the colliding run found nothing at all; the control is broken"
    for c in collided:
        assert _recheck(per_file, c), (
            "a clone invented by a hash collision was reported as a finding: %r" % (c,)
        )


# ---------------------------------------------------------------------------
# Data tables are separated from code
# ---------------------------------------------------------------------------


def test_numeric_table_is_classified_as_data_not_code(tmp_path):
    """The false positive that forced the classification to exist.

    WorldModule.h's 90-line `spawn_bot_roles_[]` was reported as the largest
    clone in the whole tree until this rule was added: every entry lexes to
    the same `NUM , } , { NUM ,` once comments are gone, so the array matches
    itself and wins.
    """
    table = "static constexpr int roles[] = {\n" + "".join(
        f"    {i}, // role\n" for i in range(60)
    ) + "};\n"
    toks = {"t.h": dup_scan.tokenize(table)}
    run_start = next(
        i for i, (t, _) in enumerate(toks["t.h"]) if t == "roles"
    )
    assert dup_scan._is_data_table(toks["t.h"], run_start, len(toks["t.h"]) - run_start)


def test_real_code_is_not_misclassified_as_data(tmp_path):
    toks = dup_scan.tokenize("int f(){ if (x) { return g(y); } return 0; }")
    assert not dup_scan._is_data_table(toks, 0, len(toks))


# ---------------------------------------------------------------------------
# Walk / skip rules
# ---------------------------------------------------------------------------


def test_vendored_and_data_files_are_skipped_and_counted(tmp_path):
    for rel in (
        "external/imgui/imgui.h",
        "il2cpp/libil2cpp/il2cpp-api-types.h",
        "include/common.h",
        "gui/menu/resources.h",
        "assets/asset_bundles.h",
        "module/impl/Real.cpp",
    ):
        p = tmp_path / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text("int x;\n", encoding="utf-8")
    files, skipped = dup_scan.iter_sources([tmp_path])
    names = {p.name for p in files}
    assert names == {"Real.cpp"}, names
    reasons = " | ".join(skipped)
    for want in ("external", "libil2cpp", "include", "resources.h", "asset_bundles.h"):
        assert want in reasons, f"{want} was skipped but not reported: {reasons}"


def test_same_file_reached_by_two_roots_is_scanned_once(tmp_path):
    write(tmp_path, "a.cpp", BODY)
    files, _ = dup_scan.iter_sources([tmp_path, tmp_path / "a.cpp"])
    assert len(files) == 1, [f.name for f in files]


# ---------------------------------------------------------------------------
# Exit codes
# ---------------------------------------------------------------------------


def test_exit_1_on_duplication(tmp_path):
    write(tmp_path, "a.cpp", "int f_a(){" + BODY + "}")
    write(tmp_path, "b.cpp", "int f_b(){" + BODY + "}")
    r = run(tmp_path, "--min-lines", "5", "--window", "25")
    assert r.returncode == 1, r.stdout + r.stderr


def test_exit_0_when_clean(tmp_path):
    write(tmp_path, "a.cpp", "int f_a(){" + BODY + "}")
    write(tmp_path, "b.cpp", "int g(int z){ return z * 3 + 1; }")
    r = run(tmp_path, "--min-lines", "5", "--window", "25")
    assert r.returncode == 0, r.stdout + r.stderr


def test_exit_2_when_nothing_was_checked(tmp_path):
    """A checker that reports success because it looked at nothing.

    Same contract as audit_config_pointers.py: 2 is neither clean nor dirty,
    it is "this run proved nothing", and it must never be normalized to 0.
    """
    (tmp_path / "empty.cpp").write_text("", encoding="utf-8")
    r = run(tmp_path, "--window", "25")
    assert r.returncode == 2, r.stdout + r.stderr
    assert "nothing was checked" in r.stderr.lower()


def test_exit_2_on_a_root_that_does_not_exist(tmp_path):
    r = run(tmp_path, tmp_path / "no-such-dir")
    assert r.returncode == 2, r.stdout + r.stderr


def test_json_output_separates_code_from_data(tmp_path):
    write(tmp_path, "a.cpp", "int f_a(){" + BODY + "}")
    write(tmp_path, "b.cpp", "int f_b(){" + BODY + "}")
    r = run(tmp_path, "--min-lines", "5", "--window", "25", "--format", "json")
    assert r.returncode == 1
    payload = json.loads(r.stdout)
    assert payload["code_clones"] >= 1
    assert payload["files_scanned"] == 2
    assert payload["tokens"] > 0


# ---------------------------------------------------------------------------
# It agrees with the tree it is pointed at
# ---------------------------------------------------------------------------


def test_the_real_tree_is_scanned_at_a_meaningful_size():
    """Guards against the skip lists quietly swallowing the project.

    The token count is taken from the first 40 files *sorted by path*, which is
    what iter_sources returns. Those are the small ones -- config/*.cpp and
    friends -- and they lex to ~12k tokens. The whole first-party set is
    241 files / ~537k tokens, checked by the pytest below rather than here,
    because tokenizing all of it costs about 4 s and this suite has no
    business paying that on every run.
    """
    files, skipped = dup_scan.iter_sources([REPO / r for r in dup_scan.DEFAULT_ROOTS])
    assert len(files) >= 120, f"only {len(files)} first-party files survived the skip lists"
    assert skipped, "nothing was skipped at all -- the skip lists are not being applied"
    total = sum(len(dup_scan.tokenize(f.read_text(errors="replace"))) for f in files[:40])
    # The floor was 25,000 until 2026-10-12, when the menu quick-jump work
    # landed two headers that sort early enough to push larger files out of
    # the first 40. It was 17,500 until 2026-11-01, when the counted-button
    # work added config/CountedActionRowValue.{h,cpp}: both sort inside the
    # window, which pushed gui/dxhook/dxhook.cpp (~7k tokens) past its end,
    # so the measured total fell 20,228 -> 12,227 without the tree losing
    # any code. A window of path-sorted files moves whenever a small file
    # lands early; that is why the floor is re-derived and sits 15% under
    # the measurement -- still far above "the lexer is dead", which is all
    # it is for.
    assert total > 10_400, f"only {total} tokens in the first 40 files; the lexer may be dead"


@pytest.mark.slow
def test_the_whole_first_party_tree_meets_the_documented_scale():
    """The numbers quoted in dup_scan.py's docstring and docs/WORKFLOW.md.

    A count nobody measured is an assertion, not evidence, so the ones in the
    documentation are re-derived here rather than trusted. Measured
    2026-10-10: 177 first-party files found, 399,627 tokens across all of
    them, and 399,331 across the 167 that are large enough to compare at the
    default 50-token window. Both figures are checked because docs/WORKFLOW.md
    quotes the second and the first is what the skip lists produce.

    Re-measured 2026-10-10 after container chams landed: 405,781 / 405,481.
    Re-measured 2026-10-11 after util/text_fold.h landed: 178 / 168 files,
    407,929 / 407,629 tokens.
    Re-measured 2026-10-11 after the AI-limit card moved into its own module:
    180 / 170 files, and the token bands widened by one measurement below.
    Re-measured 2026-10-11 after the ESP group separators and the item search's
    multi-select landed: 182 / 172 files, the three first-party additions being
    config/SeparatorValue.{h,cpp} and util/text_fold.h.
    Re-measured 2026-10-12 after module/survival_clamp.h landed: 183 / 173 files,
    410,553 / 410,253 tokens.
    Re-measured 2026-10-12 after the menu quick-jump work landed: 185 / 175
    files, 414,709 / 414,409 tokens. The two first-party additions are
    gui/menu/quick_search.h and gui/menu/hotkey_conflicts.h; the harness cases
    that cover them are outside DEFAULT_ROOTS, so they add no tokens here.
    Re-measured 2026-10-13 after module/material_catalogue.h landed: 186 / 176
    files, 416,988 / 416,688 tokens, and the bands widened by 2,000 at the top
    because the measured figures crossed the old 416,000 ceiling. The
    2,279-token rise is 1,151 from the new header plus 1,128 from its call site
    and comment in module/impl/ChamsModule.cpp. NOTE the header is a PROTOTYPE
    (its own first line says so, and tools/material_catalogue_route.md has it as
    step 1) -- deleting it removes one file and the ChamsModule.cpp lines, which
    puts this count back where it was. Re-measure rather than assume.
    Re-measured 2026-10-14 after gui/menu/changed_marker_layout.h landed (the
    changed-from-default gutter dot's geometry, split into its own header so
    tools/harness can compile it): 187 / 177 files, 419,939 / 419,639 tokens --
    a 2,951-token rise, nearly all of it the header's explanatory prose rather
    than logic. The bands did NOT need widening, but read the headroom before
    assuming they will not need it again: 419,939 against the 420,000 ceiling
    is 61 tokens, so the next header of any size crosses it.
    Re-measured 2026-10-14 after the map step-6 module landed (MapModule.cpp
    + MapModule.h) and the shared raster helper (util/raster_draw_common.h):
    190 / 180 files. Re-measured again the same day after the chams
    shader-property probe, the material catalogue's phase split and the
    quest all-cap slider: unchanged at 190 / 180 files, 423,151 / 422,851
    tokens -- the growth is all inside existing headers (unions, quest_esp,
    skeleton_visibility), none of them new. Both totals are now ABOVE the old
    422,000 ceiling by ~1-2k, so the bands widened to 420,000-428,000 rather
    than tracking the number upward each time it moves.
    Re-measured 2026-10-15: 191 / 181 files, 428,009 / 427,691 tokens, and the
    bands widened once more to 420,000-430,000 -- 428,009 sat 9 tokens under the
    old 428,000 ceiling. The file count moved by one and the totals by ~4.9k,
    which is another session's work rather than anything in the changelog edit
    this measurement was taken for; the point of recording it here is that the
    ceiling was crossed again almost immediately, which is the argument for
    widening by 2,000 rather than to the nearest 1k above the measurement.
    Re-measured 2026-10-15 after module/footprint.h landed (the mod's own
    footprint reporter): 191 / 181 files. One new header, and the growth is
    in there rather than in existing headers -- which is the point of the
    check, since a reporter that has to name its own coverage will keep
    growing and a silent total would just absorb it.
    Re-measured 2026-10-18 after module/bundle_loader.h landed (another
    workstream's item-spawn bundle retry, committed 2026-10-16, after the
    193-file measurement above was taken) and the loot-to-me merge/place
    batcher grew WorldModule.cpp: 194 / 184 files, 436,307 / 435,989 tokens.
    Both counts moved by exactly one -- the file count from the new header,
    the comparable count because that header clears the 50-token window on
    its own. The bands did not need widening: 436,307 sits 3,693 under the
    440,000 ceiling.
    Re-measured 2026-10-19: 195 / 185 files, 444,187 / 443,869 tokens. The
    new first-party file is another workstream's module/bundle_state.h, and
    the comparable count moved with it because that header clears the 50-token
    window on its own. The bands still hold: 444,187 is inside 428k-450k.
    Re-measured 2026-10-19 again after the ballistics module landed
    (module/ballistics.h and module/ballistics_game.h, two new headers):
    197 / 187 files, 447,072 / 446,754 tokens. Still inside the band, but
    the headroom is 2,928 tokens, and the next header of any size crosses it.
    Re-measured 2026-10-19 again after the hideout requirement set's state
    machine landed (module/hideout_requirement_state.h, one new header):
    198 / 188 files, 447,716 / 447,398 tokens. The band still holds.
    Re-measured 2026-10-19 again after the Appearance card landed
    (module/impl/AppearanceModule.cpp and .h, two new files):
    200 / 190 files, 448,301 / 447,983 tokens. The band still holds, with
    1,699 tokens of headroom. Both new files clear the 50-token window on
    their own, which is why the comparable count moved with the file count.
    Re-measured 2026-10-20 after the three new modules landed
    (module/impl/{AntiAfk,GameBackground,HideoutGym}Module.cpp and .h, plus
    config/PublishedCheckboxValue.cpp and .h -- eight new files, all of them
    clearing the 50-token window on their own):
    208 / 198 files, 452,682 / 452,364 tokens. The band still holds, with
    8,008 tokens of headroom.
    Re-measured 2026-10-20 again: 209 / 199 files, 453,700 / 453,382 tokens.
    One more first-party file, and the band still holds.
    Re-measured 2026-10-20 again, after the Locked Doors card landed
    (module/locked_doors.h, one new header, and the shared world-position
    reader it needed moved into unity.h):
    210 / 200 files, 454,369 / 454,051 tokens. The band still holds, with
    6,319 tokens of headroom.
    Re-measured 2026-10-20 again, after the item price table landed
    (module/price_table.h and module/price_json.h, two new headers, plus one
    first-party file from another workstream that was on the branch):
    213 / 203 files, 464,281 / 463,963 tokens. The band had to be widened --
    464,281 is over the old 460,690 ceiling -- and it was widened to
    475,000 rather than tightened, for the reason the comment above gives: a
    band that fires on ordinary work is a band nobody reads.
    Re-measured 2026-10-21 on the MERGED tree -- upstream's accessibility card
    plus the quest label dedupe, both of which land a first-party header:
    218 / 207 files, 475,556 / 475,191 tokens. The TOTAL sat 556 tokens over
    the 475,000 ceiling, so the bands widened once more to 490,000 rather than
    tightened, for the reason the comment above gives.
    Re-measured 2026-10-22: 219 / 208 files, 485,433 / 485,068 tokens. The
    +1 file is module/hideout_gate_label.h (the hideout card's gate-naming
    decision, split out so it can be compiled and asked the questions). The
    +9,877 tokens are NOT all that: the new header is 620, the call site and
    the card's draw are 357 and 21, so 8,879 of the rise is other workstreams'
    commits that landed on the branch since the 2026-10-21 measurement. The
    TOTAL is now 4,567 tokens under the 490,000 ceiling, so the band widened
    once more to 500,000 rather than tightened, for the reason the comment
    above gives.
    Re-measured 2026-10-22 again, after the quest TARGET table landed
    (module/quest_targets.h and the generated module/quest_targets_data.h,
    two new first-party files): 221 / 210 files, 517,875 / 517,510 tokens.
    The +2 files are the table and its lookup; the +32,442 tokens are almost
    all the GENERATED data (31,782 of them in quest_targets_data.h -- the
    4,611 item id literals and the 10,192 index entries), which is data
    rather than prose. The band had to be widened: 517,875 is over the old
    500,000 ceiling, and it was widened to 540,000 rather than tightened,
    for the reason the comment above gives.
    Re-measured 2026-10-22 again, after the SIDEQUEST PICKER landed
    (config/SidequestSelectValue.{h,cpp}, two new first-party files):
    223 / 212 files, 519,560 / 519,195 tokens. The +2 files are the picker;
    the +1,685 tokens are its own code plus the filter-7 case in the shared
    predicate. The band still holds.
    Re-measured 2026-10-22 again, after the SHARED sidequest selection landed
    (module/sidequest_selection.h, one new first-party file):
    224 / 213 files, 519,890 / 519,525 tokens. The new header is 313 tokens
    and the rest is the ESP's axis in the shared loot predicate. The band
    still holds.
    Re-measured 2026-10-22 again, after the hideout AREA STATUS decision was
    split out (module/hideout_area_status.h, one new first-party file):
    225 / 214 files, 520,361 / 519,996 tokens. The new header is 171 tokens
    and the rest is the in-progress filter in the requirement set, the plan
    and the card. The band still holds.
    """
    files, _ = dup_scan.iter_sources([REPO / r for r in dup_scan.DEFAULT_ROOTS])
    # Accessibility adds one header below the 50-token window; the quest label
    # dedupe adds another above it. Measured 2026-10-21 on the MERGED tree:
    # 218 files, 207 comparable, 475556 / 475191 tokens. Re-measured
    # 2026-10-22: 219 files, 208 comparable, 485433 / 485068 tokens. Re-measured
    # 2026-10-22 again after the quest target table: 221 files, 210 comparable,
    # 517875 / 517510 tokens. Re-measured again after the sidequest picker:
    # 223 files, 212 comparable, 519560 / 519195 tokens. Re-measured again
    # after the shared selection: 224 files, 213 comparable, 519890 / 519525.
    # Re-measured again after the area status header: 225 files, 214
    # comparable, 520361 / 519996.
    #
    # Re-measured 2026-10-30, on a tree whose only change from this side is the
    # item db's short-name work: 228 files, 217 comparable, 504936 / 504571
    # tokens. The +2 files are other workstreams' headers that landed since
    # (gui/menu/navigation_layout.h and module/impl/target_registry.h), and the
    # ~15,000 tokens the total LOST are the menu-navigation simplification --
    # this figure moves on any commit, which is why it is asserted rather than
    # described. Both bands still hold with room.
    #
    # Re-measured 2026-10-30 again, after module/hotkey_input.h landed (the
    # hotkey-gate card: one new first-party header, 113 tokens): 229 files,
    # 218 comparable, 509940 / 509575 tokens. The +1 file, and 113 of the
    # tokens, are that header. The other ~4,900 tokens are NOT this card's --
    # the tree moved under the 504,936 above -- and saying so is the point:
    # a figure re-derived today is the only one that can attribute its delta.
    #
    # Re-measured 2026-10-30 once more, after module/big_map_markers.h landed
    # (the big-map legend card): 230 files, 219 comparable, 512395 / 512030
    # tokens. +1 file, and 599 of the +2,455 tokens, are the new header; the
    # other ~1,850 are this card's own edits to MapModule.cpp and
    # EspModule.cpp (the legend, the rings, the hover and the shared hit test).
    # Every token of the delta is attributable this time, which is why it is
    # written down.
    #
    # Re-measured 2026-10-31, on the tree after the place-objective card and the
    # spawner's dev-item filter landed: 232 files, 221 comparable, 522726 /
    # 522361 tokens. The +2 files are one header each -- module/quest_place_spots.h
    # (413 tokens, the place-marker spot model) and module/dev_items.h (508, the
    # developer-item taxonomy) -- and both clear the 50-token window on their
    # own, which is why the comparable count moved with the file count. The
    # remaining ~9,400 tokens are the two cards' edits plus the hideout
    # simplification in flight on the shared branch; only the two headers are
    # attributable to a named change, so only those are claimed.
    # Re-measured 2026-10-31 again, after the colour-scheme table landed
    # (module/color_schemes.h, one new header, 1,571 tokens -- the three
    # per-role palettes and the accessibility note): 233 files, 222
    # comparable, 524710 / 524345 tokens. The +1 file is the table; the rest
    # of the ~2,000-token rise is the header plus this card's edits to
    # EspModule.cpp, ChamsModule.cpp, AppearanceModule.cpp and
    # ColorpickerValue. Every term is attributable this time.
    # Re-measured 2026-10-31 once more, after the palette naming pass and the
    # fourth (high contrast) scheme: 233 files, 222 comparable, 527606 /
    # 527241 tokens. The file count is unchanged -- the scheme is another block
    # in module/color_schemes.h, which grew 1571 -> 2000 tokens. Those +429 are
    # attributable to the fourth table and the renamed scheme headers; the
    # remaining ~2,470 belong to other workstreams' uncommitted edits on the
    # shared tree and are not claimed here.
    # Re-measured 2026-10-31 once more, after the label-coverage pass (the
    # grenade, tripwire, keypanel, price-ladder and radar-corpse colours joined
    # the table): 233 files, 222 comparable, 529233 / 528868 tokens. Neither
    # count moved -- no new first-party file. Of the +1,627 tokens, 684 are
    # module/color_schemes.h growing 2000 -> 2684 (14 roles x four schemes plus
    # the note on price ladders); the remaining ~940 are this card's edits to
    # EspModule.cpp/.h, AppearanceModule.cpp and MinimapModule.cpp.
    #
    # Re-measured 2026-11-01, after the cutscene-theater card split the bank
    # layout into module/cutscene_api.h and added CutsceneTheaterModule.{h,cpp}:
    # 236 files, 225 comparable, 532114 / 531749 tokens. The +3 files and +3
    # comparable are exactly those three (1660, 235 and 1919 tokens); the total
    # rose only 2,881 because Icebreaker's helpers became delegations to the
    # shared header, so part of the new header's cost was already on the tree.
    #
    # Re-measured 2026-11-01, after the counted-button card added
    # config/CountedActionRowValue.{h,cpp}: 238 files, 227 comparable,
    # 532303 / 531938 tokens. The +2 files and +2 comparable are exactly those
    # two (84 and 112 tokens), and the +189 total is their 196 less the 7 the
    # ActionRowValue edits removed. Every term is attributable this time.
    #
    # Re-measured 2026-11-01 once more, while the item-contents card's files were
    # on the shared tree: 240 files, 229 comparable, 536029 / 535664 tokens. The
    # +2 files and +2 comparable are module/item_contents.h and
    # module/item_presets.h, neither of them this session's; the +3,726 tokens
    # are those two plus that card's ItemModule/eft_api edits. Attributed
    # because a count nobody measured is an assertion, and this one is not mine.
    #
    # Re-measured 2026-11-01, after module/final_ending_map.h landed (the probe
    # that logs which Terminal ending each quest chain earns): 241 files, 230
    # comparable, 536854 / 536489 tokens. The +1 file and +1 comparable are the
    # header, 804 tokens, which clears the 50-token window on its own; the other
    # +132 tokens are its two call sites in module/common_hooks.cpp (the probe
    # and the raid-over reset). Every term is attributable this time.
    #
    # Re-measured later the same day, when that probe's capture was shared with
    # the Cutscene Theater card (the header resolves each cutscene id against the
    # raid's own bank and publishes mutex-guarded rows): 241 / 230 files,
    # 537556 / 537191 tokens. The +702 is entirely those two edits -- the header
    # and module/impl/CutsceneTheaterModule.cpp -- and lands in the comparable
    # half because both were already over the window.
    #
    # Re-measured 2026-11-03, after the auto_pve harness card wired
    # test_auto_pve.cpp into both runners: module/auto_pve_policy.h is the one
    # new first-party file (188 tokens), which is exactly the +1 in both counts.
    # The token total moved far more than 188 because the same day's
    # housekeeping commits removed ~230k tokens (Workstream_status_2026-09-24.md,
    # the CHANGELOG trim, the one-shot scripts) while other workstreams' edits
    # since the 2026-11-01 measurement landed on the shared tree: 242 / 231
    # files, 543460 / 543095 tokens. The ceiling widened 540k -> 560k, per the
    # widen-don't-tighten rule recorded above. Re-measured again the same day,
    # after the dead-zone removal and the four call-through guards landed: 242 /
    # 231 files, 543373 / 543008 tokens -- the delta is the removed zones net the
    # new guard comments.
    #
    # Re-measured 2026-11-04, after module/scene_search.h landed (the shared
    # FindObjectsOfType cache) and the ESP, chams, locked-doors and unlock-button
    # walks moved onto it: 243 files, 232 comparable, 545994 / 545629 tokens.
    # The +1 in both counts is scene_search.h, 469 tokens, which clears the
    # window on its own. Of the remaining ~2,150, this card's share is the call
    # sites in EspModule.cpp, ChamsModule.cpp, DoorsModule.cpp, locked_doors.h,
    # WorldModule.cpp and ChamsModule.h; the rest is the cross-raid pointer-reset
    # work that occupied EspModule.cpp/.h and ChamsModule.cpp at the same time.
    #
    # Re-measured 2026-11-05, after the Player Actions card landed
    # (module/fast_actions.h plus module/impl/PlayerActionsModule.{h,cpp}, the
    # five-multiplier hands-speed feature): 246 files, 235 comparable,
    # 552916 / 552551 tokens. All three additions clear the 50-token window on
    # their own (157 / 1337 / 407 tokens), so both counts move by the full +3.
    # The ~6,922-token rise is almost entirely the module header, which carries
    # the hook bodies and their evidence comments; the band still holds with
    # ~7k of headroom.
    #
    # Re-measured later the same day, after the Seasonal Perks card landed
    # (module/impl/SeasonalPerksModule.{h,cpp}; the note it also added is outside
    # DEFAULT_ROOTS): 248 files, 237 comparable, 560780 / 560415 tokens. Both
    # new files clear the window (241 / 3526 tokens), so both counts move by the
    # full +2, and the card's own share is 3,767 tokens. The rest of the +7,864
    # is other workstreams landing on the shared branch in the same window.
    # That crosses the old 560k ceiling by 780, so the band is widened to 575k
    # rather than tightened around this measurement.
    #
    # Re-measured 2026-11-08, when the menu window became a fixed full-screen
    # surface: 247 files, 236 comparable, 561218 / 560853 tokens. The -1 file
    # and -1 comparable are gui/menu/menu_window_state.h, the saved-size store
    # that a fixed window has nothing to restore into. The +438 tokens are
    # menu.cpp and menu.h: the old grip strokes went, and the comment that
    # explains why the two handles are disabled and where the right margin came
    # from arrived. Fully attributable; the band still holds.
    # Measured 2026-11-10: camera extraction gives 248/237 files, 562898/562533 tokens.
    # Re-measured 2026-11-10 after the shared-helper extraction (module/eft_memory.h,
    # the addressability probe / region memo moved out of eft_api.h): 251/240 files,
    # 565994/565629 tokens. This session's share is +1/+1 -- eft_memory.h, 1151 tokens,
    # which clears the window on its own (the move itself is token-neutral: the region
    # left eft_api.h verbatim). The other +2/+2 are asset_pool_state.h (212) and
    # drop_collision_probe.h (1796), two untracked headers from other workstreams on
    # the shared branch -- the documented failure mode of this count. Band still holds
    # with ~9k of headroom.
    #
    # Re-measured 2026-11-11, after the exfil/transit landing split landed
    # (module/teleport_area.h, the pure rectangle math, and
    # module/teleport_area_game.h, the collider/navmesh glue): 254/239 files,
    # 567063/566552 tokens. This session's share is +2 files, both clearing the
    # 50-token window on their own -- teleport_area.h (308) and
    # teleport_area_game.h (785). The other +1 file is module/loot_physics.h
    # (106), another workstream's committed header (2026-11-11); the comparable
    # count and remaining token delta also move with other workstreams' in-flight
    # edits on the shared branch -- the documented failure mode of this count.
    # Bands still hold.
    # Re-measured 2026-11-12, after the hideout walk's addressability memo became
    # region-keyed: module/hideout_probe_index.h (324 tokens) is the one new
    # first-party file, and it clears the 50-token window on its own, which is why
    # BOTH counts move by exactly +1: 255 / 240 files, 568017 / 567506 tokens. The
    # rest of the delta since the 2026-11-11 measurement is other workstreams on the
    # shared branch -- the documented failure mode of this count. Bands still hold.
    #
    # Re-measured 2026-11-12 again, after the honeypot diagnostic's ground-below and
    # player-LOS probes were REPLACED by the playable-bounds point test
    # (module/playable_bounds.h, 894 tokens, the one new first-party file, clearing
    # the 50-token window on its own): 256 / 241 files, 568613 / 568102 tokens.
    # Fully attributable, both halves. The 255 figure above was recorded at
    # 4d11ae104 (10:51); the four commits between it and HEAD added exactly +480
    # first-party tokens, all of them the honeypot probes themselves
    # (WorldModule.cpp +314, WorldModule.h +93, EspModule.cpp +63, EspModule.h +10).
    # This change removes those probes and adds the replacement, netting +116:
    # playable_bounds.h +894, WorldModule.cpp -671, WorldModule.h -123,
    # EspModule.cpp +16, EspModule.h +0. 568017 + 480 + 116 = 568613. Bands hold.
    #
    # Re-measured 2026-11-13, after the bounds oracle was corrected: BorderZones
    # measured NULL on Labs, so playable_bounds.h now reads
    # GlobalColliderBoundsZone's BoxCollider AABB and adds an inside-geometry
    # probe (OverlapSphere + ClosestPoint identity). No new first-party file, so
    # both counts hold at 256 / 241; tokens 569574 / 569063. Fully attributable
    # again: the three commits between 5e54a4858 and HEAD added +306 first-party
    # tokens, none of them this workstream (ItemModule.h +157, ItemModule.cpp +82
    # for the quest-item discard, SeasonalPerksModule.cpp +67), and this revision
    # adds +655 (playable_bounds.h +645, EspModule.cpp +10).
    # 568613 + 306 + 655 = 569574. Bands hold.
    #
    # Re-measured 2026-11-14, after the rigged Labs LEDX spawn became a named
    # refusal (module/honeypot_spawns.h, 186 tokens, the one new first-party
    # file, clearing the 50-token window on its own): 257 / 242 files,
    # 570055 / 569544 tokens. Fully attributable, both halves: the header's 186
    # plus 295 across the four files that ask it (EspModule.cpp +63,
    # EspModule.h +5, WorldModule.cpp +215, WorldModule.h +12).
    # 569574 + 186 + 295 = 570055. Bands hold, with 4,945 tokens of headroom.
    #
    # Re-measured 2026-11-25, after the two-stage bootstrap landed:
    # module/be_stage.{h,cpp} (the merged BattlEye-neutralization stage) adds two
    # first-party files, of which be_stage.cpp is comparable (over the 50-token
    # window) and be_stage.h is not. 259 / 243 files; tokens still inside the band.
    #
    # Re-measured 2026-11-26, after the Unity 6 migration landed: the new
    # il2cpp/abi_static_asserts.h (compile-time layout pins) adds one first-party
    # file, and it clears the 50-token window (it is "comparable"). 260 / 244
    # files; token total unchanged.
    #
    # Re-measured 2026-11-27, after util/klass_clobber.h (the hardware write-watchpoint
    # diagnostic) landed: one more first-party file, and it clears the window.
    # 261 / 245 files; token total unchanged.
    #
    # Re-measured 2026-12-02: 270 / 252 files, 599,749 / 599,113 tokens. The +9
    # files and +8 comparable are other workstreams' headers that landed since
    # 2026-11-27; the token total rose from ~568k to 599,749, which sits 251
    # tokens under the old 600,000 ceiling -- so the band widens to 650,000
    # rather than tightening, per the widen-don't-tighten rule this history
    # already states. The file count is asserted exactly; the token band is the
    # documented scale.
    # Re-measured 2026-12-03 after the game-enum consolidation landed
    # (module/game_enums.h, the single procured-enum header): +1 file and +1
    # comparable -- the header is 250+ tokens, so both counts move by exactly
    # one. The enums it took over were deleted from their former homes, so the
    # token total is nearly unchanged.
    # Re-measured 2026-12-03 after module/motion_nan_guard.h landed (the
    # DirectApplyMotion NaN guard, one new first-party header that clears the
    # 50-token window on its own): +1 file and +1 comparable.
    # Re-measured 2026-12-03 after module/game_structs.h landed (the consolidated
    # managed-field-offset header, 134 tokens, clearing the 50-token window on its
    # own): +1 file and +1 comparable. The measured file count is 275, one above
    # the 273 this assertion last pinned -- a first-party file from another
    # workstream landed on the shared branch in the same window (the documented
    # failure mode of this exact count) -- so both exact assertions are re-derived
    # rather than carried.
    # Re-measured 2026-12-03 after module/spt_cutscene_matchmaker_patches.h landed
    # (the four ported SPT cutscene/matchmaker UI patches, ~250 tokens, clearing
    # the 50-token window on its own): +1 file and +1 comparable -- 277 / 259,
    # 612,359 / 611,723 tokens, still inside the 428k-650k band.
    # Re-measured 2026-12-03 after the SPT timeline bank/rig patches landed
    # (module/spt_timeline_patches.h) alongside two other SPT cutscene ports on
    # the shared branch (spt_cutscene_action_patches.h, spt_final_mission_director.h):
    # +3 files and +3 comparable -- 280 / 262, 619,290 / 618,654 tokens, still
    # inside the 428k-650k band.
    # Re-measured 2026-12-05 after module/constants.h landed (the consolidated
    # human-tuned magic numbers header): +1 file and +1 comparable -- 283 / 265,
    # 621,850 / 621,214 tokens, still inside the 428k-650k band.
    # Re-measured 2026-12-06 after the Weather and Bot Behavior cards landed
    # (module/impl/WeatherModule.{h,cpp} and module/impl/BotBehaviorModule.{h,cpp},
    # four new first-party files, all clearing the 50-token window): 290 / 272,
    # 635,807 / 635,171 tokens, still inside the 428k-650k band.
    # Re-measured 2026-12-16 after the SPT-bugfixes work landed (three new spt_*
    # port headers, spt_bugfixes.h and SptBugfixesModule.{h,cpp}): +6 files and
    # +6 comparable -- 304 / 286, 677,280 / 676,627 tokens.
    # Re-measured 2026-12-16 after spt_electrical_cabinet_patch.h landed: +1 file
    # and +1 comparable -- 305 / 287, 677,856 / 677,203 tokens.
    # Re-measured 2026-12-16 after il2cpp/gc_stats.h landed (the GC write-barrier
    # patch): +1 file and +1 comparable -- 306 / 288, 678,343 comparable tokens.
    # Re-measured 2026-12-17 after module/hasparent_probe.h landed (the syscall-free
    # HasParentUnsafe validity probe): 307 / 289 files, 680,812 / 680,159 tokens.
    # The +1 file and +1 comparable are hasparent_probe.h (154 tokens); the token
    # delta is the proactive guard/listener and crash-probe additions on the branch.
    # Re-measured 2026-12-17 after util/klass_watch_policy.h landed (the pure
    # klass-clobber retirement policy): 308 / 290 files, 682,178 comparable tokens.
    # Re-measured 2026-12-17 after module/main_thread_dispatch.h landed (the
    # Unity-main-thread walk queue): 309 / 291 files, 685,112 / 684,459 tokens.
    # Re-measured 2026-12-17 after module/cutscene_theater_policy.h landed (the
    # auto-intro trigger-bound predicate, below the 50-token window):
    # 310 / 291 files, 685,448 / 684,766 tokens.
    assert len(files) == 310, f"first-party file count moved: {len(files)} (measured 310)"
    counts = [len(dup_scan.tokenize(f.read_text(errors="replace"))) for f in files]
    # WIDENED A FOURTH TIME, 2026-10-16, by 8,000 -- to 428k-440k from
    # 420k-432k. The band has now been crossed four times, each almost
    # immediately, and the previous comment's own diagnosis ("to the nearest 1k
    # above a measurement it would sit 392 tokens above the tree -- one more edit
    # from firing again") is what happened: two files
    # (module/game_log_mirror.h and its _hooks.h) took the total to 432,192 and
    # over the old ceiling.
    #
    # Widening rather than tightening, deliberately. A 2,000-token band around a
    # 430k tree fires on ordinary work, and the cost of that is not the red test
    # -- it is that the figure stops being read at all, because everyone learns it
    # needs bumping. 12,000 wide still catches a real step change (a subsystem
    # arriving or leaving) and will not fire on a new header.
    #
    # Measured 2026-10-16: 432,192 tokens over 193 files; 431,874 across the 183
    # large enough to compare at the default 50-token window. Both are checked
    # because docs/WORKFLOW.md quotes the comparable one and the file count is what
    # the skip lists produce. The two first-party additions are the game's-log
    # mirror pair; the harness case that covers them is outside DEFAULT_ROOTS, so
    # it adds no tokens here.
    #
    # Re-measured 2026-10-18: 440,122 tokens over 194 files; 439,804 across the 184
    # comparable. The ceiling was crossed by 122 tokens, which is worth recording
    # because most of the growth is NOT the change that happened to be in flight:
    # crash_probe.h grew 12,129 -> 12,290 tokens, or 161, for the ready-protocol and
    # origin-rule fixes. The other ~3,650 is other workstreams landing on the shared
    # branch since the 2026-10-16 measurement. That is the failure mode this band
    # cannot avoid -- it fires on someone else's commit -- and the only honest
    # response is to widen it and say whose work it was, not to tighten it around
    # this session's number and leave the next one to trip it again.
    #
    # Re-measured 2026-10-19: 447,072 tokens over 197 files; 446,754 across the
    # 187 comparable. Still inside the 428k-450k band, so it did not have to be
    # widened -- but the headroom is 2,928 tokens, and the next header of any
    # size crosses it.
    #
    # Re-measured 2026-10-19 again, after the hideout requirement set's state
    # machine landed (module/hideout_requirement_state.h, one new header):
    # 198 / 188 files, 447,716 / 447,398 tokens. The band still holds -- the
    # headroom is now 2,284 tokens -- and the new header clears the 50-token
    # window on its own, which is why the comparable count moved with the file
    # count.
    #
    # Re-measured 2026-10-20 after the handbook category work landed
    # (config/HandbookCategorySelectValue.{h,cpp}, two new first-party files):
    # 215 / 205 files, 467,999 / 467,681 tokens.
    # The +2 files and the token rise are BOTH the handbook table: the config
    # class, the probe that builds the table, and the three places that read it.
    # The band still holds and the headroom is 7,001 tokens.
    #
    # Re-measured 2026-11-22, after the Quest chapter "reset open tasks" action
    # landed: 257 / 242 files, 575,117 / 574,606 tokens. The ceiling was crossed
    # by 117, and the arithmetic says this change is what crossed it, not what
    # filled the band: QuestModule.cpp +725 tokens and QuestModule.h +14 are
    # this session's (net +739 for the extracted revert helper, the reset block
    # and its comments against the deleted duplicate), so the tree was at
    # 574,378 -- 622 under the old ceiling -- before the edit. Everything
    # between 2026-10-20 and that point is other workstreams on the shared
    # branch. Widened to 585,000 rather than to the nearest thousand, per the
    # rule this band's history already states: the cost of a red test is that
    # the figure stops being read.
    # Widened again 2026-11-25 to 600,000: the Unity 6 migration's additions
    # (exports.h lazy-table wrappers, il2cpp_offsets.h generation gate, the merged
    # be_stage bootstrap) crossed the 585,000 ceiling by 140 tokens.
    # Widened 2026-12-15 to 690,000: measured 673,649 tokens (673,013 across the
    # comparable files) after a week of shared-branch landings since the
    # 2026-12-08 reading -- the 49322 donation merge into game_structs.h, the
    # hands accessor, the RS visor route and the crash-probe widening between
    # them. No single commit is the crossing; that is this band's known
    # failure mode, and the remedy is the widening, per the note above.
    assert 428_000 < sum(counts) < 690_000, f"token count moved to {sum(counts):,}"
    comparable = [c for c in counts if c >= dup_scan.DEFAULT_WINDOW]
    assert len(comparable) == 291, f"comparable-file count moved to {len(comparable)}"
    assert 428_000 < sum(comparable) < 690_000, f"comparable token count moved to {sum(comparable):,}"


if __name__ == "__main__":  # pragma: no cover
    sys.exit(pytest.main([__file__, "-v"]))
