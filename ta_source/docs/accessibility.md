# Appearance accessibility

Visuals → Appearance now includes menu zoom (0.75–1.5), independent overlay
text scaling (0.75–1.5), a high-contrast menu, four colour palettes,
and a floating preview. Save through Configs to preserve these settings.

Menu zoom affects menu text and widget geometry. Overlay text scaling multiplies
the existing ESP, quest, minimap-label, ammo HUD and watermark font sizes;
world coordinates and minimap marker sizes remain unchanged.

High contrast brightens secondary text and borders and removes artwork and the
moving dot background. Turning it off restores the normal palette.

Blue/orange (vivid), purple/teal (vivid), natural (muted) and high contrast
are alternatives to red/green distinctions. Every scheme assigns a colour per
role and keeps the pairs that must be read at a glance — visible/occluded,
high/low health, the player/scav/boss comparison and the close-range tripwire
warning — separated by lightness rather than by hue alone. Lightness survives
protanopia, deuteranopia, tritanopia and monochromacy;
`tools/tests/test_color_schemes.py` simulates all four and fails if a pair
collapses. The vivid schemes are the saturated defaults; natural is
deliberately desaturated for long sessions; high contrast is a white/black
luminance ladder with the widest separation the table can express, for
achromatopsia and for displays where mid-tones wash out. Applying a palette
replaces the 43 ESP colours, the radar's corpse colour and the six chams
colours once; subsequent custom edits are retained. Restore default colours
resets them to blue/orange (vivid). Reset zoom and contrast does not alter
colours or the existing readability effects.

Loot price colouring is part of the table too. Both modes — the two-stop
gradient and the six bands — are luminance ladders, so a brighter row is worth
more in every scheme and under every simulated vision model. They used to be a
grey/green/yellow/orange/red/purple rainbow that no palette could reach, which
is why a corpse or container list kept its old colours after Apply.

The floating preview uses sample labels and the actual overlay text renderer.
It stays available while changing tabs or scrolling and hides when the menu
closes. Outline, shadow and background can be adjusted from the preview.
Unusual colour-vision needs may still require individual adjustment beyond the
four palettes.

`tools/tests/test_accessibility.py` compiles the scale bounds and palette reset
logic, including negative controls for missing bounds, NaN handling and failure
to restore the normal palette. A live game session is still needed to assess
layout and legibility on the user's display.

## Build validation (2026-10-20)

CMake/Ninja Prod built and linked all three DLL targets with MSVC 14.51.36231,
exit 0. Warnings were emitted by the launcher, SDK and vendored dependencies;
no warnings named the changed UI source files. Nothing was installed into the
launcher directory. Output: `TarkovAddons/out/prod/with_aimbot/TarkovAddons.dll`.

This checkout needed the installed Visual Studio Ninja directory on PATH and
an already-initialized vcvars64 environment. The plain deploy invocation first
failed to find Ninja, then selected MinGW; the successful build used CC=cl and
CXX=cl in the Visual Studio environment with slot `accessibility-msvc`.

Focused checks passed: 53 accessibility/menu cases, 40 accessibility/localisation/
source-count cases, and 25 map-analysis cases (these sets overlap). The complete
repository suite has additional failures and is not a clean acceptance gate.
New control labels exist in all 19 locale files; the two explanatory help
paragraphs currently use English in the non-English locales.

Final full-suite run on Windows: 807 passed, 15 skipped, 52 subtests passed,
20 failed. Eighteen failures raised TypeError while attempting to invoke an
unresolved compiler; the other two were the previously documented hwid_check
manifest expectation and aim-state stamp assertion. The suite log is retained
locally at `build/accessibility_final_pytest.log`.
