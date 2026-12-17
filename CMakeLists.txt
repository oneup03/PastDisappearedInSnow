cmake_minimum_required(VERSION 3.20)
project(BsTanteiClubSNESRecomp C CXX)

set(CMAKE_C_STANDARD 11)

# Release pin for lobby matching. Release builds stamp the VERSION file so two
# peers can prove they are the same build; everything else stamps "dev".
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" _GAME_VER_RAW)
string(STRIP "${_GAME_VER_RAW}" GAME_RELEASE_VERSION)
set(SNESRECOMP_BUILD_VERSION "" CACHE STRING
    "Lobby release pin (empty = Release uses VERSION, else dev)")
if(SNESRECOMP_BUILD_VERSION STREQUAL "")
    get_property(_is_multi GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
    if(_is_multi)
        set(SNESRECOMP_BUILD_VERSION "$<IF:$<CONFIG:Release>,${GAME_RELEASE_VERSION},dev>")
    elseif(CMAKE_BUILD_TYPE STREQUAL "Release")
        set(SNESRECOMP_BUILD_VERSION "${GAME_RELEASE_VERSION}")
    else()
        set(SNESRECOMP_BUILD_VERSION "dev")
    endif()
endif()

set(SNESRECOMP_ROOT "${CMAKE_SOURCE_DIR}/snesrecomp" CACHE PATH
    "Path to the snesrecomp checkout used by this game")
if(NOT EXISTS "${SNESRECOMP_ROOT}/runner/runner.cmake")
    message(FATAL_ERROR
        "snesrecomp submodule missing at ${SNESRECOMP_ROOT}.\n"
        "Run: git submodule update --init --recursive")
endif()
# Mod packages are part of every project, not an option. The launcher's Mods
# page, the .snesmod loader, the trusted-plugin registry and netplay's mod-set
# gate all hang off this one switch; a build without it cannot exchange mods
# with a peer that has them, and the framework says so at every lobby init.
# Must precede the include: runner.cmake reads it to add the loader sources.
set(SNESRECOMP_ENABLE_MODS ON CACHE BOOL
    "Mod package loader + trusted plugins (required for every title)" FORCE)
include(${SNESRECOMP_ROOT}/runner/runner.cmake)

add_executable(BsTanteiClubSNESRecomp
    ${SNESRECOMP_RUNNER_SOURCES}
    src/main.c
    src/host_contract.c
    src/game_rtl.c
    src/gen_stubs.c
    src/audio.c
    src/audio_cues.c
    src/audio_files.c
    src/export_3ds.c
    src/game_sounds.c
    src/audio_reader.c
    src/audio_import.c
    src/bsx_hle.c
    src/font.c
    src/loop_clean.c
    src/loop_render.c
    src/art.c
    src/mouse.c
    src/options.c
    src/pacing.c
    src/script.c
    src/session.c
    src/setup_wizard.c
    src/soundtrack.c
    src/endings.c
    src/text.c
    src/title.c
)

# ROM identity. rom_identity.txt is the one place the digests live: the build
# turns it into snesrecomp_rom_identity.h (SNESRECOMP_ROM_EXPECTED_SHA256 and
# friends) for src/main.c, and tools/regen.sh, scripts/package_release.sh and
# the release workflow read the same file. A revision bump is one edit there.
snesrecomp_rom_identity(BsTanteiClubSNESRecomp ${CMAKE_SOURCE_DIR}/rom_identity.txt)

# Generated recompiler output. Not committed: it is derived from a copyrighted
# ROM, so every developer regenerates it locally from their own copy -- and a
# release does not ship it either. With -DSNESRECOMP_SETUP_HOST=ON and an empty
# src/gen/, this builds the SETUP HOST instead: the same executable minus the
# recompiled code, whose only path is the launcher's Generate & rebuild wizard.
# That is what release zips contain; the player's machine produces the
# playable binary from their own ROM. Without the option an empty src/gen/ is
# still a hard error (the framework owns the message).
snesrecomp_target_generated_code(BsTanteiClubSNESRecomp ${CMAKE_SOURCE_DIR}/src/gen/zen)
# The later parts: tools/regen_parts.sh generates them, each with its own prefix.
if(SNESRECOMP_SETUP_HOST)
    set(_pvs_module_rule OPTIONAL)   # A setup host has no generated code; a real build must have it all.
endif()
snesrecomp_target_program_module(BsTanteiClubSNESRecomp ${CMAKE_SOURCE_DIR}/src/gen/chu ${_pvs_module_rule})
snesrecomp_target_program_module(BsTanteiClubSNESRecomp ${CMAKE_SOURCE_DIR}/src/gen/kou ${_pvs_module_rule})

# The mod catalog. This names WHERE the packages are; the framework owns the
# layout they are staged into beside the executable, and stages them on every
# build OF THE EXECUTABLE -- including the launcher's own Generate & rebuild on
# a player's machine, which builds only this target and would skip a sibling
# ALL target. mods/preloaded/packages/ holds reviewed, default-disabled
# packages; players install .snesmod archives through the launcher.
# snesrecomp/docs/MOD_PACKAGES.md.
#
# It used to be `snesrecomp_target_stage_dir(... ${CMAKE_SOURCE_DIR}/mods mods)`
# -- the destination spelled per title, which is how three ports in the same
# workspace ended up shipping an empty Mods page and nothing said so. Declaring
# it is now also enforced: a project with packages that never calls this fails
# to configure.
snesrecomp_target_mod_catalog(BsTanteiClubSNESRecomp ${CMAKE_SOURCE_DIR}/mods/preloaded)
# Any other directory the game reads exe-relative (a translations/ table, ...)
# is staged with snesrecomp_target_stage_dir, never with a separate ALL target.

target_include_directories(BsTanteiClubSNESRecomp PRIVATE
    ${SNESRECOMP_RUNNER_INCLUDE_DIRS}
    ${CMAKE_SOURCE_DIR}/minimp3
    ${CMAKE_SOURCE_DIR}/qoa
    # common_rtl.c includes "config.h": the desktop key-map / Config contract
    # the framework host supplies (snesrecomp_target_desktop_host below).
    ${SNESRECOMP_ROOT}/runner/src/desktop
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/recomp/zen
)
target_link_libraries(BsTanteiClubSNESRecomp PRIVATE ${SNESRECOMP_RUNNER_LIBRARIES})
target_compile_definitions(BsTanteiClubSNESRecomp PRIVATE
    SNES_GAME_VERSION="${SNESRECOMP_BUILD_VERSION}"
    SNES_GAME_TITLE="BS Tantei Club"
)
snesrecomp_target_sdl(BsTanteiClubSNESRecomp)

# The desktop host: launcher flow, ROM resolution, config.ini + [KeyMap],
# window + SDL/OpenGL presenters, audio, gamepads, the save-state browser and
# rewind filmstrip, the pacing clock, crash handlers and the post-mortem
# report. src/main.c is the shim that names this title and supplies its
# hooks; the host is the framework's and improves on a submodule pull.
# Add TIER2 once this port reads the interpreter-gap manifest after each run.
snesrecomp_target_desktop_host(BsTanteiClubSNESRecomp)
# Shader presets: the framework's catalog. Our own scanline preset is gone, so take it out of
# a build folder that still has it.
snesrecomp_target_glsl_shader(BsTanteiClubSNESRecomp)
snesrecomp_target_shader_presets(BsTanteiClubSNESRecomp)
add_custom_command(TARGET BsTanteiClubSNESRecomp POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E rm -f
        "$<TARGET_FILE_DIR:BsTanteiClubSNESRecomp>/assets/shaders/scanlines.glslp"
        "$<TARGET_FILE_DIR:BsTanteiClubSNESRecomp>/assets/shaders/_passes/scanlines-pass.glsl"
    VERBATIM)
snesrecomp_target_stage_dir(BsTanteiClubSNESRecomp ${CMAKE_SOURCE_DIR}/assets/fonts assets/fonts)
# Box art in each language, which the game swaps in for the launcher (src/options.c).
snesrecomp_target_stage_dir(BsTanteiClubSNESRecomp ${CMAKE_SOURCE_DIR}/assets/img assets/img)
snesrecomp_target_stage_dir(BsTanteiClubSNESRecomp ${CMAKE_SOURCE_DIR}/translation translation)
snesrecomp_target_stage_dir(BsTanteiClubSNESRecomp ${CMAKE_SOURCE_DIR}/data/cues data/cues)
snesrecomp_target_stage_dir(BsTanteiClubSNESRecomp ${CMAKE_SOURCE_DIR}/data/soundtrack data/soundtrack)
# Staging runs after a link, so an edit to any of these relinks, or a build would leave the
# old copy beside the executable.
file(GLOB_RECURSE _pvs_staged CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/assets/fonts/*" "${CMAKE_SOURCE_DIR}/assets/img/*" "${CMAKE_SOURCE_DIR}/translation/*"
    "${CMAKE_SOURCE_DIR}/data/cues/*" "${CMAKE_SOURCE_DIR}/data/soundtrack/*")
set_property(TARGET BsTanteiClubSNESRecomp APPEND PROPERTY LINK_DEPENDS ${_pvs_staged})
# rom.cfg (the ROM the wizard set this project up from; git-ignored) is
# staged beside the executable when none is there yet, so the first launch
# opens on that dump rather than asking for one.
snesrecomp_target_rom_cache(BsTanteiClubSNESRecomp)

# Shared Dear ImGui pre-boot launcher (ROM picker, verification, display /
# audio / input settings). Self-contained: it brings its own ImGui, GL link and
# staged assets, and defines RECOMP_LAUNCHER so src/main.c compiles its GUI path.
set(RECOMP_UI_ROOT "${CMAKE_SOURCE_DIR}/recomp-ui" CACHE PATH
    "Root directory of the recomp-ui launcher repo" FORCE)
if(NOT EXISTS "${RECOMP_UI_ROOT}/recomp_ui.cmake")
    message(FATAL_ERROR
        "recomp-ui missing at ${RECOMP_UI_ROOT}.\n"
        "Run: git submodule update --init --recursive recomp-ui")
endif()
include(${RECOMP_UI_ROOT}/recomp_ui.cmake)
# BOXART stages assets/img/boxart.tga beside the exe, which is where the launcher
# looks for it. EXISTS-guarded in recomp_ui.cmake,
# so this configures cleanly before any art is fetched.
recomp_target_launcher_ui(BsTanteiClubSNESRecomp CONSOLE snes
    BOXART "${CMAKE_SOURCE_DIR}/assets/img/boxart.tga")

# Generate & rebuild from inside the launcher: pick ROM -> recompile locally
# -> cmake --build -> relaunch. The implementation is the framework's; this
# project contributes no configuration (snesrecomp_codegen_host_autowire in
# src/main.c). recomp-ui/src is on the include path because the host speaks
# RecompLauncherCGameInfo.
target_sources(BsTanteiClubSNESRecomp PRIVATE
    ${SNESRECOMP_ROOT}/host/snesrecomp_codegen_host.c)
target_include_directories(BsTanteiClubSNESRecomp PRIVATE
    ${SNESRECOMP_ROOT}/host
    ${RECOMP_UI_ROOT}/src)

# Netplay is not built into this target.
# No multitap: two seats, one controller per port.
