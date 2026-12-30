import re
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
GLOBALS = ROOT / "TarkovAddons" / "util" / "globals.h"


def live_credits_block() -> str:
    source = GLOBALS.read_text(encoding="utf-8")
    source = re.sub(r"//.*?$|/\*.*?\*/", "", source, flags=re.MULTILINE | re.DOTALL)
    return source.split("inline constexpr Credit k_credits[] = {", 1)[1].split("};", 1)[0]


def test_current_menu_collaboration_is_credited():
    credits = live_credits_block()
    assert '"OfficialChaos"' in credits
    assert "Responsive menu overhaul: Raid Dashboard, quick access and favorites, section navigation" in credits
    assert "consistent card spacing, collapse styling, aligned controls, wrapped text, and layout regression checks" in credits
    assert "automatic Gym success and the default-on PvE-only mode lock" in credits
    assert "Shared ideas" not in credits
    assert '"agars + OpenAI Codex"' not in credits
