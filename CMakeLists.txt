# 3.27 for cmake_file_api(), which cmake/OneTbbGuard.cmake runs in every configuration (#1575).
cmake_minimum_required(VERSION 3.27)
# The policies stay at 3.25's, as they were before the floor moved: switching CMP0143-CMP0152 to NEW
# is its own change, not a side effect of needing one 3.27 command.
cmake_policy(VERSION 3.25)

message(STATUS "CMake version: ${CMAKE_VERSION}")

# Performance optimizations for CMake itself
set(CMAKE_FIND_PACKAGE_NO_PACKAGE_REGISTRY ON)
set(CMAKE_FIND_PACKAGE_NO_SYSTEM_PACKAGE_REGISTRY ON)

# Set CMake policies to suppress warnings
if(POLICY CMP0174)
    cmake_policy(SET CMP0174 NEW)  # Empty commands warning
endif()
if(POLICY CMP0194)
    cmake_policy(SET CMP0194 NEW)  # MSVC assembler policy
endif()

# --------------------------------------------------------------------------
# One configure at a time per build tree.
#
# Two CMake configures running against the same binary directory corrupt each
# other. They share CMakeFiles/, and the throwaway projects that try_compile()
# and check_ipo_supported() generate under it get deleted mid-flight by the
# other process. The symptom names neither concurrency nor the real culprit --
# it is two bare
#
#   CMake Error: This should not have happened. If you see this message, you are
#   probably using a broken CMakeLists.txt file or a problematic release of CMake
#
# lines followed by whichever check lost the race, observed against build-cached
# as "CheckIPOSupported.cmake:197 (try_compile): Failed to configure test project
# build system". That reads like an LTO or toolchain bug and is neither; the same
# configure had succeeded four minutes earlier. It reproduces deterministically
# by starting a second `cmake -S <src> -B <same-bin>` two seconds into the first.
#
# The overlap is easy to hit without meaning to: VS Code's CMake Tools extension
# configures on open and on every save of a CMake file (both now off in
# .vscode/settings.json), so an editor-triggered configure can land on top of one
# a terminal or an agent session already started. The build mutex in
# .claude/skills/run-oloengine/build-lock.ps1 does not cover this -- it serialises
# builds, and its guard deliberately classifies `cmake` without `--build` as
# cheap. Cheap it is; concurrency-safe it is not.
#
# GUARD PROCESS releases the lock when this cmake process exits, including on a
# fatal error. Nested try_compile cmake processes never read this file, so there
# is no self-deadlock. A queued configure waits rather than failing outright,
# because it is usually a legitimate re-configure that will produce the right
# answer a moment later; the timeout only fires if the holder has wedged.
file(LOCK "${CMAKE_BINARY_DIR}/olo-configure.lock"
     GUARD PROCESS
     TIMEOUT 600
     RESULT_VARIABLE OLO_CONFIGURE_LOCK_RESULT)
if(NOT OLO_CONFIGURE_LOCK_RESULT STREQUAL "0")
    message(FATAL_ERROR
        "Timed out waiting for another CMake configure to finish in "
        "${CMAKE_BINARY_DIR}.
"
        "Concurrent configures of one build tree corrupt each other, so this one "
        "stopped instead of racing. Wait for the other configure to finish (VS Code "
        "CMake Tools, another terminal, another agent session), or delete "
        "${CMAKE_BINARY_DIR}/olo-configure.lock if nothing is running.
"
        "Lock error: ${OLO_CONFIGURE_LOCK_RESULT}")
endif()

# --------------------------------------------------------------------------
# vcpkg manifest features (issue #773).
#
# MUST be set BEFORE project() — vcpkg's toolchain file runs the manifest
# install during the first project() call, so a feature list appended after it
# is simply ignored (silently: the ports just never get installed, and the
# failure surfaces much later as a find_package error).
#
# Each entry mirrors a CMake option declared further down. The defaults are
# duplicated here on purpose: option() has not run yet at this point, so the
# only thing available is whatever the user put in the cache / on the command
# line. Keep the two in sync — a mismatch means either an unused port build
# (harmless, slow) or a missing one (a find_package failure at configure).
foreach(_olo_feat alembic materialx openvdb usd vulkan)
    string(TOUPPER "${_olo_feat}" _olo_feat_uc)
    if(NOT DEFINED OLO_WITH_${_olo_feat_uc} OR OLO_WITH_${_olo_feat_uc})
        list(APPEND VCPKG_MANIFEST_FEATURES "${_olo_feat}")
    endif()
endforeach()
if(NOT DEFINED BUILD_TESTS OR BUILD_TESTS)
    list(APPEND VCPKG_MANIFEST_FEATURES "tests")
endif()

# The triplets in cmake/triplets keep vcpkg's stock names (x64-windows-static-md pins the
# CRT, x64-linux turns off FP contraction in the ports, #1674), so a configure that does
# not pass VCPKG_OVERLAY_TRIPLETS still builds -- against the STOCK triplet, silently. On
# the AMD box that meant FMA-fused meshoptimizer and a Samoyed whose triangle order no
# other machine produced. Refuse it before project() runs the manifest install. Checked
# only when the vcpkg toolchain is in use; without it the fatal error below fires instead.
# Before project() WIN32 is not set yet and neither is CMAKE_HOST_SYSTEM_PROCESSOR (it
# comes from project()'s system detection); CMAKE_HOST_SYSTEM_NAME and CMAKE_HOST_WIN32
# are, and the architecture is asked of the host directly.
if(CMAKE_TOOLCHAIN_FILE MATCHES "vcpkg\\.cmake$")
    set(_olo_triplet "${VCPKG_TARGET_TRIPLET}")
    if(_olo_triplet STREQUAL "")
        # What vcpkg.cmake builds when no triplet is named: the host's architecture and
        # platform. It does not read the CLI's VCPKG_DEFAULT_TRIPLET environment variable.
        # Of the host defaults only x64 Linux is one this repo overrides.
        cmake_host_system_information(RESULT _olo_host_arch QUERY OS_PLATFORM)
        if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux" AND _olo_host_arch MATCHES "^(x86_64|AMD64|amd64)$")
            set(_olo_triplet "x64-linux")
        endif()
        unset(_olo_host_arch)
    endif()
    set(_olo_overlay_dir "${CMAKE_SOURCE_DIR}/cmake/triplets")
    if(NOT _olo_triplet STREQUAL "" AND EXISTS "${_olo_overlay_dir}/${_olo_triplet}.cmake")
        # vcpkg reads overlay triplets from the CMake variable, then the environment, and
        # takes the triplet file from the FIRST directory in that order that has one.
        set(_olo_overlay_list ${VCPKG_OVERLAY_TRIPLETS})
        if(NOT "$ENV{VCPKG_OVERLAY_TRIPLETS}" STREQUAL "")
            set(_olo_env_overlays "$ENV{VCPKG_OVERLAY_TRIPLETS}")
            if(NOT CMAKE_HOST_WIN32)
                string(REPLACE ":" ";" _olo_env_overlays "${_olo_env_overlays}")
            endif()
            list(APPEND _olo_overlay_list ${_olo_env_overlays})
        endif()
        file(REAL_PATH "${_olo_overlay_dir}" _olo_overlay_real)
        if(CMAKE_HOST_WIN32)
            string(TOLOWER "${_olo_overlay_real}" _olo_overlay_real)
        endif()
        set(_olo_overlay_passed FALSE)
        set(_olo_selected_dir "")
        foreach(_olo_dir IN LISTS _olo_overlay_list)
            file(REAL_PATH "${_olo_dir}" _olo_dir_real BASE_DIRECTORY "${CMAKE_SOURCE_DIR}")
            if(NOT EXISTS "${_olo_dir_real}/${_olo_triplet}.cmake")
                continue()
            endif()
            # The first directory holding the triplet is the one vcpkg builds with.
            set(_olo_selected_dir "${_olo_dir_real}")
            if(CMAKE_HOST_WIN32)
                string(TOLOWER "${_olo_dir_real}" _olo_dir_real)
            endif()
            if(_olo_dir_real STREQUAL _olo_overlay_real)
                set(_olo_overlay_passed TRUE)
            endif()
            break()
        endforeach()
        if(NOT _olo_overlay_passed)
            if(_olo_selected_dir STREQUAL "")
                set(_olo_overlay_verdict "do not include it, so vcpkg would build its stock triplet of the same name instead")
            else()
                set(_olo_overlay_verdict "list '${_olo_selected_dir}' first, so vcpkg would build that ${_olo_triplet}.cmake instead")
            endif()
            message(FATAL_ERROR
                "The vcpkg triplet is ${_olo_triplet}, which this repo overrides in "
                "cmake/triplets/${_olo_triplet}.cmake, but the overlay triplet directories "
                "('${_olo_overlay_list}', from VCPKG_OVERLAY_TRIPLETS and its environment variable) "
                "${_olo_overlay_verdict}.\n"
                "Configure through a preset (`cmake --preset dev-cached` / `msvc` / `linux-gcc`), "
                "or pass -DVCPKG_OVERLAY_TRIPLETS=<repo>/cmake/triplets. "
                "See docs/agent-rules/vcpkg-dependency-management.md.")
        endif()
        unset(_olo_overlay_list)
        unset(_olo_env_overlays)
        unset(_olo_overlay_real)
        unset(_olo_overlay_passed)
        unset(_olo_selected_dir)
        unset(_olo_overlay_verdict)
        unset(_olo_dir_real)
    endif()
    unset(_olo_triplet)
    unset(_olo_overlay_dir)
endif()

# No CSharp language here, under any generator: the C# assemblies are built by `dotnet build`
# (cmake/CSharpAssembly.cmake, #1405), because CMake's CSharp exists only for Visual Studio.
project(OloEngineBase
        VERSION 0.0.1
        LANGUAGES CXX C)

# --------------------------------------------------------------------------
# Build identity (#894) — a git hash and a configure-time timestamp, computed
# once here and baked into the engine alongside the static CMAKE_PROJECT_VERSION
# macro (OLO_ENGINE_VERSION, below in OloEngine/CMakeLists.txt). This is what
# lets a bug report name the exact build it came from — see BuildInfo.h and
# docs/ops/shipping.md.
#
# Falls back to "unknown" rather than failing configure when there is no git
# checkout to ask (a source tarball, or a stripped-down CI archive) — build
# identity is a diagnostic aid, not a build requirement.
find_package(Git QUIET)
set(OLO_BUILD_GIT_HASH "unknown")
set(OLO_BUILD_GIT_DESCRIBE "unknown")
set(OLO_BUILD_GIT_DIRTY "0")
if(GIT_EXECUTABLE AND EXISTS "${CMAKE_SOURCE_DIR}/.git")
    execute_process(
        COMMAND ${GIT_EXECUTABLE} rev-parse --short=10 HEAD
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        OUTPUT_VARIABLE _olo_git_hash
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
        RESULT_VARIABLE _olo_git_hash_result)
    if(_olo_git_hash_result EQUAL 0 AND _olo_git_hash)
        set(OLO_BUILD_GIT_HASH "${_olo_git_hash}")
    endif()

    # --always falls back to the abbreviated hash when the checkout has no tags
    # at all (true of this repo today), so this still succeeds rather than
    # erroring — --dirty flags a build made from an uncommitted working tree
    # (display only, below; see the independent OLO_BUILD_GIT_DIRTY check).
    execute_process(
        COMMAND ${GIT_EXECUTABLE} describe --tags --always --dirty
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        OUTPUT_VARIABLE _olo_git_describe
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
        RESULT_VARIABLE _olo_git_describe_result)
    if(_olo_git_describe_result EQUAL 0 AND _olo_git_describe)
        set(OLO_BUILD_GIT_DESCRIBE "${_olo_git_describe}")
    endif()

    # Computed independently of the describe text above, rather than by
    # string-matching a "-dirty" suffix on it: a real, permitted tag name like
    # "release-dirty" would make a perfectly CLEAN checkout's describe output
    # end in "-dirty" too, so parsing the string can't tell "dirty tree" from
    # "tag that happens to end that way" apart. diff-index --quiet HEAD -- is
    # the same check `git describe --dirty` uses internally (tracked changes
    # only, matching its own semantics), just captured as its own signal.
    execute_process(
        COMMAND ${GIT_EXECUTABLE} diff-index --quiet HEAD --
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        RESULT_VARIABLE _olo_git_dirty_result
        ERROR_QUIET
        OUTPUT_QUIET)
    # Exit 1 means "differences". Any other failure (128: dubious ownership, a
    # broken repository) says nothing about the tree, so it stays "0" like the
    # "unknown" hash above rather than reporting a clean checkout as dirty.
    if(_olo_git_dirty_result EQUAL 1)
        set(OLO_BUILD_GIT_DIRTY "1")
    endif()
endif()

# Both git-derived strings are about to be embedded as a quoted C string
# literal in a compile definition (OLO_BUILD_GIT_HASH="${OLO_BUILD_GIT_HASH}",
# below in OloEngine/CMakeLists.txt) AND passed through
# target_compile_definitions, which evaluates CMake generator expressions in
# its arguments. git-check-ref-format forbids neither a double quote/backslash
# (breaks the C string literal) nor CMake's own `$<...>` generator-expression
# syntax (e.g. a tag literally named "v1$<SEMICOLON>evil" — CMake would expand
# $<SEMICOLON> to `;`, which target_compile_definitions then reads as a list
# separator, silently splitting or corrupting the definitions that follow).
# Whitelist rather than blacklist: keep only characters with any legitimate
# place in a hash or describe string (alnum, dot, dash, underscore, slash,
# plus — covers every abbreviated hash and every `git describe` shape this
# repo produces) and drop everything else, which is a strict superset of
# "no quotes, no backslashes, no generator-expression syntax" and doesn't rely
# on enumerating every dangerous character by hand.
string(REGEX REPLACE "[^a-zA-Z0-9._+/-]" "" OLO_BUILD_GIT_HASH "${OLO_BUILD_GIT_HASH}")
string(REGEX REPLACE "[^a-zA-Z0-9._+/-]" "" OLO_BUILD_GIT_DESCRIBE "${OLO_BUILD_GIT_DESCRIBE}")

string(TIMESTAMP OLO_BUILD_TIMESTAMP "%Y-%m-%dT%H:%M:%SZ" UTC)
message(STATUS "Build identity: version=${CMAKE_PROJECT_VERSION} git=${OLO_BUILD_GIT_HASH} describe=${OLO_BUILD_GIT_DESCRIBE} dirty=${OLO_BUILD_GIT_DIRTY}")

# Fail fast and helpfully when the vcpkg toolchain is absent. Without it every
# find_package() below resolves against system paths (or not at all), and the
# first symptom is a wall of "Could not find a package configuration file" —
# which reads like a broken checkout rather than a missing one-time setup step.
if(NOT DEFINED VCPKG_TOOLCHAIN)
    message(FATAL_ERROR
        "This project resolves its third-party dependencies through a vcpkg manifest "
        "(vcpkg.json) since issue #773, but the vcpkg toolchain file was not loaded.\n"
        "Use a CMake preset (`cmake --preset msvc` / `clangcl` / `linux-gcc`) with the "
        "VCPKG_ROOT environment variable pointing at a bootstrapped vcpkg clone, or pass "
        "-DCMAKE_TOOLCHAIN_FILE=<vcpkg>/scripts/buildsystems/vcpkg.cmake yourself.\n"
        "Setup instructions: docs/ops/build.md.")
endif()

# The second vcpkg trap, and this one is silent. Visual Studio's developer
# environment sets VCPKG_ROOT to the copy bundled inside the VS install, and
# VS Code's CMake Tools applies that environment on top of the process
# environment BEFORE expanding the presets -- so the presets'
# `"toolchainFile": "$env{VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake"` can
# resolve to <VS>/VC/vcpkg even though VCPKG_ROOT is your own clone in every
# shell you can inspect. Observed here as a configure invoked with
# -DCMAKE_TOOLCHAIN_FILE=".../Microsoft Visual Studio/18/Community/VC/vcpkg/..."
# while VCPKG_ROOT was D:cpkg.
#
# Not fatal: that copy is a real bootstrapped vcpkg and will build. It is a
# WARNING because the consequences are quiet rather than absent -- it is a
# different registry clone, it does not have vcpkg.json's builtin-baseline
# commit locally (so it re-fetches the registry from HEAD), and it keeps its own
# downloads/, diverging from every other worktree on this machine. An existing
# build tree is unaffected either way: CMAKE_TOOLCHAIN_FILE is only honoured on
# the FIRST configure, so a tree already pinned to the right vcpkg stays pinned.
set(_olo_vs_vcpkg_re "[Mm]icrosoft [Vv]isual [Ss]tudio.*[/\\]VC[/\\]vcpkg")
# NOTE the DOUBLED backslash. This is a quoted argument, so CMake unescapes it
# before the regex engine ever sees it: "[/\]" becomes the regex [/], a class
# holding only the forward slash, and the backslash alternative is silently gone.
# That matters because the two operands are spelled differently: CMAKE_TOOLCHAIN_FILE
# is normalised to forward slashes and matched either way, but $ENV{VCPKG_ROOT} on
# Windows keeps its backslashes -- so the single-backslash version checked only the
# half that cannot be acted on, and never fired for the env var that causes this.
if(CMAKE_TOOLCHAIN_FILE MATCHES "${_olo_vs_vcpkg_re}" OR "$ENV{VCPKG_ROOT}" MATCHES "${_olo_vs_vcpkg_re}")
    message(WARNING
        "vcpkg is being resolved from the copy bundled with Visual Studio, not from a "
        "vcpkg clone you control:
"
        "  CMAKE_TOOLCHAIN_FILE = ${CMAKE_TOOLCHAIN_FILE}
"
        "  VCPKG_ROOT (env)     = $ENV{VCPKG_ROOT}
"
        "This happens when the Visual Studio developer environment overrides VCPKG_ROOT "
        "-- VS Code's CMake Tools applies it before expanding the presets. The build will "
        "work, but it uses a separate registry clone that lacks vcpkg.json's "
        "builtin-baseline and re-fetches the registry from HEAD, and it does not share "
        "downloads/ with the other worktrees on this machine.
"
        "Set VCPKG_ROOT so it survives the VS environment (see docs/ops/build.md), or pass "
        "-DCMAKE_TOOLCHAIN_FILE=<your vcpkg>/scripts/buildsystems/vcpkg.cmake explicitly.")
endif()
unset(_olo_vs_vcpkg_re)

# Native game module (issue #1731, ADR 0027 §4). The NAME of a project directory under
# OloEditor/ whose Source/CMakeLists.txt builds a static library of game simulation code that
# OloEditor, OloRuntime and OloServer then link (cmake/GameModule.cmake). Empty, the default,
# builds the apps with no game code in them, exactly as before the option existed; a project
# that names a module in its .oloproj is then refused at open with an error naming the module.
# Example: -DOLO_GAME_PROJECT=KestrelProject
set(OLO_GAME_PROJECT "" CACHE STRING "Project directory under OloEditor/ whose native game module is linked into the apps (empty: none)")

# Build optimization options
option(OLO_ENABLE_LTO "Enable Link Time Optimization" ON)
option(OLO_ENABLE_PCH "Enable Precompiled Headers" ON)
option(OLO_ENABLE_UNITY_BUILD "Enable Unity (Jumbo) Builds for faster compilation" OFF)

# Static-initialisation audit (issue #763). clang-cl only, warnings only, never -Werror.
# OFF by default: ~220 distinct sites are deliberate process-lifetime singletons, so
# always-on would be noise rather than signal. See cmake/CommonProperties.cmake.
option(OLO_WARN_STATIC_INIT "Warn on global constructors / exit-time destructors (clang-cl only)" OFF)

# Asset-import format options (#655). All default ON — importing USD / Alembic / MaterialX works
# out of the box, matching UE5's USD-by-default posture. Alembic + MaterialX are small static
# FetchContent builds. OpenUSD is large + install-centric: it is built from source once via
# ExternalProject (static-monolithic USD against vcpkg's oneTBB, ~30-45 min + ~10 GB on the FIRST
# build, then cached per machine). CI that doesn't need USD should pass -DOLO_WITH_USD=OFF to skip
# the heavy build.
# See docs/agent-rules/asset-import-usd-alembic.md.
option(OLO_WITH_ALEMBIC "Import Alembic (.abc) geometry caches (vendors Imath + Alembic)" ON)
option(OLO_WITH_MATERIALX "Import MaterialX (.mtlx) materials (vendors MaterialX)" ON)
option(OLO_WITH_USD "Import OpenUSD stages (.usd/.usda/.usdc/.usdz); builds USD from source against vcpkg's oneTBB" ON)

# OpenVDB (.vdb) volumetric import (#724). Unlike Alembic/USD/MaterialX above, this is
# deliberately NOT linked onto the OloEngine target — the issue's second acceptance
# criterion is no OpenVDB dependency in the shipped runtime. OpenVDB (and the blosc/
# boost/imath/openexr/tbb it drags in) is confined to the OloEngine-VolumeCook static
# lib, linked only by OloEditor (and OloEngine-Tests, for CPU contract-test coverage of
# the grid->texture transform math) — never by OloRuntime or OloServer. See
# docs/agent-rules/asset-import-usd-alembic.md and OloEngine-VolumeCook/CMakeLists.txt.
option(OLO_WITH_OPENVDB "Import OpenVDB (.vdb) volumetric grids at cook/editor time (vendors OpenVDB via OloEngine-VolumeCook; never linked into shipped runtime)" ON)

# Vulkan RHI backend (#691 Phase 4, ADR 0011 §2). This is the AVAILABILITY axis only —
# "is the backend compiled in at all" — deliberately separate from the runtime SELECTION
# axis (`--rhi=opengl|vulkan` at process start; default OpenGL). There is no `vulkan`
# CMake preset and must never be one: one binary carries every compiled-in backend, so a
# machine below Vulkan's hardware floor (ADR 0010) can fall back to GL at runtime.
# The backend vendors Vulkan-Headers + volk + VMA pinned at SDK 1.4.357.0 (the ADR 0010
# tooling floor) and volk dlopens the loader, so turning this ON adds no link-time
# dependency on an installed Vulkan SDK beyond what the shaderc toolchain already needs.
option(OLO_WITH_VULKAN "Compile the Vulkan RHI backend (vendors Vulkan-Headers + volk + VMA; runtime selection stays --rhi=)" ON)

# --------------------------------------------------------------------------
# Steamworks platform integration (#644) — achievements, Steam Cloud, rich presence/overlay.
#
# AVAILABILITY axis only ("is the Steam code compiled in at all"), deliberately separate from
# runtime availability: even an ON build degrades when the Steam client isn't running
# (SteamAPI_Init() returns false → warn + disable, NEVER throw), so an ON binary still starts
# fine on a machine with no Steam. Both variants are required; they cover different failures.
#
# The SDK is NOT vendored and NOT a vcpkg dependency, and can never become either: it downloads
# from partner.steamgames.com behind a Valve login, its licence forbids redistribution, and THIS
# REPO IS PUBLIC. It is therefore resolved from an environment variable the developer sets —
# mirroring how the Vulkan SDK is found ($ENV{VULKAN_SDK}, OloEngine/CMakeLists.txt) rather than
# how Mono is vendored in-tree, which is only legal there because Mono is redistributable.
#
# DEVELOPERS MUST OBTAIN THE SDK THEMSELVES. It is free — the Steamworks SDK Access Agreement
# needs only an ordinary Steam account; the $100 Steam Direct fee is for publishing, not for
# building. Setup instructions: docs/ops/build.md § "Steamworks SDK (optional)".
#
# The default is auto-detected rather than a flat OFF: a developer who went to the trouble of
# installing the SDK and exporting the variable almost certainly wants it compiled. CI sets no
# such variable, so every workflow gets OFF for free — which is precisely the problem that
# OLO_WITH_STEAM_STUB_SDK below exists to solve. NOTE the usual CMake cache caveat: this default
# is only consulted on the FIRST configure, so installing the SDK later needs an explicit
# -DOLO_WITH_STEAM=ON (or a wiped cache) to take effect.
set(OLO_STEAM_SDK_DEFAULT OFF)
if(DEFINED ENV{STEAMWORKS_SDK_ROOT} AND NOT "$ENV{STEAMWORKS_SDK_ROOT}" STREQUAL "")
    if(IS_DIRECTORY "$ENV{STEAMWORKS_SDK_ROOT}/public/steam")
        set(OLO_STEAM_SDK_DEFAULT ON)
    else()
        # The variable is set but does not point at an SDK. Do NOT fall through to a silent OFF:
        # a developer who exported the variable clearly wants Steam, and a quiet "Steam does
        # nothing" build is the worst outcome — the FATAL_ERROR in OloEngine/CMakeLists.txt that
        # explains the correct layout only fires when the option is explicitly forced ON, so it
        # would never reach the person who made this mistake. Warn here instead.
        #
        # Pointing one level too high (at the zip's outer folder rather than the inner `sdk/`)
        # is by far the most common way to get here, so detect it and name the exact fix.
        if(IS_DIRECTORY "$ENV{STEAMWORKS_SDK_ROOT}/sdk/public/steam")
            # Native separators: this line exists to be copy-pasted into a setx/export.
            file(TO_NATIVE_PATH "$ENV{STEAMWORKS_SDK_ROOT}/sdk" OLO_STEAM_SUGGESTED_ROOT)
            message(WARNING
                "STEAMWORKS_SDK_ROOT is set one level too high, so Steam support is OFF.\n"
                "  current: $ENV{STEAMWORKS_SDK_ROOT}\n"
                "  correct: ${OLO_STEAM_SUGGESTED_ROOT}\n"
                "It must point at the directory DIRECTLY containing public/ and "
                "redistributable_bin/. See docs/ops/build.md.")
        else()
            message(WARNING
                "STEAMWORKS_SDK_ROOT is set to '$ENV{STEAMWORKS_SDK_ROOT}' but no "
                "public/steam/ directory was found there, so Steam support is OFF. It must point "
                "at the directory DIRECTLY containing public/ and redistributable_bin/ (the inner "
                "'sdk' folder of the Steamworks SDK zip). See docs/ops/build.md.")
        endif()
    endif()
endif()
option(OLO_WITH_STEAM "Compile Steamworks platform integration (requires STEAMWORKS_SDK_ROOT; see docs/ops/build.md)" ${OLO_STEAM_SDK_DEFAULT})

# Build the Steam-enabled path against HAND-WRITTEN STUB headers instead of the real SDK.
#
# This exists because the real SDK can never reach CI (public repo + non-redistributable
# headers), so without it the ON path would be compiled on developer machines only and would
# bitrot silently — exactly Trap 3 in docs/agent-rules/vcpkg-dependency-management.md. A repo
# secret smuggling the SDK onto the runner was considered and rejected: it is a licence question
# we should not answer unilaterally, and secrets are unavailable to fork PRs anyway.
#
# The stubs declare ONLY the entry points this engine actually calls AND provide their symbols,
# so CI compiles, LINKS and RUNS a genuine OLO_WITH_STEAM=ON binary against canned returns —
# including the SteamAPI_Init()-returns-false branch, the one behaviour that must never regress.
# A call the stubs do not declare turns CI red; that is the mechanism working, not a maintenance
# tax, so do not "fix" it by deleting the job.
option(OLO_WITH_STEAM_STUB_SDK "Build the Steam path against hand-written stub headers (CI anti-rot; implies OLO_WITH_STEAM)" OFF)
if(OLO_WITH_STEAM_STUB_SDK AND NOT OLO_WITH_STEAM)
    message(STATUS "OLO_WITH_STEAM_STUB_SDK=ON implies OLO_WITH_STEAM=ON — enabling it.")
    set(OLO_WITH_STEAM ON CACHE BOOL "Compile Steamworks platform integration" FORCE)
endif()

# Includes
include(cmake/SetupConfigurations.cmake)
include(cmake/CommonProperties.cmake)
# Resolves OLO_STEAM_{SDK_ROOT,INCLUDE_DIR,IMPORT_LIB,RUNTIME_DLL} from the two options above.
# MUST stay ABOVE every add_subdirectory() below — those variables are read from four different
# subdirectories (OloEngine/tests, OloEditor/src, OloRuntime/src, OloServer/src) and a variable
# set after a subdirectory is added is invisible inside it. That ordering trap is issue #828; the
# file's header comment carries the full story. It touches no targets, so it has no ordering
# requirement of its own and can sit here with the other pure-configuration includes.
include(cmake/Steamworks.cmake)

# Nsight Aftermath (#1198). Same placement rule as Steamworks above and for the same reason:
# OLO_AFTERMATH_RUNTIME_DLL is read from four app directories, so it must be resolved before any
# add_subdirectory() below. See the header of cmake/Aftermath.cmake.
include(cmake/Aftermath.cmake)
include(cmake/Sanitizers.cmake)
# Defines olo_verify_shader_toolchain_floor(); OloEngine/CMakeLists.txt calls it once
# the shaderc it is going to link has been resolved (issue #1139, amendment (97)).
include(cmake/ShaderToolchainFloor.cmake)
# Must come AFTER SetupConfigurations.cmake (it overrides that file's MSVC
# debug-info default) and BEFORE the target subdirectories below (it sets the
# compiler-launcher variables that initialize each target's property).
include(cmake/CompilerCache.cmake)

# Default FetchContent downloads to PROJECT_SOURCE_DIR/OloEngine/vendor so vendor
# libraries live in a predictable location alongside the checked-in vendor tree.
# Must be set BEFORE include(cmake/CPM.cmake) — CPM internally does
# include(FetchContent) which caches the default (_deps/) and would prevent a
# later override.
# Presets (e.g. clangcl) can still override via -DFETCHCONTENT_BASE_DIR=…
if(NOT DEFINED CACHE{FETCHCONTENT_BASE_DIR})
	set(FETCHCONTENT_BASE_DIR "${PROJECT_SOURCE_DIR}/OloEngine/vendor" CACHE PATH "" FORCE)
endif()

# Fuzzing.cmake must be included BEFORE add_subdirectory(OloEngine) so its
# add_compile_definitions(_DISABLE_VECTOR_ANNOTATION …) propagates to the
# OloEngine static lib. Otherwise the harnesses fail to link with a /failif
# mismatch: annotate_string ABI error because the lib was compiled with one
# STL annotation flag and the harness was compiled with another. Must also
# be included AFTER the FETCHCONTENT_BASE_DIR setting above — Fuzzing.cmake's
# file(DOWNLOAD) call for the compiler-rt tarball builds its destination path
# from FETCHCONTENT_BASE_DIR.
include(cmake/Fuzzing.cmake)

include(cmake/CPM.cmake)

# Project wide setup - Configure module paths
list(APPEND CMAKE_MODULE_PATH 
    ${CMAKE_CURRENT_LIST_DIR}/cmake
    ${CMAKE_CURRENT_BINARY_DIR}
)

# --------------------------------------------------------------------------
# Link concurrency (Ninja only).
#
# Linking is this project's memory spike, not compiling: OloEngine-Tests and
# OloEditor pull in the whole static engine plus its vendored dependencies, and
# each concurrent link holds that peak at once. Ninja's default width is
# `cores + 2` (18 on a 16-core host), so an unqualified `ninja` will happily
# start several of those together and take the machine out — which is exactly
# how this host was OOM-killed while three other CI runners shared it.
#
# A pool is the right tool rather than a smaller `-j`: it throttles ONLY the
# link step, leaving compilation at full width. It also lives in the generated
# build.ninja, so it protects a bare `ninja` invocation too — not just
# `cmake --build`, which is the only thing CMAKE_BUILD_PARALLEL_LEVEL reaches.
#
# Raise it on a machine with memory to spare: -DOLO_LINK_JOBS=4.
if(CMAKE_GENERATOR MATCHES "Ninja")
    set(OLO_LINK_JOBS "2" CACHE STRING "Maximum concurrent link steps (Ninja generators)")
    # THIS PROJECT requires a finite positive depth — that is a stricter rule
    # than the toolchain's, deliberately.
    #
    # Measured, rather than assumed: CMake already rejects a non-numeric depth
    # at configure time (build.ninja is never generated), so that case needs no
    # help here. But `depth = 0` passes straight through CMake AND ninja, and
    # the build then runs happily with the cap doing nothing. Since the entire
    # point of this pool is to bound peak memory during linking, a value that
    # quietly disables it is worse than one that fails — so reject it here and
    # say why, instead of leaving a green build that is not actually capped.
    if(NOT OLO_LINK_JOBS MATCHES "^[1-9][0-9]*$")
        message(FATAL_ERROR
            "OLO_LINK_JOBS must be a positive integer (got '${OLO_LINK_JOBS}'). "
            "It bounds concurrent link steps to limit peak memory; 0 or empty "
            "would leave links effectively uncapped.")
    endif()
    set_property(GLOBAL PROPERTY JOB_POOLS olo_link=${OLO_LINK_JOBS})
    set(CMAKE_JOB_POOL_LINK olo_link)
endif()

# The pool above is PER BUILD TREE, which is the gap: N concurrent worktrees get up to
# N x OLO_LINK_JOBS linkers and no pool can see the others. Three concurrent linkers
# were measured taking this 64 GB host to 4.7 GiB free. LinkSemaphore.cmake closes that
# with an OS-named semaphore every tree contends for. MUST stay above the
# add_subdirectory() calls below: a linker launcher is read when a target is created.
include(cmake/LinkSemaphore.cmake)
include(cmake/WindowsLinkResources.cmake)

# --------------------------------------------------------------------------
# Heavy-TU compile concurrency (CMake 4.4+, Ninja only — issue #822).
#
# The missing middle between the link pool above and the blunt -j width used for
# everything else. #759's instrumented trace (docs/agent-rules/
# build-trees-and-windows-asan.md §5) found compilation, not linking, sets this
# host's build memory ceiling — and it's a HANDFUL of TUs that set it, not the
# lane count. A fresh trace taken while adding this (issue #822) confirms the
# same two outliers, both roughly unchanged in identity from #759: LuaScriptGlue.cpp
# (~198s CPU-time, more than 3x the next-heaviest TU -- SINCE SPLIT into
# LuaScriptGlue_*.cpp, which is what this pool now binds; see
# OloEngine/src/CMakeLists.txt) and McpFieldRegistry.cpp
# (~67s, compiled separately into both OloEditor and OloEngine-Tests). Both wrap
# heavy macro-driven binding-glue generation (Sol2 Lua bindings; the generated MCP
# writable-field registry) the compiler has to instantiate wholesale, unlike
# ordinary engine TUs.
#
# 4.4 lets a SOURCES-type file set carry its own JOB_POOL_COMPILE, which overrides
# both the target- and source-level setting — so these specific TUs can be
# throttled without capping compilation for the rest of the tree. Each target that
# compiles one of the heavy TUs binds it via olo_bind_heavy_compile_pool()
# (cmake/CommonProperties.cmake) after removing it from its own plain source
# list — see that function's comment for why the removal is mandatory.
#
# Raise -DOLO_HEAVY_COMPILE_JOBS=<N> (or set it to the compile -j width) to
# loosen the throttle without reverting the file-set wiring.
#
# Outside that condition the pool does not exist, and cmake/HeavyCompileSemaphore.cmake
# (included below) can bound the same TU set with a launcher instead — the olo-ci box runs
# CMake 3.31, where that gap OOM-killed the AMD GPU nightly (#1473). Both read
# OLO_HEAVY_COMPILE_JOBS, so it is declared and validated for every generator.
set(OLO_HEAVY_COMPILE_JOBS "2" CACHE STRING
    "Maximum concurrent compiles of the handful of memory-heavy TUs (the LuaScriptGlue_*.cpp parts, McpFieldRegistry.cpp — issue #822). The olo_heavy Ninja pool, or OLO_HEAVY_COMPILE_SEMAPHORE where that pool is unavailable.")
# Same rule, and the same reason, as OLO_LINK_JOBS above: depth 0 or empty
# passes straight through CMake AND Ninja and leaves the pool silently uncapped.
if(NOT OLO_HEAVY_COMPILE_JOBS MATCHES "^[1-9][0-9]*$")
    message(FATAL_ERROR
        "OLO_HEAVY_COMPILE_JOBS must be a positive integer (got '${OLO_HEAVY_COMPILE_JOBS}'). "
        "It bounds concurrent compiles of the memory-heavy TU set; 0 or empty "
        "would leave them effectively uncapped.")
endif()
if(CMAKE_VERSION VERSION_GREATER_EQUAL 4.4 AND CMAKE_GENERATOR MATCHES "Ninja")
    # APPEND — the link pool above already set JOB_POOLS; a plain (non-APPEND) set
    # here would silently clobber olo_link's registration, uncapping links instead
    # of adding a second pool alongside them.
    set_property(GLOBAL APPEND PROPERTY JOB_POOLS olo_heavy=${OLO_HEAVY_COMPILE_JOBS})
    set(OLO_HEAVY_COMPILE_POOL_AVAILABLE TRUE)
else()
    set(OLO_HEAVY_COMPILE_POOL_AVAILABLE FALSE)
endif()
# After CompilerCache.cmake (it wraps the launcher chosen there) and before the
# add_subdirectory() calls (a launcher is read when a target is created).
include(cmake/HeavyCompileSemaphore.cmake)

# --------------------------------------------------------------------------
# Static-archive headroom against the 4 GiB COFF ceiling (issue #762).
#
# A .lib stores member offsets as 32-bit values and has no 64-bit variant, so 4 GiB is a hard
# format limit rather than a tunable. OloEngine.lib crossed it in the Dist configuration — whose
# /GL objects hold compiler IL rather than machine code — and every app target stopped linking
# with a message that names neither the cause nor the cure:
#
#     OloEngine.lib : fatal error LNK1248: image size (10007B6EE) exceeds maximum allowable size
#
# Nothing was watching, because no CI workflow builds Dist and the ones that build Release pass
# -DOLO_ENABLE_LTO=OFF, so no gate had ever produced a /GL object at all. The thresholds below
# turn that cliff into a slope: cmake/CheckArchiveSize.cmake runs after the archive is written
# and reports its size every time, warns while there is still room to act, and fails with an
# actionable message short of the point lib.exe gives up.
#
# Expressed as a percentage of the format limit, because that is the number that matters — the
# absolute size is meaningless without it. Raise them only to buy time for a real fix; lowering
# WARN is free and gives earlier notice.
set(OLO_ARCHIVE_WARN_PERCENT "75" CACHE STRING
    "Warn when a static archive reaches this percentage of the 4 GiB COFF limit (issue #762)")
set(OLO_ARCHIVE_FAIL_PERCENT "90" CACHE STRING
    "Fail the build when a static archive reaches this percentage of the 4 GiB COFF limit (issue #762)")
foreach(_olo_archive_var OLO_ARCHIVE_WARN_PERCENT OLO_ARCHIVE_FAIL_PERCENT)
    # Same rule and reason as OLO_LINK_JOBS above: a value CMake would accept but that silently
    # disables the check (empty, 0, or past the format limit) is worse than one that fails here.
    #
    # 100 is rejected along with 0, and for the same reason rather than as an off-by-one: an
    # archive can never REACH 100% of 4 GiB, because lib.exe refuses to write one at or past the
    # limit — that refusal is the whole premise of this check. A threshold of 100 is therefore a
    # threshold that can never fire, which is exactly the silently-disabled case above.
    if(NOT ${_olo_archive_var} MATCHES "^[1-9][0-9]?$")
        message(FATAL_ERROR
            "${_olo_archive_var} must be an integer percentage in 1..99 (got "
            "'${${_olo_archive_var}}'). It bounds how close a static archive may get to the "
            "4 GiB COFF limit; an out-of-range value would leave the archive unguarded, and 100 "
            "is unreachable because lib.exe never writes an archive that large.")
    endif()
endforeach()
# GREATER_EQUAL, not GREATER: cmake/CheckArchiveSize.cmake tests the fail threshold first and the
# warn threshold in an elseif, so equal thresholds do not merely make the warning redundant — they
# make it unreachable, which is the same defect this message already describes.
if(OLO_ARCHIVE_WARN_PERCENT GREATER_EQUAL OLO_ARCHIVE_FAIL_PERCENT)
    message(FATAL_ERROR
        "OLO_ARCHIVE_WARN_PERCENT (${OLO_ARCHIVE_WARN_PERCENT}) must be strictly less than "
        "OLO_ARCHIVE_FAIL_PERCENT (${OLO_ARCHIVE_FAIL_PERCENT}) — the build would fail before "
        "ever emitting the warning that is supposed to precede it.")
endif()
math(EXPR OLO_ARCHIVE_WARN_BYTES "(4294967296 / 100) * ${OLO_ARCHIVE_WARN_PERCENT}")
math(EXPR OLO_ARCHIVE_FAIL_BYTES "(4294967296 / 100) * ${OLO_ARCHIVE_FAIL_PERCENT}")

# --------------------------------------------------------------------------
# Build instrumentation (CMake 4.3+, Makefile/Ninja/FASTBuild only — issue #822).
#
# Native successor to the recipe issue #759 used by hand
# (docs/agent-rules/build-trees-and-windows-asan.md §5): the same
# Instrumentation API existed pre-4.3 but only behind an experimental,
# UUID-suffixed query directory undocumented outside Help/dev/experimental.rst
# (not shipped in the binary install). cmake_instrumentation() is the same
# feature, now stable, invoked from the project itself — no gate UUID, no
# manually-written query file, repeatable by any future agent.
#
# Opt-in, default OFF: the API wraps every compile/link/custom command in a
# launcher, and profiling every developer build by default is not wanted.
# Enable with -DOLO_BUILD_INSTRUMENTATION=ON on a Ninja tree (build-clang/, or
# a Linux preset). The API itself only supports Makefile / Ninja / FASTBuild
# generators (cmake-instrumentation(7)) — checked as an ALLOW-list below, not a
# deny-list on just "Visual Studio", so Xcode (and any other generator this
# repo doesn't currently use) also gets the loud message(WARNING) instead of
# silently attempting instrumentation and doing nothing.
#
# stdout/stderr capture (the `captureOutput` option, 4.4+) is deliberately
# left off: it inflates snippet volume considerably for data this project
# doesn't currently consume — timing and host memory before/after (the two
# questions #759 asked) don't need it.
#
# THE option() IS DELIBERATELY OUTSIDE THE 4.3 GUARD (issue #1305). It is now the
# switch for two independent mechanisms with different requirements, and nesting it
# would lend one of them a gate it does not need:
#
#   - cmake_instrumentation() below: needs CMake 4.3+ AND a Makefile/Ninja/FASTBuild
#     generator. Still guarded, unchanged.
#   - cmake/ProcStatReport.cmake (per-invocation peak RSS): a clang COMMAND-LINE flag.
#     No CMake version floor, no generator restriction — it works under the Visual
#     Studio generator too, which is the one place the instrumentation API cannot go.
#
# On CMake < 4.3 the option now simply exists and drives the second mechanism, instead
# of producing a "Manually-specified variables were not used by the project" warning
# that made -DOLO_BUILD_INSTRUMENTATION=ON look like a typo.
option(OLO_BUILD_INSTRUMENTATION
    "Instrument this build tree: CMake Instrumentation API trace data (compile/link/custom timing + host memory before/after; Ninja/Makefile/FASTBuild only) AND per-invocation peak RSS for every compile and link (clang only — see cmake/ProcStatReport.cmake, issue #1305)."
    OFF)
if(CMAKE_VERSION VERSION_GREATER_EQUAL 4.3)
    if(OLO_BUILD_INSTRUMENTATION)
        if(CMAKE_GENERATOR MATCHES "Makefiles|Ninja|FASTBuild")
            cmake_instrumentation(
                API_VERSION 1
                DATA_VERSION 1
                HOOKS postGenerate postCMakeBuild
                OPTIONS staticSystemInformation dynamicSystemInformation trace
            )
        else()
            message(WARNING
                "OLO_BUILD_INSTRUMENTATION has no effect under the '${CMAKE_GENERATOR}' "
                "generator - the CMake Instrumentation API is Makefile/Ninja/"
                "FASTBuild only (cmake-instrumentation(7)). Configure the clangcl "
                "preset (or a Linux preset) instead.")
        endif()
    endif()
endif()

# The field the API above cannot record: per-invocation PEAK RSS, for compiles and links
# alike (issue #1305). Rides the same OLO_BUILD_INSTRUMENTATION switch and returns
# immediately when it is OFF, so an ordinary build is untouched. MUST stay above the
# add_subdirectory() calls: it works through add_compile_options()/add_link_options(),
# which are read when a target is created.
include(cmake/ProcStatReport.cmake)

# Split debug info out of the objects so the linker never loads it (issue #1313). OFF by
# default and measured rather than assumed — cmake/SplitDwarf.cmake has the symbolization
# trade-off in full. MUST stay above the add_subdirectory() calls for the same reason as
# the include above: it works through add_compile_options().
include(cmake/SplitDwarf.cmake)

# Drop variable/type DWARF so the linker loads less of it — the other half of the same
# attack as SplitDwarf above, and the lever docs/agent-rules/build-memory-per-tu.md named
# but left unpriced. Measured to remove 93% of the linker-visible debug info against split
# DWARF's 66%, and unlike split DWARF it keeps inlined frames. OFF by default until the
# build-memory.yml cell gives it a number. Same placement rule as its two siblings.
include(cmake/MinimalDebugInfo.cmake)

# Take upstream ASan's own -O1 recommendation on the sanitizer jobs. OFF by default and
# deliberately so: it aims at compile memory, which #1305 showed is not the ceiling, and it
# changes what the suites exercise. Same placement rule again.
include(cmake/SanitizerOptimize.cmake)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS ON)
set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)
# No floating-point contraction on GCC/Clang (#1473). Under the GNU dialects above GCC
# defaults to -ffp-contract=fast, which fuses a*b+c into an FMA across statements wherever
# the target has FMA -- and Rocky Linux 10's GCC targets x86-64-v3 by default, so the AMD
# box's builds have it while no other CI compiler does. Two inlined copies of one function
# were then fused differently: BSDF::Sample's pdf and BSDF::Pdf on the same direction came
# out 1 ulp apart (ClosureV2Consistency). Off makes a float expression mean the same thing
# on every compiler and at every call site. MSVC and clang-cl do not contract by default.
# This reaches the engine's own code only; the vcpkg ports get the same flag from the
# x64-linux overlay triplet (cmake/triplets/x64-linux.cmake, #1674).
if(NOT MSVC)
    add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:-ffp-contract=off>")
endif()
set_property(GLOBAL PROPERTY USE_FOLDERS YES)
set_property(GLOBAL PROPERTY PREDEFINED_TARGETS_FOLDER "Utilities/cmake")

# Build options
option(BUILD_TESTS "Build tests" ON)

# Tools
add_subdirectory(tools/OloHeaderTool)
# The GGX energy-table baker (issue #998) — run by hand; its outputs are committed source.
add_subdirectory(tools/OloGgxEnergyTableGen)

# Main targets built by this project
add_subdirectory(OloEngine)
add_subdirectory(OloEngine-LuaScriptCore)

# Editor/cook-only OpenVDB importer (#724) — see the OLO_WITH_OPENVDB option comment above.
# Built whenever the option is on and there's at least one consumer (the editor); tests link
# it too when BUILD_TESTS is on so the grid->texture transform math gets CPU coverage.
if(OLO_WITH_OPENVDB)
    add_subdirectory(OloEngine-VolumeCook)
endif()

# The configured project's native game module (issue #1731). After OloEngine, which it links,
# and before the C# block, which makes that project's assembly depend on the module's codegen.
include(cmake/GameModule.cmake)
if(OLO_GAME_PROJECT)
    olo_add_game_project("${OLO_GAME_PROJECT}")
endif()

# C# scripting assemblies (#1405): `dotnet build` on tracked .csproj files, under any generator.
include(cmake/CSharpAssembly.cmake)
if(OLO_WITH_CSHARP)
    add_subdirectory(OloEngine-ScriptCore)
    olo_add_project_assemblies(OloProjectScripts)
endif()

add_subdirectory(OloEditor)
add_subdirectory(OloRuntime)
set_target_properties(OloEditor PROPERTIES FOLDER "Applications")
set_target_properties(OloRuntime PROPERTIES FOLDER "Applications")
# Ensure OloRuntime is always up-to-date when building OloEditor.
# Both link against OloEngine, and the editor's BuildGamePanel copies
# OloRuntime.exe into game builds — a stale binary would silently ship
# without the latest engine fixes.
add_dependencies(OloEditor OloRuntime)

add_subdirectory(OloServer)

# All three hosts link the configured native game module (issue #1731). Plain signature, like
# every other link line of these targets (CMake refuses to mix it with the keyword one). The
# module's INTERFACE definition OLO_GAME_MODULE_NAME reaches the hosts' own sources only, which
# is how their entry points know to register it (GameModuleLink.h); no engine object changes.
get_property(_olo_game_module GLOBAL PROPERTY OLO_GAME_MODULE_TARGET)
if(_olo_game_module)
    foreach(host IN ITEMS OloEditor OloRuntime OloServer)
        target_link_libraries(${host} ${_olo_game_module})
    endforeach()
endif()

# All three hosts can launch a loose project and load its scripts.
if(OLO_WITH_CSHARP)
    foreach(host IN ITEMS OloEditor OloRuntime OloServer)
        add_dependencies(${host} OloProjectScripts)
    endforeach()
endif()

# oloctl (#1125): the CLI frontend over the automation registry. Placed after
# OloEngine so nlohmann_json::nlohmann_json and httplib::httplib exist, and it
# links NOTHING else -- see OloCtl/CMakeLists.txt for why that is a constraint.
add_subdirectory(OloCtl)

# Every target has handed its heavy TUs to olo_bind_heavy_compile_pool() by now.
olo_write_heavy_compile_manifest()

# One oneTBB per linked binary (#1575): every target exists by now, so the check sees them all.
include(cmake/OneTbbGuard.cmake)
olo_add_onetbb_guard(OloEngine)

set_target_properties(OloEngine-LuaScriptCore PROPERTIES FOLDER "Scripting")
set_target_properties(OloServer PROPERTIES FOLDER "Applications")
set_target_properties(oloctl PROPERTIES FOLDER "Applications")

# App-launch smoke test wiring (issue #303). Hand OloEngine-Tests the on-disk
# paths of the three shipped executables so AppLaunchSmokeTest can spawn each one
# with `--smoke-test` and assert a clean exit. Done here — after every app target
# exists — because OloEngine/tests is configured before the app subdirectories,
# so an `if(TARGET ...)` check inside tests/CMakeLists.txt would be premature.
# $<PATH:CMAKE_PATH,...> normalises the native path to forward slashes so it
# stays a valid C string literal on Windows. A target absent on this platform
# simply leaves its macro undefined and the matching test SKIPs at runtime.
if(TARGET OloEngine-Tests)
    # oloctl alone gets a real build edge (#1125). $<TARGET_FILE:...> supplies a PATH to
    # the compile definition and nothing more, so a targeted `--target OloEngine-Tests`
    # build leaves the binary absent and AppLaunchSmoke.OloCtlLaunchesCleanly SKIPS --
    # which is the build shape every Linux CI job uses, and exactly the case that test
    # was added to cover. Six small TUs linking two header-only libraries and nothing
    # from the engine, so the edge is affordable; the other three apps are not, which is
    # why they keep skipping.
    add_dependencies(OloEngine-Tests oloctl)
    foreach(_olo_app OloServer OloEditor OloRuntime oloctl)
        if(TARGET ${_olo_app})
            string(TOUPPER ${_olo_app} _olo_app_uc)
            target_compile_definitions(OloEngine-Tests PRIVATE
                "OLO_TEST_${_olo_app_uc}_EXE=\"$<PATH:CMAKE_PATH,$<TARGET_FILE:${_olo_app}>>\"")
        endif()
    endforeach()
endif()

# Auto-run OloHeaderTool before compiling targets that consume its output.
# OloEngine includes the generated .inl files. OloEngine-ScriptCore compiles
# the generated .cs files; its edge lives in OloEngine-ScriptCore/CMakeLists.txt.
add_dependencies(OloEngine GenerateBindings)

if(${CMAKE_GENERATOR} MATCHES "Visual Studio")
    set_property(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT "OloEditor")
endif()
