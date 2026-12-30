# vk_swiftshader — Vulkan SwiftShader entrypoint DLL.
#
# Loads alongside TarkovLauncherBypass.dll. Minimal: mostly file logging.

enable_language(C)

set(SHADER_SOURCES
    dllmain.cpp
    ${CMAKE_SOURCE_DIR}/external/safetyhook/safetyhook.cpp
    ${CMAKE_SOURCE_DIR}/external/safetyhook/Zydis.c
)

set(SHADER_HEADERS
    ${CMAKE_SOURCE_DIR}/external/safetyhook/safetyhook.hpp
    ${CMAKE_SOURCE_DIR}/external/safetyhook/Zydis.h
    ${CMAKE_SOURCE_DIR}/shared/module_paths.h
)

add_library(vk_swiftshader SHARED ${SHADER_SOURCES} ${SHADER_HEADERS})

set_target_properties(vk_swiftshader PROPERTIES
    OUTPUT_NAME vk_swiftshader
    RUNTIME_OUTPUT_DIRECTORY_PROD "${CMAKE_BINARY_DIR}/out/prod/with_aimbot"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_SOURCE_DIR}/TarkovLauncherEntrypoint/vk_swiftshader/x64/Debug"
)

target_include_directories(vk_swiftshader PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/external
    ${CMAKE_SOURCE_DIR}/shared
)

# /bigobj: Zydis.c
target_compile_options(vk_swiftshader PRIVATE /bigobj)

# Common flags (defined project-wide in the top-level CMakeLists.txt)
target_compile_options(vk_swiftshader PRIVATE ${TA_COMMON_COMPILE_FLAGS})

target_compile_definitions(vk_swiftshader PRIVATE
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
target_compile_definitions(vk_swiftshader PRIVATE
    $<$<CONFIG:Debug>:_DEBUG>
)

# Prod
target_compile_definitions(vk_swiftshader PRIVATE
    $<$<CONFIG:Prod>:NDEBUG>
)

set_target_properties(vk_swiftshader PROPERTIES
    DEBUG_INFORMATION_FORMAT "$<$<CONFIG:Debug>:Database>$<$<CONFIG:Prod>:None>"
    LINK_FLAGS_PROD "/LTCG /OPT:REF /OPT:ICF"
)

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
