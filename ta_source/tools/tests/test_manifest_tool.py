from __future__ import annotations

import json
import struct
import tempfile
import unittest
from pathlib import Path

from tools.manifest_tool import (
    build_manifest,
    describe_module,
    find_pattern_matches,
    inspect_isil,
    inspect_pe,
    main as manifest_tool_main,
    parse_legacy_cfg,
    parse_pattern,
    parse_unsigned,
    rva_to_file_offset,
    validate_manifest,
)


class LegacyParserTests(unittest.TestCase):
    def test_parser_trims_comments_and_rejects_duplicates(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "offsets.cfg"
            path.write_text(
                "\n".join(
                    [
                        "# comment = ignored",
                        " first = 0x10 # inline comment",
                        "first = 0x20",
                        "empty=",
                        "malformed",
                    ]
                ),
                encoding="utf-8",
            )

            values, issues = parse_legacy_cfg(path)

        self.assertEqual(values, {"first": "0x10", "empty": ""})
        self.assertEqual(len(issues), 2)
        self.assertTrue(any(issue.path.endswith(":3") for issue in issues))
        self.assertTrue(any(issue.path.endswith(":5") for issue in issues))
        self.assertTrue(any("duplicate" in issue.message for issue in issues))

    def test_unsigned_parser_accepts_hex_and_decimal(self) -> None:
        self.assertEqual(parse_unsigned("0x20", "test"), 32)
        self.assertEqual(parse_unsigned("32", "test"), 32)
        self.assertIsNone(parse_unsigned("", "test"))
        with self.assertRaises(ValueError):
            parse_unsigned("-1", "test")
        with self.assertRaises(ValueError):
            parse_unsigned("0x10000000000000000", "test")


class IsilTests(unittest.TestCase):
    def test_isil_build_identity_is_detected(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            build = root / "Assembly-CSharp" / "EFT" / "Build.txt"
            build.parent.mkdir(parents=True)
            build.write_text('Build id: 9.8.7.12345\n', encoding="utf-8")
            info = inspect_isil(root)

        self.assertEqual(info.build_version, "9.8.7.12345")
        self.assertEqual(info.build_evidence, (str(Path("Assembly-CSharp") / "EFT" / "Build.txt"),))

    def test_clear_rvas_keeps_patterns_for_new_profile(self) -> None:
        manifest, issues = build_manifest(
            {"il2cpp_domain_assembly_open": "0x1234"},
            {"il2cpp_domain_assembly_open": "48 83 ??"},
            profile_id="",
            game_version="9.8.7.12345",
            clear_rvas=True,
        )

        self.assertEqual(issues, [])
        self.assertEqual(manifest["profile"]["id"], "eft-9.8.7.12345")
        self.assertIsNone(manifest["symbols"][0]["rva"])
        self.assertEqual(manifest["symbols"][0]["patterns"], ["48 83 ?"])


    def test_launcher_entries_keep_their_native_module_mapping(self) -> None:
        manifest, issues = build_manifest(
            {
                "be_service_check": "",
                "load_be_client": "",
                "be_client_start": "",
                "be_client_init": "",
                "load_be_client_known_offset": "0x1000",
                "run_validation_movenext_offset": "0x2000",
            },
            {},
            profile_id="launcher-test",
            game_version="test",
            clear_rvas=True,
        )
        modules = {symbol["name"]: symbol["module"] for symbol in manifest["symbols"]}
        self.assertEqual(issues, [])
        self.assertEqual(modules["be_service_check"], "UnityPlayer.dll")
        self.assertEqual(modules["load_be_client"], "GameAssembly.dll")
        self.assertEqual(modules["be_client_start"], "GameAssembly.dll")
        self.assertEqual(modules["be_client_init"], "GameAssembly.dll")
        self.assertEqual(modules["load_be_client_known_offset"], "GameAssembly.dll")
        self.assertEqual(modules["run_validation_movenext_offset"], "GameAssembly.dll")

    def test_hwid_check_maps_to_gameassembly_regardless_of_default_module(self) -> None:
        # hwid_check matches no legacy prefix, so it used to be placed by the
        # --default-module fallback. A non-default default-module would have
        # misfiled it; the explicit mapping must win.
        manifest, issues = build_manifest(
            {"hwid_check": "0x1000"},
            {},
            profile_id="hwid-test",
            game_version="test",
            default_module="UnityPlayer.dll",
        )
        symbols = {symbol["name"]: symbol for symbol in manifest["symbols"]}
        self.assertEqual(issues, [])
        self.assertEqual(symbols["hwid_check"]["module"], "GameAssembly.dll")

    def test_hwid_check_is_tracked_but_never_required(self) -> None:
        # It is consumed by feature/spoofer.cpp only, so it must never become a
        # required symbol of the core profile.
        manifest, _ = build_manifest(
            {},
            {"hwid_check": ""},
            profile_id="hwid-test",
            game_version="test",
            clear_rvas=True,
        )
        symbols = {symbol["name"]: symbol for symbol in manifest["symbols"]}
        self.assertIn("hwid_check", symbols)
        self.assertFalse(symbols["hwid_check"]["required"])
        self.assertEqual(symbols["hwid_check"]["patterns"], [])
        self.assertIsNone(symbols["hwid_check"]["rva"])

    def test_shipped_patterns_cfg_exposes_hwid_check_slot(self) -> None:
        # Guards the regression: hwid_check was read by spoofer.cpp but existed in
        # no config file, making it an invisible compiled-in dependency. F7 in
        # compatibility/PROFILE_GUIDE.md fixed it by adding the slot; the
        # regression is ABSENCE.
        #
        # The assertion used to require the cfg's hwid_check pattern to match the
        # pattern a shipped profile carried. That no longer holds: the Unity 6
        # profiles (1.3.5.0.48914, 1.3.5.1.48982) intentionally omit
        # GameAssembly-side BattlEye/HWID targets, because GameAssembly's
        # executable sections are encrypted on disk and those addresses must be
        # re-derived in-process after decryption. The cfg's hwid_check slot is a
        # legacy 1.3.0.2.48779 leftover, so there is no current profile pattern
        # for it to match. This asserts that fact rather than fabricating a match:
        # the slot must still exist and parse, and no shipped profile may carry
        # hwid_check. If a future profile ships it again, restore the match check
        # and re-point the cfg at its live pattern.
        repo = Path(__file__).resolve().parents[2]
        values, truncated = parse_legacy_cfg(repo / "TarkovAddons" / "patterns.cfg")
        self.assertEqual(truncated, [])
        self.assertIn("hwid_check", values)
        raw = values["hwid_check"]
        self.assertNotEqual(raw, "", "a blank slot falls back to the signature "
                            "compiled into the DLL -- PROFILE_GUIDE.md §5")
        parse_pattern(raw)  # the slot must still hold a parseable pattern
        shipped = {
            symbol["name"]
            for manifest in (repo / "compatibility" / "profiles").glob("*/manifest.json")
            for symbol in json.loads(manifest.read_text(encoding="utf-8-sig"))["symbols"]
            if symbol["name"] == "hwid_check"
        }
        self.assertEqual(
            shipped,
            set(),
            "a shipped profile carries hwid_check again; re-point the cfg slot at "
            "its live pattern and restore the match assertion",
        )


class PatternTests(unittest.TestCase):
    def test_pattern_parser_preserves_literal_zero(self) -> None:
        pattern = parse_pattern("48 00 ? 89")
        self.assertEqual(pattern, (0x48, 0x00, None, 0x89))

    def test_legacy_pattern_can_be_built(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            offsets = root / "offsets.cfg"
            patterns = root / "patterns.cfg"
            offsets.write_text("il2cpp_domain_assembly_open=0x1000\n", encoding="utf-8")
            patterns.write_text("il2cpp_domain_assembly_open=48 83 ??\n", encoding="utf-8")
            offset_values, offset_issues = parse_legacy_cfg(offsets)
            pattern_values, pattern_issues = parse_legacy_cfg(patterns)

        manifest, issues = build_manifest(
            offset_values,
            pattern_values,
            profile_id="test-profile",
            game_version="test-build",
        )

        self.assertEqual(offset_issues, [])
        self.assertEqual(pattern_issues, [])
        self.assertEqual(issues, [])
        self.assertEqual(manifest["symbols"][0]["rva"], "0x1000")
        self.assertEqual(manifest["symbols"][0]["patterns"], ["48 83 ?"])


class PeTests(unittest.TestCase):
    @staticmethod
    def make_pe() -> bytes:
        # Minimal PE32+ image with one .text section at RVA 0x1000.
        pe_offset = 0x80
        optional_offset = pe_offset + 4 + 20
        optional_size = 0xF0
        section_offset = optional_offset + optional_size
        raw_offset = 0x200
        raw_size = 0x200
        data = bytearray(raw_offset + raw_size)

        data[0:2] = b"MZ"
        struct.pack_into("<I", data, 0x3C, pe_offset)
        data[pe_offset:pe_offset + 4] = b"PE\0\0"
        struct.pack_into("<H", data, pe_offset + 4, 0x8664)
        struct.pack_into("<H", data, pe_offset + 6, 1)
        struct.pack_into("<I", data, pe_offset + 8, 0x12345678)
        struct.pack_into("<H", data, pe_offset + 20, optional_size)
        struct.pack_into("<H", data, optional_offset, 0x20B)
        struct.pack_into("<I", data, optional_offset + 56, 0x2000)
        struct.pack_into("<I", data, optional_offset + 60, raw_offset)
        data[section_offset:section_offset + 5] = b".text"
        struct.pack_into("<I", data, section_offset + 8, 0x1000)
        struct.pack_into("<I", data, section_offset + 12, 0x1000)
        struct.pack_into("<I", data, section_offset + 16, raw_size)
        struct.pack_into("<I", data, section_offset + 20, raw_offset)
        data[raw_offset:raw_offset + 8] = bytes.fromhex("48 83 EC 28 90 90 90 90")
        return bytes(data)

    def test_pe_metadata_and_rva_conversion(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "GameAssembly.dll"
            path.write_bytes(self.make_pe())
            info = inspect_pe(path)
            descriptor = describe_module(path)

            self.assertEqual(info.size_of_image, 0x2000)
            self.assertEqual(info.timestamp, 0x12345678)
            self.assertEqual(descriptor["size"], 0x2000)
            self.assertEqual(descriptor["pe_timestamp"], "0x12345678")
            self.assertIsNotNone(descriptor["text_sha256"])
            self.assertEqual(rva_to_file_offset(info, 0x1000), 0x200)
            self.assertIsNone(rva_to_file_offset(info, 0x3000))

            manifest = {
                "schema_version": 1,
                "profile": {"id": "pe-test", "game_version": "test"},
                "modules": {"GameAssembly.dll": descriptor},
                "symbols": [
                    {
                        "name": "test_symbol",
                        "module": "GameAssembly.dll",
                        "kind": "function",
                        "rva": "0x1000",
                        "patterns": ["48 83 EC 28 ? ? ? ?"],
                        "required": True,
                    }
                ],
            }
            issues = validate_manifest(manifest, module_dir=Path(directory), strict=True)

        self.assertEqual(issues, [])

    def test_pattern_scan_and_manifest_mismatch(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "GameAssembly.dll"
            path.write_bytes(self.make_pe())
            info = inspect_pe(path)
            with path.open("rb") as stream:
                import mmap

                with mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as data:
                    matches, truncated = find_pattern_matches(
                        data, info, parse_pattern("48 83 EC 28")
                    )
            self.assertEqual(matches, [0x1000])
            self.assertFalse(truncated)

            manifest = {
                "schema_version": 1,
                "profile": {"id": "pe-test", "game_version": "test"},
                "modules": {"GameAssembly.dll": describe_module(path)},
                "symbols": [
                    {
                        "name": "test_symbol",
                        "module": "GameAssembly.dll",
                        "kind": "function",
                        "rva": "0x1001",
                        "patterns": ["48 83 EC 28"],
                        "required": True,
                    }
                ],
            }
            issues = validate_manifest(manifest, module_dir=Path(directory))

        self.assertTrue(any("does not match" in issue.message for issue in issues))
        self.assertTrue(any("not among" in issue.message for issue in issues))


class ManifestValidationTests(unittest.TestCase):
    def test_il2cpp_runtime_generation_is_validated(self) -> None:
        manifest = {
            "schema_version": 1,
            "profile": {"id": "test", "game_version": "test"},
            "modules": {"GameAssembly.dll": {}},
            "symbols": [],
        }
        for runtime in ("unity2022", "unity6000"):
            with self.subTest(runtime=runtime):
                manifest["profile"]["il2cpp_runtime"] = runtime
                self.assertEqual(validate_manifest(manifest), [])
        del manifest["profile"]["il2cpp_runtime"]
        self.assertEqual(validate_manifest(manifest), [], "legacy profiles omit the generation")
        for runtime in ("unity7", "Unity6000", 6000, None):
            with self.subTest(runtime=runtime):
                manifest["profile"]["il2cpp_runtime"] = runtime
                issues = validate_manifest(manifest)
                self.assertTrue(any(issue.path == "profile.il2cpp_runtime" for issue in issues))

    def test_schema_validation_rejects_unknown_fields(self) -> None:
        manifest = {
            "schema_version": 1,
            "profile": {"id": "test", "game_version": "test"},
            "modules": {"GameAssembly.dll": {}},
            "symbols": [
                {
                    "name": "test",
                    "module": "GameAssembly.dll",
                    "kind": "function",
                    "rva": None,
                    "patterns": [],
                    "required": True,
                }
            ],
            "unexpected": True,
        }
        issues = validate_manifest(manifest)
        self.assertTrue(any(issue.path == "unexpected" for issue in issues))

    def test_missing_required_symbol_field_is_rejected(self) -> None:
        manifest = {
            "schema_version": 1,
            "profile": {"id": "test", "game_version": "test"},
            "modules": {"GameAssembly.dll": {}},
            "symbols": [
                {
                    "name": "test",
                    "module": "GameAssembly.dll",
                    "kind": "function",
                    "patterns": [],
                    "required": True,
                }
            ],
        }
        issues = validate_manifest(manifest)
        self.assertTrue(any(issue.path == "symbols[0].rva" for issue in issues))

    def test_managed_resolver_requires_reference(self) -> None:
        manifest = {
            "schema_version": 1,
            "profile": {"id": "test", "game_version": "test"},
            "modules": {"Assembly-CSharp.dll": {}},
            "symbols": [
                {
                    "name": "managed",
                    "module": "Assembly-CSharp.dll",
                    "kind": "function",
                    "resolver": "managed",
                    "rva": None,
                    "patterns": [],
                    "required": True,
                }
            ],
        }
        issues = validate_manifest(manifest)
        self.assertTrue(any(issue.path == "symbols[0].managed" for issue in issues))

    def test_managed_resolver_accepts_reference(self) -> None:
        manifest = {
            "schema_version": 1,
            "profile": {"id": "test", "game_version": "test"},
            "modules": {"Assembly-CSharp.dll": {}},
            "symbols": [
                {
                    "name": "managed",
                    "module": "Assembly-CSharp.dll",
                    "kind": "data",
                    "resolver": "managed",
                    "rva": None,
                    "patterns": [],
                    "required": True,
                    "managed": {
                        "assembly": "Assembly-CSharp",
                        "namespace": "EFT.CameraControl",
                        "type": "CameraManager",
                        "member": "<OpticCameraManager>k__BackingField",
                        "member_kind": "field",
                    },
                }
            ],
        }
        self.assertEqual(validate_manifest(manifest), [])

    def test_schema_file_is_json(self) -> None:
        schema_path = Path(__file__).parents[1] / "manifest.schema.json"
        schema = json.loads(schema_path.read_text(encoding="utf-8"))
        self.assertEqual(schema["$schema"], "https://json-schema.org/draft/2020-12/schema")
        self.assertEqual(schema["properties"]["schema_version"]["const"], 1)


class UpdateRvasTests(unittest.TestCase):
    """`update-rvas` must not report success while dropping a requested symbol.

    Regression: `tools/README.md` documents an rvas.json containing
    `run_validation_movenext_offset`. Run verbatim against the shipped profile
    it printed `WARN skipping unknown symbol`, `Updated 1 symbol(s)` and
    exited 0 -- so 0x1B76260 ended up recorded nowhere in version control and
    nothing went red.
    """

    @staticmethod
    def make_manifest(names: list[str]) -> dict:
        return {
            "schema_version": 1,
            "profile": {"id": "t", "game_version": "t"},
            "modules": {"GameAssembly.dll": {}},
            "symbols": [
                {
                    "name": name,
                    "module": "GameAssembly.dll",
                    "kind": "function",
                    "resolver": "native",
                    "rva": None,
                    "patterns": [],
                    "required": False,
                }
                for name in names
            ],
        }

    def _run(self, manifest: dict, rvas: dict, *extra: str) -> tuple[int, dict, str]:
        argv = ["update-rvas"]
        with tempfile.TemporaryDirectory() as directory:
            manifest_path = Path(directory) / "manifest.json"
            rvas_path = Path(directory) / "rvas.json"
            manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
            rvas_path.write_text(json.dumps(rvas), encoding="utf-8")
            before = manifest_path.read_bytes()
            code = manifest_tool_main([*argv, str(manifest_path), "--rvas", str(rvas_path), *extra])
            after = manifest_path.read_bytes()
            written = json.loads(manifest_path.read_text(encoding="utf-8"))
        return code, written, "unchanged" if before == after else "written"

    def test_unknown_symbol_fails_and_writes_nothing(self) -> None:
        code, written, state = self._run(
            self.make_manifest(["load_be_client"]),
            {"load_be_client": "0xEE2660", "run_validation_movenext_offset": "0x1B76260"},
        )
        self.assertEqual(code, 1, "an unknown name must be an error, not a warning")
        self.assertEqual(state, "unchanged", "a partial update must not be written")
        # The known symbol must not have been applied either -- fail closed.
        self.assertIsNone(written["symbols"][0]["rva"])

    def test_every_unknown_name_is_reported(self) -> None:
        code, _, _ = self._run(self.make_manifest(["a"]), {"nope1": "0x1", "nope2": "0x2"})
        self.assertEqual(code, 1)

    def test_allow_unknown_records_the_known_subset(self) -> None:
        code, written, state = self._run(
            self.make_manifest(["load_be_client"]),
            {"load_be_client": "0xEE2660", "run_validation_movenext_offset": "0x1B76260"},
            "--allow-unknown",
        )
        self.assertEqual(code, 0)
        self.assertEqual(state, "written")
        self.assertEqual(written["symbols"][0]["rva"], "0xEE2660")
        self.assertEqual(len(written["symbols"]), 1)

    def test_all_known_succeeds(self) -> None:
        code, written, state = self._run(
            self.make_manifest(["load_be_client"]), {"load_be_client": "0xEE2660"}
        )
        self.assertEqual(code, 0)
        self.assertEqual(state, "written")
        self.assertEqual(written["symbols"][0]["rva"], "0xEE2660")

    def test_rvas_must_be_an_object(self) -> None:
        self.assertEqual(self._run(self.make_manifest(["a"]), ["nope"])[0], 2)


class ShippedProfileDriftTests(unittest.TestCase):
    """The newer shipped profile must not silently drop symbols the older one had.

    `compatibility/profiles/<build>/manifest.json` used to be generated from
    `TarkovAddons/{offsets,patterns}.cfg`, and this class checked that the
    profile did not drift from those cfg files. The Unity 6 migration changed
    that: the shipped profiles (1.3.5.0.48914, 1.3.5.1.48982) are derived from
    the decrypted GameDump via compatibility/REFRESH_RUNBOOK.md, not from the
    legacy cfg files, which now describe build 1.3.0.2.48779. So the
    cfg-vs-profile comparison is gone, and the drift that matters now is between
    the two shipped profiles themselves: 1.3.5.1.48982 supersedes 1.3.5.0.48914,
    and a hand-edit or refresh that silently dropped a symbol 48914 shipped would
    be invisible until the game stopped resolving it -- which is the failure this
    class exists to catch.

    Deliberately does NOT read `TarkovAddons/GameDump/`: it is gitignored, so a
    test needing it would be unrunnable on a fresh clone. Byte/RVA checking
    belongs to `manifest_tool.py validate`, which needs the PE files supplied.
    """

    REPO = Path(__file__).resolve().parents[2]
    PROFILES_DIR = REPO / "compatibility" / "profiles"
    OLDER = PROFILES_DIR / "1.3.5.0.48914" / "manifest.json"
    NEWER = PROFILES_DIR / "1.3.5.1.48982" / "manifest.json"

    # The symbols 1.3.5.1.48982 legitimately adds over 1.3.5.0.48914, measured
    # 2026-12-02 by diffing the two manifest symbol sets. Anything NOT on this
    # list is an un-accounted change and the test fails closed.
    KNOWN_ADDED_IN_NEWER = frozenset(
        {
            "be_client_init",
            "be_client_start",
            "il2cpp_gchandle_free",
            "il2cpp_gchandle_get_target",
            "il2cpp_gchandle_new",
            "il2cpp_gchandle_new_weakref",
            "il2cpp_gc_wbarrier_set_field",
            "run_validation_movenext",
            "unity6_body_class_from_name",
            "unity6_body_class_from_type",
            "unity6_body_class_get_field_from_name",
            "unity6_body_class_get_method_from_name",
            "unity6_body_class_get_methods_builder",
            "unity6_body_class_get_nested_types",
            "unity6_body_class_init",
            "unity6_body_field_static_get_value",
            "unity6_body_field_static_set_value",
            "unity6_body_object_new",
            "unity6_body_runtime_class_init",
            "unity6_body_string_new",
            "unity6_body_type_get_object",
            "unitywebrequest_set_url",
        }
    )

    def _names(self, path: Path) -> set[str]:
        self.assertTrue(path.is_file(), f"{path} is missing")
        manifest = json.loads(path.read_text(encoding="utf-8-sig"))
        self.assertEqual(manifest.get("schema_version"), 1, path)
        return {symbol["name"] for symbol in manifest["symbols"]}

    def test_shipped_profile_drops_no_imported_symbol(self) -> None:
        dropped = sorted(self._names(self.OLDER) - self._names(self.NEWER))
        self.assertEqual(
            dropped,
            [],
            "the newer profile (1.3.5.1.48982) dropped a symbol the older one "
            "(1.3.5.0.48914) shipped; a silent drop is invisible until the game "
            "stops resolving it",
        )

    def test_shipped_profile_invents_no_symbol(self) -> None:
        extra = sorted(
            self._names(self.NEWER) - self._names(self.OLDER) - set(self.KNOWN_ADDED_IN_NEWER)
        )
        self.assertEqual(
            extra,
            [],
            f"the newer profile adds symbols that are not on KNOWN_ADDED_IN_NEWER: {extra}",
        )

    def test_shipped_profile_reports_the_symbol_count_it_claims(self) -> None:
        self.assertEqual(len(self._names(self.OLDER)), 18, "1.3.5.0.48914 symbol count")
        self.assertEqual(len(self._names(self.NEWER)), 40, "1.3.5.1.48982 symbol count")


class ExportUnwrapArityTests(unittest.TestCase):
    """A baked RVA that overrides an export must preserve the caller's arity.

    A profile symbol may declare both `export_name` and a baked `rva`. That
    combination means "the PE export is a wrapper; call the body it reaches
    instead", and it is usually right: on 1.2.5.0.48146 four il2cpp exports are
    security/argument wrappers around a distinct internal body, and
    `scan::follow_export_thunk` cannot reach those bodies because it only
    follows a LEADING `E9 rel32` / `FF 25 jmp [rip+disp32]`.

    It is wrong for exactly one symbol, and the failure is silent.
    `il2cpp_string_new`'s export is not a wrapper but an ARITY ADAPTER: it
    computes `strlen(str)` into rdx and only then tail-jmps to the 2-arg
    `il2cpp_string_new_len` body. `il2cpp/exports.h` calls `il2cpp_string_new`
    with ONE argument, so recording that body leaves edx as caller residue
    (measured 0) and returns a valid, non-null, ZERO-LENGTH Il2CppString. No
    fault, no log -- every string the mod builds is simply empty, and because
    `Il2CppString.length` is written once at allocation and never recomputed,
    writing into `chars` cannot recover it.

    Deliberately does NOT read `TarkovAddons/GameDump/`: it is gitignored, so a
    test needing the PE would be unrunnable on a fresh clone. The invariants
    here are properties of the il2cpp API, not of one build, so they hold
    without the bytes. Byte-level checking belongs to `verify_manifest.py`.
    """

    REPO = Path(__file__).resolve().parents[2]
    PROFILES_DIR = REPO / "compatibility" / "profiles"

    # Measured on 1.2.5.0.48146 by disassembling each export and comparing the
    # argument registers its body reads against the call in il2cpp/exports.h.
    # Adding a name here is a claim that you did the same; see the docstring for
    # the one shape that passes every other check and is still wrong.
    MEASURED_SAFE_UNWRAPS = frozenset(
        {
            "il2cpp_class_from_name",  # export 0x5B7CF0 calls body 0x5A4000, 3 args both sides
            "il2cpp_class_get_method_from_name",  # 0x5B8550 calls 0x5C82F0, 4 args both sides
            "il2cpp_field_static_get_value",  # 0x5B9900 calls 0x5ADD40, 2 args both sides
            "il2cpp_runtime_class_init",  # 0x5BAD60 is a pure jmp to 0x5B4050, 1 arg
        }
    )

    def _profiles(self) -> list[Path]:
        found = sorted(self.PROFILES_DIR.glob("*/manifest.json"))
        self.assertTrue(found, f"no shipped profiles under {self.PROFILES_DIR}")
        return found

    def test_every_shipped_profile_declares_the_identities_the_build_gate_checks(
        self,
    ) -> None:
        """The launcher's build gate compares SizeOfImage and PE timestamp per module.

        Those two fields are the only thing that turns "the game updated" into
        one loud message instead of a per-symbol byte-check warning, so a
        profile that omits them is not a cosmetic omission: `gate_live_module`
        cannot match, reports Unreadable, and patches anyway on the per-symbol
        byte checks. That is the silent degradation the gate exists to end, so
        the data it reads is asserted here rather than assumed.

        Both module keys are required because a gate keyed on one file cannot
        see the other change: GameAssembly's identity moved between 1.2.5 and
        1.3.0 while UnityPlayer's did not.
        """
        for path in self._profiles():
            manifest = json.loads(path.read_text(encoding="utf-8-sig"))
            with self.subTest(profile=path.parent.name):
                modules = manifest.get("modules")
                self.assertIsInstance(modules, dict, f"{path} declares no modules block")
                for module in ("GameAssembly.dll", "UnityPlayer.dll"):
                    self.assertIn(module, modules, f"{path} declares no identity for {module}")
                    identity = modules[module]
                    size = identity.get("size")
                    self.assertIsInstance(size, int, f"{path}: {module} size is not an integer")
                    self.assertGreater(size, 0, f"{path}: {module} size is zero")
                    stamp = identity.get("pe_timestamp")
                    self.assertRegex(
                        stamp if isinstance(stamp, str) else "",
                        r"^0x[0-9A-Fa-f]{1,8}$",
                        f"{path}: {module} pe_timestamp must be a hex string",
                    )

    def _symbols(self, path: Path) -> dict[str, dict]:
        manifest = json.loads(path.read_text(encoding="utf-8-sig"))
        self.assertEqual(manifest.get("schema_version"), 1, path)
        return {symbol["name"]: symbol for symbol in manifest["symbols"]}

    def test_il2cpp_string_new_is_never_unwrapped(self) -> None:
        for path in self._profiles():
            symbol = self._symbols(path).get("il2cpp_string_new")
            if symbol is None:
                continue
            with self.subTest(profile=path.parent.name):
                self.assertIsNone(
                    symbol.get("rva"),
                    "il2cpp_string_new must resolve through the export table. Its "
                    "export computes strlen(str) into rdx before tail-jumping to the "
                    "2-arg il2cpp_string_new_len body; baking that body makes every "
                    "string the mod builds zero-length. See ExportUnwrapArityTests.",
                )
                self.assertEqual(
                    symbol.get("resolution_order"),
                    ["export"],
                    "il2cpp_string_new must not gain an rva/native resolution step",
                )

    def test_every_export_unwrap_is_on_the_measured_allowlist(self) -> None:
        for path in self._profiles():
            unwrapped = {
                name
                for name, symbol in self._symbols(path).items()
                if symbol.get("export_name") and symbol.get("rva")
            }
            with self.subTest(profile=path.parent.name):
                self.assertLessEqual(
                    unwrapped,
                    set(self.MEASURED_SAFE_UNWRAPS),
                    f"{sorted(unwrapped - set(self.MEASURED_SAFE_UNWRAPS))} override an export "
                    "with a baked RVA and are not on MEASURED_SAFE_UNWRAPS. Disassemble the "
                    "export first: if it sets or derives an argument register rather than "
                    "forwarding the caller's own, the body has a different arity and calling "
                    "it directly is wrong.",
                )


if __name__ == "__main__":
    unittest.main()
