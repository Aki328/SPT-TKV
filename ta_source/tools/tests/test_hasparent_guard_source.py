"""Pin the HasParentUnsafe hot path and idle consumer against the 2026-12-17 hang.

pid 10644 pegged two threads at 100% CPU during boot:
  * Unity Main Thread inside types_inflation_guard::is_readable_byte ->
    KERNELBASE!VirtualQuery -> ntdll!NtQueryVirtualMemory, repeatedly from the
    proactive HasParentUnsafe MidHook (0x646C9A), which runs once per interface
    entry inside Class::IsAssignableFrom's walker. Five syscalls per call turned
    boot inflation into an apparent hang.
  * the class-init consumer thread spinning in std::this_thread::yield() when
    the mailbox was empty.

These are comments-stripped source pins on the real headers (the runtime behavior
is covered by tools/harness/test_hasparent_guard.cpp). They fail when either
regression is reintroduced.
"""

from __future__ import annotations

import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
GUARD = ROOT / "TarkovAddons" / "module" / "types_inflation_guard.h"
PROBE = ROOT / "TarkovAddons" / "module" / "hasparent_probe.h"
OBSERVE = ROOT / "TarkovAddons" / "il2cpp" / "class_init_observe.h"
LEDGER = ROOT / "TarkovAddons" / "il2cpp" / "class_init_ledger.h"


def _strip_comments(src: str) -> str:
    src = re.sub(r"/\*.*?\*/", "", src, flags=re.S)
    return re.sub(r"//[^\n]*", "", src)


def _function_body(src: str, signature: str) -> str:
    """Return the brace-matched body of the function whose declaration contains signature."""
    code = _strip_comments(src)
    start = code.index(signature)
    open_brace = code.index("{", start)
    depth = 0
    for i in range(open_brace, len(code)):
        if code[i] == "{":
            depth += 1
        elif code[i] == "}":
            depth -= 1
            if depth == 0:
                return code[open_brace + 1 : i]
    raise AssertionError(f"unbalanced braces after {signature!r}")


def test_hasparent_probe_uses_no_syscalls() -> None:
    probe = _function_body(PROBE.read_text(encoding="utf-8"), "hasparent_hierarchy_slot_readable(")
    assert "__try" in probe, "probe must guard the direct read with __try"
    for forbidden in ("VirtualQuery", "safe_read_u64", "safe_read_u32", "is_readable_byte"):
        assert forbidden not in probe, (
            f"hasparent hot-path probe must not call {forbidden}; the 2026-12-17 "
            "VirtualQuery loop pinned the Unity main thread at 100%"
        )


def test_hasparent_hook_hot_path_is_probe_only() -> None:
    hook = _function_body(GUARD.read_text(encoding="utf-8"), "inline void hk_hasparent_load(")
    # Everything up to the cold invalid path (publish_victim) is executed on every
    # HasParentUnsafe call.
    hot = hook.split("klass_clobber::publish_victim", 1)[0]
    assert "hasparent_hierarchy_slot_readable" in hot, (
        "hk_hasparent_load must decide validity through the __try probe"
    )
    for forbidden in ("VirtualQuery", "safe_read_u64", "safe_read_u32", "is_readable_byte"):
        assert forbidden not in hot, (
            f"hk_hasparent_load hot path calls {forbidden}; per-call syscalls turned "
            "Class::IsAssignableFrom into the 2026-12-17 100% main-thread hang"
        )


def test_consumer_idle_waits_instead_of_spinning() -> None:
    consumer = _function_body(OBSERVE.read_text(encoding="utf-8"), "inline void class_init_consumer_run(")
    assert "std::this_thread::yield()" not in consumer, (
        "class_init_consumer_run must not busy-spin on yield() when the mailbox is empty"
    )
    assert "WaitForSingleObject" in consumer, (
        "the idle consumer must block on its wake event (or Sleep when unavailable)"
    )


def test_mailbox_push_signals_consumer_wake_event() -> None:
    push = _function_body(LEDGER.read_text(encoding="utf-8"), "inline void class_init_mailbox_push(")
    assert "SetEvent" in push, "class_init_mailbox_push must signal the consumer wake event"
