"""A module cache of raw managed pointers must not outlive the world it came from.

WHY THIS FILE EXISTS. On 2026-11-04 at 09:15 (pid 12468, build 0x6AEAC96E) the game
thread faulted natively inside UnityPlayer while EspModule walked its cached switch
list:

    hk_game_world_update -> ModuleManager::apply -> EspModule::gameworld_update+0xDF2
      -> UnityPlayer+0xB97C9A (Component.get_gameObject) -> fault

The scan in raid A (Lighthouse) had cached ten `EFT.Interactive.Switch` objects in
`switch_objects_`. Raid A ended, raid B loaded on the SAME map, so the location-keyed
rescan never fired and the loop called the Unity getter on objects that had already
been torn down -- by then one of those addresses held the UTF-16 text "mry". The
loop's own `sw->klass != nullptr` check cannot see that: freed memory stays readable,
and a reused slot's first word looks just as plausible as a klass pointer.

THE DEFECT CLASS, stated once so the checker can look for it. A member holds an
`Il2CppObject*` / `Il2CppArray*` / `Il2CppString*` across frames. When a raid ends or
the transit swaps the GameWorld, the game destroys those objects and the next world
reuses their addresses. Such a member is only safe if one of these holds:

  * it is DROPPED on the world edge (`!game_state::is_in_raid`, a `clear_*`/`reset_*`
    path, or a named not-ready publication), or
  * every use REVALIDATES it against live identity -- the dictionary base, the key
    pointer, the value pointer -- so a stale entry yields "miss", never a dereference.

`docs/AGENTS_TODO.md` records the same shape twice already (a freed collider, then the
walk that followed it), and `test_managed_pointer_validity.py` covers the *value* side
of it (`is_il2cpp_object_likely_valid`). This file covers the *lifetime* side: an
object that was valid when cached and is not valid now.

WHAT THIS FILE IS NOT. It is not a proof. It finds the member declarations and the
clearing statements a human can verify; a pointer dropped in a function with an
unusual name is reported, not silently accepted. Exemptions below carry the invariant
that makes the member safe, so the list is a set of arguments rather than a set of
excuses.

OUT OF SCOPE, deliberately:
  * `Il2CppClass*` / `Il2CppImage*` / `Il2CppMethodInfo*` -- image metadata, whose
    lifetime is the process, not the raid.
  * structs never stored anywhere: a snapshot built and consumed inside one call
    cannot outlive a world.
  * function-pointer members (`T (*)(...)`), which hold code addresses.

THE NEGATIVE CONTROLS. Each runs against a MUTATED copy of the real source: the
EspModule switch drop deleted, the EspModule loot-chain drop deleted, the switch drop
commented out rather than removed (a checker that passes on a comment is not a checker
-- this repository has paid for that one), ChamsModule's raid-end drop reverted to the
containers-only reset it used to be, the switch publish moved back outside data_mutex,
and the radar loop put back on the unlocked member. One more asserts that every
exemption still names a member that exists, so the allow-list cannot rot into a list
of dead keys.

WHAT THE AUDIT FOUND, so the next reader does not have to re-derive it:

  * EspModule::loot_node_cache_ -- same defect as switch_objects_: keyed by a loot
    object's address, holding a transform resolved from it. A new raid reusing an
    address for an object of the same class passed `loot_node_cache_valid`'s one
    guard and handed back a transform from a world that no longer exists. Fixed in
    clear_runtime_cache(), 2026-11-04.
  * ChamsModule's item and player material caches -- cleared ONLY by the menu's
    "clear cache" button, never at a raid edge, despite a comment claiming raid
    transitions. Fixed in application_update(): the out-of-raid branch now drops the
    whole runtime cache, not just the container state.
  * EspModule::switch_store -- not a lifetime bug either, but the same question found it:
    it was a snapshot published WITHOUT data_mutex while thirteen siblings were published
    under it, so the render thread read the member the game thread was replacing. On
    2026-11-05 that was 0xC0000005 inside draw_radar_overlay, reading pos.z from a vector
    already freed. Now: locked publish, captured with its siblings at the top of
    draw_overlay, and handed to both draw paths as a parameter.
  * EspModule's bone transform table -- the one case here that is NOT a lifetime bug.
    The per-hit identity checks are sound, and the live-run probe showed skeletons do
    not survive a raid boundary (0 of 342 cached pairs crossed one on 2026-11-04), which
    made the never-evicting table degrade to zero hits by the third raid. It is now
    dropped at the raid end and sized for a single raid's working set.

BOUNDARY NAMES ARE NOT PROOF OF CALLERS. `clear_runtime_cache` and `clear_all_caches`
are the menu buttons in ConfigModule. Treating them as world edges would have hidden
the ChamsModule finding behind a path no raid transition takes; they only count when
a world-edge function calls them, which the callee expansion in `boundary_text`
verifies (EspModule::reset_raid_context and ChamsModule::application_update both do).

WHAT IS STILL OUTSIDE THIS CHECK. A raid-end drop does not cover an in-raid TRANSIIT
(world rebuilt while is_in_raid stays true). Chams handles that case per use instead:
live-list sweeps, applied-set identity, and aliveness checks. That trade is
documented in the module; this audit does not try to prove it.
"""

from __future__ import annotations

import re
import unittest
from dataclasses import dataclass, field
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
IMPL = ROOT / "TarkovAddons" / "module" / "impl"

# The three GC-managed reference types we hold. `Il2CppClass`/`Il2CppImage`/
# `Il2CppMethodInfo` are metadata: the image owns them for the process lifetime, so a
# raid boundary does not invalidate one.
MANAGED = re.compile(r"\bIl2Cpp(?:Object|Array|String)\b")

CLASS_KEYWORD = re.compile(r"\b(?:class|struct|union)\b")
MODULE_BASE = re.compile(r":\s*(?:public\s+)?(?:[\w:]+::)?\w*Module\b")
NON_TYPES = re.compile(
    r"^(?:using|typedef|friend|enum|return|template|static_assert|#|constexpr|"
    r"auto|extern|namespace|public|private|protected|virtual|explicit|operator)\b"
)
STATIC_LOCAL = re.compile(
    r"\bstatic\s+(?!constexpr\b)([A-Za-z_][\w:]*)\s+([A-Za-z_]\w*)\s*"
    r"(?:\[[^\]]*\])?\s*(?:=\s*\{[^{}]*\}|=\s*\w+\s*\(\s*\))?\s*;"
)

# A function whose name says it is a teardown path. This codebase names them
# consistently; the ones that matter here are listed so the rule is readable rather
# than a bare prefix test.
BOUNDARY_NAME = re.compile(
    r"^(?:clear_|reset_|publish_empty$|on_raid_end$|on_round_end$|on_scene_unload$)"
)

# ...but a teardown-shaped NAME is not proof of a teardown CALLER. These three are the
# menu buttons in ConfigModule, not world edges: `clear_cache_btn` and
# `reset_defaults_btn` run when a player clicks them. A module's cache is only
# world-edge-cleared if a world-edge path actually calls one of these, and the callee
# expansion in `boundary_text` credits exactly that (EspModule::reset_raid_context and
# ChamsModule::application_update both do). Before this exclusion, `clear_runtime_cache`
# was a root by itself, so ChamsModule's item and player caches counted as cleared on a
# path no raid transition ever took.
MENU_FLUSH = frozenset({"clear_runtime_cache", "clear_all_caches", "reset_all_to_defaults"})

# The other world edge the code writes explicitly: a branch on "no longer in a raid".
IS_IN_RAID_TEST = re.compile(r"\bis_in_raid\b")

CLEAR_ACTION = (
    r"\s*(?:\.\s*clear\s*\(\s*\)|\.\s*reset\s*\(\s*\)|\.\s*store\s*\(\s*nullptr\b"
    r"|=\s*nullptr\b|=\s*\{\s*\}|=\s*publish_empty\b|=\s*empty_snapshot\b"
    r"|=\s*std::make_shared\s*<\s*const\s+\w+\s*>\s*\(\s*\))"
)


def strip_code(src: str) -> str:
    """Blank comments and string/char literals, preserving offsets and newlines.

    A checker that can pass on a comment is not a checker, and a brace inside a log
    format string would unbalance every range computed below.
    """
    out = list(src)
    i, n = 0, len(src)
    while i < n:
        c = src[i]
        if c in "\"'":
            quote = c
            i += 1
            while i < n and src[i] != quote:
                if src[i] == "\\":
                    i += 1
                if i < n and src[i] != "\n":
                    out[i] = " "
                i += 1
            if i < n:
                out[i] = " "
            i += 1
        elif src.startswith("//", i):
            while i < n and src[i] != "\n":
                out[i] = " "
                i += 1
        elif src.startswith("/*", i):
            while i < n and not src.startswith("*/", i):
                if src[i] != "\n":
                    out[i] = " "
                i += 1
            for j in range(i, min(i + 2, n)):
                out[j] = " "
            i += 2
        else:
            i += 1
    return "".join(out)


@dataclass
class TypeRange:
    name: str
    head_start: int        # the `class`/`struct` keyword
    body_start: int
    body_end: int


def type_ranges(src: str) -> list[TypeRange]:
    """Every class/struct/union body, outermost and nested.

    The LAST class keyword between the previous brace and this one names the body --
    that is the C++ rule, and taking the first is the bug MapModule.h's forward
    declaration (`class EspModule;` above `class MapModule : public Module`) once
    caused in `test_pointer_members_initialised`. Same rule here for the same reason.
    """
    stack: list[int] = []
    opens: list[tuple[int, str | None]] = []
    last = 0
    for i, c in enumerate(src):
        if c == "{":
            head = src[last:i]
            kws = list(CLASS_KEYWORD.finditer(head))
            name = None
            head_start = i
            if kws:
                km = kws[-1]
                nm = re.match(r"(?:class|struct|union)\s+([A-Za-z_]\w*)", head[km.start():])
                if nm:
                    name = nm.group(1)
                    head_start = last + km.start()
            opens.append((head_start, name))
            stack.append(i)
            last = i + 1
        elif c == "}":
            if stack:
                body_start = stack.pop()
                head_start, name = opens.pop()
                if name:
                    yield TypeRange(name, head_start, body_start + 1, i)
            last = i + 1


def strip_braced(text: str, open_at: int) -> int:
    """Index just past the balanced region opened at `open_at`."""
    depth, i = 0, open_at
    while i < len(text):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                return i + 1
        i += 1
    return len(text)


def strip_function_bodies(text: str) -> str:
    """Inline function definitions removed, so their locals are not read as members.

    A body is a `{` whose previous non-space character is `)`. Member initialisers
    (`= { }`) and array bounds are left alone.
    """
    out = list(text)
    i = 0
    while i < len(text):
        if text[i] == "{":
            j = i - 1
            while j >= 0 and text[j] in " \t\r\n":
                j -= 1
            if j >= 0 and text[j] == ")":
                end = strip_braced(text, i)
                for k in range(i, end):
                    if out[k] != "\n":
                        out[k] = " "
                i = end
                continue
        i += 1
    return "".join(out)


def blank_spans(text: str, spans: list[tuple[int, int]]) -> str:
    out = list(text)
    for start, end in spans:
        for i in range(start, end):
            if out[i] != "\n":
                out[i] = " "
    return "".join(out)


BRACE_INIT = re.compile(r"\s*=\s*\{[^{}]*\}")
TRAILING_INIT = re.compile(r"\{[^{}]*\}\s*$")
CTOR_INIT = re.compile(r"\s*=\s*[A-Za-z_][\w:<>,\s*&]*\(\s*\)\s*$")
PREPROCESSOR = re.compile(r"(?m)^\s*#.*$")


def statements(text: str) -> list[str]:
    """Declaration-ish statements: no parentheses, no nested type header, one `;`.

    Initialisers are removed rather than treated as syntax: `std::vector<x> v_{}`,
    `std::atomic<T*> p_{nullptr}` and
    `std::unordered_map<k, v> m = std::unordered_map<k, v>()` are all ordinary
    members. Dropping statements that contain a brace or a constructor call silently
    lost the inline-static registries and the map that holds ChamsModule's saved
    materials -- both of which this audit exists to see.
    """
    out = []
    for chunk in PREPROCESSOR.sub("", text).split(";"):
        stmt = " ".join(chunk.split())
        stmt = BRACE_INIT.sub("", stmt)
        stmt = TRAILING_INIT.sub("", stmt)
        stmt = CTOR_INIT.sub("", stmt)
        if not stmt or "(" in stmt or "{" in stmt:
            continue
        if NON_TYPES.match(stmt):
            continue
        out.append(stmt)
    return out


def declared_name(stmt: str) -> str | None:
    head = stmt.split("=")[0]
    head = " ".join(head.split())
    m = re.search(r"([A-Za-z_]\w*)$", head)
    return m.group(1) if m else None


def declared_type(stmt: str) -> str:
    """The part of the statement before the member name, for holder matching."""
    name = declared_name(stmt)
    if not name:
        return stmt
    return stmt[: stmt.rfind(name)]


@dataclass
class Member:
    path: Path
    owner: str | None          # class name, or None for a namespace-scope variable
    stmt: str
    name: str

    @property
    def is_managed(self) -> bool:
        return bool(MANAGED.search(self.stmt))

    @property
    def key(self) -> tuple[str, str, str]:
        return (self.path.name, self.owner or "<namespace>", self.name)


@dataclass
class Candidate:
    member: Member
    roots: list[Member] = field(default_factory=list)

    @property
    def key(self) -> tuple[str, str, str]:
        return self.member.key


@dataclass
class FileScan:
    path: Path
    ranges: list[TypeRange]
    members: list[Member]
    module_classes: set[str]


def scan_header(path: Path) -> FileScan:
    raw = path.read_text(errors="replace")
    src = strip_code(raw)
    ranges = list(type_ranges(src))
    members: list[Member] = []
    module_classes: set[str] = set()

    for r in ranges:
        head = src[r.head_start : r.body_start]
        if MODULE_BASE.search(head):
            module_classes.add(r.name)
        nested = [
            (n.head_start, n.body_end + 1)
            for n in ranges
            if n is not r and r.body_start <= n.head_start and n.body_end <= r.body_end
        ]
        body = blank_spans(src[r.body_start : r.body_end], [(a - r.body_start, b - r.body_start) for a, b in nested])
        body = strip_function_bodies(body)
        for stmt in statements(body):
            name = declared_name(stmt)
            if name:
                members.append(Member(path, r.name, stmt, name))

    # Namespace-scope declarations: everything outside every type body.
    outside = blank_spans(src, [(r.head_start, r.body_end + 1) for r in ranges])
    for stmt in statements(strip_function_bodies(outside)):
        name = declared_name(stmt)
        if name:
            members.append(Member(path, None, stmt, name))

    # Function-local caches. `esp_bones::bone_transform_table()` returns a
    # `static BoneTransformCacheEntry table[...]`, and that local static IS the cache:
    # without this, the struct's fields look transient (built and thrown away) when in
    # fact they live for the process. Collected as holders only; the .cpp bodies are
    # parsed the same way for the modules whose statics live there.
    for _, body in function_bodies(src):
        for m in STATIC_LOCAL.finditer(body):
            type_name, var = m.group(1), m.group(2)
            members.append(Member(path, "<static-local>", f"{type_name} {var}", var))

    cpp = path.with_suffix(".cpp")
    if cpp.exists():
        csrc = strip_code(cpp.read_text(errors="replace"))
        for _, body in function_bodies(csrc):
            for m in STATIC_LOCAL.finditer(body):
                type_name, var = m.group(1), m.group(2)
                members.append(Member(path, "<static-local>", f"{type_name} {var}", var))

    return FileScan(path, ranges, members, module_classes)


# `if (...) {` looks exactly like a definition to the pattern in `function_bodies`.
# Left in, every control-flow body in the file becomes a callee named "if", and the
# one-level expansion below drags in code that never runs on a world edge -- which is
# how a deleted drop once still counted as a live one.
STATEMENT_KEYWORDS = frozenset(
    {"if", "for", "while", "switch", "catch", "do", "else", "return", "sizeof", "decltype"}
)


def function_bodies(src: str) -> list[tuple[str, str]]:
    """(name, body) for every function definition the .cpp spells out.

    Only names are needed for the boundary rule, so the definition forms handled are
    the two this codebase uses: `Ret Class::name(args) {` and `Ret name(args) {`. A
    class-qualified definition is keyed on the method name, which is what callers use.
    """
    out: list[tuple[str, str]] = []
    for m in re.finditer(r"\b([A-Za-z_]\w*)\s*(?:::\s*([A-Za-z_]\w*))?\s*\(([^;{}]*)\)"
                         r"\s*(?:const\s*)?(?:override\s*)?\{", src):
        if not m.group(2) and m.group(1) in STATEMENT_KEYWORDS:
            continue
        name = m.group(2) or m.group(1)
        body = src[m.end() - 1 : strip_braced(src, m.end() - 1)]
        out.append((name, body))
    return out


def function_body(src: str, name: str) -> str | None:
    """The body of the named definition, in a header or a .cpp."""
    for candidate, body in function_bodies(src):
        if candidate == name:
            return body
    return None


def enclosing_scope(text: str, index: int) -> str:
    """The innermost `{ ... }` block containing `index`, as text from `{` to `index`.

    Used to ask "is this statement inside the lock?" without a C++ parser. Call it on
    `strip_code` output only: a brace inside a comment or a string literal would answer
    for the wrong block.
    """
    depth = 0
    i = index
    while i > 0:
        i -= 1
        if text[i] == "}":
            depth += 1
        elif text[i] == "{":
            if depth == 0:
                return text[i:index]
            depth -= 1
    return ""


def unlocked_switch_touches(cpp: str) -> list[str]:
    """Every `switch_store` touch in a STRIPPED .cpp that no data_mutex block contains."""
    lock = "lock_guard<std::mutex> lock(data_mutex)"
    return [
        cpp[max(0, m.start() - 60) : m.start() + 40].strip()
        for m in re.finditer(r"\bswitch_store\b", cpp)
        if lock not in enclosing_scope(cpp, m.start())
    ]


def matching_paren(text: str, open_at: int) -> int:
    depth, i = 0, open_at
    while i < len(text):
        if text[i] == "(":
            depth += 1
        elif text[i] == ")":
            depth -= 1
            if depth == 0:
                return i
        i += 1
    return len(text) - 1


def out_of_raid_blocks(src: str) -> list[str]:
    """Bodies of `if (... is_in_raid ...)` branches that mean "the raid is over".

    Both spellings occur: the plain bool (`!game_state::is_in_raid`) and the atomic
    (`!game_state::is_in_raid.load(...)` / `if (game_state::is_in_raid.load(...))`).
    The condition is parsed with balanced parentheses for that reason, and a
    single-statement body (MapModule's is one) counts as much as a braced one.
    """
    blocks = []
    for m in re.finditer(r"\bif\s*\(", src):
        open_at = src.find("(", m.start())
        close_at = matching_paren(src, open_at)
        cond = src[open_at + 1 : close_at]
        if not IS_IN_RAID_TEST.search(cond):
            continue
        negated = cond.strip().startswith(("!", "not "))
        after = close_at + 1
        body, after_body = _statement_or_block(src, after)
        if negated:
            blocks.append(body)
        else:
            else_at = re.match(r"\s*else\b", src[after_body:])
            if else_at:
                blocks.append(_statement_or_block(src, after_body + else_at.end())[0])
    return blocks


def _statement_or_block(src: str, after: int) -> tuple[str, int]:
    i = after
    while i < len(src) and src[i] in " \t\r\n":
        i += 1
    if i < len(src) and src[i] == "{":
        end = strip_braced(src, i)
        return src[i:end], end
    end = src.find(";", i)
    if end < 0:
        return "", i
    return src[i : end + 1], end + 1


def boundary_text(cpp: str) -> str:
    """Every body that runs on the world edge, plus one level of their callees.

    The callee expansion is what makes `clear_runtime_cache()` -> a `reset_*` helper
    count: the helper's body is where the clear is written.
    """
    by_name: dict[str, list[str]] = {}
    for name, body in function_bodies(cpp):
        by_name.setdefault(name, []).append(body)

    roots: list[str] = [body for name, bodies in by_name.items()
                        if BOUNDARY_NAME.match(name) and name not in MENU_FLUSH
                        for body in bodies]
    roots.extend(out_of_raid_blocks(cpp))

    seen = set()
    expanded = list(roots)
    for body in roots:
        for call in re.finditer(r"\b([A-Za-z_]\w*)\s*\(", body):
            callee = call.group(1)
            if callee in seen or callee not in by_name:
                continue
            seen.add(callee)
            expanded.extend(by_name[callee])
    return "\n".join(expanded)


def is_cleared(name: str, text: str) -> bool:
    return bool(re.search(rf"\b{re.escape(name)}{CLEAR_ACTION}", text))


def holders_of(type_name: str, scans: dict[Path, FileScan]) -> list[Member]:
    """Members (and namespace-scope variables) whose type names `type_name`."""
    pattern = re.compile(rf"\b{re.escape(type_name)}\b")
    found = []
    for scan in scans.values():
        for member in scan.members:
            if member.name == type_name:
                continue
            if pattern.search(declared_type(member.stmt)):
                found.append(member)
    return found


def roots_of(member: Member, scans: dict[Path, FileScan], depth: int = 0) -> list[Member]:
    """Follow a member's holder chain to the module member / global that owns it."""
    if member.owner is None or member.owner.startswith("<"):
        return [member]
    scan = scans[member.path]
    if member.owner in scan.module_classes:
        return [member]
    if depth > 4:
        return [member]
    holders = holders_of(member.owner, scans)
    roots: list[Member] = []
    for holder in holders:
        roots.extend(roots_of(holder, scans, depth + 1))
    return roots


def candidates_for(scan: FileScan, scans: dict[Path, FileScan]) -> tuple[list[Candidate], list[Member]]:
    cands, transient = [], []
    for member in scan.members:
        if not member.is_managed:
            continue
        # A module's own member is a cache by construction. Anything else is only a
        # cache if something stores it -- a struct built and consumed in one call
        # cannot outlive a world.
        if member.owner is not None and member.owner not in scan.module_classes:
            roots = roots_of(member, scans)
            if not roots or roots == [member]:
                transient.append(member)
                continue
        else:
            roots = [member]
        cands.append(Candidate(member, roots))
    return cands, transient


def cpp_for(header: Path, overrides: dict[Path, str] | None = None) -> str:
    cpp = header.with_suffix(".cpp")
    if overrides and cpp in overrides:
        # Stripped here too: an override is a mutated copy of the real source, and a
        # checker that reads a commented-out clear as a clear is not a checker.
        return strip_code(overrides[cpp])
    if not cpp.exists():
        return ""
    return strip_code(cpp.read_text(errors="replace"))


def evaluate(overrides: dict[Path, str] | None = None) -> tuple[list[Candidate], list[Candidate], list[Member]]:
    """(cleared, at_risk, transient) over every module implementation header."""
    scans = {p: scan_header(p) for p in sorted(IMPL.glob("*.h"))}
    cleared, at_risk, transient = [], [], []
    for scan in scans.values():
        cands, trans = candidates_for(scan, scans)
        transient.extend(trans)
        text = boundary_text(cpp_for(scan.path, overrides))
        for cand in cands:
            root_names = [r.name for r in cand.roots]
            if all(is_cleared(n, text) for n in root_names):
                cleared.append(cand)
            else:
                at_risk.append(cand)
    return cleared, at_risk, transient


# --------------------------------------------------------------------------------------
# EXEMPTIONS. Each one is an argument, not a waiver: why this pointer can survive a
# world, stated as the invariant that makes it safe. A member listed here is no longer
# reported; the ratchet test below fails if a key stops naming a real member.
# --------------------------------------------------------------------------------------
EXEMPTIONS: dict[tuple[str, str, str], str] = {
    ("EspModule.h", "BoneTransformCacheEntry", "skeleton_root"): (
        "per-hit revalidation AND a raid-edge drop: a hit requires the live dictionary's "
        "entries base, the slot, the key pointer and the value pointer to all still agree "
        "(lookup_cached_bone_transform), so a stale entry returns nullptr, never a "
        "dereference; reset_bone_transform_cache() then empties the table at the raid end "
        "(application_update), after the counter report. That drop is measured, not "
        "assumed: on 2026-11-04 not one of 342 entries crossed a raid boundary"
    ),
    ("EspModule.h", "BoneTransformCacheEntry", "entries"): "see skeleton_root: entries-base identity is the revalidation",
    ("EspModule.h", "BoneTransformCacheEntry", "key"): "see skeleton_root: key-pointer identity is the load-bearing check",
    ("EspModule.h", "BoneTransformCacheEntry", "value"): "see skeleton_root: value-pointer identity is checked before use",
    ("AimbotModule.h", "shot_trace_state", "shot"): (
        "identity-only: used as `shot != trace.shot` to match the live bullet, never "
        "dereferenced; the trace also expires after kShotTraceLifeMs (20 s) and is "
        "re-armed per shot, so it cannot cross a world that loads in tens of seconds"
    ),
    ("AimbotModule.h", "child_watch", "parent"): (
        "identity-only: compared against shot_parent_of(live shot), never dereferenced; "
        "the slot also self-drops after kChildWaitMs (150 ms) and when the debug log "
        "is off, far shorter than any raid transition"
    ),
    ("AimbotModule.h", "child_watch", "child"): "see parent: compared by identity only, same 150 ms bound",
    ("GameBackgroundModule.h", "GameBackgroundModule", "owner_"): (
        "identity-only: `owner_ != environment` compares against the live instance every "
        "frame; the pointer is never dereferenced, and a new instance re-arms the reset"
    ),
    ("ItemModule.h", "preset_snapshot", "list"): (
        "staleness key only: compared against the live List<ItemNamedPreset> pointer and "
        "count to decide whether to rebuild; the published rows are plain strings, so a "
        "stale key costs one redundant refresh and never a dereference"
    ),
    ("PlayerModule.h", "<namespace>", "local_health_controller"): (
        "identity-only: compared with the live `self` in the ChangeHealth/Kill hooks; "
        "validated with is_il2cpp_object_likely_valid before it is stored, never "
        "dereferenced through the cached pointer"
    ),
}


def describe(cand: Candidate) -> str:
    return f"{cand.key[0]}|{cand.key[1]}|{cand.key[2]}"


def classify() -> tuple[dict[str, str], list[Candidate], list[Member]]:
    """(label per discovered member, at_risk, transient).

    Exemption wins over the mechanical label: a member whose safety argument is a
    per-use invariant is neither "cleared" nor "out of scope", and calling it either
    would misdescribe why it is safe.
    """
    cleared, at_risk, transient = evaluate()
    table: dict[str, str] = {}
    for cand in cleared:
        table[describe(cand)] = "cleared"
    for cand in at_risk:
        table[describe(cand)] = "EXEMPT" if cand.key in EXEMPTIONS else "RISK"
    for member in transient:
        key = (member.path.name, member.owner or "<namespace>", member.name)
        table.setdefault(describe(Candidate(member)), "EXEMPT" if key in EXEMPTIONS else "transient")
    return table, at_risk, transient


def replace_in_function(text: str, function: str, old: str, new: str) -> str:
    """Replace `old` once, inside `function` only.

    The negative controls must hit the world-edge drop, not the switch scan's own
    `switch_objects_.clear()` a few hundred lines later in gameworld_update. Anchoring
    on the definition rather than "first match in the file" keeps them honest if the
    file is reordered.
    """
    marker = f"void EspModule::{function}()"
    start = text.index(marker)
    end = text.find("\nvoid ", start + len(marker))
    if end < 0:
        end = len(text)
    body = text[start:end]
    if old not in body:
        raise AssertionError(f"{old!r} does not occur in EspModule::{function}()")
    return text[:start] + body.replace(old, new, 1) + text[end:]


class WorldCachePointerResetTest(unittest.TestCase):
    def test_no_uncleared_managed_pointer_caches(self):
        table, at_risk, _ = classify()
        unhandled = [describe(c) for c in at_risk if c.key not in EXEMPTIONS]
        self.assertEqual(
            unhandled, [],
            "a module cache holds a raw managed pointer that no world-edge path drops, "
            "and it is not exempt: " + "; ".join(unhandled),
        )

    def test_scanner_saw_the_known_caches(self):
        """The exit-2 analogue: a scan that examined nothing must not report clean."""
        table, _, transient = classify()
        self.assertGreaterEqual(
            len(table), 20,
            f"the scanner classified only {len(table)} members -- it is not seeing the "
            "module headers, so a green result would prove nothing",
        )
        # The 2026-11-04 crash, and the second instance the audit found.
        self.assertEqual(table.get("EspModule.h|EspModule|switch_objects_"), "cleared")
        self.assertEqual(table.get("EspModule.h|EspModule|loot_node_cache_"), "cleared")
        # Different world-edge shapes, all load-bearing examples of the rule.
        self.assertEqual(table.get("EspModule.h|EspModule|last_game_world_ptr"), "cleared")
        self.assertEqual(table.get("ChamsModule.h|ChamsModule|container_objs_"), "cleared")
        self.assertEqual(table.get("CutsceneTheaterModule.h|CutsceneTheaterModule|bank_filled_"), "cleared")
        # The Icebreaker directors that are DEREFERENCED were migrated to
        # weak_object_handle (so they no longer match the raw-pointer scan); the
        # still-raw identity-compared ref is the one the scanner must still see.
        self.assertEqual(table.get("IcebreakerScenarioModule.h|IcebreakerScenarioModule|playable_director_client_"), "cleared")
        self.assertIsNone(table.get("IcebreakerScenarioModule.h|IcebreakerScenarioModule|cutscene_root_"))
        self.assertEqual(table.get("MapModule.h|MapModule|main_player_"), "cleared")
        self.assertTrue(transient, "expected some transient snapshots to be recognised as such")

    def test_negative_control_switch_drop_deleted(self):
        cpp = IMPL / "EspModule.cpp"
        text = cpp.read_text(errors="replace")
        mutated = replace_in_function(text, "reset_raid_context", "    switch_objects_.clear();\n", "")
        self.assertNotEqual(mutated, text, "the switch drop was not found to delete")
        _, at_risk, _ = evaluate({cpp: mutated})
        self.assertIn("EspModule.h|EspModule|switch_objects_", [describe(c) for c in at_risk])

    def test_negative_control_loot_drop_deleted(self):
        cpp = IMPL / "EspModule.cpp"
        text = cpp.read_text(errors="replace")
        mutated = replace_in_function(text, "clear_runtime_cache", "    loot_node_cache_.clear();\n", "")
        self.assertNotEqual(mutated, text, "the loot-chain drop was not found to delete")
        _, at_risk, _ = evaluate({cpp: mutated})
        self.assertIn("EspModule.h|EspModule|loot_node_cache_", [describe(c) for c in at_risk])

    def test_negative_control_comment_is_not_evidence(self):
        cpp = IMPL / "EspModule.cpp"
        text = cpp.read_text(errors="replace")
        mutated = replace_in_function(
            text, "reset_raid_context", "    switch_objects_.clear();", "    // switch_objects_.clear();"
        )
        self.assertNotEqual(mutated, text)
        _, at_risk, _ = evaluate({cpp: mutated})
        self.assertIn(
            "EspModule.h|EspModule|switch_objects_",
            [describe(c) for c in at_risk],
            "a commented-out drop was counted as a drop",
        )

    def test_bone_paths_refuse_a_world_being_torn_down(self):
        """The removed raid generation's real job was readiness, not invalidation.

        A Skeleton is an engine object, so "is this entry from this raid" was the wrong
        question to hang invalidation on. The window that does matter is a transit, where
        the old scene is being torn down while is_in_raid still reads true. Every bone
        path funnels through get_player_body, so that is where the gate has to be -- and
        it has to run before the _playerBody field read it exists to prevent.
        """
        src = strip_code((IMPL / "EspModule.h").read_text(errors="replace"))
        ready = function_body(src, "bones_ready") or ""
        self.assertRegex(
            ready,
            r"return\s+!\s*game_state::world_handover_suspended\s*\(\s*\)",
            "bones_ready no longer consults the world-handover flag",
        )

        def guarded(body: str) -> bool:
            # `game_structs::Player::player_body` is the field-read anchor: the
            # gate must run before the offset read that replaced the getter call.
            return "!bones_ready()" in body and body.index("!bones_ready()") < body.index("game_structs::Player::player_body")

        body = function_body(src, "get_player_body") or ""
        self.assertTrue(guarded(body), "get_player_body lost the readiness gate, or moved it after the call")
        mutated = body.replace("if (!bones_ready())", "if (false)", 1)
        self.assertNotEqual(mutated, body, "the gate was not found to mutate")
        self.assertFalse(guarded(mutated), "negative control: deleting the gate still passed")

    def test_bone_cache_crossing_is_reported_on_the_raid_end_edge(self):
        """The persistence question is answered (2026-11-04: no), so crossings are a defect now.

        The header used to state that skeletons live for the process. The probe measured that
        and it was false, and the table became per-raid. So the line reads PER-RAID when the
        edge did its job, and MISSED EDGE -- naming how many entries crossed -- when a
        boundary went by without this report running. It is logged before reset_raid_context,
        so it sees the ending raid's stamp and the table as that raid left it.
        """
        raw = (IMPL / "EspModule.cpp").read_text(errors="replace")
        src = strip_code(raw)
        edge = "\n".join(out_of_raid_blocks(src))
        self.assertIn("report_bone_cache_stats()", edge, "the crossing report is not wired to the raid-end edge")
        self.assertLess(
            edge.index("report_bone_cache_stats()"),
            edge.index("reset_raid_context();"),
            "the report runs after the context reset, so it can see a cleared/re-stamped table",
        )
        body = function_body(src, "report_bone_cache_stats") or ""
        self.assertNotEqual(body, "", "report_bone_cache_stats has no definition")
        for token in ("cross_raid_hits", "cross_raid_rejects", "stale", "logger::info"):
            self.assertIn(token, body, f"the report does not use {token}")

        # The verdict labels are string literals, which strip_code blanks out, so they are
        # checked against the raw text. Both halves must survive a reword: an edge that ran
        # has to be distinguishable from a boundary that went missing.
        for literal in ('"PER-RAID (edge observed', '"MISSED EDGE ('):
            self.assertIn(literal, raw, f"the raid-boundary verdict lost {literal}")
        self.assertLess(
            raw.index('"PER-RAID (edge observed'),
            raw.index("st.reset()"),
            "the verdict is assigned after the counters are re-armed",
        )

    def test_crossing_is_counted_once_per_entry_per_raid(self):
        """One crossing must not become a per-frame flood.

        A rejected entry that the walk then fails to re-find would be probed every frame.
        Both the accepted and the rejected path therefore adopt the live stamp: the
        crossing is counted exactly once, and later probes in that raid are same-raid.
        """
        src = strip_code((IMPL / "EspModule.h").read_text(errors="replace"))
        hit = function_body(src, "lookup_cached_bone_transform") or ""
        miss = function_body(src, "bone_probe_miss") or ""
        self.assertIn("cross_raid_hits", hit)
        self.assertIn("e.raid_stamp = live_stamp", hit, "an accepted crossing was not adopted")
        self.assertIn("cross_raid_rejects", miss)
        self.assertIn("e.raid_stamp = live_stamp", miss, "a rejected crossing is recounted every frame")

    def test_bone_table_is_dropped_at_the_raid_end_edge(self):
        """One raid's 342 entries; keeping them filled the table and killed the cache.

        The 2026-11-04 run reported cross_raid_hits=0 at every boundary and, by the third
        raid, 0 hits in 598,488 lookups with the table at its cap. So the table is emptied
        at the raid-end edge -- after the report, which is its only reader, and before the
        raid context reset.
        """
        cpp = strip_code((IMPL / "EspModule.cpp").read_text(errors="replace"))
        edge = "\n".join(out_of_raid_blocks(cpp))
        self.assertIn(
            "esp_bones::reset_bone_transform_cache()",
            edge,
            "no bone-table drop on the raid-end edge",
        )
        self.assertLess(
            edge.index("report_bone_cache_stats()"),
            edge.index("reset_bone_transform_cache()"),
            "the table is dropped before the report can read the ended raid's entries",
        )
        self.assertLess(
            edge.index("reset_bone_transform_cache()"),
            edge.index("reset_raid_context();"),
            "the drop moved out of the raid-end block",
        )

        header = strip_code((IMPL / "EspModule.h").read_text(errors="replace"))
        reset = function_body(header, "reset_bone_transform_cache") or ""
        self.assertRegex(
            reset,
            r"bone_transform_used\s*\(\s*\)\s*=\s*0\s*;",
            "reset_bone_transform_cache does not empty the table",
        )

        # Negative control: deleting the drop must not pass the same check.
        mutated = edge.replace("esp_bones::reset_bone_transform_cache();", "", 1)
        self.assertNotEqual(mutated, edge, "the drop was not found to mutate")
        self.assertNotIn("reset_bone_transform_cache()", mutated)

    def test_bone_table_is_sized_for_one_raid(self):
        """The table is per-raid now, so its cap is one raid's peak, not two raids' worth.

        512 -- the original cap -- was smaller than two raids' pairs, and the live run
        filled it: 342 from the first raid plus 170 from the second. The ratchet keeps the
        size at 4x the measured peak so a re-shrink cannot restore the walk-only third raid.
        """
        measured_peak = 342  # laboratory, 2026-11-04: one raid's (skeleton_root, bone) pairs
        header = strip_code((IMPL / "EspModule.h").read_text(errors="replace"))
        m = re.search(r"kMaxCachedBoneTransforms\s*=\s*(\d+)", header)
        self.assertIsNotNone(m, "kMaxCachedBoneTransforms is no longer a literal")
        self.assertGreaterEqual(
            int(m.group(1)),
            4 * measured_peak,
            "the bone table shrank back into the range the live run filled up",
        )

    # ---- switch_store: the snapshot published outside its lock until 2026-11-05 ----

    def test_switch_store_is_touched_exactly_twice_and_both_times_locked(self):
        """0xC0000005, 2026-11-05: the publish swapped the vector under a lockless reader.

        `switch_store` was the only snapshot written WITHOUT data_mutex while the game
        thread replaced it, and three draw paths read the member directly -- first to die
        was draw_radar_overlay, reading pos.z out of the freed vector. The .cpp now touches
        the member exactly twice, the capture and the publish, and each sits in a block
        that takes the lock. A third touch, or a touch outside the block, is the bug back.
        """
        cpp = strip_code((IMPL / "EspModule.cpp").read_text(errors="replace"))
        touches = list(re.finditer(r"\bswitch_store\b", cpp))
        self.assertEqual(
            len(touches), 2,
            f"switch_store touched {len(touches)} times in EspModule.cpp, expected the capture and the publish",
        )
        self.assertEqual(
            unlocked_switch_touches(cpp), [],
            "a switch_store touch outside a data_mutex block: the 2026-11-05 race, restored",
        )
        capture, publish = touches
        self.assertIn("local_switches", cpp[max(0, capture.start() - 40) : capture.start()])
        self.assertIn(
            "publish(",
            cpp[publish.start() : publish.start() + 80],
            "the second locked touch is not the publish",
        )

        # Negative control: the pre-fix publish -- assigned outside the lock -- must be
        # reported, not silently accepted.
        mutated = cpp.replace(
            "std::lock_guard<std::mutex> lock(data_mutex);\n            switch_store = publish(",
            "switch_store = publish(",
            1,
        )
        self.assertNotEqual(mutated, cpp, "the publish lock was not found to mutate")
        self.assertEqual(
            len(unlocked_switch_touches(mutated)), 1,
            "a publish outside the lock passed the checker",
        )

    def test_no_render_path_reads_the_switch_member(self):
        """The two draw functions take the snapshot as a parameter, not off `this`."""
        cpp = strip_code((IMPL / "EspModule.cpp").read_text(errors="replace"))
        self.assertNotIn("*switch_store", cpp, "a draw path dereferences the member snapshot")
        for function in ("draw_radar_overlay", "draw_big_map_markers"):
            body = function_body(cpp, function)
            self.assertIsNotNone(body, f"{function} is no longer defined in EspModule.cpp")
            self.assertNotIn(
                "switch_store", body,
                f"{function} still reaches the member instead of its parameters",
            )

        # Negative control: restore the pre-fix radar loop and watch the check go red.
        radar = function_body(cpp, "draw_radar_overlay")
        loop = "for (const auto &sw : switches)"
        self.assertIn(loop, radar, "the radar loop no longer iterates its parameter")
        mutated = cpp.replace(radar, radar.replace(loop, "for (const auto &sw : *switch_store)", 1), 1)
        self.assertNotEqual(mutated, cpp, "the radar loop was not found to mutate")
        self.assertIn("*switch_store", function_body(mutated, "draw_radar_overlay") or "")

    def test_draw_overlay_hands_the_radar_its_locked_copy(self):
        """The capture block is the radar's ONLY source, and the ESP switch loop's too."""
        cpp = strip_code((IMPL / "EspModule.cpp").read_text(errors="replace"))
        body = function_body(cpp, "draw_overlay")
        self.assertIsNotNone(body, "draw_overlay is no longer defined in EspModule.cpp")
        self.assertIn("local_switches = switch_store;", body)
        self.assertIn("for (const auto &sw : *local_switches)", body,
                      "the ESP switch loop reads something other than the locked copy")
        call_at = body.index("draw_radar_overlay(")
        call_end = matching_paren(body, body.index("(", call_at))
        self.assertIn(
            "*local_switches", body[call_at:call_end],
            "the radar is handed something other than the locked copy",
        )

    def test_big_map_copies_the_switch_snapshot_before_drawing(self):
        """MapModule is the second draw path outside draw_overlay's capture block."""
        src = strip_code((IMPL / "MapModule.cpp").read_text(errors="replace"))
        self.assertNotIn("switch_store", src, "the big map still names the member")
        copy_at = src.index("esp_->switch_snapshot_copy()")
        draw_at = src.index("draw_big_map_markers(")
        self.assertLess(copy_at, draw_at, "the big map draws before the snapshot is copied")
        draw_end = matching_paren(src, src.index("(", draw_at))
        self.assertIn("*switches", src[draw_at:draw_end], "the draw pass does not read the copy")

        header = strip_code((IMPL / "EspModule.h").read_text(errors="replace"))
        helper = function_body(header, "switch_snapshot_copy")
        self.assertIsNotNone(helper, "switch_snapshot_copy is gone from EspModule.h")
        self.assertIn(
            "lock_guard<std::mutex> lock(data_mutex)", helper,
            "switch_snapshot_copy hands out the member without the lock",
        )
        self.assertRegex(helper, r"return\s+switch_store\s*;")

    def test_zero_result_switch_scan_leaves_a_trace_before_the_publish(self):
        """A scan that finds nothing still republishes, and that publish had no witness.

        The 2026-11-05 crash could not be placed against a publish because the empty path
        logged nothing. The line is asserted in the RAW source: strip_code blanks string
        literals, and a blanked literal would make this check pass on any code at all.
        """
        raw = (IMPL / "EspModule.cpp").read_text(errors="replace")
        literal = '"esp: switch scan found nothing on'
        self.assertIn(literal, raw, "a zero-result switch scan republishes without a trace")
        publish_at = strip_code(raw).index("switch_store = publish(")
        self.assertLess(raw.index(literal), publish_at,
                        "the trace is printed after the publish it is meant to explain")

    def test_every_exemption_still_names_a_real_member(self):
        table, _, _ = classify()
        found = set(table)
        stale = [f"{a}|{b}|{c}" for (a, b, c) in EXEMPTIONS if f"{a}|{b}|{c}" not in found]
        self.assertEqual(stale, [], f"exemption keys that no longer name a reported member: {stale}")


if __name__ == "__main__":
    table, at_risk, transient = classify()
    width = max(len(k) for k in table) if table else 0
    for key in sorted(table):
        print(f"{key:<{width}}  {table[key]}")
    print()
    for cand in at_risk:
        print(f"{'EXEMPT' if cand.key in EXEMPTIONS else 'RISK  '} {describe(cand)}")
        if cand.key in EXEMPTIONS:
            print(f"       {EXEMPTIONS[cand.key]}")
    print(f"\n{len(table)} managed-pointer caches: "
          f"{sum(1 for v in table.values() if v == 'cleared')} cleared on a world edge, "
          f"{len(at_risk)} exempt, "
          f"{sum(1 for v in table.values() if v == 'RISK')} at risk, "
          f"{len(transient)} transient snapshots out of scope")
    unittest.main(exit=False)
