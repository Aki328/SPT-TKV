from __future__ import annotations

import copy
import json
import re
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
MANIFEST = REPO / "compatibility" / "profiles" / "1.3.5.0.48914" / "manifest.json"

EXPORTS = {
    "il2cpp_array_new": "WfD1EVqxncS1777h4gy6EnUu9b6EXwrCMH7c4yUi37VZrvEWt9ie6VNRui2DZWK0",
    "il2cpp_class_from_name": "E1EA2fn34UwDc57jWXNqjOrggr4UuRJsk5jdZFmS0zsI5krp3xDsPhI6JxtKkDJm",
    "il2cpp_class_get_fields": "rQ9VGNmE1yPBulgkAllkNbagRgM5JFdouZ8dNZSCVxiAG0dg70ebjddtQ2dzaq5v",
    "il2cpp_class_get_interfaces": "p4WgFFhDMez8CPM9qqCH66mq2UT20xnIMyhTasKXf32nX51QnTqzssovSGoUVpNo",
    "il2cpp_class_get_methods": "FMJfKJuB7WRzCe6rSG3wMCCA5xiVNz4be4GRiZW2tO25D9JYm3pZxo2ijiknAJYI",
    "il2cpp_class_get_nested_types": "rBhEmdGLDTzp3KK0cG8SBbfqWPwUVtBECWefTI43tDIzOXzgsnwEsm4uw0SGQV0k",
    "il2cpp_class_get_field_from_name": "TgzlLpLLm5XkB8Loqvdaf0nq9N3uaStlLvyc3YxqsQyiuR5wBNg0Skzb3il8wqLE",
    "il2cpp_class_get_method_from_name": "TPuHIoi3Ubc7KH75XuIUkfOZcyHaOJBU0udXPbq8Uvevm4IMkozgaeyXbEFjQiol",
    "il2cpp_domain_assembly_open": "NDTY9WrayqvZU4ChhjfwjBcH3kyOGBChLGkpSUSWzk8gwVUprjNcS6WtAm5ZyMD6",
    "il2cpp_domain_get_assemblies": "PoooUmywAs79C6khzjxxXAyOT0YGZ2yWQbsiGFEeUrLz9W0EcXAppgjxZKE3x2HI",
    "il2cpp_field_get_value_object": "zq5XjcoVuAbGWooUYAqxerRKlgDOgSlnvHcEErF0IJ1yITLTyi0mJEonIvLdJKPL",
    "il2cpp_field_static_get_value": "Ptj2DxAzKTsAX6Jwy6de3QCeotKV92zHVO4t9OmW53HJdk3rYrZSMLfh0fOjXPzS",
    "il2cpp_field_static_set_value": "qUPjbqwTTrj9j3bezs7ScR4jIXD4ac9qEZpsEUpH4f8vCg76eKUESRPM0FKoWCTR",
    "il2cpp_object_new": "fPXTBPnJqX6WmghlHbxWbBSCQxuDlr9RQNga2RXuQuAbHeJY55BpBldP6vdduTy8",
    "il2cpp_runtime_class_init": "UYQGidsC7oEdQAMTx6Hef93VEA6wetyUoilgRiLcw2AyYbHj8JzHLCO444bSg5xN",
    "il2cpp_string_new": "mmT3bQHRfPV30m445RYFtdj2UvN26koA3BbXLduxzd1s2oEOjxXosmTkd1iQcOV5",
    "il2cpp_type_get_object": "wJvT06ZOK6ooOHBYO1o3AH0GjwQ2ZnoEdRbhdw4OhhGl5vXMSKmlq3d2TYKEp7Zw",
}


def _manifest() -> dict:
    return json.loads(MANIFEST.read_text(encoding="utf-8"))


def _strip_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.DOTALL)
    return re.sub(r"//[^\n]*", " ", text)


def test_build_outputs_the_single_merged_mod() -> None:
    cmake = _strip_comments((REPO / "TarkovAddons" / "CMakeLists.txt").read_text(encoding="utf-8"))
    properties = re.search(
        r"set_target_properties\(TarkovAddons PROPERTIES(?P<body>.*?)\)", cmake, re.DOTALL
    )
    assert properties is not None
    assert re.search(r"\bOUTPUT_NAME\s+TarkovAddons\b", properties.group("body"))
    assert re.search(r"\bPDB_NAME\s+TarkovAddons\b", properties.group("body"))

    project = (REPO / "TarkovAddons" / "TarkovAddons.vcxproj").read_text(encoding="utf-8")
    project = re.sub(r"<!--.*?-->", " ", project, flags=re.DOTALL)
    assert re.search(r"<TargetName>TarkovAddons</TargetName>", project)
    assert "stage2=TarkovAddons.dll" in (REPO / "TarkovAddons" / "launcher.cfg").read_text(encoding="utf-8")


def test_deploy_and_runtime_paths_use_the_mod_name() -> None:
    module_paths = _strip_comments((REPO / "shared" / "module_paths.h").read_text(encoding="utf-8"))
    assert 'GetModuleHandleW(L"TarkovAddons.dll")' in module_paths
    assert 'GetModuleHandleW(L"TarkovAddonsMod.dll")' not in module_paths

    pricing = _strip_comments((REPO / "TarkovAddons" / "module" / "item_pricing.h").read_text(encoding="utf-8"))
    minimap = _strip_comments((REPO / "TarkovAddons" / "module" / "minimap.h").read_text(encoding="utf-8"))
    assert 'get_module_directory("TarkovAddons.dll")' in pricing
    assert 'get_module_directory("TarkovAddons.dll")' in minimap
    assert 'get_module_directory("TarkovAddonsMod.dll")' not in pricing + minimap

    loader = (REPO / "TarkovAddons.SptLoader" / "SptLoaderPlugin.cs").read_text(encoding="utf-8")
    assert 'NativeDllName = "TarkovAddons.dll"' in loader


def test_build_and_symbol_tools_default_to_the_mod_artifact() -> None:
    expectations = {
        "tools/build.ps1": "'TarkovAddons.dll'",
        "tools/build_cmake.ps1": "TarkovAddons.dll",
        "tools/copy_out.ps1": '"TarkovAddons.dll"',
        "tools/symbolize.py": "TarkovAddons.map",
        "tools/check_dll_resources.py": "TarkovAddons.dll",
        "tools/verify/verify_lang_embedded.py": "with_aimbot/TarkovAddons.dll",
    }
    for path, needle in expectations.items():
        text = _strip_comments((REPO / path).read_text(encoding="utf-8"))
        assert needle in text, path


def _function_body(text: str, signature: str) -> str:
    start = text.index(signature)
    opening = text.index("{", start)
    depth = 0
    for index in range(opening, len(text)):
        if text[index] == "{":
            depth += 1
        elif text[index] == "}":
            depth -= 1
            if depth == 0:
                return text[opening + 1:index]
    raise AssertionError(f"unterminated function: {signature}")


def test_unity6_profile_identity_and_runtime_generation() -> None:
    manifest = _manifest()
    assert manifest["schema_version"] == 1
    profile = manifest["profile"]
    assert profile["id"] == "eft-1.3.5.0.48914"
    assert profile["game_version"] == "1.3.5.0.48914"
    assert profile["architecture"] == "x64"
    assert profile["status"] == "staged"
    assert profile["il2cpp_runtime"] == "unity6000"
    assert manifest["modules"] == {
        "GameAssembly.dll": {
            "size": 132706304,
            "pe_timestamp": "0x6B033115",
            "text_sha256": "fab7b5ef69ddf123b511731a88fc12e7389b24307fd5464a845db10b1cc21626",
        },
        "UnityPlayer.dll": {
            "size": 35934208,
            "pe_timestamp": "0x6AEA0BF9",
            "text_sha256": "b10bdfa37b412ac9b055a5b3168115d52c5771d46433eefe13aaeae55f6d3e51",
        },
    }


def test_unity6_profile_pins_the_required_public_exports() -> None:
    symbols = _manifest()["symbols"]
    exports = [symbol for symbol in symbols if symbol["resolver"] == "export"]
    assert {symbol["name"] for symbol in exports} == set(EXPORTS)
    assert len(exports) == len(EXPORTS)
    for symbol in exports:
        assert symbol["module"] == "GameAssembly.dll"
        assert symbol["kind"] == "function"
        assert symbol["export_name"] == EXPORTS[symbol["name"]]
        assert symbol["resolution_order"] == ["export"]
        assert symbol["patterns"] == []
        assert symbol["rva"] is None
        assert symbol["required"] is True
    # The only non-export symbols are re-derived anti-cheat patch targets.
    patch_targets = {symbol["name"] for symbol in symbols if symbol["resolver"] != "export"}
    assert patch_targets == {"be_service_check"}


def test_unity6_profile_defers_encrypted_gameassembly_bypass_targets() -> None:
    # GameAssembly's executable sections are encrypted at launcher patch time, so its
    # BattlEye/HWID targets cannot be launcher-side RVA/pattern pairs; they are re-derived
    # in-process after decryption. None may be carried here as legacy offsets.
    names = {symbol["name"] for symbol in _manifest()["symbols"]}
    assert names.isdisjoint({
        "be_client_init",
        "be_client_start",
        "hwid_check",
        "load_be_client",
        "load_be_client_known_offset",
        "run_validation_movenext_offset",
    })


def test_unity6_be_service_check_is_rederived_with_a_validation_pattern() -> None:
    # be_service_check is allowed because it lives in UnityPlayer's plaintext .text and is
    # re-derived for Unity 6 with a unique validation pattern, not a legacy RVA copy.
    symbol = next(s for s in _manifest()["symbols"] if s["name"] == "be_service_check")
    assert symbol["module"] == "UnityPlayer.dll"
    assert symbol["kind"] == "function"
    assert symbol["rva"] == "0x104E830"
    assert symbol["patterns"] == ["48 89 5C 24 20 56 48 83 EC 60 48 8B D9"]
    assert symbol["required"] is False
    assert symbol["resolver"] == "native"


def test_unity6_api_wrappers_select_the_public_signatures() -> None:
    text = _strip_comments((REPO / "TarkovAddons" / "il2cpp" / "exports.h").read_text(encoding="utf-8"))
    method = _function_body(text, "inline const MethodInfo* il2cpp_class_get_method_from_name")
    value = _function_body(text, "inline Il2CppObject* il2cpp_field_get_value_object")
    # The Unity 6 export is a 4-arg token-guarded wrapper, so the wrapper must call
    # the token-less Class::GetMethodFromName body rather than the tokenized export
    # with a 3-arg cast (which would leave the token/context register garbage).
    assert "unity6_body::class_get_method_from_name" in method
    assert "Il2CppClass*, const char*, int)>" not in method
    assert "FieldInfo*, Il2CppObject*)>" in value


CLASS_ACCESSORS = {
    "il2cpp_class_fields": ("inline FieldInfo* il2cpp_class_fields", 0x80, "il2cpp_class_get_fields"),
    "il2cpp_class_methods": ("inline const MethodInfo** il2cpp_class_methods", 0x88, "il2cpp_class_get_methods"),
    "il2cpp_class_implemented_interfaces": (
        "inline Il2CppClass** il2cpp_class_implemented_interfaces", 0x90, "il2cpp_class_get_interfaces"
    ),
    "il2cpp_class_nested_types": ("inline Il2CppClass** il2cpp_class_nested_types", 0xC8, "il2cpp_class_get_nested_types"),
}


def _accessor_uses_layout(body: str, offset: int, lazy_api: str) -> bool:
    lazy_call = f"{lazy_api}(const_cast<Il2CppClass*>(klass), &iter)"
    layout_read = re.search(rf"\+\s*0x{offset:X}\b", body)
    return (
        lazy_call in body
        and layout_read is not None
        and body.index(lazy_call) < layout_read.start()
    )


def test_unity6_class_accessors_delegate_to_observe_only_iterators_before_the_moved_layout_read() -> None:
    text = _strip_comments((REPO / "TarkovAddons" / "il2cpp" / "exports.h").read_text(encoding="utf-8"))
    for name, (signature, offset, lazy_api) in CLASS_ACCESSORS.items():
        body = _function_body(text, signature)
        assert _accessor_uses_layout(body, offset, lazy_api), name


def test_unity6_class_layout_check_rejects_the_legacy_offset() -> None:
    text = _strip_comments((REPO / "TarkovAddons" / "il2cpp" / "exports.h").read_text(encoding="utf-8"))
    body = _function_body(text, CLASS_ACCESSORS["il2cpp_class_methods"][0])
    broken = body.replace("+ 0x88", "+ 0x98", 1)
    assert broken != body
    assert not _accessor_uses_layout(broken, 0x88, "il2cpp_class_get_methods")


def test_unity6_class_layout_check_rejects_an_unprimed_table_read() -> None:
    text = _strip_comments((REPO / "TarkovAddons" / "il2cpp" / "exports.h").read_text(encoding="utf-8"))
    body = _function_body(text, CLASS_ACCESSORS["il2cpp_class_fields"][0])
    broken = body.replace("il2cpp_class_get_fields(const_cast<Il2CppClass*>(klass), &iter)", "iter", 1)
    assert broken != body
    assert not _accessor_uses_layout(broken, 0x80, "il2cpp_class_get_fields")


def _iterator_observe_only(body: str) -> bool:
    # The Unity 6 branch of il2cpp_class_get_fields / il2cpp_class_get_methods must
    # gate on il2cpp_class_initialized before the moved layout read, and must NOT
    # force Class::Init through the class_init body / the lazy methods builder --
    # Class::Init recursively initializes klass->parent, which faults on a GC-freed
    # -1 parent mid-raid (0x5D9121 ACCESS_VIOLATION).
    return (
        "il2cpp_class_initialized(klass)" in body
        and "unity6_body_class_init" not in body
        and "class_get_methods_builder" not in body
    )


def test_unity6_lazy_iterators_observe_without_forcing_class_init() -> None:
    text = _strip_comments((REPO / "TarkovAddons" / "il2cpp" / "exports.h").read_text(encoding="utf-8"))
    fields = _function_body(text, "inline FieldInfo* il2cpp_class_get_fields")
    methods = _function_body(text, "inline const MethodInfo* il2cpp_class_get_methods")
    assert _iterator_observe_only(fields)
    assert _iterator_observe_only(methods)
    # fields (0x80) over field_count (0x124); methods (0x88) over method_count (0x120).
    assert "+ 0x80" in fields and "+ 0x124" in fields
    assert "+ 0x88" in methods and "+ 0x120" in methods


def test_unity6_lazy_iterators_reject_a_forced_class_init() -> None:
    text = _strip_comments((REPO / "TarkovAddons" / "il2cpp" / "exports.h").read_text(encoding="utf-8"))
    fields = _function_body(text, "inline FieldInfo* il2cpp_class_get_fields")
    broken = fields.replace(
        "if (!il2cpp_class_initialized(klass))",
        'il2cpp_offsets::unity6_body::addr("unity6_body_class_init", '
        "il2cpp_offsets::unity6_body::class_init);\n            if (false)",
        1)
    assert broken != fields
    assert not _iterator_observe_only(broken)


def _field_from_name_observe_only(body: str) -> bool:
    # The Unity 6 branch of il2cpp_class_get_field_from_name must gate on
    # il2cpp_class_initialized BEFORE calling the Class::GetFieldFromName body --
    # that body primes klass->fields through Class::Init, whose recursive parent
    # init faults on a GC-freed -1 parent mid-raid (0x5D9121 ACCESS_VIOLATION).
    return (
        "il2cpp_class_initialized(klass)" in body
        and "unity6_body::class_get_field_from_name" in body
        and "unity6_body_class_init" not in body
        and body.index("il2cpp_class_initialized(klass)")
        < body.index("unity6_body::class_get_field_from_name")
    )


def test_unity6_field_from_name_observes_without_forcing_class_init() -> None:
    text = _strip_comments((REPO / "TarkovAddons" / "il2cpp" / "exports.h").read_text(encoding="utf-8"))
    body = _function_body(text, "inline FieldInfo* il2cpp_class_get_field_from_name")
    assert _field_from_name_observe_only(body)


def test_unity6_field_from_name_rejects_a_forced_class_init() -> None:
    text = _strip_comments((REPO / "TarkovAddons" / "il2cpp" / "exports.h").read_text(encoding="utf-8"))
    body = _function_body(text, "inline FieldInfo* il2cpp_class_get_field_from_name")
    broken = body.replace(
        "if (!il2cpp_class_initialized(klass))",
        'il2cpp_offsets::unity6_body::addr("unity6_body_class_init", '
        "il2cpp_offsets::unity6_body::class_init);\n            if (false)",
        1)
    assert broken != body
    assert not _field_from_name_observe_only(broken)


def _cached_field_positive_only(body: str) -> bool:
    # eft_api::cached_field must be a POSITIVE-ONLY cache, mirroring
    # il2utils::resolve_field's own "only successes are cached" policy. resolve_field now
    # returns null while a class is still initialising (the observe-only
    # il2cpp_class_initialized gate), so caching that null as a NOT_FOUND marker would pin
    # a transient miss for the rest of the raid -- try_get_head_position would then stop
    # re-reading the NPC head transform and the label anchors to a stale position.
    return (
        "not_found" not in body
        and "reinterpret_cast<const FieldInfo*>(1)" not in body
        and "if (resolved)" in body
        and "slots[insert_slot] = {klass, field_name, resolved}" in body
    )


def _cached_field_source() -> str:
    return _strip_comments(
        (REPO / "TarkovAddons" / "module" / "eft_api.h").read_text(encoding="utf-8")
    )


def test_cached_field_caches_only_successes() -> None:
    body = _function_body(_cached_field_source(), "inline const FieldInfo* cached_field")
    assert _cached_field_positive_only(body)


def test_cached_field_rejects_a_not_found_marker() -> None:
    text = _cached_field_source()
    body = _function_body(text, "inline const FieldInfo* cached_field")
    # Reintroduce the negative cache: a NOT_FOUND sentinel and an unconditional store,
    # which is the exact shape the NPC-label regression had. Any one of these three
    # edits must flip the positive-only verdict.
    broken = body.replace(
        "static entry slots[k_slots] = {};",
        "static entry slots[k_slots] = {};\n"
        "        static const FieldInfo* const not_found = reinterpret_cast<const FieldInfo*>(1);",
        1,
    )
    broken = broken.replace(
        "slots[insert_slot] = {klass, field_name, resolved};",
        "slots[insert_slot] = {klass, field_name, resolved ? resolved : not_found};",
        1,
    )
    broken = broken.replace("if (resolved)", "if (true)", 1)
    assert broken != body
    assert not _cached_field_positive_only(broken)


def _head_anchor_gate(body: str) -> bool:
    # try_get_head_position reads the Head through a BifacialTransform. That getter has a
    # third exit that returns a position CACHED IN THE TRANSFORM OBJECT (both `Original`
    # and `_positionImitator` null), and consuming it is what froze the NPC label to the
    # position the game last wrote. The gate must reject that exit the same way
    # skeleton_vis::get_bifacial_position does, so the caller falls back to the body.
    # The field resolve must be the TRUSTED one: `head` is a live object, and the
    # observe-only `initialized` gate on resolve_field false-negatives on it (0x135
    # publish bit), which would skip the gate and consume the cached position again.
    return (
        'il2utils::resolve_field_trusted(head->klass, "Original")' in body
        and 'il2utils::resolve_field_trusted(head->klass, "_positionImitator")' in body
        and "if (!has_native && !has_imitator)" in body
    )


def _head_anchor_source() -> str:
    return _strip_comments(
        (REPO / "TarkovAddons" / "module" / "eft_api.h").read_text(encoding="utf-8")
    )


def test_head_anchor_rejects_the_bifacialtransform_cached_position() -> None:
    body = _function_body(_head_anchor_source(), "inline bool try_get_head_position")
    assert _head_anchor_gate(body)


def test_head_anchor_gate_negative_control() -> None:
    text = _head_anchor_source()
    body = _function_body(text, "inline bool try_get_head_position")
    # Remove the rejection: the cached-position exit would be consumed again, which is
    # the exact frozen-label shape this gate prevents.
    broken = body.replace("if (!has_native && !has_imitator)", "if (false)", 1)
    assert broken != body
    assert not _head_anchor_gate(broken)


def _method_from_name_observe_only(body: str) -> bool:
    # The Unity 6 branch of il2cpp_class_get_method_from_name must gate on
    # il2cpp_class_initialized BEFORE calling the Class::GetMethodFromNameFlags body --
    # that body opens with Class::Init(klass) (0x5DB4F0 -> InitLocked), whose recursive
    # parent init faults on a GC-freed -1 parent mid-raid (0x5D9121 ACCESS_VIOLATION).
    return (
        "il2cpp_class_initialized(klass)" in body
        and "unity6_body::class_get_method_from_name" in body
        and "unity6_body_class_init" not in body
        and body.index("il2cpp_class_initialized(klass)")
        < body.index("unity6_body::class_get_method_from_name")
    )


def test_unity6_method_from_name_observes_without_forcing_class_init() -> None:
    text = _strip_comments((REPO / "TarkovAddons" / "il2cpp" / "exports.h").read_text(encoding="utf-8"))
    body = _function_body(text, "inline const MethodInfo* il2cpp_class_get_method_from_name")
    assert _method_from_name_observe_only(body)


def test_unity6_method_from_name_rejects_a_forced_class_init() -> None:
    text = _strip_comments((REPO / "TarkovAddons" / "il2cpp" / "exports.h").read_text(encoding="utf-8"))
    body = _function_body(text, "inline const MethodInfo* il2cpp_class_get_method_from_name")
    broken = body.replace(
        "if (!il2cpp_class_initialized(klass))",
        'il2cpp_offsets::unity6_body::addr("unity6_body_class_init", '
        "il2cpp_offsets::unity6_body::class_init);\n            if (false)",
        1)
    assert broken != body
    assert not _method_from_name_observe_only(broken)


def _interfaces_observe_only(body: str) -> bool:
    # The Unity 6 branch of il2cpp_class_get_interfaces must gate on
    # il2cpp_class_initialized BEFORE reading the implementedInterfaces table --
    # that table is populated by Class::Init, so reading it must never drive the
    # lazy SetupInterfacesLocked path on a possibly-freed class.
    return (
        "il2cpp_class_initialized(klass)" in body
        and "Il2CppClass* (*)(Il2CppClass*, void**)" in body
        and body.index("il2cpp_class_initialized(klass)")
        < body.index("Il2CppClass* (*)(Il2CppClass*, void**)")
    )


def test_unity6_interfaces_observes_without_forcing_setup() -> None:
    text = _strip_comments((REPO / "TarkovAddons" / "il2cpp" / "exports.h").read_text(encoding="utf-8"))
    body = _function_body(text, "inline Il2CppClass* il2cpp_class_get_interfaces")
    assert _interfaces_observe_only(body)


def test_unity6_interfaces_rejects_an_ungated_read() -> None:
    text = _strip_comments((REPO / "TarkovAddons" / "il2cpp" / "exports.h").read_text(encoding="utf-8"))
    body = _function_body(text, "inline Il2CppClass* il2cpp_class_get_interfaces")
    broken = body.replace("if (!il2cpp_class_initialized(klass))", "if (false)", 1)
    assert broken != body
    assert not _interfaces_observe_only(broken)


def _static_fields_observe_only(body: str) -> bool:
    # The Unity 6 branch must gate on il2cpp_class_initialized (the `initialized`
    # flag, 0x135 mask 0x02) before the static_fields slot (0xA0), and must NOT
    # force Class::Init through il2cpp_class_get_fields / the class_init body --
    # that is the inflation race that faults the interface dispatch slow path with
    # klass->name == 0.
    return (
        "il2cpp_class_initialized(klass)" in body
        and "+ 0xA0" in body
        and "il2cpp_class_get_fields" not in body
    )


def test_unity6_static_fields_observes_without_forcing_class_init() -> None:
    text = _strip_comments((REPO / "TarkovAddons" / "il2cpp" / "exports.h").read_text(encoding="utf-8"))
    body = _function_body(text, "inline void* il2cpp_class_static_fields")
    assert _static_fields_observe_only(body)
    # The gate itself must read the `initialized` flag at 0x135 (mask 0x02), the
    # bit Class::PublishInitialized sets last after a full barrier.
    gate = _function_body(text, "inline bool il2cpp_class_initialized")
    assert "+ 0x135" in gate
    assert "& 0x02" in gate


def test_unity6_static_fields_rejects_a_forced_class_init() -> None:
    text = _strip_comments((REPO / "TarkovAddons" / "il2cpp" / "exports.h").read_text(encoding="utf-8"))
    body = _function_body(text, "inline void* il2cpp_class_static_fields")
    broken = body.replace(
        "if (!il2cpp_class_initialized(klass))",
        "void* iter = nullptr;\n            il2cpp_class_get_fields(const_cast<Il2CppClass*>(klass), &iter);\n            if (false)", 1)
    assert broken != body
    assert not _static_fields_observe_only(broken)


def _cctor_done_gate(body: str) -> bool:
    # il2cpp_class_cctor_done must read the game's OWN "static ready" flag for
    # Unity 6: cctor_finished_or_no_cctor, the uint32 at 0xE4, pinned by the
    # 1.3.5.1.48982 decrypted disassembly (runtime_class_init 0x5E48E0:
    # `cmp [rcx+0xE4],esi`). That byte is set when the .cctor finishes, or when
    # the class has no cctor, so it cannot falsely report done the way the
    # has_cctor(0x136 bit 2) -> initialized(0x135 bit 1) chain did: `initialized`
    # is set by Class::Init BEFORE the cctor runs, leaving cctor-built statics
    # (HighPolyWithTerrainMaskAI, BallisticsCalculatorConstants.HitMask) zeroed.
    # The field is read by raw offset (no legacy member access remains).
    return "+ 0xE4" in body


def test_unity6_cctor_done_reads_cctor_finished_or_no_cctor() -> None:
    text = _strip_comments((REPO / "TarkovAddons" / "il2cpp" / "exports.h").read_text(encoding="utf-8"))
    body = _function_body(text, "inline bool il2cpp_class_cctor_done")
    assert _cctor_done_gate(body)


def test_unity6_cctor_done_rejects_a_drifted_cctor_finished_offset() -> None:
    # Moving the read from cctor_finished_or_no_cctor (0xE4) to the initialized
    # bitfield byte (0x135) re-arms the bug: `initialized` is set by Class::Init
    # before the cctor runs, so the gate reports a still-zeroed cctor-built static
    # as ready.
    text = _strip_comments((REPO / "TarkovAddons" / "il2cpp" / "exports.h").read_text(encoding="utf-8"))
    body = _function_body(text, "inline bool il2cpp_class_cctor_done")
    broken = body.replace("+ 0xE4", "+ 0x135", 1)
    assert broken != body
    assert not _cctor_done_gate(broken)


def test_unity6_cctor_done_rejects_a_drifted_cctor_finished_mask() -> None:
    # Reading cctor_started (0xE0) instead of cctor_finished_or_no_cctor (0xE4)
    # reports "ready" the moment the cctor starts, before its statics are written.
    text = _strip_comments((REPO / "TarkovAddons" / "il2cpp" / "exports.h").read_text(encoding="utf-8"))
    body = _function_body(text, "inline bool il2cpp_class_cctor_done")
    broken = body.replace("+ 0xE4", "+ 0xE0", 1)
    assert broken != body
    assert not _cctor_done_gate(broken)


def _collider_images(text: str) -> list[str]:
    return re.findall(
        r'resolve_image\("([^"]+)"\),\s*"UnityEngine",\s*"Collider"',
        text,
    )


def test_collider_lookups_use_the_physics_module() -> None:
    sources = {
        "TarkovAddons/module/teleport_area_game.h": 2,
        "TarkovAddons/module/drop_collision_probe.h": 1,
    }
    for path, expected in sources.items():
        text = _strip_comments((REPO / path).read_text(encoding="utf-8"))
        assert _collider_images(text) == ["UnityEngine.PhysicsModule.dll"] * expected, path
        broken = text.replace("UnityEngine.PhysicsModule.dll", "UnityEngine.CoreModule.dll")
        assert broken != text
        assert _collider_images(broken) != ["UnityEngine.PhysicsModule.dll"] * expected


def test_icebreaker_collider_bounds_uses_the_hidden_result_buffer() -> None:
    text = _strip_comments((REPO / "TarkovAddons/module/impl/IcebreakerScenarioModule.cpp").read_text(encoding="utf-8"))
    body = _function_body(text, "void IcebreakerScenarioModule::try_activate_rally_zone")
    assert "get_method<void (*)(collider_bounds*, Il2CppObject*)>" in body
    assert "collider_bounds bounds{};" in body
    assert "get_bounds(&bounds, scenario_rally_collider_)" in body
    broken = body.replace(
        "get_method<void (*)(collider_bounds*, Il2CppObject*)>",
        "get_method<collider_bounds (*)(Il2CppObject*)>",
    )
    assert broken != body
    assert "get_method<void (*)(collider_bounds*, Il2CppObject*)>" not in broken


def test_dictionary_identity_walks_parent_classes_instead_of_the_lazy_type_hierarchy() -> None:
    text = _strip_comments((REPO / "TarkovAddons" / "module" / "game_item_db.h").read_text(encoding="utf-8"))
    body = _function_body(text, "inline bool klass_looks_like_dictionary")
    assert "for (const Il2CppClass* base = klass; base; base = base->parent)" in body
    assert "il2cpp_class_type_hierarchy" not in body


def test_staged_profile_passes_offline_structure_validation() -> None:
    from tools.manifest_tool import validate_manifest

    manifest = json.loads(MANIFEST.read_text(encoding="utf-8"))
    # Offline (no --module-dir) a declared RVA/pattern can only be structurally checked;
    # the "not statically verified" warning is expected, errors are not.
    errors = [item for item in validate_manifest(manifest) if item.severity == "error"]
    assert errors == []


def test_schema_allows_only_known_runtime_generations() -> None:
    schema = json.loads((REPO / "tools" / "manifest.schema.json").read_text(encoding="utf-8"))
    runtime_schema = schema["properties"]["profile"]["properties"]["il2cpp_runtime"]
    assert runtime_schema == {"type": "string", "enum": ["unity2022", "unity6000"]}
    assert runtime_schema["type"] != "null"


def test_unity6_profile_loader_resolves_the_lazy_apis_and_has_no_legacy_fallback() -> None:
    text = _strip_comments((REPO / "TarkovAddons" / "il2cpp" / "il2cpp_offsets.h").read_text(encoding="utf-8"))
    init = _function_body(text, "inline bool init()")
    for name in ("il2cpp_class_get_fields", "il2cpp_class_get_interfaces", "il2cpp_class_get_methods"):
        assert f'{{"{name}"' in init
    # The Unity 2022 offsets.cfg/patterns.cfg resolver is gone: a missing profile
    # now fails closed instead of falling back to a signature scan.
    assert "offsets.cfg" not in init
    assert "Loading Il2CPP offsets" not in init
    assert "std::to_string(profile_entries.size())" in init


def test_unity6_reference_archive_is_not_first_party_code() -> None:
    from tools.scope_map import first_party_files, is_junk_dir

    archive = "TarkovAddons/libil2cpp-archive-6000.5.7"
    assert is_junk_dir(archive)
    assert not any(path.startswith(archive + "/") for path in first_party_files())


def _resolver() -> object:
    from tools.verify import unityplayer_il2cpp_resolver

    return unityplayer_il2cpp_resolver


def _alias(number: int) -> bytes:
    return (f"{number:064d}").encode("ascii")


def test_resolver_parser_binds_each_diagnostic_to_the_following_alias() -> None:
    resolver = _resolver()
    data = (
        b"prefixil2cpp: function IL2CPP_API_NAME_0 not found\n\x00\x00"
        + _alias(0)
        + b"\x00il2cpp: function "
        + _alias(0)
        + b" not found\n"
        + _alias(1)
        + b"\x00suffix"
    )
    records = resolver.parse_resolver_records(data)
    assert records == [
        (b"IL2CPP_API_NAME_0", _alias(0)),
        (_alias(0), _alias(1)),
    ]


def test_api_header_parser_preserves_declaration_order() -> None:
    resolver = _resolver()
    text = """
    #define DO_API_NO_RETURN(r, n, p) DO_API(r, n, p)
    DO_API(void, il2cpp_first, ());
    // DO_API(void, ignored, ());
    DO_API_NO_RETURN(void, il2cpp_second, ());
    """
    assert resolver.parse_api_names(text) == ["il2cpp_first", "il2cpp_second"]


def test_resolver_assigns_ids_across_the_seven_entry_profiler_gap() -> None:
    resolver = _resolver()
    records = [(b"IL2CPP_API_NAME_0", _alias(0))]
    for index in range(1, 154):
        records.append((_alias(index - 1), _alias(index)))
    records.append((b"IL2CPP_API_NAME_161", _alias(154)))
    assigned = resolver.assign_api_ids(records, 242)
    assert [record.api_id for record in assigned[:3]] == [0, 1, 2]
    assert assigned[153].api_id == 153
    assert assigned[153].offset == 0
    assert assigned[154].api_id == 161
    assert assigned[154].offset == 7


def test_resolver_reports_but_does_not_name_a_trailing_out_of_range_record() -> None:
    resolver = _resolver()
    records = [
        (b"IL2CPP_API_NAME_0", _alias(0)),
        (_alias(0), _alias(1)),
        (_alias(1), _alias(2)),
    ]
    assigned = resolver.assign_api_ids(records, 2)
    assert [record.api_id for record in assigned] == [0, 1, 2]
    selected, missing = resolver.select_required_apis(
        ["il2cpp_array_new", "il2cpp_domain_assembly_open"], assigned, ["il2cpp_array_new"]
    )
    assert selected["il2cpp_array_new"].alias == _alias(0).decode()
    assert missing == []


@pytest.mark.parametrize(
    "records, message",
    [
        ([(_alias(9), _alias(0))], "numeric anchor"),
        ([(b"IL2CPP_API_NAME_0", _alias(0)), (_alias(8), _alias(1))], "preceding alias"),
        ([(b"IL2CPP_API_NAME_0", _alias(0)), (b"IL2CPP_API_NAME_1", _alias(0))], "duplicate resolver alias"),
        ([(b"IL2CPP_API_NAME_1", _alias(0)), (b"IL2CPP_API_NAME_1", _alias(1))], "offset decreased"),
    ],
)
def test_resolver_rejects_ambiguous_or_decreasing_records(records, message: str) -> None:
    resolver = _resolver()
    with pytest.raises(ValueError, match=message):
        resolver.assign_api_ids(records, 242)


def test_resolver_rejects_unparsed_diagnostics() -> None:
    resolver = _resolver()
    with pytest.raises(ValueError, match="parsed 0 resolver records"):
        resolver.parse_resolver_records(b"il2cpp: function IL2CPP_API_NAME_0 not found\nno-alias")


def test_required_api_selection_fails_closed_when_an_id_is_absent() -> None:
    resolver = _resolver()
    assigned = resolver.assign_api_ids([(b"IL2CPP_API_NAME_0", _alias(0))], 2)
    selected, missing = resolver.select_required_apis(
        ["il2cpp_domain_assembly_open", "il2cpp_array_new"], assigned, ["il2cpp_array_new"]
    )
    assert selected == {}
    assert missing == ["il2cpp_array_new"]


def test_old_preceding_record_alias_pairing_fails_the_semantic_check() -> None:
    resolver = _resolver()
    api_names = ["il2cpp_domain_assembly_open", "il2cpp_array_new"]
    assigned = resolver.assign_api_ids(
        [(b"IL2CPP_API_NAME_0", _alias(0)), (b"IL2CPP_API_NAME_1", _alias(1))], 2
    )
    selected, missing = resolver.select_required_apis(api_names, assigned, ["il2cpp_array_new"])
    assert missing == []
    correct_alias = selected["il2cpp_array_new"].alias
    old_preceding_alias = _alias(0).decode()
    assert correct_alias != old_preceding_alias

    manifest = {
        "symbols": [{
            "name": "il2cpp_array_new",
            "required": True,
            "resolver": "export",
            "resolution_order": ["export"],
            "export_name": old_preceding_alias,
        }]
    }
    result = resolver.Verification()
    resolver._check_manifest_aliases(
        manifest, selected, {correct_alias: 0x2000}, {correct_alias: 0x2000}, result
    )
    assert any("manifest alias" in problem and "resolver alias" in problem
               for problem in result.problems)


def test_manifest_oracle_hashes_are_validated() -> None:
    from tools.manifest_tool import validate_manifest

    manifest = _manifest()
    assert [item for item in validate_manifest(manifest) if item.severity == "error"] == []
    broken = copy.deepcopy(manifest)
    broken["profile"]["provenance"]["oracle_sha256"]["GameAssembly.pdb"] = "not-a-hash"
    assert any(issue.path.endswith("GameAssembly.pdb") for issue in validate_manifest(broken))


def test_real_unity6_resolver_oracles_agree_with_the_staged_profile() -> None:
    pytest.importorskip("purelypdb")
    resolver = _resolver()
    module_dir = REPO / "TarkovAddons" / "GameDump" / "135048914"
    api_header = REPO / "TarkovAddons" / "libil2cpp-archive-6000.5.7" / "il2cpp-api-functions.h"
    required_paths = [
        MANIFEST,
        module_dir / "UnityPlayer.dll",
        module_dir / "GameAssembly.dll",
        module_dir / "GameAssembly.pdb",
        api_header,
    ]
    if not all(path.is_file() for path in required_paths):
        pytest.skip("Unity 6 binary oracles are not present")

    result = resolver.verify(MANIFEST, module_dir, api_header)
    assert result.problems == []
    assert set(result.resolved) == set(EXPORTS)
    assert {name: record.alias for name, record in result.resolved.items()} == EXPORTS
    assert not any("differs from PE CodeView GUID" in note for note in result.notes)
    assert any("154, 155, 156, 157, 158, 159, 160" in note for note in result.notes)
    assert any("out-of-range resolver IDs: 242" in note for note in result.notes)


def test_unity6_be_service_check_pattern_is_unique_in_unityplayer() -> None:
    import struct

    unity = REPO / "TarkovAddons" / "GameDump" / "135048914" / "UnityPlayer.dll"
    if not unity.is_file():
        pytest.skip("Unity 6 UnityPlayer oracle is not present")
    data = unity.read_bytes()
    e_lfanew = struct.unpack_from("<I", data, 0x3C)[0]
    num_sec = struct.unpack_from("<H", data, e_lfanew + 6)[0]
    opt_size = struct.unpack_from("<H", data, e_lfanew + 20)[0]
    sec_table = e_lfanew + 24 + opt_size
    text = None
    for i in range(num_sec):
        e = sec_table + i * 40
        name = data[e:e + 8].split(b"\0", 1)[0].decode()
        vsize, va, rawsize, rawptr = struct.unpack_from("<IIII", data, e + 8)
        if name == ".text":
            text = (va, data[rawptr:rawptr + rawsize])
    assert text is not None
    va, tb = text
    symbol = next(s for s in _manifest()["symbols"] if s["name"] == "be_service_check")
    pattern = bytes.fromhex(symbol["patterns"][0].replace(" ", ""))
    hits = [va + m.start() for m in re.finditer(re.escape(pattern), tb)]
    assert hits == [int(symbol["rva"], 16)]


def _skeleton_source() -> str:
    return _strip_comments(
        (REPO / "TarkovAddons" / "module" / "skeleton_visibility.h").read_text(encoding="utf-8")
    )


def test_unity6_raycast_hit_buffer_holds_the_64_bit_collider_id() -> None:
    text = _skeleton_source()
    match = re.search(r"struct raycast_hit\s*\{.*?\n    \};", text, re.DOTALL)
    assert match is not None
    body = match.group()
    assert "uint64_t m_collider_entity_id" in body
    assert "int m_collider_instance_id" not in body
    assert "static_assert(sizeof(raycast_hit) == 0x30)" in text
    assert "offsetof(raycast_hit, m_collider_entity_id) == 0x28" in text


def test_unity6_ballistic_resolver_gates_static_identity_and_hidden_method_info() -> None:
    text = _skeleton_source()
    assert "using try_get_ballistic_unity6_sig" in text
    assert "using try_get_ballistic_legacy_sig" in text
    assert "const MethodInfo*" in text
    assert "method_attribute_static" in text
    assert "unity6000_runtime()" in text
    assert "g_try_get_ballistic(nullptr" not in text
    assert "try_get_ballistic(&hit, &layer_ballistic)" in text


def test_raycast_managed_calls_keep_their_method_info_argument() -> None:
    text = _skeleton_source()
    assert "g_linecast_method" in text
    assert "g_hit_get_transform_method" in text
    assert "g_transform_get_parent_method" in text
    assert "inline bool linecast(" in text
    assert "inline Il2CppObject* hit_get_transform(" in text
    assert "inline Il2CppObject* transform_get_parent(" in text


def test_unity6_bullet_mask_observes_cctor_without_forcing() -> None:
    text = _skeleton_source()
    body = _function_body(text, "inline int try_get_bullet_layer_mask")
    # The fix: never force the BallisticsCalculatorConstants .cctor. Its .cctor
    # builds HitMask from LayerMask.NameToLayer, and forcing it before the game
    # has registered its layers writes a degenerate mask into the game's OWN
    # static, so Shot.CheckCollision misses every bullet. Observe only: wait for
    # il2cpp_class_cctor_done, then read the static without priming the cctor.
    assert "il2cpp::il2cpp_runtime_class_init" not in body
    assert "il2cpp::il2cpp_class_cctor_done(cls)" in body
    assert 'il2utils::resolve_field(cls, "HitMask")' in body
    assert "il2cpp::il2cpp_field_static_get_value" in body
    assert body.index("il2cpp::il2cpp_class_cctor_done(cls)") < body.index(
        'il2utils::resolve_field(cls, "HitMask")'
    )


def test_unity6_bullet_mask_rejects_a_forced_cctor() -> None:
    # Reverting the observe-only cctor gate to the forced il2cpp_runtime_class_init
    # re-arms the bug: the cctor runs at the mod's first penetration walk instead of
    # when the game runs it, and a pre-layer-registration force corrupts HitMask.
    text = _skeleton_source()
    body = _function_body(text, "inline int try_get_bullet_layer_mask")
    broken = body.replace(
        "il2cpp::il2cpp_class_cctor_done(cls)",
        "il2cpp::il2cpp_runtime_class_init(const_cast<Il2CppClass*>(cls))",
        1,
    )
    assert broken != body
    assert "il2cpp::il2cpp_runtime_class_init" in broken
    assert "il2cpp::il2cpp_class_cctor_done(cls)" not in broken


def test_unity6_occlusion_mask_observes_cctor_without_forcing() -> None:
    text = _skeleton_source()
    body = _function_body(text, "inline int try_get_occlusion_layer_mask")
    # The AI-vision mask read must wait for the game's LayersMaskController..cctor
    # (observe-only) instead of priming it. Forcing it before the game registered
    # its layers bakes a degenerate HighPolyWithTerrainMaskAI into the game's OWN
    # static -- the mask BotOwner.LookSensor hands EnemyPartVision -- so bots see
    # through walls. Gate on il2cpp_class_cctor_done before the static read.
    assert "il2cpp::il2cpp_runtime_class_init" not in body
    assert "il2cpp::il2cpp_class_cctor_done(layers_class)" in body
    assert body.index("il2cpp::il2cpp_class_cctor_done(layers_class)") < body.index(
        'read_static_layer_mask(layers_class, "HighPolyWithTerrainMaskAI"'
    )


def test_unity6_occlusion_mask_rejects_a_forced_cctor() -> None:
    # Reverting the observe-only cctor gate to the forced il2cpp_runtime_class_init
    # re-arms the bug: LayersMaskController's cctor runs at the mod's first raycast
    # instead of when the game runs it, and a pre-layer-registration force corrupts
    # HighPolyWithTerrainMaskAI (the bots' LookSensor mask).
    text = _skeleton_source()
    body = _function_body(text, "inline int try_get_occlusion_layer_mask")
    broken = body.replace(
        "il2cpp::il2cpp_class_cctor_done(layers_class)",
        "il2cpp::il2cpp_runtime_class_init(const_cast<Il2CppClass*>(layers_class))",
        1,
    )
    assert broken != body
    assert "il2cpp::il2cpp_runtime_class_init" in broken
    assert "il2cpp::il2cpp_class_cctor_done(layers_class)" not in broken


def test_unity6_read_static_layer_mask_observes_cctor_without_forcing() -> None:
    text = _skeleton_source()
    body = _function_body(text, "inline int read_static_layer_mask")
    # read_static_layer_mask is the shared reader for LayersMaskController statics
    # (the AI vision mask and the Door module's InteractiveMask). It must gate on
    # the cctor having run BEFORE resolve_field, so it never drives Class::Init on
    # a class the game is still setting up, and never reports a zeroed static as
    # resolved.
    assert "il2cpp::il2cpp_class_cctor_done(cls)" in body
    assert body.index("il2cpp::il2cpp_class_cctor_done(cls)") < body.index(
        "il2utils::resolve_field(cls, field_name)"
    )


def _optics_route_source() -> str:
    return _strip_comments(
        (REPO / "TarkovAddons" / "module" / "optics_lens_pipeline.h").read_text(encoding="utf-8")
    )


def _optics_build_route_body(text: str) -> str:
    return _function_body(text, "inline bool build_route")


def _optics_acquire_packet_body(text: str) -> str:
    return _function_body(text, "inline bool acquire_packet")


def _optics_mesh_retired(text: str) -> bool:
    build = _optics_build_route_body(text)
    acquire = _optics_acquire_packet_body(text)
    return (
        "Unity 6 native optics layout is not derived" not in build
        and "read_mesh_managed" not in build
        and "build_affine_map" not in build
        and "read_material_vectors_managed" in build
        and "renderer_bounds_managed" in build
        and "resolve_fov_nodes" in build
        and "r.valid = false" in build
        and "Unity 6 native optics layout unsupported" not in acquire
        and "read_camera_matrices_managed" not in acquire
        and "camera_transform_pose_managed" not in acquire
        and "read_mesh_managed" not in acquire
        and "out.valid = false" in acquire
    )


def test_unity6_optics_mesh_retired_radial_fit_only() -> None:
    # The exact scoped projection (mesh decode -> affine map -> combined/imageQuad/
    # mask) is retired: build_route no longer reads the lens mesh (read_mesh_managed
    # and build_affine_map are gone) and acquire_packet fails closed, so the caller
    # degrades to the CPU-side radial fit (material vectors / renderer bounds / FOV
    # nodes). Missing objects/fields still reject the route -- the radial path is
    # unchanged.
    assert _optics_mesh_retired(_optics_route_source())


def test_unity6_optics_mesh_retired_rejects_a_reintroduced_mesh_read() -> None:
    # Re-introducing a mesh decode in build_route re-arms the GPU-memory read and the
    # checker must go red on it.
    text = _optics_route_source()
    broken = text.replace(
        "read_material_vectors_managed(material_managed, _scales, _shifts, _shift_dir)",
        "read_material_vectors_managed(material_managed, _scales, _shifts, _shift_dir)\n"
        "        mesh_data mesh;\n"
        "        read_mesh_managed(mesh_managed, mesh);",
        1,
    )
    assert broken != text
    assert not _optics_mesh_retired(broken)


def test_unity6_optic_camera_reads_the_static_singleton_without_reinitialising() -> None:
    text = _strip_comments(
        (REPO / "TarkovAddons" / "module" / "optics_lens_pipeline.h").read_text(encoding="utf-8")
    )
    body = _function_body(text, "inline Il2CppObject* optic_camera_from_manager")
    raw_read = "std::memcpy(&cm_managed, cm_static_fields, sizeof(void*))"
    # The fix: _instance is read directly off the static fields, never through
    # il2cpp_runtime_class_init / il2cpp_field_static_get_value, whose Class::Init /
    # SetupFields re-triggers the lazy singleton and frees the raid-scoped instance
    # (klass -> -1) on Unity 6.
    assert "il2cpp::il2cpp_class_static_fields(cm_class)" in body
    assert raw_read in body
    assert "il2cpp::il2cpp_runtime_class_init" not in body
    assert "il2cpp_field_static_get_value" not in body


def test_unity6_chams_loads_the_unity2022_bundle_as_is() -> None:
    # The bundle is a Unity 2022 asset bundle but loads and works on Unity 6, so
    # start_load no longer gates on unity6000_runtime() -- the "embedded bundle
    # targets Unity 2022" WARN was removed (2026-11-30). It must still stage the
    # file and call LoadFromFileAsync, with the failure paths returning null.
    text = _strip_comments(
        (REPO / "TarkovAddons" / "assets" / "asset_bundles.h").read_text(encoding="utf-8")
    )
    load = re.search(r"inline Il2CppObject\* start_load\b.*?\n    \}", text, re.DOTALL)
    assert load is not None
    assert "il2cpp_offsets::unity6000_runtime()" not in load.group()
    assert "std::ofstream" in load.group()
    assert "LoadFromFileAsync" in load.group()
    assert "return request_object" in load.group()


def _unity_header_source() -> str:
    return _strip_comments(
        (REPO / "TarkovAddons" / "il2cpp" / "unity.h").read_text(encoding="utf-8")
    )


def _init_waits_for_class_init_before_resolving(body: str) -> bool:
    # unity::init() must WAIT, observe-only, for the required classes to be
    # initialized by the game before it resolves any method. The alternative is
    # that get_method_by_param -> il2cpp_class_methods -> il2cpp_class_initialized
    # FORCES Class::Init on a false read during boot, which faults SetupFields
    # hashing a null field type while the game's own MetadataCache::Initialize is
    # still building the type table on Unity's main thread (GameAssembly+0x6850A6,
    # the null+0x2A read).
    return (
        "all_required_initialized(required, kUnityRequiredClassCount)" in body
        and body.index("all_required_initialized(required, kUnityRequiredClassCount)")
        < body.index("find_objects_of_type_internal")
    )


def test_unity6_init_waits_for_class_init_before_resolving_methods() -> None:
    body = _function_body(_unity_header_source(), "inline bool init()")
    assert _init_waits_for_class_init_before_resolving(body)


def test_unity6_init_rejects_resolved_without_initialized() -> None:
    # Swapping the wait predicate for the resolved-only check makes the wait pass
    # the moment the class pointer is non-null, which is exactly the pre-fix shape:
    # method resolution runs while the class may still be un-initialized and forces
    # Class::Init on a half-built class.
    text = _unity_header_source()
    body = _function_body(text, "inline bool init()")
    broken = body.replace("all_required_initialized", "all_required_resolved")
    assert broken != body
    assert not _init_waits_for_class_init_before_resolving(broken)


def _required_initialized_observes_without_forcing(body: str) -> bool:
    return (
        "il2cpp_class_initialized_observe" in body
        and "il2cpp_class_initialized(" not in body
    )


def test_unity6_required_initialized_predicate_observes_without_forcing() -> None:
    body = _function_body(_unity_header_source(), "inline bool all_required_initialized")
    assert _required_initialized_observes_without_forcing(body)


def test_unity6_required_initialized_predicate_rejects_forcing() -> None:
    # Reverting the predicate to the forcing il2cpp_class_initialized re-arms the
    # boot-time Class::Init force, which is the exact crash this gate exists to
    # prevent. il2cpp_class_initialized_observe never calls Class::Init; the
    # forcing wrapper does.
    text = _unity_header_source()
    body = _function_body(text, "inline bool all_required_initialized")
    broken = body.replace(
        "il2cpp_class_initialized_observe", "il2cpp_class_initialized", 1
    )
    assert broken != body
    assert not _required_initialized_observes_without_forcing(broken)
