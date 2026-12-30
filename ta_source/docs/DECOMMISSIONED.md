# Decommissioned diagnostics

Features that were implemented to catch a specific bug, served their purpose,
and were then removed (or are marked for removal) once the root cause was
fixed. Each entry records what it watched, what it proved, what replaced it,
and its status. This is a living list — add to it as diagnostics retire.

## Retired

### Jump-state one-shot hooks
- **Watched:** the first jump-state frame's horizontal displacement
  (`ApplyMotion` / `DirectApplyMotion` one-shot hooks).
- **Proved:** the jump-height boost needed a sustained horizontal lerp, not a
  one-shot multiply — the one-shot read in-game as "rise, then a forward
  lurch".
- **Replaced by:** scaling `JumpPlayerState._initialMagnitude` once in
  `hk_jump_state_enter`, so the per-frame lerp target is scaled for the whole
  arc.
- **Status:** removed.

### `klass_clobber` (DR0–DR3 hardware write-watchpoints)
- **Watched:** resolved `class+0x58` parent slots (the `CameraManager`
  placeholder victim).
- **Proved:** the negative — no wild write into the watched slots. The
  type-clobber crash is a wild READ via a garbage parent index, not a write
  into `types[]`.
- **Replaced by:** the null-return tripwire in `hk_il2cpp_class_from_type`
  (returns null on a non-canonical `Il2CppType*`, so the read no longer
  faults).
- **Status:** retired (annotation only; code retained).

### `type_clobber_probe` (MidHook at `0x5FD845`)
- **Watched:** the `types[]` slots at boot (first-N materialization samples +
  a NON-CANONICAL `Il2CppType*` tripwire) and the write-read proximity at the
  parent-load site.
- **Proved:** the negative — the `types` base is stable (`rva=0x67A0FF0`) and
  the slots are valid at boot; the corrupt value is read, not written (a wild
  READ via a garbage parent index), so the write-read race hypothesis is
  disproven.
- **Replaced by:** the null-return tripwire in `hk_il2cpp_class_from_type`
  (survives the wild read instead of naming only the reader).
- **Status:** retired (annotation only; code retained). Its sample lines stay
  only until the null-return tripwire supersedes them.

### `types_region_guard` (VirtualProtect PAGE_READONLY)
- **Watched:** any post-init write into `types[0..typesCount)`.
- **Proved:** the negative — there is no wild write into `types[]`; the crash
  is a wild READ via a garbage parent index, so the guard never caught a
  writer because there is none to catch.
- **Replaced by:** the null-return tripwire in `hk_il2cpp_class_from_type`.
- **Status:** retired (annotation only; code retained).

### `types_slot_watch` (DR0 write-watchpoint on the pinned slot)
- **Watched:** the one pinned corrupt generic-type slot `types[1048674]`
  (`rva=0x6FA1300`), an 8-byte DR0 write-watchpoint.
- **Proved:** the negative — no write ever lands there; the slot is already
  non-canonical at the read (a wild READ via a garbage parent index), so the
  writer hypothesis is disproven.
- **Replaced by:** the null-return tripwire in `hk_il2cpp_class_from_type`.
- **Status:** re-enabled as an opt-in instrument (2026-12-08) — default OFF,
  `TA_CATCH_TYPES_SLOT=1` arms the DR0 watchpoint, and `install()` refuses to arm
  while `klass_clobber` is enabled (DR0 is shared; the repro runs
  `TA_CATCH_KLASS_CLOBBER=0`). See `il2cpp/types_slot_watch.h`.

### `string_newlen_probe` (InlineHook on `String::NewLen`)
- **Watched:** every IL2CPP `String::NewLen` allocation (2-arg body, RVA
  `0x65AD60`) whose UTF-8 byte length exceeded 4096 — chasing a hypothesis that
  the telemetry/WebSocketSend JSON string overran its trailing `chars` buffer.
- **Proved:** the negative — the `>4096` UTF-16 overflow hypothesis was
  disproven. `String::NewLen` / `NewUtf16` are correct; the corruption was the
  mod's own stale field write (since fixed).
- **Replaced by:** nothing — the probe was chasing a disproven hypothesis.
- **Status:** removed.

### `ws_wire_probe` (InlineHooks on `WsWireProtocol.Encode` + `GetUtf8BytesOrEmpty`)
- **Watched:** the Ws wire encoder — `WsWireProtocol.GetUtf8BytesOrEmpty(string)`
  (RVA `0x1C2E330`) and `WsWireProtocol.Encode(messageType, byte[], byte[],
  byte[])` (RVA `0x1C2DBD0`) — the two edges of the WebSocket message assembly.
- **Proved:** the negative — in build 1.3.5.1.48982 the client<->server
  transport is HTTP, not Ws: `json_traffic_dump`
  (`JsonConvert.SerializeObject`/`DeserializeObject`) fires while `Encode` never
  does. The corrupting UTF-16 write (fragments `"gw-pve"` / `"rkov.ru"` /
  `"repeatalbeQuests"` / `"hand"` / `"3k6"` landing contiguously across
  `Il2CppClass` fields 0x58→0xB0) is sourced from the HTTP request-string build,
  not the Ws wire assembly.
- **Replaced by:** `module/http_wire_probe.h` — an observe-only InlineHook on
  `UnityEngine.Networking.UnityWebRequest.set_url(string)` (RVA `0x594DC00`,
  name-resolved from the manifest as `unitywebrequest_set_url`), the choke point
  every `EftClientBackendSession` request reaches with the full assembled URL.
  Gate `TA_DUMP_HTTP_WIRE`, side file `tarkovaddons_http_wire.log`.
- **Status:** removed.

## Standing diagnostics (retained, not retired)

- `util/crash_probe.h` — the freed-type / null-object catch cases (1–7) are
  the standing survive-the-game's-own-races instrument; they are retained
  because the game's half-built-class races recur.
- `type-clobber-probe:` sample lines — retained as the boot-time `types[]`
  sanity witness until the null-return tripwire supersedes them.
