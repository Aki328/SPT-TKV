# Third-party licenses and credits

Vendored or imported code carries a note here and a per-file attribution
comment at its use site. Add an entry whenever code is brought in from
another project.

## SPTushonka (SPT patches)

- **Source:** `spt-modules/SPTushonka.SinglePlayer/Patches/…`
- **License:** NCSA Open Source License — Copyright (c) 2026 SPTushonka.
  Full text: [`spt-modules/LICENSE.md`](../spt-modules/LICENSE.md).
- **Attribution convention:** each ported section carries
  `// Ported from SPTushonka <PatchName> (NCSA License, Copyright (c) 2026 SPTushonka). See spt-modules/LICENSE.md.`

Ported patches:

| Patch | Ported as | Notes |
|---|---|---|
| `Progression/ProfileSkillsTerminatePatch` | skill-manager terminate skip | keeps hideout→raid skill progress |
| `MainMenu/ForceRaidModeToLocalPatch` | `force_local_raid_mode` + `IsPveOffline` force | |
| `MainMenu/DisableUseBSGServersCheckbox` | BSG-servers toggle hide | |
