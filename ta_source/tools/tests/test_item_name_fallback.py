"""An item's name may not stick as "item_mod", and a locale miss must be proven.

Reported symptom: from the SECOND raid of a session onward, item labels can read
"item_mod" -- EspModule's sentinel for "could not read this item". Two separate
ways to get there, and both are pinned here:

  * the ground-loot scan resolved a name ONCE per Il2CppObject* and then only
    refreshed the price, so a first sighting that landed in the raid-start
    locale rebuild painted that item for the rest of the raid;
  * the locale layer cached an EMPTY answer produced by a table that was still
    being rebuilt. "Entry absent" and "table not loaded" return the same empty
    string, so a negative may only be cached once the table has proven itself.

A THIRD way, reported after the first two were fixed, and it is not the
sentinel: labels can read the template's DESIGN NAME ("g_..."). Measured on the
1.3.0 client's Russian table (6844 ids): 1062 ids carry `"<id> ShortName": ""`
-- the key exists and answers nothing -- and 717 of those carry a real
`"<id> Name"`. The short-name lookup therefore returns empty for those items,
and the chain fell through to the template's own ShortName FIELD, which holds
the design name. A short name that is empty must fall back to the localized FULL
name, and a template-field fallback must never be cached as the item's name.

That last clause is the rule the whole file now turns on, and it has FOUR
places to hold, because a name reaches the screen by four routes: EspModule's
resolver (template id keyed, held for the process), eft_api's display resolver
(quest labels and container rows), the ground-loot scan's table (item object
keyed, held until the raid ends), and the locale layer below all of them
(content keyed, held -- so a cached MISS there also outlives its reason).
Which is why the raid boundary drops cached misses and re-arms the proven-table
latch: a name cannot become untrue, but a negative taken while the table was
filling can be wrong the moment it finishes.

Every check is a pure function of source text with a negative control beside it:
the same predicate is run against a deliberately reverted snippet and must go
RED. That is the only thing that distinguishes a check from a comment -- this
tree has shipped checks that passed while comparing nothing.

Comments are stripped before every scan. `test_profile_path.py` matched its own
fix's explanatory comment and passed 10/10 against reverted code; the prose here
quotes both `"item_mod"` and the old call, so it would do the same.
"""
import re
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
ESP = REPO / "TarkovAddons/module/impl/EspModule.cpp"
API = REPO / "TarkovAddons/module/eft_api.h"

SENTINEL = '"item_mod"'


def strip_comments(text: str) -> str:
    return re.sub(r"//[^\n]*", "", re.sub(r"/\*.*?\*/", "", text, flags=re.S))


def function_body(text: str, signature: str) -> str:
    """The braced body of the definition of `signature`, comments assumed out.

    Whitespace in `signature` is matched as any whitespace, so a declaration
    that gets re-wrapped does not read as "definition not found".
    """
    pattern = r"\s*".join(re.escape(part) for part in signature.split())
    m = re.search(pattern + r"\s*\{", text)
    assert m, "definition not found: %s" % signature
    opening = m.end() - 1
    depth = 0
    for i in range(opening, len(text)):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                return text[opening:i + 1]
    raise AssertionError("unbalanced braces after %s" % signature)


def braced_at(text: str, index: int) -> str:
    """The brace-matched block whose opening brace is the first one at/after index."""
    opening = text.index("{", index)
    depth = 0
    for i in range(opening, len(text)):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                return text[opening:i + 1]
    raise AssertionError("unbalanced braces at offset %d" % index)


def read(path: Path) -> str:
    return strip_comments(path.read_text(encoding="utf-8", errors="replace"))


# ---- the ground-loot scan -------------------------------------------------

LOT_IDENTIFY = 'TA_ZONE_N("esp_scan::loot_identify")'
LOT_SIDEQUEST = "const bool in_sidequest = sidequest_wants(item_template_id)"

RETRY_IF = re.compile(
    r"if\s*\(\s*item_name\.empty\(\)\s*\|\|\s*item_name\s*==\s*" + SENTINEL + r"\s*\)")


def loot_region(text: str) -> str:
    start = text.index(LOT_IDENTIFY)
    return text[start:text.index(LOT_SIDEQUEST, start)]


def first_sighting_window(region: str) -> str:
    """From the end of the cache-hit branch to the cache store: the else-branch
    that names an item the scan is seeing for the first time."""
    retry = RETRY_IF.search(region)
    assert retry, "the cached-sentinel retry is gone from the loot scan"
    after_retry = region.index(braced_at(region, retry.start()))
    store = region.index("item_info_cache[item_obj] = {")
    assert store > after_retry, "cache store is no longer after the cache-hit branch"
    return region[after_retry:store]


def first_sighting_uses_shared_resolver(region: str) -> bool:
    try:
        window = first_sighting_window(region)
    except AssertionError:
        return False
    return ("resolve_localized_item_name(item_obj, item_template_id" in window
            and "try_get_item_short_name_for_template_id(" not in window)


def cached_sentinel_is_retried(region: str) -> bool:
    m = RETRY_IF.search(region)
    if not m:
        return False
    block = braced_at(region, m.start())
    return ("resolve_localized_item_name" in block
            and "cache_it->second.name" in block)


def test_the_loot_scan_names_items_through_the_shared_resolver():
    text = read(ESP)
    region = loot_region(text)
    assert "auto cache_it = item_info_cache.find(item_obj)" in region, (
        "scanner located the wrong region: no item_info_cache lookup inside "
        "loot_identify")
    assert first_sighting_uses_shared_resolver(region), (
        "the ground-loot scan's first sighting no longer resolves through "
        "EspModule::resolve_localized_item_name(item_obj, item_template_id). "
        "That resolver carries the display-name fallback; a bare key lookup "
        "means one miss is cached as the item's name for the raid.")


def test_the_first_sighting_check_fails_on_the_old_code():
    """Negative control: put the previous line back and the check must go red.

    Only the FIRST sighting reverts; the retry branch keeps its call, which is
    the shape the old code actually had.
    """
    text = read(ESP)
    region = loot_region(text)
    window = first_sighting_window(region)
    reverted = re.sub(
        r"item_name = resolve_localized_item_name\(item_obj, item_template_id[^;]*\);",
        "item_name = eft_api::try_get_item_short_name_for_template_id(item_template_id);",
        window, count=1)
    assert reverted != window, "the first-sighting call moved; rebuild this control"
    control = region.replace(window, reverted, 1)
    assert not first_sighting_uses_shared_resolver(control), (
        "the first-sighting check still passes on the old bare-key lookup -- it "
        "is not measuring what it claims")


def test_the_ground_loot_scan_retries_a_cached_sentinel():
    text = read(ESP)
    region = loot_region(text)
    assert cached_sentinel_is_retried(region), (
        "the ground-loot scan no longer retries a cached empty/\"item_mod\" "
        "name. Without it a single failed lookup is that item's label for the "
        "whole raid, because the cache hit reused the stored name.")


def test_the_retry_check_fails_when_the_sentinel_arm_is_removed():
    """Negative control: drop the `== "item_mod"` arm and the check must go red."""
    text = read(ESP)
    region = loot_region(text)
    control = RETRY_IF.sub("if (item_name.empty())", region, count=1)
    assert control != region, "the retry condition moved; rebuild this control"
    assert not cached_sentinel_is_retried(control), (
        "the retry check still passes with the sentinel arm removed -- a cached "
        "\"item_mod\" would then be final, which is the reported symptom")


# A TEMPLATE-FIELD NAME IS NOT HELD FOR THE RAID.
#
# item_info_cache is keyed by the item OBJECT and lives until the raid ends, so
# whatever it stores is that label until the player extracts. A localized name
# belongs there; the template's raw field does not -- it is what the resolver
# hands back when the locale table could not answer, which is precisely the
# state that recovers a second later. Storing it makes a transient miss look
# like a name, and nothing would ever ask again. The scan asks the resolver
# whether its answer was localized and stores nothing when it was not, so the
# existing retry branch picks the item up on the next sweep.
LOOT_STORE = re.compile(r"item_info_cache\[item_obj\]\s*=\s*\{\s*item_name\b")


def loot_scan_keeps_stand_ins_out_of_the_cache(region: str) -> list:
    problems = []
    asked = region.count("resolve_localized_item_name(item_obj, item_template_id, &")
    if asked != 2:
        problems.append(
            "the scan resolves a name in two places and both must ask whether the "
            "answer was localized; %d of 2 do" % asked)
    if LOOT_STORE.search(region):
        problems.append(
            "the first sighting stores the name even when it is the template's raw "
            "field, so a lookup that could not run is the label for the whole raid")
    return problems


def test_a_loot_row_holds_no_stand_in_name():
    problems = loot_scan_keeps_stand_ins_out_of_the_cache(loot_region(read(ESP)))
    assert not problems, "\n  ".join(problems)


def test_the_stand_in_check_fails_when_the_name_is_stored_unchecked():
    """Negative control: store the resolver's answer whatever it is."""
    text = read(ESP)
    region = loot_region(text)
    control = re.sub(r"item_info_cache\[item_obj\]\s*=\s*\{\s*\w+",
                     "item_info_cache[item_obj] = {item_name", region, count=1)
    assert control != region, "the loot cache store moved; rebuild this control"
    problems = loot_scan_keeps_stand_ins_out_of_the_cache(control)
    assert any("stores the name even when" in p for p in problems), problems


# ---- the one place a name is decided --------------------------------------

RESOLVER = ("std::string EspModule::resolve_localized_item_name"
            "(Il2CppObject *item_obj, const std::string &template_id, "
            "bool *is_localized)")


def resolver_has_display_fallback_and_retry(src: str) -> bool:
    try:
        body = function_body(src, RESOLVER)
    except AssertionError:
        return False
    return ("try_get_item_display_name(item_obj)" in body
            and "cached_it->second.empty()" in body
            and "cached_it->second != " + SENTINEL in body)


def test_the_shared_resolver_falls_back_and_retries():
    text = read(ESP)
    assert resolver_has_display_fallback_and_retry(text), (
        "resolve_localized_item_name must (a) fall back to the game's own "
        "template name when the locale key answers nothing and (b) treat a "
        "cached empty/\"item_mod\" as a failure to retry rather than a name.")


def test_the_resolver_check_fails_without_the_display_fallback():
    text = read(ESP)
    body = function_body(text, RESOLVER)
    control = text.replace(body, body.replace("eft_api::try_get_item_display_name(item_obj)",
                                               "std::string{}"), 1)
    assert not resolver_has_display_fallback_and_retry(control), (
        "the resolver check passes with the display-name fallback removed")


def test_the_resolver_check_fails_without_the_sentinel_retry():
    text = read(ESP)
    body = function_body(text, RESOLVER)
    control = text.replace(
        body, body.replace(" && cached_it->second != " + SENTINEL, "", 1), 1)
    assert control != body, "the sentinel arm moved; rebuild this control"
    assert not resolver_has_display_fallback_and_retry(control), (
        "the resolver check passes with the cached-failure retry removed")


def resolver_caches_only_a_localized_name(src: str) -> list:
    """A raw-template fallback is for the frame, not for the item's lifetime."""
    try:
        body = function_body(src, RESOLVER)
    except AssertionError:
        return ["resolve_localized_item_name is gone"]
    problems = []
    fallback = "return eft_api::try_get_item_display_name(item_obj);"
    if fallback not in body:
        problems.append(
            "the display-name fallback is no longer returned directly, so the "
            "template's raw field can be stored as the item's name")
    stores = [m.start() for m in re.finditer(r"template_name_cache_\s*\[", body)]
    if len(stores) > 1:
        problems.append(
            "template_name_cache_ is written from more than one place (%d); the "
            "one write must be the localized answer" % len(stores))
    fallback_at = body.find(fallback)
    if stores and fallback_at != -1 and stores[0] < fallback_at:
        problems.append("the name cache is written before the fallback is returned")
    return problems


def test_a_template_field_fallback_is_never_cached_as_the_name():
    problems = resolver_caches_only_a_localized_name(read(ESP))
    assert not problems, (
        "an item's name can come from the template's raw field (the design name, "
        "\"g_...\"), which is a stand-in for the frame and not a name:\n  "
        + "\n  ".join(problems))


def test_the_no_cache_check_fails_when_the_fallback_is_assigned():
    """Negative control: turn the direct return into an assignment the cache can
    store, which is the shape that made a bad lookup stick."""
    src = read(ESP)
    body = function_body(src, RESOLVER)
    control_body = body.replace(
        "return eft_api::try_get_item_display_name(item_obj);",
        "name = eft_api::try_get_item_display_name(item_obj);", 1)
    assert control_body != body, "the fallback return moved; rebuild this control"
    problems = resolver_caches_only_a_localized_name(src.replace(body, control_body, 1))
    assert any("no longer returned directly" in p for p in problems), problems


# The SAME DECISION, written a second time: the header's own display-name
# resolver, which the quest labels and the container rows use. It has the same
# shape and therefore the same defect -- an empty localized lookup assigned into
# the same local that is then written to template_display_cache, which the
# raid-boundary rule holds for the process. "One decision lives in one place"
# would merge these; this tree keeps eft_api free of EspModule, so the rule is
# checked here twice instead of assumed to have been copied.
DISPLAY = ("inline std::string try_get_item_localized_display_name"
           "(Il2CppObject* item_obj)")


def display_name_caches_only_a_localized_name(src: str) -> list:
    try:
        body = function_body(src, DISPLAY)
    except AssertionError:
        return ["try_get_item_localized_display_name is gone"]
    problems = []
    fallback = "return try_get_item_display_name(item_obj);"
    if fallback not in body:
        problems.append(
            "the display-name fallback is no longer returned directly, so the "
            "template's raw field can be stored as the item's name")
    stores = [m.start() for m in re.finditer(r"template_display_cache\(\)\s*\[", body)]
    if len(stores) > 1:
        problems.append(
            "template_display_cache is written from more than one place (%d); the "
            "one write must be the localized answer" % len(stores))
    fallback_at = body.find(fallback)
    if stores and fallback_at != -1 and stores[0] < fallback_at:
        problems.append("the display cache is written before the fallback is returned")
    return problems


def test_the_header_display_resolver_never_caches_a_template_field_name():
    problems = display_name_caches_only_a_localized_name(read(API))
    assert not problems, (
        "quest labels and container rows can be given the template's raw design "
        "name (\"g_...\") for the rest of the process:\n  " + "\n  ".join(problems))


def test_the_header_display_cache_check_fails_when_the_fallback_is_assigned():
    src = read(API)
    body = function_body(src, DISPLAY)
    control_body = body.replace(
        "return try_get_item_display_name(item_obj);",
        "display_name = try_get_item_display_name(item_obj);", 1)
    assert control_body != body, "the fallback return moved; rebuild this control"
    problems = display_name_caches_only_a_localized_name(src.replace(body, control_body, 1))
    assert any("no longer returned directly" in p for p in problems), problems


# ---- a short name can legitimately be absent -------------------------------
#
# The key EXISTS and answers nothing, which is not the same as "no such key":
# the measured Russian table has 1062 such ids, 717 of which carry a real full
# name. Falling through to the template's own field labels exactly those items
# with their design name ("g_..."). The full name is the correct stand-in for a
# label, and it is localized.

SHORT_NAME = ("inline std::string try_get_item_short_name_for_template_id"
              "(const std::string& template_id)")


def short_name_fallback_order(src: str) -> list:
    try:
        body = function_body(src, SHORT_NAME)
    except AssertionError:
        return ["try_get_item_short_name_for_template_id is gone"]
    problems = []
    short_at = body.find('template_id + " ShortName"')
    full_at = body.find('template_id + " Name"')
    chain_at = body.find("try_localize_game_key(template_id)")
    if short_at == -1:
        problems.append("the exact ShortName key is no longer asked for")
    if full_at == -1:
        problems.append(
            "no full-name fallback: an item whose ShortName entry is empty is "
            "labelled with the template's raw design name (\"g_...\")")
    elif chain_at != -1 and full_at > chain_at:
        problems.append(
            "the full-name fallback sits after the generic chain, whose bare-id "
            "steps cannot answer for an item id")
    if short_at != -1 and full_at != -1 and full_at < short_at:
        problems.append("the full name is tried before the short name")
    return problems


def test_a_short_name_falls_back_to_the_localized_full_name():
    problems = short_name_fallback_order(read(API))
    assert not problems, "\n  ".join(problems)


def test_the_short_name_check_fails_without_the_full_name_fallback():
    """Negative control: the pre-fix body asked for the short name and then went
    straight to the generic chain."""
    src = read(API)
    body = function_body(src, SHORT_NAME)
    without = re.sub(
        r'if \(const std::string full = try_localize_exact_game_key'
        r'\(template_id \+ " Name"\); !full\.empty\(\)\)\s*\{[^}]*\}', "", body, count=1)
    assert without != body, "the full-name fallback moved; rebuild this control"
    problems = short_name_fallback_order(src.replace(body, without, 1))
    assert any("no full-name fallback" in p for p in problems), problems


def test_the_short_name_check_fails_when_the_full_name_is_tried_last():
    """Negative control: the same two lookups, ordered so the chain runs first."""
    src = read(API)
    body = function_body(src, SHORT_NAME)
    block = re.search(
        r'if \(const std::string full = try_localize_exact_game_key'
        r'\(template_id \+ " Name"\); !full\.empty\(\)\)\s*\{[^}]*\}', body)
    assert block, "the full-name fallback moved; rebuild this control"
    chain = "        return try_localize_game_key(template_id);"
    assert chain in body, "the chain's last step moved; rebuild this control"
    moved = body.replace(block.group(0), "", 1).replace(chain, chain + "\n" + block.group(0), 1)
    problems = short_name_fallback_order(src.replace(body, moved, 1))
    assert any("after the generic chain" in p for p in problems), problems


# ---- the locale layer -----------------------------------------------------

# Each function that may CACHE A NEGATIVE, and the line that writes one. The
# conclusive-miss guard has to come before that write, or the negative is stored
# without ever asking whether the table could answer. The third field says
# whether the function keeps a single `result` local: the chain in
# try_localize_game_key holds each stage in its own `if` initialiser instead, so
# the "proves the table on a hit" arm does not apply to it.
NEGATIVE_STORES = {
    "try_localize_key":
        ("inline std::string try_localize_key(const std::string& key)",
         "localization_lookup_cache()[key] = result", True),
    "try_parse_localization":
        ("inline std::string try_parse_localization(const std::string& key)",
         "localization_lookup_cache()[cache_key] = result", True),
    "try_localize_game_key":
        ("inline std::string try_localize_game_key(const std::string& key)",
         "game_key_cache()[key] = {}", False),
}


def unguarded_negative_stores(src: str) -> list:
    problems = []
    for name, (signature, store, has_result_local) in NEGATIVE_STORES.items():
        try:
            body = function_body(src, signature)
        except AssertionError:
            problems.append("%s: definition not found" % name)
            continue
        guard = body.find("localization_miss_is_conclusive")
        store_at = body.find(store)
        if guard == -1:
            problems.append("%s: no conclusive-miss guard" % name)
        elif store_at == -1:
            problems.append("%s: negative store not found (%s)" % (name, store))
        elif guard > store_at:
            problems.append("%s: stores the negative before asking whether it "
                            "is conclusive" % name)
        if "provisional_miss" not in body:
            problems.append("%s: cannot report an inconclusive lookup" % name)
        if has_result_local:
            empty_at = body.find("result.empty()")
            proven_at = body.find("localization_has_resolved().store(true")
            if empty_at == -1 or proven_at < empty_at:
                problems.append("%s: does not mark the table as proven on a hit" % name)
    return problems


def test_localization_negatives_need_a_proven_table():
    problems = unguarded_negative_stores(read(API))
    assert not problems, (
        "an empty locale answer is cached without evidence that the table could "
        "answer. That is how a raid-start rebuild turns into a permanent miss "
        "for every key it touched:\n  " + "\n  ".join(problems))


def test_the_locale_guard_check_fails_when_the_guard_is_removed():
    """Negative control: disarm the guard in one function; the check must name it."""
    src = read(API)
    body = function_body(src, NEGATIVE_STORES["try_localize_key"][0])
    disarmed = body.replace("!detail::localization_miss_is_conclusive(manager)", "false", 1)
    assert disarmed != body, "the guard moved; rebuild this control"
    problems = unguarded_negative_stores(src.replace(body, disarmed, 1))
    assert any("try_localize_key" in p for p in problems), (
        "removing try_localize_key's guard did not fail the check: %r" % (problems,))


# ---- the pre-raid allocation gate -----------------------------------------
#
# A pre-raid lookup must not allocate. The manager exists in the main menu, so
# the manager-only check used to pass and then allocate an Il2CppString per key
# (~6000 keys, retried every TTL) for a table the raid transition is about to
# rebuild -- the pre-raid GC-pressure loop. The manager acquisition now goes
# through try_get_raid_localization_manager(), which also requires
# game_state::is_in_raid, so a pre-raid call returns a TTL-limited miss BEFORE
# il2cpp_string_new.
#
# try_localize_key allocates NOTHING anymore: it reads LocalizationManager's
# _locales dictionary directly (see the "direct _locales read" block in
# eft_api.h), so it has no il2cpp_string_new of its own and `allocates` is
# False. try_parse_localization and has_valid_localization still allocate a
# managed string to call ParseLocalization / HasValidLocalization.
#
# try_localize_game_key allocates transitively (each fallback step goes through
# try_localize_key / try_parse_localization), so it is gated but carries no
# il2cpp_string_new of its own.
GATED_ALLOCATORS = {
    "try_localize_key":
        ("inline std::string try_localize_key(const std::string& key)", False),
    "try_parse_localization":
        ("inline std::string try_parse_localization(const std::string& key)", True),
    "has_valid_localization":
        ("inline bool has_valid_localization(const std::string& key)", True),
    "try_localize_game_key":
        ("inline std::string try_localize_game_key(const std::string& key)", False),
}


def allocation_is_raid_gated(src: str) -> list:
    problems = []
    for name, (signature, allocates) in GATED_ALLOCATORS.items():
        try:
            body = function_body(src, signature)
        except AssertionError:
            problems.append("%s: definition not found" % name)
            continue
        gate = body.find("try_get_raid_localization_manager")
        if gate == -1:
            problems.append("%s: does not acquire the manager through the "
                            "raid gate" % name)
            continue
        if allocates:
            alloc = body.find("il2cpp_string_new")
            if alloc == -1:
                problems.append("%s: allocation site missing" % name)
            elif alloc < gate:
                problems.append("%s: allocates an Il2CppString before the "
                                "raid gate" % name)
    return problems


def test_localization_allocation_is_raid_gated():
    problems = allocation_is_raid_gated(read(API))
    assert not problems, (
        "a localization helper can allocate an Il2CppString pre-raid (the "
        "manager is present in the menu, so the manager-only check passes and "
        "then allocates a string per key for a table the raid is about to "
        "rebuild):\n  " + "\n  ".join(problems))


def test_the_gate_check_fails_when_the_gate_is_bypassed():
    """Negative control: acquire the raw manager in try_localize_key and the
    check must name it."""
    src = read(API)
    body = function_body(src, GATED_ALLOCATORS["try_localize_key"][0])
    bypassed = body.replace(
        "try_get_raid_localization_manager()", "try_get_localization_manager()", 1)
    assert bypassed != body, "the gate call moved; rebuild this control"
    problems = allocation_is_raid_gated(src.replace(body, bypassed, 1))
    assert any("try_localize_key" in p for p in problems), (
        "bypassing try_localize_key's raid gate did not fail the check: %r"
        % (problems,))


# A raid transition forgets what it invalidates and nothing else. The split is
# the decision, so it is the thing checked: a table whose KEY is the game's data
# (a locale key, a template id, a location id, a role) maps to the game's own
# text and cannot change while the process runs; a table whose key is a raw
# IL2CPP object address is pointing at a different object next raid.
#
# A cached MISS is neither. It is an observation of the locale TABLE, which the
# transition rebuilds -- and the observation was often taken while it was
# rebuilding, i.e. before it could answer. So the empty entries go, the resolved
# ones stay, and the "this table has answered" latch is re-armed: without that,
# the next rebuild is indistinguishable from a loaded table and a transient
# empty answer is final for the process.
CONTENT_KEYED = [
    "localization_lookup_cache", "role_label_cache", "game_key_cache",
    "template_display_cache", "location_display_cache",
]
OBJECT_KEYED = ["exfil_display_cache", "transit_display_cache", "container_display_cache"]
MISS_HOLDING = ["localization_lookup_cache", "game_key_cache"]


def raid_boundary_split(src: str) -> list:
    try:
        body = function_body(src, "inline void clear_object_display_caches()")
    except AssertionError:
        return ["clear_object_display_caches is gone; the split has no home"]
    problems = []
    for table in OBJECT_KEYED:
        if table + "().clear()" not in body:
            problems.append("%s survives a raid: its keys are object addresses, "
                            "which the next raid hands to a different object" % table)
    for table in CONTENT_KEYED:
        if table + "().clear()" in body:
            problems.append("%s is forgotten per raid: its key is content and its "
                            "value is the game's own text, so re-resolving it can "
                            "only produce the same string again" % table)
    for table in MISS_HOLDING:
        if "drop_cached_misses(detail::" + table + "())" not in body:
            problems.append("%s keeps its EMPTY entries across a raid; a miss is an "
                            "observation of a table the transition replaces, not a "
                            "name" % table)
    if "localization_has_resolved().store(false" not in body:
        problems.append("the proven-table latch is not re-armed at the raid "
                        "boundary, so the next rebuild cannot be told apart from "
                        "a table that has already answered")
    return problems


def test_a_raid_transition_forgets_objects_and_misses_not_names():
    problems = raid_boundary_split(read(API))
    assert not problems, (
        "the raid-boundary clear no longer matches the one rule it exists to "
        "express:\n  " + "\n  ".join(problems))


def test_the_split_check_fails_when_a_name_cache_is_cleared_again():
    """Negative control: put one content-keyed table back into the clear."""
    src = read(API)
    body = function_body(src, "inline void clear_object_display_caches()")
    control_body = body.replace(
        "{", "{\n        detail::game_key_cache().clear();", 1)
    problems = raid_boundary_split(src.replace(body, control_body, 1))
    assert any("game_key_cache" in p for p in problems), (
        "clearing game_key_cache per raid did not fail the split check: %r" % (problems,))


def test_the_split_check_fails_when_an_object_cache_is_held():
    """Negative control: stop clearing a pointer-keyed table."""
    src = read(API)
    body = function_body(src, "inline void clear_object_display_caches()")
    control_body = body.replace("detail::transit_display_cache().clear();", "", 1)
    assert control_body != body, "the transit clear moved; rebuild this control"
    problems = raid_boundary_split(src.replace(body, control_body, 1))
    assert any("transit_display_cache" in p for p in problems), (
        "holding transit_display_cache across a raid did not fail the split "
        "check: %r" % (problems,))


def esp_holds_names(src: str) -> list:
    try:
        body = function_body(src, "void EspModule::clear_runtime_cache()")
    except AssertionError:
        return ["EspModule::clear_runtime_cache is gone"]
    problems = []
    if "eft_api::clear_object_display_caches()" not in body:
        problems.append("clear_runtime_cache no longer asks eft_api to forget "
                        "the pointer-keyed display caches")
    if "item_info_cache.clear()" not in body:
        problems.append("item_info_cache is keyed by the item object and must be "
                        "dropped per raid")
    if "template_name_cache_.clear()" in body:
        problems.append("template_name_cache_ is forgotten per raid; it is keyed "
                        "by template id and holds the game's own text")
    return problems


def test_the_esp_holds_names_and_forgets_object_rows():
    """The ESP's own caches follow the same split: template_name_cache_ is keyed
    by template id and held, item_info_cache is keyed by the item object and
    dropped."""
    problems = esp_holds_names(read(ESP))
    assert not problems, "\n  ".join(problems)


def test_the_esp_hold_check_fails_when_the_name_cache_is_dropped():
    src = read(ESP)
    body = function_body(src, "void EspModule::clear_runtime_cache()")
    control_body = body.replace(
        "item_info_cache.clear();",
        "item_info_cache.clear();\n        template_name_cache_.clear();", 1)
    assert control_body != body, "the item_info_cache clear moved; rebuild this control"
    problems = esp_holds_names(src.replace(body, control_body, 1))
    assert any("template_name_cache_" in p for p in problems), (
        "clearing template_name_cache_ per raid did not fail the check: %r" % (problems,))


def test_the_table_probe_is_plausibility_only():
    """The offset is from one build's ISIL; the code must check the pointer, not
    trust the field position."""
    src = read(API)
    body = function_body(src, "inline bool localization_manager_has_table(Il2CppObject* manager)")
    assert "0x38" in body, "the locale-table field offset disappeared"
    assert "!manager" in body, "the probe dereferences a null manager"
    assert "is_il2cpp_object_likely_valid(table)" in body, (
        "the table pointer is dereferenced without a validity check -- on a "
        "build that moved the field this reads arbitrary memory")


if __name__ == "__main__":
    import sys
    import pytest
    sys.exit(pytest.main([__file__, "-v"]))
