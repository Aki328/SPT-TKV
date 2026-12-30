# TarkovLauncherBypass — launcher-side proxy.
#
# Loads the TarkovAddons.dll stage2 mod (the BattlEye-neutralization stage and the
# mod are one image now).

enable_language(C)

set(BYPASS_SOURCES
    dllmain.cpp
    feature/disabler.cpp
    feature/injector.cpp
    feature/spoofer.cpp
    util/compat_profile.cpp
    util/hooking.cpp
    util/logger.cpp
    ${CMAKE_SOURCE_DIR}/external/safetyhook/safetyhook.cpp
    ${CMAKE_SOURCE_DIR}/external/safetyhook/Zydis.c
)

set(BYPASS_HEADERS
    feature/disabler.h
    feature/injector.h
    feature/spoofer.h
    libs/ntdll.h
    ${CMAKE_SOURCE_DIR}/external/safetyhook/safetyhook.hpp
    ${CMAKE_SOURCE_DIR}/external/safetyhook/Zydis.h
    ${CMAKE_SOURCE_DIR}/shared/module_paths.h
    util/compat_profile.h
    util/globals.h
    util/hooking.h
    util/logger.h
)

add_library(TarkovLauncherBypass SHARED ${BYPASS_SOURCES} ${BYPASS_HEADERS})

set_target_properties(TarkovLauncherBypass PROPERTIES
    OUTPUT_NAME TarkovLauncherBypass
    RUNTIME_OUTPUT_DIRECTORY_PROD "${CMAKE_BINARY_DIR}/out/prod/with_aimbot"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_SOURCE_DIR}/TarkovLauncherBypass/x64/Debug"
)

target_include_directories(TarkovLauncherBypass PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/external
    ${CMAKE_SOURCE_DIR}/shared
)

# /bigobj: external/safetyhook/Zydis.c is an ~11 MB single TU.
# threadSafeInit- removes the compiler's _tls_index guard code from this
# manually-mapped module, so it does not need static-CRT TLS on arbitrary
# BsgLauncher/CEF threads or a rewritten TEB TLS array.
target_compile_options(TarkovLauncherBypass PRIVATE /bigobj /Zc:threadSafeInit-)

# Common flags (defined project-wide in the top-level CMakeLists.txt)
target_compile_options(TarkovLauncherBypass PRIVATE ${TA_COMMON_COMPILE_FLAGS})

target_compile_definitions(TarkovLauncherBypass PRIVATE
    CPPDYNAMICLIBRARYTEMPLATE_EXPORTS
    _WINDOWS
    _USRDLL
    # Spelling kept in step with the vcxproj's <CharacterSet>Unicode</CharacterSet>
    # and with TarkovAddons/CMakeLists.txt. `=0` was a trap, not a difference:
    # #ifdef tests definedness, not value, so -DUNICODE=0 still selects the wide
    # side of every UNICODE-ambiguous Windows typedef. Measured: with no define
    # WNDCLASSEX becomes WNDCLASSEXA; with either spelling it is WNDCLASSEXW.
    UNICODE
    _UNICODE
    ZYDIS_STATIC_BUILD
)

# Debug
target_compile_definitions(TarkovLauncherBypass PRIVATE
    $<$<CONFIG:Debug>:_DEBUG>
)

# Prod
target_compile_definitions(TarkovLauncherBypass PRIVATE
    $<$<CONFIG:Prod>:NDEBUG>
)

# Link options
set_target_properties(TarkovLauncherBypass PROPERTIES
    DEBUG_INFORMATION_FORMAT "$<$<CONFIG:Debug>:Database>$<$<CONFIG:Prod>:None>"
    LINK_FLAGS_PROD "/LTCG /OPT:REF /OPT:ICF"
)

# Bypass Prod does not emit debug info (GenerateDebugInformation=false in vcxproj)

# ---------------------------------------------------------------------------
# Copy compatibility profiles into the output tree.
# ---------------------------------------------------------------------------
set(TA_COMPAT_PROFILES_DIR "${CMAKE_SOURCE_DIR}/compatibility/profiles")
if(EXISTS "${TA_COMPAT_PROFILES_DIR}")
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/ta/compatibility/profiles)

    # CMake foreach does NOT expand globs -- a literal "*" entry is never a
    # directory, so the old loop body never ran and the profile tree was
    # missing from the build output. GLOB explicitly.
    #
    # CONFIGURE_DEPENDS because adding a profile is a DATA change: without it a
    # configured tree keeps copying the profiles it saw last time it configured,
    # and a refreshed profile silently never reaches out\.
    file(GLOB TA_PROFILE_DIRS CONFIGURE_DEPENDS
        LIST_DIRECTORIES true
        "${TA_COMPAT_PROFILES_DIR}/*"
    )

    foreach(TA_PROFILE_DIR ${TA_PROFILE_DIRS})
        if(NOT IS_DIRECTORY "${TA_PROFILE_DIR}")
            continue()
        endif()
        get_filename_component(TA_PROFILE_NAME "${TA_PROFILE_DIR}" NAME)
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/ta/compatibility/profiles/${TA_PROFILE_NAME})
        # COPYONLY: the manifest is data. Without it configure_file expands
        # @VAR@ sequences inside the notes and ships a corrupted profile.
        configure_file(
            ${TA_PROFILE_DIR}/manifest.json
            ${CMAKE_CURRENT_BINARY_DIR}/ta/compatibility/profiles/${TA_PROFILE_NAME}/manifest.json
            COPYONLY
        )
    endforeach()
endif()
