"""tools/audit_debug_format.py -- the guard-defeat checker must actually check.

Every case here has a negative control beside it, because the failure mode of
this tool is not crashing: it is reporting a clean bill of health because it
lexed nothing, or missing a call because its paren matcher lost the closing
bracket to an apostrophe in a comment. Both of those happened while it was being
written, which is why they are cases rather than prose.

The shape being hunted:

    logger::debug(std::format("x={}", x))     <- formats eagerly, always
    logger::debug("x=" + std::to_string(x))   <- same, by concatenation
    logger::debug(std::format("x={}"))        <- and 1 placeholder, 0 arguments

The shapes that must stay clean are just as important: `debug("x={}", x)` is the
fix, a bare literal is fine, a pre-built string is fine, and a call inside a
comment is not a call at all.
"""

import subprocess
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import audit_debug_format as A  # noqa: E402

REPO = Path(__file__).resolve().parents[2]
TOOL = REPO / "tools" / "audit_debug_format.py"


def kinds(src):
    return [s["kind"] for s in A.scan_source(src)]


# ---------------------------------------------------------------------------
# The classifier: one control per finding kind, and one for each clean shape
# ---------------------------------------------------------------------------


def test_eager_format_is_flagged():
    assert kinds('void f(){ logger::debug(std::format("x={}", x)); }') == ["eager-format"]


def test_eager_concat_is_flagged():
    assert kinds('void f(){ logger::debug("x=" + std::to_string(x)); }') == ["eager-concat"]


def test_string_variable_concat_is_flagged():
    """`text + "..."` does not start with a literal, so a checker that only
    greps for a quote followed by a plus cannot see it."""
    assert kinds('void f(){ logger::debug(text + " (base-relative)"); }') == ["eager-concat"]


def test_placeholder_mismatch_is_flagged():
    assert kinds('void f(){ logger::debug("x={} y={}", x); }') == ["mismatch"]


def test_too_many_arguments_is_flagged():
    """Too MANY arguments is the other half, and it is the half that compiles as
    a call and only throws when the line is finally reached."""
    assert kinds('void f(){ logger::debug("x={}", a, b); }') == ["mismatch"]


def test_converted_site_is_clean():
    assert kinds('void f(){ logger::debug("x={} y={}", a, b); }') == ["formatted"]


def test_bare_literal_is_clean():
    assert kinds('void f(){ logger::debug("ready"); }') == ["literal"]


def test_prebuilt_string_is_clean():
    assert kinds('void f(){ logger::debug(msg); }') == ["prebuilt"]


def test_spliced_literal_counts_across_the_join():
    """A long message is broken with `"a" "b"` by the formatter. Counting `{`
    per string, or stopping at the first `"`, both mis-count this."""
    src = 'void f(){ logger::debug("one={} " "two={}", a, b); }'
    assert kinds(src) == ["formatted"]


def test_escaped_braces_are_not_placeholders():
    assert kinds('void f(){ logger::debug("a {{b}} c={}", x); }') == ["formatted"]


def test_a_call_in_a_block_comment_is_not_a_call():
    """ItemModule.h carries ~20 lines of commented-out `logger::debug("  " + ...)`
    sites. Masking only `//` would report them as live findings on a file nobody
    is going to change."""
    assert kinds('/*\n logger::debug("  " + x);\n*/\nint y;') == []


def test_runtime_format_string_is_flagged():
    """The format string must be a constant expression, so `debug(fmt, x)` with a
    variable fmt binds to neither overload. Nothing in the tree does this; the
    case exists so that the one time it appears, it is a finding and not a build
    break on the Windows machine."""
    assert kinds('void f(){ logger::debug(fmt, x); }') == ["runtime-fmt"]


def test_orphaned_continuation_is_flagged():
    """The shape a half-finished rewrite leaves: the statement closed, the tail
    dangling. It reports as "extraneous ')' before ';'" in every TU that includes
    the file, which names nothing about the cause."""
    assert kinds('x = 1;\n    + y;\n') == ["orphaned"]


def test_a_legal_continuation_is_not_an_orphan():
    """`x = a` newline `+ b;` is legal C++ -- the previous significant character
    is the operand. Flagging this would make the check useless on the tree."""
    assert kinds('const int x = a\n    + b;\n') == []


def test_raw_enum_constant_argument_is_flagged():
    """std::to_string(kA) compiles; std::format("{}", kA) does not. Measured
    2026-11-02: this broke ten translation units."""
    src = 'enum EExit : int { kSurvived = 0, kKilled = 1 };\n' \
          'void f(){ logger::debug("v={}", kSurvived); }'
    assert kinds(src) == ["enum-arg"]


def test_the_same_constant_cast_to_int_is_clean():
    src = 'enum EExit : int { kSurvived = 0 };\n' \
          'void f(){ logger::debug("v={}", static_cast<int>(kSurvived)); }'
    assert kinds(src) == ["formatted"]


def test_an_unparsable_site_is_reported_not_dropped():
    """A paren matcher that loses a call reports a LOWER site count with no
    indication anything was missing. Dropping is the failure mode; `unparsed` is
    a finding so the exit code says so."""
    assert kinds('void f(){ logger::debug("x=" + y; }') == ["unparsed"]


def test_a_call_in_a_comment_is_not_a_call():
    """AGENTS.md: a checker that can pass on a comment is not a checker. The
    reverse also holds -- one that finds calls in comments reports phantoms."""
    assert kinds('// logger::debug(std::format("x={}", x))\nint y;') == []


def test_apostrophe_in_a_comment_does_not_swallow_the_call():
    """The regression this tool shipped with: `'` in a `//` comment opened an
    unterminated char literal, so match_paren ran past the real `)` and the
    whole site disappeared. Reported as a classification, not an absence, so a
    future parser change cannot quietly reintroduce it."""
    src = ('void f(){\n'
           '    logger::debug(std::format("hit={}", c.hit_on));  // the collider\'s name\n'
           '}\n')
    assert kinds(src) == ["eager-format"]


def test_digit_separator_is_not_a_char_literal():
    src = 'void f(){ logger::debug(std::format("n={}", 1\'000\'000)); }'
    assert kinds(src) == ["eager-format"]


# ---------------------------------------------------------------------------
# The CLI: exit codes carry meaning
# ---------------------------------------------------------------------------

# ROOT is derived from the tool's own location, so a fixture tree is reached by
# overriding it rather than by adding a positional argument the CLI does not
# have. Kept as one helper so the three cases below cannot drift apart.
RUNNER = (
    "import sys; sys.path.insert(0, %r); "
    "import audit_debug_format as A; A.ROOT = %r; "
    "sys.argv = ['audit_debug_format.py']; sys.exit(A.main())"
)


def cli(root):
    return subprocess.run(
        [sys.executable, "-c", RUNNER % (str(REPO / "tools"), str(root))],
        capture_output=True, text=True)


def test_exit_2_when_nothing_was_checked(tmp_path):
    """A scan that walked no call sites is not evidence of anything. Same rule
    as audit_config_pointers.py and dup_scan.py."""
    (tmp_path / "TarkovAddons").mkdir()
    done = cli(tmp_path)
    assert done.returncode == 2, done.stdout + done.stderr
    assert "checked nothing" in done.stderr


def test_exit_1_on_a_finding(tmp_path):
    (tmp_path / "TarkovAddons").mkdir()
    (tmp_path / "TarkovAddons" / "x.h").write_text(
        'void f(){ logger::debug(std::format("x={}", x)); }\n', encoding="utf-8")
    done = cli(tmp_path)
    assert done.returncode == 1, done.stdout + done.stderr
    assert "eager-format" in done.stdout


@pytest.mark.slow
def test_the_real_tree_is_clean():
    """The whole-tree run. The site count is asserted as a FLOOR rather than an
    exact number: it moves with every logger::debug added, and a test pinning it
    would fail on an unrelated commit and be deleted as noise."""
    done = subprocess.run([sys.executable, str(TOOL)], capture_output=True, text=True)
    assert done.returncode == 0, done.stdout + done.stderr
    examined = int(done.stdout.split("call sites examined:")[1].split()[0])
    assert examined > 100, f"only {examined} sites parsed -- the scan is broken"

