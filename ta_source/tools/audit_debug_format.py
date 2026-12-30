#!/usr/bin/env python3
"""Audit every `logger::debug` call site for a DEBUG guard that does not guard.

Why this exists
---------------
`util/logger.h` declares TWO overloads:

    void debug(std::string msg);                          // pre-built message
    template <class... A> void debug(std::format_string<A...>, A&&...);

The variadic one checks `debug_enabled()` BEFORE `std::format` runs, so its
arguments cost nothing when the Debug Log toggle is off. The plain one takes an
already-built string -- which means the caller built it, unconditionally, on
every call, whether or not the toggle is on.

So `logger::debug(std::format("x={}", x))` reads as guarded and is not: the
`std::format` is evaluated at the call site, before either overload is entered,
and it binds to the plain `debug(std::string)` overload (a non-template beats a
template when both need a user-defined conversion). Same for
`logger::debug("x=" + std::to_string(x))`, and for `logger::debug(a + b)`.

That is not a style question. `skeleton_visibility.h:report_fireport_window`
records the measured bill for this shape: 140,875 eager `std::format` calls and
64.87 s, with the guard reading as if it were working.

What it reports
---------------
1. `eager-format`  -- `logger::debug(std::format(...))`: formatting outside the
   guard. Fix is to unwrap: pass the format string and the arguments themselves.
2. `eager-concat`  -- first argument is a concatenation / `std::to_string`
   expression: string building outside the guard. Fix is the same.
3. `mismatch`      -- a formatted site whose `{}` count disagrees with its
   argument count. `std::format_string` is checked at compile time, so this is
   a build break someone will hit sooner or later; catching it here costs a
   second and needs no MSVC.
4. `runtime-fmt`   -- a multi-argument call whose first argument is not a
   literal. It cannot bind to the variadic overload (the format string must be
   a constant expression) and it cannot bind to debug(std::string) either, so
   it does not compile. Same class as the mismatch, reached another way.
5. `enum-arg`      -- an argument that is a RAW enum constant, e.g.
   `debug("exit: {} -> {}", status, kExitStatusSurvived)`. `std::format` has no
   formatter for an enum, scoped or not, so this does not compile on ANY
   compiler -- but it does compile as `std::to_string(kExitStatusSurvived)`,
   because an unscoped enum converts to int implicitly. That is why a rewrite
   from `std::to_string` to `{}` introduces it: measured 2026-11-02, this shape
   broke TEN translation units at once. Cast in the argument:
   `static_cast<int>(kExitStatusSurvived)`.
6. `orphaned`      -- a line that starts with `+` immediately after a statement
   was closed by `;`. A half-finished rewrite looks exactly like this: the head
   of a concatenation is replaced with a format string, the statement is closed
   early, and the tail is left dangling. The compiler then reports
   "extraneous ')' before ';'" in every TU that includes the file. Measured
   2026-11-02 on `skeleton_visibility.h`'s vis-breakdown line.
7. `unparsed`      -- a call whose closing parenthesis could not be found. Not
   a defect in the tree; a defect in THIS TOOL, reported rather than skipped,
   because a skipped site is a lower count with no warning attached.

A bare `logger::debug(some_string_variable)` is NOT a finding: that is the
documented use of the plain overload, and the string was built (or not) by
code this tool cannot see.

What it does NOT report, deliberately
-------------------------------------
A `std::format` or `std::to_string` nested INSIDE an argument of an otherwise
well-formed site -- `debug("ratio={}", ok ? std::format("{:.2f}", r) : "n/a")`
-- is still evaluated eagerly, because arguments are evaluated before the call.
Those are left out because the fix is not mechanical (the sub-format is part of
a conditional expression, not a wrapper) and because flagging them would make
the tool permanently red on sites nobody intends to change. This tool's claim is
narrow and true: every FIRST-argument wrapper is gone, and every placeholder
count agrees with its arguments.

Exit codes, per the house rule: 0 clean, 1 findings, **2 when it checked
nothing** -- a scan that walked no call sites is not evidence of anything.

    usage: python tools/audit_debug_format.py [--csv out.csv]
"""
import argparse
import csv
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SKIP_DIRS = {"out", "x64", "obj", ".git", "node_modules", "GameDump", "ISIL-references"}

CALL = re.compile(r'(?<![\w:])logger::debug\s*\(')
# A string literal, possibly several spliced by the formatter ("a" "b") --
# that is how a long message is broken across lines.
PURE_LITERAL = re.compile(
    r'^\s*(?:u8|u|U|L)?"(?:[^"\\]|\\.)*"(?:\s*(?:u8|u|U|L)?"(?:[^"\\]|\\.)*")*\s*$', re.S)



def mask_comments(text):
    """Blank out comments, preserving offsets and newlines.

    Deliberately keeps string literals intact -- the FORMAT STRING is a literal
    and its contents are one of the things being counted. Offsets are preserved
    so a match index still maps to the right line in the original file.

    This also removes the apostrophes that made a first, quote-aware paren
    matcher miss a whole call site: `// the collider's name` opens an
    unterminated "char literal" to a scanner that does not know about comments,
    and swallowed the `)` it was looking for. A checker that mis-parses is the
    same class of bug as a checker that passes on a comment.
    """
    out = list(text)
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if c == '/' and i + 1 < n and text[i + 1] == '/':
            while i < n and text[i] != '\n':
                out[i] = ' '
                i += 1
        elif c == '/' and i + 1 < n and text[i + 1] == '*':
            while i < n and not (text[i] == '*' and i + 1 < n and text[i + 1] == '/'):
                if text[i] != '\n':
                    out[i] = ' '
                i += 1
            for _ in range(2):
                if i < n:
                    out[i] = ' '
                    i += 1
        else:
            i += 1
    return ''.join(out)


def skip_quoted(s, i):
    """Return the index just past the literal starting at `i`, or i+1.

    Handles both `"..."` and `'...'`, and treats C++14 digit separators
    (`1'000'000`) as NOT a literal by requiring a closing quote close by.
    """
    q = s[i]
    if q == '"':
        j = i + 1
        while j < len(s):
            if s[j] == '\\':
                j += 2
                continue
            if s[j] == '"':
                return j + 1
            j += 1
        return j
    j = i + 1
    if j < len(s) and s[j] == '\\':
        j += 2
    elif j < len(s):
        j += 1
    if j < len(s) and s[j] == "'":
        return j + 1
    return i + 1


def match_paren(s, open_idx):
    """Index of the `)` matching the `(` at `open_idx`, or -1."""
    depth = 0
    i = open_idx
    while i < len(s):
        ch = s[i]
        if ch in '"\'':
            i = skip_quoted(s, i)
            continue
        if ch == '(':
            depth += 1
        elif ch == ')':
            depth -= 1
            if depth == 0:
                return i
        i += 1
    return -1


def split_args(s):
    """Split an argument list on top-level commas, respecting literals/nesting."""
    out, depth, cur = [], 0, []
    i = 0
    while i < len(s):
        ch = s[i]
        if ch in '"\'':
            j = skip_quoted(s, i)
            cur.append(s[i:j])
            i = j
            continue
        if ch in '([{':
            depth += 1
        elif ch in ')]}':
            depth -= 1
        if ch == ',' and depth == 0:
            out.append(''.join(cur))
            cur = []
            i += 1
            continue
        cur.append(ch)
        i += 1
    tail = ''.join(cur)
    if tail.strip():
        out.append(tail)
    return [a.strip() for a in out]


def count_placeholders(literal):
    """Number of `{` replacement fields in a (possibly spliced) format literal.

    `{{` and `}}` are escapes and count as zero. A nested `{}` inside a
    replacement field's format spec is not a thing in std::format, so counting
    every unescaped `{` is right.
    """
    n, i = 0, 0
    while i < len(literal):
        if literal[i] == '{':
            if i + 1 < len(literal) and literal[i + 1] == '{':
                i += 2
                continue
            n += 1
        i += 1
    return n


def top_level_plus(expr):
    """True when `+` appears outside literals/parens: a concatenation."""
    depth = 0
    i = 0
    while i < len(expr):
        ch = expr[i]
        if ch in '"\'':
            i = skip_quoted(expr, i)
            continue
        if ch in '([{':
            depth += 1
        elif ch in ')]}':
            depth -= 1
        elif ch == '+' and depth == 0:
            return True
        i += 1
    return False


ENUM_DECL = re.compile(r"\benum\s+(?:class\s+|struct\s+)?(\w+)?\s*(?::\s*[\w:]+)?\s*\{")


def enum_constants(text):
    """Names of enum constants declared in `text` (k-style names only).

    Per-FILE, deliberately: the constants a call site can pass are nearly always
    declared in the same header, and a tree-wide name set would make a collision
    between a local `constexpr kFoo` and an unrelated enum constant look like a
    finding. `k`-prefixed only, because that is this tree's convention for enum
    constants and guessing further afield is how a checker earns its reputation
    for noise.
    """
    clean = mask_comments(text)
    names = set()
    for m in ENUM_DECL.finditer(clean):
        depth, i = 1, m.end()
        while i < len(clean) and depth:
            if clean[i] == '{':
                depth += 1
            elif clean[i] == '}':
                depth -= 1
            i += 1
        for tok in re.finditer(r"\b(k[A-Z]\w*)\b", clean[m.end():i - 1]):
            names.add(tok.group(1))
    return names


def orphaned_continuations(text):
    """1-based line numbers of `+ ...` lines that follow a `;`.

    A statement cannot start with `+`, so this shape can only be the tail of an
    expression whose head was replaced. `x = a` newline `+ b;` is legal and is
    NOT reported: the previous significant character there is the operand, not
    the semicolon.
    """
    clean = mask_comments(text)
    out, last, i, at_line_start = [], '', 0, True
    while i < len(clean):
        ch = clean[i]
        if ch in '"\'':
            i = skip_quoted(clean, i)
            last, at_line_start = '"', False
            continue
        if ch == '\n':
            at_line_start = True
            i += 1
            continue
        if ch.isspace():
            i += 1
            continue
        if at_line_start and ch == '+' and last == ';' and (
                i + 1 >= len(clean) or clean[i + 1] not in '+='):
            out.append(text.count('\n', 0, i) + 1)
        at_line_start, last = False, ch
        i += 1
    return out


def classify(args):
    """Classify one call site. Returns (kind, detail)."""
    if not args:
        return 'empty', ''
    first = args[0]
    if PURE_LITERAL.match(first):
        if len(args) == 1:
            return 'literal', ''
        want = count_placeholders(first)
        got = len(args) - 1
        if want != got:
            return 'mismatch', f'{want} placeholder(s) vs {got} argument(s)'
        return 'formatted', ''
    flat = re.sub(r'\s+', ' ', first)
    if len(args) > 1:
        # The variadic overload takes std::format_string, which can only be
        # built from a compile-time literal. A multi-argument call whose first
        # argument is a variable cannot bind to it, and cannot bind to
        # debug(std::string) either -- so this is a build break, not a finding
        # about eagerness.
        return 'runtime-fmt', flat[:60]
    if flat.startswith('std::format(') or flat.startswith('std::format ('):
        return 'eager-format', flat[:60]
    if top_level_plus(first) or 'std::to_string' in first:
        return 'eager-concat', flat[:60]
    if flat.endswith('.c_str()'):
        return 'eager-concat', flat[:60]
    return 'prebuilt', flat[:60]


def scan_source(text):
    """Return one dict per `logger::debug(` call site in `text`.

    A site whose closing parenthesis cannot be found is reported as `unparsed`
    rather than dropped. Dropping it is how a checker silently under-reports:
    the first version of the paren matcher lost every call whose argument list
    contained an apostrophe in a comment, and the tool happily printed a lower
    site count with no indication that anything was missing.
    """
    clean = mask_comments(text)
    consts = enum_constants(text)
    sites = []
    for line in orphaned_continuations(text):
        sites.append({'line': line, 'kind': 'orphaned', 'nargs': 0,
                      'detail': "statement closed by ';', then a line starting with '+'"})
    for m in CALL.finditer(clean):
        open_idx = m.end() - 1
        line = text.count('\n', 0, m.start()) + 1
        close_idx = match_paren(clean, open_idx)
        if close_idx < 0:
            sites.append({'line': line, 'kind': 'unparsed', 'detail': 'no matching )',
                          'nargs': 0})
            continue
        args = split_args(clean[open_idx + 1:close_idx])
        kind, detail = classify(args)
        if kind == 'formatted':
            raw = [a for a in args[1:] if re.sub(r'\s+', '', a) in consts]
            if raw:
                kind = 'enum-arg'
                detail = f'raw enum constant {raw[0].strip()} -- cast it to int'
        sites.append({
            'line': line,
            'kind': kind,
            'detail': detail,
            'nargs': len(args),
        })
    sites.sort(key=lambda s: s['line'])
    return sites


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--csv')
    args = ap.parse_args()

    findings, counts = [], {}
    examined = 0
    for dirpath, dirnames, filenames in os.walk(os.path.join(ROOT, 'TarkovAddons')):
        dirnames[:] = [d for d in dirnames if d not in SKIP_DIRS]
        for fn in sorted(filenames):
            if not fn.endswith(('.h', '.cpp')):
                continue
            path = os.path.join(dirpath, fn)
            try:
                text = open(path, 'r', encoding='utf-8', errors='replace').read()
            except OSError:
                continue
            if 'logger::debug' not in text:
                continue
            rel = os.path.relpath(path, ROOT).replace('\\', '/')
            for site in scan_source(text):
                examined += 1
                counts[site['kind']] = counts.get(site['kind'], 0) + 1
                if site['kind'] in ('eager-format', 'eager-concat', 'mismatch',
                                    'runtime-fmt', 'enum-arg', 'orphaned', 'unparsed'):
                    findings.append({'file': rel, **site})

    findings.sort(key=lambda r: (r['file'], r['line']))

    print(f'call sites examined: {examined}')
    for kind in ('formatted', 'literal', 'prebuilt', 'eager-format', 'eager-concat',
                 'mismatch', 'runtime-fmt', 'enum-arg', 'orphaned', 'unparsed'):
        if kind in counts:
            print(f'  {kind:<14}{counts[kind]}')
    print()

    if not examined:
        print('checked nothing: no logger::debug call sites were parsed', file=sys.stderr)
        return 2

    by_file = {}
    for r in findings:
        by_file.setdefault(r['file'], []).append(r)

    print(f'FINDINGS: {len(findings)}')
    print()
    for f in sorted(by_file, key=lambda k: (-len(by_file[k]), k)):
        print(f'### {f}  ({len(by_file[f])})')
        for r in by_file[f]:
            print(f"  {r['line']:>6}  {r['kind']:<13} {r['detail']}")
        print()

    if args.csv:
        with open(args.csv, 'w', newline='', encoding='utf-8') as fh:
            w = csv.DictWriter(fh, fieldnames=['file', 'line', 'kind', 'detail', 'nargs'])
            w.writeheader()
            w.writerows([{k: r.get(k, '') for k in w.fieldnames} for r in findings])
        print(f'csv -> {args.csv}')

    return 1 if findings else 0


if __name__ == '__main__':
    sys.exit(main())
