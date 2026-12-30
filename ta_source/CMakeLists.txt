cmake_minimum_required(VERSION 3.23)

project(TarkovAddonsReloaded
    LANGUAGES CXX C RC
    VERSION 3.3.0
)

# The single-EXE delivery maps these DLLs reflectively instead of calling
# LoadLibrary. A dynamically-linked MSVC CRT expects the Windows loader to
# register its module/TLS state and can block during CRT init in that mode.
# Link the CRT statically so the mapped images only import system DLLs.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# ---------------------------------------------------------------------------
# Requirements
# ---------------------------------------------------------------------------
# MSVC v145 (Visual Studio 2022 18.3+)
# CMake 3.23+ (MSVC_MAPFILE support)
# Windows SDK 10.0+

# ---------------------------------------------------------------------------
# Standard
# ---------------------------------------------------------------------------
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ---------------------------------------------------------------------------
# Optimization
#
# CMAKE_BUILD_TYPE is Prod, not one of CMake's four built-in names, so
# CMAKE_CXX_FLAGS_PROD is empty unless it is set here. That is the trap: the
# link flags DID arrive (LINK_FLAGS_PROD is honoured for arbitrary
# configuration names) while no compile flag did, so a Prod build linked
# /LTCG /OPT:REF over 82 translation units compiled at /Od. Every Prod|x64
# build between the CMake conversion (e605d6395) and this commit shipped
# unoptimized.
#
# Kept in step with the vcxproj's Prod|x64 ItemDefinitionGroup:
#   Optimization MaxSpeed          -> /O2
#   WarningLevel Level3            -> /W3   (CMake adds no /W flag for MSVC)
#   ConformanceMode true           -> /permissive-
#   DebugInformationFormat
#     ProgramDatabase              -> /Zi
#
# WholeProgramOptimization (/GL + /LTCG) is deliberately ABSENT from both
# backends. /GL emits MSIL objects that only /LTCG can link, and /LTCG's
# whole-program code generation is a single-threaded Pass 1 that stalls the
# machine (measured 2026-11-30: 53.4 s of a 53.7 s link, vs 0.11 s for
# /OPT:ICF). /O2 stays -- it is per-TU optimisation and compiles in parallel.
# See TarkovAddons/CMakeLists.txt "Link options" and the vcxproj Link blocks.
#
# The two flags below are CORRECTIONS, not new policy. Both were set in the
# vcxproj and missing here, and each had a comment asserting the opposite:
#
#  * /permissive-. The line above used to read "ConformanceMode true ->
#    /permissive- is NOT wanted; /Zc:__cplusplus is already in
#    TA_COMMON_COMPILE_FLAGS". That was wrong on both counts: ConformanceMode
#    true DOES emit /permissive- (measured from the vcxproj's own Tracker.exe
#    command line on 2026-10-12), and /Zc:__cplusplus is a different switch
#    that only makes __cplusplus tell the truth -- it buys no conformance.
#    So the vcxproj compiled in conformance mode and this file did not, and
#    the comment made it look considered.
#
#  * /Zi. DEBUG_INFORMATION_FORMAT was set via a generator expression
#    ($<$<CONFIG:Debug>:Database>$<$<CONFIG:Prod>:Database>) and it produced
#    no /Zi at all -- measured, zero occurrences of /Zi in build.ninja. The
#    link still got /DEBUG, so Prod shipped a PDB with public symbols and no
#    line tables: 4.18 MB, 3 references to 'dxhook.cpp'. With /Zi it is
#    35.49 MB with 7, and every .cpp/.h path is present. This is the same
#    shape as the /O2 bug described above: the text looked configured and the
#    build system quietly did not apply it.
#
#   /Zi matters for this project in particular: tools/symbolize.py resolves an
#   RVA to a function from the .map, and a .map only carries PUBLIC symbols.
#   crash_probe.h's whole output is per-function attribution, so a PDB with no
#   line tables makes every crash report weaker than the vcxproj build it was
#   compared against.
#
# NEGATIVE-CONTROLLED: a clean build with /O2 /GL /W3 instead of the flags
# below produced a byte-identical warning set (135 lines, all Windows SDK
# ntstatus.h C4005 plus xutility C4244, Zydis.h C4005 and the two documented
# Bypass warnings injector.cpp C4312 / spoofer.cpp C4200). /permissive-
# introduced no new warning and no new error on this tree.
# /O2 /GL deliberately NOT applied to Debug: CMake's own Debug defaults
# (/Zi /Ob0 /Od /RTC1) are already correct and this would overwrite them.
set(CMAKE_CXX_FLAGS_PROD "/Zi /O2 /W3 /permissive-")
set(CMAKE_C_FLAGS_PROD "/Zi /O2 /W3")

# ---------------------------------------------------------------------------
# /std is deliberately NOT "unified" with the vcxproj. Read before touching it.
#
# The two spellings do not mean the same thing, so matching them would be a
# downgrade. Measured with a probe compiled three ways against this toolchain
# (MSVC 14.51.36231):
#
#   /std:c++latest       -> _MSVC_LANG 202400   <-- what this build uses
#   /std:c++23preview    -> _MSVC_LANG 202302   <-- what the vcxproj's
#                                                  <LanguageStandard>stdcpp23
#                                                  resolves to
#   /std:c++23           -> _MSVC_LANG 201402   (C++14 -- not a typo)
#
# So `c++latest` is 202400 and `c++23preview` is 202302: this tree compiles a
# NEWER dialect than the vcxproj build does. Adding /std:c++23preview here to
# make the two agree would silently take Prod back two years of standard.
#
# Worse, it would not even work. CMake emits -std:c++latest from the
# CMAKE_CXX_STANDARD 23 / CMAKE_CXX_EXTENSIONS OFF pair, and it appends it
# AFTER CMAKE_CXX_FLAGS_PROD on the command line. cl.exe takes the last /std it
# sees, so a /std added to CMAKE_CXX_FLAGS_PROD is overridden by the generated
# one and changes nothing -- a no-op that looks like a fix, which is the exact
# failure mode this file's other three corrections exist to undo.
#
# If the two ever MUST agree, the vcxproj is the side that should move, not
# this one. Raise its LanguageStandard so both land on the newer dialect.
# ---------------------------------------------------------------------------

# Debug keeps CMake's own defaults (/Zi /Ob0 /Od /RTC1) and only gains /W3,
# which MSVC otherwise does not get from CMake. Appended rather than assigned
# so the defaults survive.
string(APPEND CMAKE_CXX_FLAGS_DEBUG " /W3")
string(APPEND CMAKE_C_FLAGS_DEBUG " /W3")

# ---------------------------------------------------------------------------
# Architecture: x64 only
# ---------------------------------------------------------------------------
# CMAKE_ARCHITECTURE is not available during configure for all generators.
# Check CMAKE_SYSTEM_PROCESSOR or the generator's -A setting.
if(CMAKE_SYSTEM_PROCESSOR STREQUAL "ARM64")
    message(FATAL_ERROR "This project builds x64 only. Detected: ARM64")
endif()

# ---------------------------------------------------------------------------
# Configurations: Debug and Prod
# ---------------------------------------------------------------------------
set(CMAKE_CONFIGURATION_TYPES "Debug;Prod" CACHE STRING "" FORCE)

# ---------------------------------------------------------------------------
# Shared compiler flags
# ---------------------------------------------------------------------------
# /utf-8: source files are UTF-8
# /FS: serialize PDB writes (avoids C1041 with parallel CL)
# /Zc:__cplusplus: don't lie about C++ version
set(TA_COMMON_COMPILE_FLAGS
    /utf-8
    /FS
    /Zc:__cplusplus
)

# ---------------------------------------------------------------------------
# Analysis tree (clang-tidy, and anything else that reads compile_commands.json)
#
# TA_NO_PCH=ON turns the precompiled header off for this configure only.
#
# Why it exists: the Ninja generator exports compile_commands.json and the
# Visual Studio generator does not, which is the entire reason the CMake
# conversion bought us a static-analysis entry point. But the flags it exports
# point at a .pch produced by cl.exe, and clang cannot read an MSVC PCH --
# measured, not guessed:
#
#   $ clang-tidy WatermarkModule.cpp -p build/Prod/x64/opencode
#   error: file '...\cmake_pch.cxx.pch' is not a valid PCH file:
#          file doesn't start with precompiled file magic
#   error: input is not a PCH file
#
# clang *does* accept the /-prefixed MSVC flags in the same file, so the PCH is
# the only blocker. This option exists so tools/run_tidy.ps1 can configure a
# throwaway tree that has none.
#
# It costs a lot of time on purpose -- without the PCH every TU re-parses
# windows.h, 38 standard headers and nlohmann/json -- and it is NEVER what the
# shipping DLL is built with. Do not set it in a tree you intend to deploy.
# ---------------------------------------------------------------------------
option(TA_NO_PCH "Disable the precompiled header (for clang-based tooling only)" OFF)

# ---------------------------------------------------------------------------
# SPT variant
#
# TA_SPT=ON builds the Single Player Tarkov flavour: loaded into the game by
# BepInEx's ordinary LoadLibrary instead of the launcher-side manual map, with
# no anticheat to evade. It compiles out the manual-map survival code (the
# early image-base capture, the PEB-hidden module fallbacks, and the manual
# .rsrc walk) that exists only because the live DLL is mapped with no loader
# record. Live builds leave it OFF.
# ---------------------------------------------------------------------------
option(TA_SPT "Build the SPT (offline, BepInEx-loaded) variant" OFF)

# ---------------------------------------------------------------------------
# Source trees
# ---------------------------------------------------------------------------
add_subdirectory(TarkovAddons)
add_subdirectory(TarkovLauncherBypass)
add_subdirectory(TarkovLauncherEntrypoint/vk_swiftshader)

# ---------------------------------------------------------------------------
# Deployment
# ---------------------------------------------------------------------------
# tools/deploy.py is the authoritative deploy tool. It copies out/prod/* to
# C:\Battlestate Games\BsgLauncher\ and archives symbols.
#
# CMake's role is to build the DLLs and their accompanying PDB/MAP into out/.
