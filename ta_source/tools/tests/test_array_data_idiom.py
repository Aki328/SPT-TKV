"""The Il2CppArray `data` member is an ADDRESS, never a pointer value.

Why this file exists. The 2026-10-19 23:07 crash, pid 12364, and it is a one
character bug that broke an invariant this repo documents in capitals.

TarkovAddons/il2cpp/libil2cpp/il2cpp-object-internals.h adds a trailing
`void* data;` to Il2CppArray -- a ZERO-REAL-SIZE member -- so that ~70 call sites
can write `&array->data` and mean "the address of element 0". Its comment says:

    1. Every use takes its ADDRESS (&arr->data). Nothing ever reads or writes
       through it, so no value stored there is ever consulted -- only the fact
       that the member sits immediately after the real header, which is exactly
       where IL2CPP stores the elements.

That is a promise about the whole tree, and one call site broke it.
TarkovAddons/module/ballistics_game.h read the member's VALUE as a pointer:

    const auto* base = reinterpret_cast<const float*>(array->data);

The value stored there is the game's own first eight bytes of element data.
Used as a base pointer, the whole drag table's base address became eight bytes of
game data reinterpreted as an address. The disassembly of the crash:

    0000000180180664: mov  rdx, qword ptr [rbx+20h]   ; rdx = array->data
    0000000180180690: mov  eax, dword ptr [rdx+rcx*8]  ; FAULT

and the faulting address was 0xFFFFFFFFFFFFFFFF -- the member held a GC poison
fill, and the read was at -1. Which is the "access at -1" the report was about.

THE TEST IS TREE-WIDE, not about the one site, because the promise in the header
is about the tree. A fix to the one call site leaves the promise unchecked, and
the next `->data` value-read is another process.

    tools/tests/test_zone_site_expansion.py is where the MSVC discovery helpers come
    from.
"""

import re
import subprocess
import tempfile
import unittest
from pathlib import Path

try:
    from tools.tests.test_zone_site_expansion import msvc_env, find_vcvars64, find_cl
except ImportError:  # pytest may put tools/tests on sys.path instead
    from test_zone_site_expansion import msvc_env, find_vcvars64, find_cl

ROOT = Path(__file__).resolve().parents[2]
ADDONS = ROOT / "TarkovAddons"
BALLISTICS = ADDONS / "module" / "ballistics_game.h"
TIMEOUT_S = 60

# The first-party roots. GameDump and external are excluded: GameDump is a vendored
# dump of the game's own sources, and external is third-party code we do not own.
FIRST_PARTY_ROOTS = ["module", "util", "il2cpp", "config", "gui"]

# `X->data` where X is NOT an Il2CppArray. Every one of these is a different
# member -- Il2CppType::data (a union of type descriptions) and friends -- and the
# member that follows is what says so.
NOT_AN_ARRAY = {"generic_class", "typeHandle", "type", "array", "etype", "class_inst"}

# A `->data` use, and the chain step that walks a receiver back one link.
DATA_USE = re.compile(r"->\s*data\b")
CHAIN_STEP = re.compile(r"(\w+)\s*->\s*$")
MEMBER_TAIL = re.compile(r"\.\s*(\w+)")

_BLOCK = re.compile(r"/\*.*?\*/", re.S)
_LINE = re.compile(r"//[^\n]*")


def strip_comments(src):
    return _LINE.sub("", _BLOCK.sub("", src))


def _takes_address(text, dash_pos):
    """Is the `->data` at `dash_pos` reached through an address-of?

    Walks the chain back to its ROOT and looks at the character in front of it.
    A chain can be arbitrarily long -- `&body_state->m_p_entries->data` -- and
    looking at only the immediate predecessor of `->data` gets `m_p_entries`
    rather than `body_state`, which is how the first version of this scanner
    reported seventy correct call sites as violations.

    `dash_pos` is the index of the '-' of the arrow that precedes `data`.
    """
    i = dash_pos
    while True:
        j = i - 1
        while j >= 0 and text[j] in " \t":
            j -= 1
        if j < 0:
            break
        e = j
        while j >= 0 and (text[j].isalnum() or text[j] == "_"):
            j -= 1
        if j == e:
            break                       # no identifier here: the chain ends
        ident_start = j + 1
        k = j
        while k >= 0 and text[k] in " \t":
            k -= 1
        if k >= 0 and text[k] == ">" and k >= 1 and text[k - 1] == "-":
            i = k - 1                   # this identifier was reached by an arrow
            continue
        if k >= 0 and text[k] == ".":
            i = k                       # a member access: keep walking back
            continue
        i = ident_start                # the chain root
        break
    j = i - 1
    while j >= 0 and text[j] in " \t":
        j -= 1
    return j >= 0 and text[j] == "&"


def first_party_files():
    for root in FIRST_PARTY_ROOTS:
        base = ADDONS / root
        if not base.is_dir():
            continue
        for p in sorted(base.rglob("*")):
            if p.suffix in (".h", ".cpp", ".hpp", ".inl"):
                yield p


def _is_value_read(raw, m):
    """Is this one `->data` use a read of the member's VALUE?

    The three exclusions, in one place so the tree scan and the scanner's own
    test cannot drift apart:
      * `->data()` is a call, and the Il2CppArray member is a data pointer, never
        a function -- std::vector::data() and the like.
      * `->data.generic_class` and friends are a different member entirely:
        Il2CppType::data is a union of type descriptions.
      * `&X->data` takes the ADDRESS, which is the idiom the member exists for.
    """
    if raw[m.end():m.end() + 1] == "(":
        return False
    tail = MEMBER_TAIL.match(raw, m.end())
    if tail and tail.group(1) in NOT_AN_ARRAY:
        return False
    return not _takes_address(raw, m.start())


def value_reads():
    """Every first-party `X->data` that reads the member's VALUE.

    Returns a list of (path, lineno, line). Comments are stripped first, so a
    comment describing the idiom cannot be reported as a use of it.
    """
    hits = []
    for p in first_party_files():
        try:
            text = p.read_text(encoding="utf-8-sig", errors="replace")
        except OSError:
            continue
        for n, raw in enumerate(strip_comments(text).splitlines(), 1):
            for m in DATA_USE.finditer(raw):
                if _is_value_read(raw, m):
                    hits.append((p.relative_to(ROOT), n, raw.strip()))
                break               # one report per line is enough
    return hits


class TestArrayDataIsNeverReadAsAValue(unittest.TestCase):
    def test_no_first_party_site_reads_the_data_member_as_a_value(self):
        """The tree-wide promise, checked.

        The header says no value stored there is ever consulted. That is a claim
        about every call site, so it is checked against every call site, and the
        failure names them: a report rather than a bare count, because the reader
        has to go and look at each one.
        """
        hits = value_reads()
        if hits:
            listed = "\n".join(f"    {p}:{n}: {line}" for p, n, line in hits)
            self.fail(
                "first-party code reads Il2CppArray::data as a VALUE. The member is "
                "a zero-real-size trailing member whose ADDRESS is element 0; its "
                "value is the game's first bytes of element data, and using it as a "
                "pointer is what faulted at 0xFFFFFFFFFFFFFFFF on 2026-10-19 "
                "(TarkovAddons.dll+0x180690, ballistics_game::g1_table). Use "
                "&array->data.\n"
                f"{listed}")

    def test_the_scan_itself_finds_the_known_bad_shape(self):
        """The scanner must be able to see a bad site at all.

        Without this, the tree-wide check could pass because the pattern never
        matches -- the checker-that-cannot-fail shape, and the one that matters
        most here, because a scanner that matches nothing looks exactly like a
        clean tree.
        """
        sample = ("const auto* base = reinterpret_cast<const float*>(array->data);\n"
                  "const auto* ok = reinterpret_cast<const float*>(&array->data);\n"
                  "const auto* chained = reinterpret_cast<const int*>(&body->m_p_entries->data);\n"
                  "const auto* member = reinterpret_cast<const int*>(&state.loot_array->data);\n"
                  "const auto* ty = tf->type->data.generic_class;\n"
                  "const auto* v = tile_src->data();\n")
        text = strip_comments(sample)
        found = list(DATA_USE.finditer(text))
        self.assertEqual(len(found), 6, f"the scanner sees {len(found)} uses, not 6")
        bad = [m for m in found if _is_value_read(text, m)]
        self.assertEqual(
            len(bad), 1,
            "the scanner does not separate value-reads from address-of uses and "
            "from the other two shapes of `->data`")
        self.assertTrue(
            text[:bad[0].start()].rstrip().endswith("array"),
            f"the one value-read is not the array->data line, so the scanner is "
            f"flagging the wrong thing: {text[:bad[0].start()][-60:]!r}")


class TestG1TableFix(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.src = strip_comments(BALLISTICS.read_text(encoding="utf-8-sig"))
        cls.raw = BALLISTICS.read_text(encoding="utf-8-sig")

    def test_the_data_member_is_taken_by_address(self):
        """The one-character fix, asserted on the SHAPE rather than the spelling.

        The site no longer spells `&array->data` at all: it goes through the
        shared accessor, which takes the address and does the checks. So the
        assertion is that the raw idiom is GONE from this file and the accessor
        is used instead -- which is the stronger claim, because it also covers
        the next call site somebody adds here.
        """
        self.assertNotRegex(
            self.src, r"&?\s*array->data",
            "g1_table still names the data member directly, so the one place in "
            "the tree that knows the idiom is not the shared accessor")
        self.assertIn(
            "il2cpp_array_elements<ballistics::drag_row>(array", self.src,
            "g1_table does not go through the shared accessor, so the element "
            "area is read without the array being validated")

    def test_the_element_type_is_the_row_and_the_count_is_in_rows(self):
        """The accessor's count is a count of ELEMENTS of T.

        So T has to be the array's element type, and the count has to be in
        those elements. Asking for FLOATS asked for 158 elements out of an
        array that holds 79 (capacity 128), and the accessor correctly refused
        it -- `if (element_count > length) return nullptr;`.

        That refusal is what the 2026-10-20 09:29 raid log said:

            ballistics: Shot.G1's element area is not readable -- the drop is
            NOT compensated

        so the whole trajectory solve was inert for that raid: no drag table,
        no drop compensation, and every shot landed low by the full drop.

        The row is two floats, so asking for `usable * 2` floats LOOKED right
        and was not: the array's elements are eight-byte structs, and the
        accessor counts elements, not floats. The element type is what
        carries the stride, so it is what the call has to name.
        """
        self.assertIn(
            "il2cpp_array_elements<ballistics::drag_row>(array, usable)", self.src,
            "the accessor is not called with the array's ELEMENT type and the "
            "row count, so the count is in the wrong unit and the accessor "
            "refuses the read")
        self.assertNotRegex(
            self.src, r"il2cpp_array_elements<\s*float\s*>",
            "the accessor is asked for FLOATS, so the count is in floats while "
            "the array holds eight-byte rows -- the accessor counts elements "
            "and refuses a count larger than the array")

    def test_the_first_row_at_mach_zero_is_accepted(self):
        """The game's own first row is at mach 0.0 EXACTLY, and it must be.

        EFT.Ballistics.Shot's static constructor builds that row by zeroing the
        register rather than loading a constant, and two independent extractors
        of the .cctor agree on the value: the first row is {mach 0.0, cd
        0.2629}.

        So a check that says `mach > 0` refuses the game's own table, which is
        the same failure as no table at all -- the drop is not compensated and
        every shot lands low. `mach >= 0` still rejects NaN, because every
        comparison with NaN is false.
        """
        self.assertRegex(
            self.src, r"mach\s*>=\s*0\.f",
            "the plausibility check requires a strictly positive mach, but the "
            "game's own first row is at mach 0.0 -- so the game's table is "
            "refused and the drop is never compensated")
        self.assertNotRegex(
            self.src, r"mach\s*>\s*0\.f\s*&&",
            "the plausibility check requires a strictly positive mach, but the "
            "game's own first row is at mach 0.0 -- so the game's table is "
            "refused and the drop is never compensated")

    def test_the_list_and_the_array_are_both_plausibility_checked(self):
        """A poison fill is not zero, so a null test is not a validity test.

        This is the same reasoning as the 2026-10-18 crash's fix in eft_api.h, and
        it is applied here because g1_table was written before that helper existed
        and still carries the older, weaker shape.
        """
        for what in ("list", "array"):
            self.assertRegex(
                self.src, rf"is_plausible_managed_pointer\(\s*{what}\b",
                f"the {what} is not plausibility-checked, so a GC poison fill on it "
                f"passes the null test and faults on the first dereference")

    def test_the_row_count_is_bounded_by_the_array_length(self):
        """The list's count and the array's length are two objects that can disagree.

        The array's max_length is the harder bound, and on a poisoned array it is
        itself poison -- which the min turns into an empty table rather than a wild
        read.

        Asserted on the CLAMP, not on the mention of max_length: a guard that only
        checks that the field is named passes while the bound does nothing, which is
        the checker-that-cannot-fail shape with a straight face.
        """
        self.assertIn("array->max_length", self.src,
                      "the array's own length is not read at all")
        self.assertRegex(
            self.src, r"usable\s*=\s*array_len|array_len\s*<\s*usable",
            "the array's length is read but never CLAMPS the row count, so a list "
            "and an array that disagree read past the end of the array")


class TestTheDifferenceIsLoadBearing(unittest.TestCase):
    """The compiled half: the one character decides whether the process dies.

    A stand-in Il2CppArray whose element area holds a GC poison fill, exactly as the
    crashed one did. The value form is used as a base pointer and faults; the
    address form reads the same bytes back as float VALUES and does not.

    The negative control is the value form, and it must FAULT -- a test asserting
    "the value form returns garbage" could not be written without faking the
    access, and faking the access is the one thing a crash cannot do.
    """

    HARNESS = r"""
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <windows.h>

// The stand-in. `data` sits where the real member sits, and the element area
// after it holds a GC poison fill: 0xFFFFFFFFFFFFFFFF, which is what the crashed
// array had at offset 0x20.
struct Il2CppObject { void* klass; void* monitor; };
struct Il2CppArray {
    Il2CppObject obj;
    void* bounds;
    uintptr_t max_length;
    void* data;              // <- the member, at the same offset as the real one
    // the element area follows, inline, exactly as in IL2CPP
};

static Il2CppArray g_array;

static void poison_the_element_area() {
    // Fill the bytes AFTER the header with 0xFF, which is a GC poison fill, and
    // then make the member's VALUE equal to those bytes -- which is exactly what
    // the real array had, because the member overlaps the first element.
    unsigned char* bytes = reinterpret_cast<unsigned char*>(&g_array) + sizeof(Il2CppArray);
    std::memset(bytes, 0xFF, 16);
    std::memcpy(&g_array.data, bytes, sizeof(void*));
}

int main() {
    poison_the_element_area();

    // THE ADDRESS FORM. The base is a valid mapped address, so the read returns
    // the poison bytes as a float and does not fault.
    {
        const auto* base = reinterpret_cast<const float*>(&g_array.data);
        const float v = base[0];
        std::printf("addr_ok : %d\n", 1);
        std::printf("addr_nan: %d\n", (v != v) ? 1 : 0);
    }

    // THE VALUE FORM. The base IS the poison, so the read is at -1.
    {
        int faulted = 0;
        float out = 0.f;
        __try {
            const auto* base = reinterpret_cast<const float*>(g_array.data);
            out = base[0];
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            faulted = 1;
        }
        std::printf("val_fault: %d\n", faulted);
    }
    return 0;
}
"""

    def test_the_address_form_reads_and_the_value_form_faults(self):
        with tempfile.TemporaryDirectory() as tmp:
            cpp = Path(tmp) / "data_idiom.cpp"
            cpp.write_text(self.HARNESS, encoding="utf-8")
            exe = Path(tmp) / "data_idiom.exe"
            vcvars = find_vcvars64()
            build = subprocess.run(
                [find_cl(msvc_env(vcvars)), "/nologo", "/EHsc", "/std:c++17", "/W3",
                 f"/Fe:{exe}", f"/Fo{Path(tmp) / 'data_idiom.obj'}", str(cpp)],
                capture_output=True, text=True, cwd=tmp, timeout=180,
                env=msvc_env(vcvars))
            if build.returncode != 0 or not exe.exists():
                raise AssertionError(
                    f"the harness did not build:\n{build.stdout}\n{build.stderr}")
            run = subprocess.run([str(exe)], capture_output=True, text=True,
                                 timeout=TIMEOUT_S)
        out = run.stdout
        for line in out.splitlines():
            print("   ", line)
        vals = {}
        for line in out.splitlines():
            if ":" in line:
                k, v = line.split(":", 1)
                vals[k.strip()] = v.strip()
        self.assertEqual(
            vals.get("addr_ok"), "1",
            "the address form did not read at all, so the comparison proves "
            f"nothing:\n{out}")
        self.assertEqual(
            vals.get("addr_nan"), "1",
            "the address form did not return the poison bytes as a float, so the "
            f"stand-in is not reproducing the crash's array:\n{out}")
        self.assertEqual(
            vals.get("val_fault"), "1",
            "the VALUE form did NOT fault, so this test is not demonstrating the "
            f"difference that matters:\n{out}")


class TestTheRawIdiomIsRatchetingOut(unittest.TestCase):
    """A ratchet on the sites that still spell the idiom.

    The migration onto the shared accessor is not finished. Rather than let the
    remaining sites sit there looking finished, this counts them and fails if
    the count goes UP -- so a new call site cannot appear while the old ones
    are being retired, and the number can only go one way.

    The count is a CEILING, not a target, and it is a ceiling on the number of
    first-party lines that take the address of an array's data member. It
    includes the accessor's own two uses, because they are spelled the same way
    and the point of the count is the spelling.
    """

    CEILING = 22

    def test_no_new_site_may_appear(self):
        n = 0
        where = []
        for p in first_party_files():
            # il2cpp/unity.h is where the member is DECLARED and explained. Its
            # uses are the definition, not call sites.
            if p.name == "unity.h":
                continue
            try:
                text = p.read_text(encoding="utf-8-sig", errors="replace")
            except OSError:
                continue
            for i, raw in enumerate(strip_comments(text).splitlines(), 1):
                if "&" not in raw or "->data" not in raw:
                    continue
                # The accessor's own uses: the one place in the tree that is
                # allowed to spell the idiom, because it IS the idiom.
                if p.name == "eft_api.h" and "array->data" in raw:
                    continue
                # `->data` on a NON-array member -- Il2CppType::data and its union
                # -- is not this idiom at all, and counting it would make the
                # number mean something it does not.
                m = re.search(r"->\s*data\s*\.\s*(\w+)", raw)
                if m and m.group(1) in NOT_AN_ARRAY:
                    continue
                n += 1
                where.append(f"{p.relative_to(ROOT)}:{i}")
        self.assertLessEqual(
            n, self.CEILING,
            f"the number of first-party `->data` address-of sites went UP, from "
            f"{self.CEILING} to {n}. The migration onto the shared accessor is "
            f"still running, so the count may only go DOWN:\n    "
            + "\n    ".join(where[:20]))


class TestTheDeclarationMatchesTheCode(unittest.TestCase):
    """docs/ARRAY_ACCESS.md is a DECLARATION, and a declaration that drifts is a lie.

    It tells the next author how to reach a managed array's elements. If the
    accessors are renamed, or the template-argument convention changes, the
    document becomes a trap: it would be authoritative, specific, and wrong.

    So the two are checked against each other. Not the prose -- that would be a
    spell-check, and a spell-check that fails on a rewording is a tax on the
    next author -- but the CLAIMS the document makes about the API, because
    those are the ones a reader will act on.
    """

    DOC = ROOT / "docs/ARRAY_ACCESS.md"

    @classmethod
    def setUpClass(cls):
        cls.doc = cls.DOC.read_text(encoding="utf-8-sig") if cls.DOC.exists() else ""
        cls.eft = strip_comments((ROOT / "TarkovAddons" / "module" / "eft_api.h")
                                 .read_text(encoding="utf-8-sig"))

    def test_the_declaration_exists(self):
        self.assertTrue(self.doc, "docs/ARRAY_ACCESS.md is missing, so the rule about "
                                 "how to reach a managed array's elements lives "
                                 "only in the accessors' comments")

    def test_it_names_both_accessors_and_they_exist(self):
        for name in ("il2cpp_array_range", "il2cpp_array_elements"):
            self.assertIn(name, self.doc, f"the declaration does not mention {name}")
            self.assertIn(name, self.eft, f"{name} is named in the declaration but "
                                          f"does not exist in eft_api.h")

    def test_the_template_argument_convention_is_the_one_the_code_uses(self):
        """The document says the template argument is the ELEMENT type.

        That is the single easiest thing to get wrong when writing a call site
        -- `il2cpp_array_range<Il2CppObject>` instead of
        `il2cpp_array_range<Il2CppObject*>` compiles differently and iterates
        the wrong thing -- so the claim is checked against the code.
        """
        self.assertRegex(
            self.doc, r"ELEMENT type",
            "the declaration no longer states which type the template argument is, "
            "which is the thing a caller is most likely to get wrong")
        # The range yields T and the pointer accessor returns T*.
        self.assertRegex(
            self.eft, r"T\*\s+begin\(\)\s+const",
            "the range no longer yields T*, so the declaration's convention no "
            "longer describes it")
        self.assertRegex(
            self.eft, r"inline\s+T\*\s+il2cpp_array_elements\(",
            "the element accessor no longer returns T*, so the declaration's "
            "convention no longer describes it")

    def test_it_carries_the_measurement_that_makes_the_rule_credible(self):
        """A rule without its evidence is a preference, and a preference gets
        argued with instead of followed."""
        self.assertIn(
            "0xFFFFFFFFFFFFFFFF", self.doc,
            "the declaration does not carry the faulting address, so the rule it "
            "states has nothing behind it")


if __name__ == "__main__":
    unittest.main()