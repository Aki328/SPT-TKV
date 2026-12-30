"""The config-pointer audit, and the false positive it used to report.

WHAT THE TOOL IS FOR
-------------------
`AimbotModule::show_cone` was declared, documented, dereferenced, had its
i18n key in all 19 `lang/*.json`, and was missing from the constructor's
member-init list -- so it held indeterminate memory and the game died on the
first rendered frame in a raid. Nothing about that looks wrong in review, so
the tool is a mechanical check for it: every config-value pointer in every
`module/impl/*.h` must actually be constructed.

THE FALSE POSITIVE, and it is the reason this file exists
---------------------------------------------------------
A STATIC member is not constructed in the member-init list, because there is
no instance to construct it for. It is ASSIGNED:

    s_handbook_reveal_unknown = handbook_reveal_unknown;

The tool used to ask a static for the init-list shape anyway, so it reported
every static as "not in the constructor init list" -- a false positive on a
perfectly wired pointer. A checker that cries wolf is a checker nobody
reads, which is this project's own rule applied in the other direction: the
tool reported a problem where there was none, and the tree carried a FAIL it
could not act on.

So a static is asked a DIFFERENT question -- is it assigned at all? -- and
the tool still catches a static that is never wired.

NEGATIVE CONTROLS: each one breaks the tool in a specific way and asserts
that the check notices.
"""

import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TOOL = ROOT / "tools" / "audit_config_pointers.py"

# The two shapes a header can carry.
HEADER = """#pragma once
#include "Module.h"

class {cls} : public Module {{
  public:
    {cls}(WorldModule* w) : Module("{name}", General, "{name}_sec"), world_(w) {{
        {constructed}
    }}
    void draw_menu_extra() override {{}}

  private:
    WorldModule* world_ = nullptr;
{declarations}
}};
"""

CPP = """#include "common.h"
#include "{cls}.h"

{cls}::{cls}(WorldModule* w) : Module("{name}", General, "{name}_sec"), world_(w) {{
    {constructed}
}}
"""


def run_tool(headers, cpps):
    """Run the tool against a temporary module/impl tree."""
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        impl = root / "TarkovAddons" / "module" / "impl"
        impl.mkdir(parents=True)
        for name, text in headers.items():
            (impl / name).write_text(text, encoding="utf-8")
        for name, text in cpps.items():
            (impl / name).write_text(text, encoding="utf-8")
        # The tool resolves its root from its OWN location, so it is copied
        # into the tree rather than run from the repo.
        tool = root / "tools" / "audit_config_pointers.py"
        tool.parent.mkdir(parents=True)
        tool.write_text(TOOL.read_text(encoding="utf-8"), encoding="utf-8")
        run = subprocess.run([sys.executable, str(tool)], capture_output=True,
                             text=True, timeout=120)
        return run.returncode, run.stdout + run.stderr


class TestConfigPointerAudit(unittest.TestCase):
    def test_a_wired_pointer_is_clean(self):
        code, out = run_tool(
            {"Demo.h": HEADER.format(
                cls="Demo", name="Demo",
                constructed="        show_cone(conf(new CheckboxValue(\"demo_cone\")));",
                declarations="    CheckboxValue* show_cone;")},
            {"Demo.cpp": CPP.format(
                cls="Demo", name="Demo",
                constructed="    show_cone(conf(new CheckboxValue(\"demo_cone\")));")})
        self.assertEqual(code, 0, f"the tool did not pass a wired pointer:\n{out}")
        self.assertIn("OK", out)

    def test_an_unwired_pointer_is_caught(self):
        """The failure the tool exists for."""
        code, out = run_tool(
            {"Demo.h": HEADER.format(
                cls="Demo", name="Demo",
                constructed="        // nothing constructed",
                declarations="    CheckboxValue* show_cone;")},
            {"Demo.cpp": CPP.format(
                cls="Demo", name="Demo", constructed="    // nothing constructed")})
        self.assertEqual(code, 1, f"the tool passed an unwired pointer:\n{out}")
        self.assertIn("show_cone", out)

    def test_a_wired_static_is_clean(self):
        """THE FALSE POSITIVE.

        A static is ASSIGNED, not constructed in the init list, and asking it
        for the init-list shape reports a perfectly wired pointer as broken.
        """
        code, out = run_tool(
            {"Demo.h": HEADER.format(
                cls="Demo", name="Demo",
                constructed="        reveal(conf(new CheckboxValue(\"demo_reveal\")));",
                declarations=(
                    "    static CheckboxValue* s_reveal;\n"
                    "    CheckboxValue* reveal;"))},
            {"Demo.cpp": CPP.format(
                cls="Demo", name="Demo",
                constructed=(
                    "    reveal(conf(new CheckboxValue(\"demo_reveal\")));\n"
                    "    s_reveal = reveal;"))})
        self.assertEqual(
            code, 0,
            f"the tool reported a WIRED static as unconstructed:\n{out}\n"
            "A static is assigned, not constructed in the member-init list -- "
            "there is no instance to construct it for.")

    def test_an_unwired_static_is_caught(self):
        """The static case is not a hole in the check.

        A static that is never assigned is exactly as broken as a member that
        is never constructed: it holds a null, and the query that reads it
        cannot tell that from "not yet built".
        """
        code, out = run_tool(
            {"Demo.h": HEADER.format(
                cls="Demo", name="Demo",
                constructed="        reveal(conf(new CheckboxValue(\"demo_reveal\")));",
                declarations=(
                    "    static CheckboxValue* s_reveal;\n"
                    "    CheckboxValue* reveal;"))},
            {"Demo.cpp": CPP.format(
                cls="Demo", name="Demo",
                constructed="    reveal(conf(new CheckboxValue(\"demo_reveal\")));")})
        self.assertEqual(
            code, 1,
            f"the tool passed a static that is never assigned:\n{out}")

    def test_the_shipped_tree_is_clean(self):
        """The tree itself, with the real tool.

        The shipped tree is the thing the tool is for, and a FAIL there is a
        real problem -- so it is checked rather than assumed.
        """
        run = subprocess.run([sys.executable, str(TOOL)], capture_output=True,
                             text=True, timeout=300, cwd=str(ROOT))
        self.assertEqual(
            run.returncode, 0,
            f"the audit of the shipped tree is not clean:\n{run.stdout}\n{run.stderr}")


if __name__ == "__main__":
    unittest.main()
