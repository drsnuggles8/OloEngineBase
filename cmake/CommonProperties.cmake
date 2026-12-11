# CommonProperties.cmake
# Common CMake property settings for OloEngine and related projects
# This file centralizes common settings to avoid duplication across projects

# Prevent multiple inclusion
if(DEFINED OLO_COMMON_PROPERTIES_INCLUDED)
    return()
endif()
set(OLO_COMMON_PROPERTIES_INCLUDED TRUE)

include(CMakePrintHelpers)
include(CheckIPOSupported)

# Configure output directories for a target based on project name.
# Executables and DLLs go to the shared <repo>/bin/<Config>/<target>/, where the tasks, scripts and
# smoke tests run them. Static and import libraries stay in THIS build tree (#1386): a second tree
# in the same worktree used to overwrite them, and Ninja then linked the newer foreign archive
# without rebuilding. See docs/agent-rules/worktree-shared-build-outputs.md.
function(olo_set_output_directories target_name)
    set_target_properties(${target_name} PROPERTIES
        ARCHIVE_OUTPUT_DIRECTORY_DEBUG     ${CMAKE_BINARY_DIR}/lib/Debug/${target_name}
        ARCHIVE_OUTPUT_DIRECTORY_RELEASE   ${CMAKE_BINARY_DIR}/lib/Release/${target_name}
        ARCHIVE_OUTPUT_DIRECTORY_DIST      ${CMAKE_BINARY_DIR}/lib/Dist/${target_name}
        LIBRARY_OUTPUT_DIRECTORY_DEBUG     ${CMAKE_SOURCE_DIR}/bin/Debug/${target_name}
        LIBRARY_OUTPUT_DIRECTORY_RELEASE   ${CMAKE_SOURCE_DIR}/bin/Release/${target_name}
        LIBRARY_OUTPUT_DIRECTORY_DIST      ${CMAKE_SOURCE_DIR}/bin/Dist/${target_name}
        RUNTIME_OUTPUT_DIRECTORY_DEBUG     ${CMAKE_SOURCE_DIR}/bin/Debug/${target_name}
        RUNTIME_OUTPUT_DIRECTORY_RELEASE   ${CMAKE_SOURCE_DIR}/bin/Release/${target_name}
        RUNTIME_OUTPUT_DIRECTORY_DIST      ${CMAKE_SOURCE_DIR}/bin/Dist/${target_name}
    )
endfunction()

# Set VS debugger working directory
function(olo_set_debugger_directory target_name)
    if(MSVC)
        set_target_properties(${target_name} PROPERTIES
            VS_DEBUGGER_WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        )
    endif()
endfunction()

# Ask the toolchain ONCE whether it supports IPO/LTO, and cache the answer.
#
# check_ipo_supported() is not a cheap predicate: every call generates a small
# `_CMakeLTOTest-<lang>` project under the current binary dir and runs a full
# nested CMake configure + compile + link on it. olo_enable_lto() is called per
# target -- OloEngine, every engine part in the loop, and every app through
# olo_configure_app() -- so an unguarded call meant ~25 nested configures per
# configure of this repo, all recomputing the same toolchain-wide answer.
#
# That was not just slow. A nested configure writes into the shared build tree,
# so it is exactly what a SECOND concurrent CMake configure of the same build
# directory corrupts: the observed failure is two bare
# "CMake Error: This should not have happened..." lines followed by
# "CheckIPOSupported.cmake:197 (try_compile): Failed to configure test project
# build system". The configure lock in the top-level CMakeLists.txt is the real
# defence against that; caching here shrinks the window by ~25x and takes a
# large bite out of configure time either way.
#
# CACHE INTERNAL, so the answer survives a re-configure of the same tree. That
# is the right lifetime: the answer is a property of the toolchain, and changing
# the compiler under an existing build tree is not supported here anyway (it
# needs a fresh tree -- see docs/agent-rules/build-trees-and-windows-asan.md).
function(olo_check_lto_support out_var out_output)
    # RELEASE AND DIST MUST SHARE A LINKER, or there is no answer to give. One
    # probe answers for both (see below), and concatenating two differing sets is
    # not a valid probe -- `-fuse-ld=` is last-one-wins, so the answer would
    # describe one configuration and be reported for both. Report NO instead.
    # Checked ahead of the cache so an earlier cached YES cannot hide a later
    # divergence, and never cached so the NO does not outlive a fix to the flags.
    # olo_enable_lto() prints the reason through its "not supported" warning.
    if(NOT MSVC AND NOT "${CMAKE_EXE_LINKER_FLAGS_RELEASE}" STREQUAL "${CMAKE_EXE_LINKER_FLAGS_DIST}")
        string(CONCAT _olo_divergence
            "CMAKE_EXE_LINKER_FLAGS_RELEASE ('${CMAKE_EXE_LINKER_FLAGS_RELEASE}') and "
            "CMAKE_EXE_LINKER_FLAGS_DIST ('${CMAKE_EXE_LINKER_FLAGS_DIST}') differ, and a single "
            "IPO/LTO probe cannot answer for both. Give them the same linker to enable LTO.")
        set(${out_var} NO PARENT_SCOPE)
        set(${out_output} "${_olo_divergence}" PARENT_SCOPE)
        return()
    endif()

    if(NOT DEFINED OLO_LTO_SUPPORTED)
        # GIVE THE PROBE THE SAME LINKER THE BUILD USES. check_ipo_supported()
        # configures and links its own generated `_CMakeLTOTest-<lang>` project,
        # and CheckIPOSupported.cmake forwards only CMAKE_<LANG>_FLAGS and
        # CMAKE_<LANG>_FLAGS_DEBUG into it (and only under CMP0138 NEW -- the root
        # sets cmake_policy(VERSION 3.25), so it is). No linker-flag variable is
        # forwarded, in any configuration. Every Linux configure line in this
        # repo selects the linker there, as
        # `-DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld`, so the probe alone ignored it
        # and fell back to clang's default /usr/bin/ld.
        #
        # That is not a cosmetic difference on the self-hosted box. BFD ld with
        # -flto needs the gold plugin, and the official LLVM release tarball at
        # /opt/llvm-23.1.0 does not ship one, so the probe died on
        #
        #     /usr/bin/ld: /opt/llvm-23.1.0/bin/../lib/LLVMgold.so:
        #     error loading plugin: cannot open shared object file
        #
        # -- cached NO, and every configure then printed that linker error
        # through the message(WARNING) below. Nothing was actually broken: those
        # jobs are all -DCMAKE_BUILD_TYPE=Debug and olo_enable_lto() only sets
        # INTERPROCEDURAL_OPTIMIZATION for Release/Dist. But it reads exactly
        # like a broken toolchain, it has already cost one wrong diagnosis
        # ("re-provision the runner"), and it silently denied LTO to any
        # Release/Dist build on that box. See
        # docs/ops/self-hosted-linux-toolchain.md, which documents the missing
        # LLVMgold.so as a property of the tarball.
        #
        # Forwarding the linker flags through CMAKE_<LANG>_FLAGS is the channel
        # that IS propagated. Scoped to this function, so the real build's flags
        # are untouched (verified: the parent's CMAKE_CXX_FLAGS is unchanged
        # after this call). -Wno-unused-command-line-argument because -fuse-ld=
        # is a link-only flag and the probe compiles with these flags too --
        # harmless today, and it keeps this from becoming a compile error if
        # -Werror is ever added.
        # THE CONFIG-SPECIFIC LINKER FLAGS COUNT TOO. olo_enable_lto() only ever
        # sets INTERPROCEDURAL_OPTIMIZATION_RELEASE / _DIST, so the configurations
        # whose linker this probe has to match are Release and Dist -- and a linker
        # can be selected in CMAKE_EXE_LINKER_FLAGS_<CONFIG> just as well as in the
        # config-agnostic variable. Neither reaches the probe on its own:
        # CheckIPOSupported.cmake pins CMAKE_TRY_COMPILE_CONFIGURATION to Debug and
        # forwards only CMAKE_<LANG>_FLAGS and CMAKE_<LANG>_FLAGS_DEBUG, so a
        # ..._RELEASE / ..._DIST linker selection would be absent from the probe
        # while the build that LTO is applied to uses it.
        #
        # ONE probe still answers for both configurations, deliberately.
        # SetupConfigurations.cmake defines CMAKE_EXE_LINKER_FLAGS_DIST as a copy of
        # ..._RELEASE, so they are identical unless a configure line overrides them
        # apart (handled at the top of this function), and this probe is a full
        # nested configure that the caching above exists to run exactly once.
        if(NOT MSVC)
            set(_olo_probe_link_flags "${CMAKE_EXE_LINKER_FLAGS} ${CMAKE_EXE_LINKER_FLAGS_RELEASE}")
            string(STRIP "${_olo_probe_link_flags}" _olo_probe_link_flags)
            if(_olo_probe_link_flags)
                get_property(_olo_probe_langs GLOBAL PROPERTY ENABLED_LANGUAGES)
                foreach(_olo_probe_lang IN LISTS _olo_probe_langs)
                    if(_olo_probe_lang STREQUAL "C" OR _olo_probe_lang STREQUAL "CXX")
                        string(APPEND CMAKE_${_olo_probe_lang}_FLAGS
                            " ${_olo_probe_link_flags} -Wno-unused-command-line-argument")
                    endif()
                endforeach()
            endif()
        endif()

        check_ipo_supported(RESULT _olo_lto_supported OUTPUT _olo_lto_output)
        set(OLO_LTO_SUPPORTED "${_olo_lto_supported}" CACHE INTERNAL
            "Whether the toolchain supports IPO/LTO (check_ipo_supported, run once per build tree)")
        set(OLO_LTO_SUPPORT_OUTPUT "${_olo_lto_output}" CACHE INTERNAL
            "check_ipo_supported() diagnostic output, kept for the 'not supported' warning")
        message(STATUS "IPO/LTO supported by this toolchain: ${OLO_LTO_SUPPORTED}")
    endif()
    set(${out_var} "${OLO_LTO_SUPPORTED}" PARENT_SCOPE)
    set(${out_output} "${OLO_LTO_SUPPORT_OUTPUT}" PARENT_SCOPE)
endfunction()

# Apply Link Time Optimization if supported and enabled (Release/Dist only)
function(olo_enable_lto target_name)
    if(NOT DEFINED OLO_ENABLE_LTO)
        set(OLO_ENABLE_LTO ON)
    endif()

    olo_check_lto_support(LTO_SUPPORT output)
    if(OLO_ENABLE_LTO AND LTO_SUPPORT)
        message(STATUS "Enabled Link-Time Optimization (LTO) for ${target_name} (Release/Dist only)")
        # Only enable LTO for Release and Dist — it dramatically slows Debug builds
        set_target_properties(${target_name} PROPERTIES
            INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE
            INTERPROCEDURAL_OPTIMIZATION_DIST TRUE
        )
    else()
        if(OLO_ENABLE_LTO AND NOT LTO_SUPPORT)
            message(WARNING "LTO requested but not supported: ${output}")
        endif()
    endif()
endfunction()

# Enable precompiled headers for a target
function(olo_enable_pch target_name pch_header)
    if(NOT DEFINED OLO_ENABLE_PCH)
        set(OLO_ENABLE_PCH ON)
    endif()
    
    if(OLO_ENABLE_PCH)
        target_precompile_headers(${target_name} PUBLIC ${pch_header})
        # ccache can only cache a GCC compile that uses a PCH when the compile
        # carries -fpch-preprocess (ccache manual, "Precompiled headers"); without
        # it every such compile is "could not use precompiled header" and runs
        # uncached -- 1417 of 1468 objects on the AMD CI job. Clang needs nothing
        # here: CMake already emits -include-pch and -fno-pch-timestamp for it.
        # The flag only changes preprocessor (-E) output, so it is safe to carry.
        target_compile_options(${target_name} PRIVATE $<$<CXX_COMPILER_ID:GNU>:-fpch-preprocess>)
    endif()
endfunction()

# Configure common compiler options
function(olo_set_compiler_options target_name)
    if(MSVC)
        target_compile_options(${target_name} PRIVATE
            /W4
            /wd4324   # 'X': structure padded due to alignment specifier — alignas() is intentional.
                      # Fires across Task/, Containers/, Audio/ for every cache-line-aligned struct
                      # we deliberately request; the padding is the point, not a defect.
            /MP       # Multi-processor compilation (parallel file compilation)
            /FS       # Force synchronous PDB writes (fixes PDB contention with /MP)
            /utf-8    # Enable UTF-8 encoding for source files
            /Zc:preprocessor  # Enable conforming preprocessor (required for __VA_OPT__)
            /Zc:inline        # Remove unreferenced COMDAT functions (reduces linker work)
            /bigobj           # Increase COFF section limit for large translation units
        )
        # A [[deprecated]] declaration is migrated in the PR that adds it, never
        # left for later (#1501): using one is an error on both Windows compilers.
        # clang-cl reports as MSVC but spells the warning the clang way.
        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
            target_compile_options(${target_name} PRIVATE -Werror=deprecated-declarations)
        else()
            target_compile_options(${target_name} PRIVATE /we4996)
        endif()
        # Static-initialisation audit (issue #763), OPT-IN and off by default.
        #
        # Why opt-in rather than always on: the audit measured 220 distinct sites that
        # survive after every free fix has been taken, because the engine legitimately
        # keeps process-lifetime singletons, caches and warn-once sets (Task/, Networking/,
        # Renderer/, Project/). These flags cannot tell those apart from an accidental
        # global, so leaving them on would add ~4900 raw warnings to every clang-cl build
        # -- signal that trains people to ignore the log rather than read it.
        #
        # Turn it on to repeat the audit:
        #   cmake --preset dev-cached -DOLO_WARN_STATIC_INIT=ON
        # Warnings only, never -Werror, and clang-cl only: clang-cl reports as MSVC, so
        # this nests inside the MSVC branch and never reaches the cl.exe path, which has
        # no equivalent flag.
        if(OLO_WARN_STATIC_INIT AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
            target_compile_options(${target_name} PRIVATE
                -Wglobal-constructors
                -Wexit-time-destructors
            )
        endif()
        # Use multi-threaded DLL runtime library.
        # When ASan or fuzzing is on, force the release CRT (/MD) for ALL
        # configurations — MSVC ASan's runtime links against release CRT,
        # and mixing /MDd with release-only third-party static libs (Vulkan
        # SDK spirv-cross on CI without debug libs, etc.) causes
        # _ITERATOR_DEBUG_LEVEL mismatches. Fuzzing uses dynamic ASan +
        # builds libFuzzer from source so it can also use /MD (stock LLVM
        # ships only /MT-built clang_rt.fuzzer-x86_64.lib).
        # Sanitizers.cmake / Fuzzing.cmake also set CMAKE_MSVC_RUNTIME_LIBRARY
        # globally, but this per-target property would otherwise override it.
        if(OLO_ENABLE_ASAN OR OLO_ENABLE_FUZZING)
            set_target_properties(${target_name} PROPERTIES
                MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
        else()
            set_target_properties(${target_name} PROPERTIES
                MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
        endif()
    else()
        target_compile_options(${target_name} PRIVATE 
            -Wall 
            -Wextra 
            -Wno-cast-function-type 
            -Werror=deprecated-declarations # a [[deprecated]] shim is migrated in the PR that adds it (#1501)
            -Wno-error=delete-incomplete # Forward-declared types in Ref<T> smart pointers
        )
    endif()
endfunction()

# Set common compiler definitions for OloEngine-based projects
function(olo_set_common_definitions target_name)
    target_compile_definitions(${target_name} PRIVATE
        $<$<CONFIG:Debug>:OLO_DEBUG>
        $<$<CONFIG:Release>:OLO_RELEASE>
        $<$<CONFIG:Dist>:OLO_DIST>
    )
    # Tracy: only define the macro when the CMake option is on. This lets the
    # TSan preset turn Tracy off (-DTRACY_ENABLE=OFF) — Tracy's rpmalloc has a
    # known static-init-order race that TSan flags, halting test discovery.
    if(TRACY_ENABLE)
        target_compile_definitions(${target_name} PRIVATE
            $<$<CONFIG:Release>:TRACY_ENABLE>
            $<$<CONFIG:Release>:TRACY_ON_DEMAND>
        )
    endif()
endfunction()

# Configure link options for all builds
function(olo_set_link_options target_name)
    if(MSVC)
        if(OLO_CODEVIEW_GHASH)
            set(_olo_release_debug_option /DEBUG:GHASH)
        else()
            set(_olo_release_debug_option /DEBUG)
        endif()
        target_link_options(${target_name} PRIVATE
            # lld-link accepts /INCREMENTAL but does not implement it.
            $<$<AND:$<CONFIG:Debug>,$<NOT:$<BOOL:${OLO_USING_LLD_LINK}>>>:/INCREMENTAL>
            $<$<CONFIG:Release>:/INCREMENTAL:NO>
            $<$<CONFIG:Release>:${_olo_release_debug_option}>
            $<$<CONFIG:Release>:/OPT:REF> # Remove unreferenced functions and data
            # Identical COMDAT folding, except under ASan or fuzzing: cmake/Sanitizers.cmake
            # and cmake/Fuzzing.cmake turn it off with a directory-wide /OPT:NOICF, and this target-level flag comes later
            # on the link line, so it used to win. lld-link then folded string literals
            # onto one address, and every ASan app (OloEditor, OloRuntime, OloServer)
            # aborted at startup with a bogus odr-violation or global-buffer-overflow
            # (issue #2007). The test binary never links through here, so CI's ASan job
            # did not see it.
            $<$<AND:$<CONFIG:Release>,$<NOT:$<OR:$<BOOL:${OLO_ENABLE_ASAN}>,$<BOOL:${OLO_ENABLE_FUZZING}>>>>:/OPT:ICF>
            $<$<CONFIG:Dist>:/INCREMENTAL:NO>
            $<$<CONFIG:Dist>:/OPT:REF>
            $<$<AND:$<CONFIG:Dist>,$<NOT:$<OR:$<BOOL:${OLO_ENABLE_ASAN}>,$<BOOL:${OLO_ENABLE_FUZZING}>>>>:/OPT:ICF>
            # Suppress LNK4099 warnings for missing PDB files from third-party libraries
            # This is common when linking against precompiled libraries (like Mono) that
            # don't include debug information, and there's no way for us to fix it
            /IGNORE:4099
        )
    endif()
endfunction()

# Copy the FFmpeg runtime libs (Windows DLLs / Linux .so) next to an executable
# target's output so a build with OLO_VIDEO_FFMPEG=ON can load them at runtime.
# No-op when FFmpeg is off (OLO_FFMPEG_RUNTIME_DIR is only set by cmake/ffmpeg.cmake).
# Must be called from the directory that created the target (add_custom_command TARGET).
function(olo_copy_ffmpeg_runtime target_name)
    if(DEFINED OLO_FFMPEG_RUNTIME_DIR)
        add_custom_command(TARGET ${target_name} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
                    "${OLO_FFMPEG_RUNTIME_DIR}" "$<TARGET_FILE_DIR:${target_name}>"
            COMMENT "Copying FFmpeg runtime libs to ${target_name} output dir"
            VERBATIM)
        if(NOT WIN32)
            # Resolve the FFmpeg .so copied next to the executable at run time.
            set_target_properties(${target_name} PROPERTIES
                BUILD_RPATH "$ORIGIN" INSTALL_RPATH "$ORIGIN")
        endif()
    endif()
endfunction()

# Stage steam_api64.dll next to an executable (#644). No-op unless OLO_WITH_STEAM is on with the
# real SDK — a stub-SDK build has no DLL to stage (the symbols are compiled in), and an OFF build
# has no Steam at all.
#
# The DLL is copied from STEAMWORKS_SDK_ROOT at build time rather than committed. It IS the one
# redistributable piece of the SDK — that is what redistributable_bin/ means, Valve intends it to
# ship with your game — but copying sidesteps having to reason about what "redistribution" means
# in a PUBLIC repo, and costs nothing.
#
# Same directory-scope rule as olo_copy_ffmpeg_runtime above: add_custom_command(TARGET ...) must
# run in the directory that created the target, so call this next to each add_executable.
#
# The DEFINED check used to be part of the `if` condition, so an unset variable meant this
# function quietly staged nothing — issue #828: OLO_STEAM_RUNTIME_DLL was resolved BELOW
# add_subdirectory(tests), so on a fresh configure OloEngine-Tests silently shipped without the
# DLL and died hours later at gtest discovery with 0xC0000135, an error naming nothing about
# Steam. It is now a FATAL_ERROR: if Steam is on with the real SDK, there is no legitimate way to
# reach here without the path, and a configure-time sentence naming Steam beats an opaque runtime
# status code. Safe in CI, which is Steam-OFF (or stub) and never enters this branch at all.
function(olo_copy_steam_runtime target_name)
    if(OLO_WITH_STEAM AND NOT OLO_WITH_STEAM_STUB_SDK)
        if(NOT OLO_STEAM_RUNTIME_DLL)
            message(FATAL_ERROR
                "olo_copy_steam_runtime(${target_name}): OLO_WITH_STEAM is ON with the real SDK, "
                "but OLO_STEAM_RUNTIME_DLL is not set, so steam_api64.dll would not be staged "
                "next to ${target_name} and the executable would fail to start with 0xC0000135 "
                "(STATUS_DLL_NOT_FOUND). This is an ordering bug: cmake/Steamworks.cmake resolves "
                "that variable and MUST be included from the root CMakeLists before the "
                "add_subdirectory() that created ${target_name}. See issue #828.")
        endif()
        add_custom_command(TARGET ${target_name} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${OLO_STEAM_RUNTIME_DLL}" "$<TARGET_FILE_DIR:${target_name}>"
            COMMENT "Staging steam_api64.dll next to ${target_name}"
            VERBATIM)
    endif()
endfunction()

# Stage GFSDK_Aftermath_Lib.x64.dll next to an executable (#1198). No-op unless the build was
# configured with AFTERMATH_SDK_ROOT — a build without the SDK has no Aftermath at all and its
# VulkanAftermath TU is the stub.
#
# Same directory-scope rule as olo_copy_steam_runtime above, and the same failure it exists to
# prevent: add_custom_command(TARGET ...) must run in the directory that created the target, so
# call this next to each add_executable. A missing DLL is not a build error — it is 0xC0000135
# at startup, hours later, naming nothing about Aftermath.
#
# OLO_AFTERMATH_RUNTIME_DLL is set by cmake/Aftermath.cmake, included from the ROOT above every
# add_subdirectory(), so it is always resolved by the time a caller reaches it. Unlike the Steam twin this is not a FATAL_ERROR when unset: Aftermath is
# genuinely optional and "no SDK" is the normal case, not a misconfiguration.
function(olo_copy_aftermath_runtime target_name)
    if(OLO_AFTERMATH_RUNTIME_DLL AND EXISTS "${OLO_AFTERMATH_RUNTIME_DLL}")
        add_custom_command(TARGET ${target_name} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${OLO_AFTERMATH_RUNTIME_DLL}" "$<TARGET_FILE_DIR:${target_name}>"
            COMMENT "Staging GFSDK_Aftermath_Lib.x64.dll next to ${target_name}"
            VERBATIM)
    endif()
endfunction()

# Complete setup for an application target (combines all the above).
# Pass PCH_HEADER <path/to/pch.h> to opt-in to PCH; omit it to skip PCH entirely.
function(olo_configure_app target_name)
    cmake_parse_arguments(PARSE_ARGV 1 ARG "" "PCH_HEADER" "")
    olo_set_output_directories(${target_name})
    olo_set_debugger_directory(${target_name})
    olo_enable_lto(${target_name})
    olo_set_compiler_options(${target_name})
    olo_set_common_definitions(${target_name})
    olo_set_link_options(${target_name})
    # NOTE: olo_copy_ffmpeg_runtime() is NOT called here — add_custom_command(TARGET ...)
    # must run in the directory that created the target, and olo_configure_app is invoked
    # from each app's parent dir. Call it explicitly next to each add_executable instead.

    if(DEFINED ARG_PCH_HEADER)
        olo_enable_pch(${target_name} ${ARG_PCH_HEADER})
    endif()
endfunction()

# Setup common include directories for OloEngine projects
function(olo_set_common_include_directories target_name)
    target_include_directories(${target_name} PRIVATE
        ${CMAKE_SOURCE_DIR}/OloEngine/src
        ${CMAKE_SOURCE_DIR}/OloEngine/vendor
        ${CMAKE_SOURCE_DIR}/OloEngine/vendor/filewatch-src
        ${CMAKE_SOURCE_DIR}/OloEngine/vendor/imgui-src
        ${imguizmo_SOURCE_DIR}
        ${CMAKE_SOURCE_DIR}/OloEngine/vendor/sol2-src/include
    )
endfunction()

# Bind FILES to a JOB_POOL_COMPILE-bound SOURCES file set on target_name (CMake 4.4+, Ninja
# only — issue #822). The binding happens only under OLO_HEAVY_COMPILE_POOL_AVAILABLE (set once
# in the root CMakeLists.txt, alongside the olo_heavy pool itself and its OLO_HEAVY_COMPILE_JOBS
# validation); the recording described below happens on every tree.
#
# Each FILE must already be REMOVED from target_name's plain source list by the caller — a file
# added via a FILE_SET SOURCES set is a distinct code path from the ordinary SOURCES target
# property (CMake's own docs on prop_tgt:SOURCES: it "does not include File Sets"), so leaving
# the same path in both schedules two build edges for one output file.
#
# FILES may be relative to base_dir OR already absolute — resolved explicitly below rather than
# left to target_sources()'s own relative-path handling, which resolves against the CALLER's
# CMAKE_CURRENT_SOURCE_DIR (this function's call site), not base_dir. That mismatch is exactly how
# this function first failed: OloEngine/tests/CMakeLists.txt calling with base_dir pointing at
# OloEditor/src still had CMake look for the file under OloEngine/tests/, a hard configure error
# ("must be in one of the file set's base directories") rather than a silent misconfiguration.
#
# TYPE SOURCE (not SOURCES) in set_property(FILE_SET ...)'s own example is a documented-but-wrong
# CMake 4.4 doc snippet — verified against a throwaway project: it errors "set_property required
# TARGET option is missing". The working form is set_property(FILE_SET <name> TARGET <target> ...).
#
# CALL IT ON EVERY TREE, pool or not. It records FILES in the global OLO_HEAVY_COMPILE_SOURCES
# before the pool check, and that list is the manifest cmake/HeavyCompileSemaphore.cmake bounds
# the same TUs with where the pool does not exist (CMake < 4.4 or a non-Ninja generator, #1473).
# Only the caller's REMOVE_ITEM from its plain source list stays conditional on the pool.
function(olo_bind_heavy_compile_pool target_name base_dir)
    set(_olo_heavy_files "")
    foreach(_olo_heavy_file ${ARGN})
        if(IS_ABSOLUTE "${_olo_heavy_file}")
            list(APPEND _olo_heavy_files "${_olo_heavy_file}")
        else()
            list(APPEND _olo_heavy_files "${base_dir}/${_olo_heavy_file}")
        endif()
    endforeach()
    set(_olo_heavy_normalised "")
    foreach(_olo_heavy_file ${_olo_heavy_files})
        cmake_path(NORMAL_PATH _olo_heavy_file)
        list(APPEND _olo_heavy_normalised "${_olo_heavy_file}")
    endforeach()
    set_property(GLOBAL APPEND PROPERTY OLO_HEAVY_COMPILE_SOURCES ${_olo_heavy_normalised})
    if(NOT OLO_HEAVY_COMPILE_POOL_AVAILABLE)
        return()
    endif()
    target_sources(${target_name} PRIVATE
        FILE_SET olo_heavy_compile TYPE SOURCES
        BASE_DIRS ${base_dir}
        FILES ${_olo_heavy_files}
    )
    set_property(FILE_SET olo_heavy_compile TARGET ${target_name} PROPERTY JOB_POOL_COMPILE olo_heavy)
endfunction()

# Exclude specific translation units from whole-program optimization / LTO (issue #762).
#
# olo_enable_lto() turns INTERPROCEDURAL_OPTIMIZATION on for Release and Dist, which makes MSVC
# compile every TU with /GL: the object then holds the compiler's intermediate representation
# instead of machine code, and codegen is deferred to the /LTCG link. For ordinary engine code
# that costs a few extra MB. For a TU that is one enormous wall of template instantiation it is
# catastrophic — OloEngine's Sol2 binding glue produced a 348 MiB object this way. A single
# OloEngine.lib would have had to hold 4.98 GB of members, making a ~5.10 GB archive: 119% of the
# COFF format's hard 4 GiB ceiling, and every Dist link failed with LNK1248 (see
# cmake/CheckArchiveSize.cmake).
#
# Excluding TUs is NOT what fixed that, and the arithmetic is worth keeping in view: the six
# heaviest objects come to only ~14% of the mass, which does not close a 19% overshoot, let alone
# leave headroom — and one of those six (Scene.cpp) is hot, so it is not a candidate here at all.
# The engine is split across three archives (OloEngine/src/CMakeLists.txt); this function is the
# cheap extra margin on top, worth a measured ~449 MiB across the five TUs it is applied to.
#
# The trade is only worth making where whole-program optimization has nothing to optimize: these
# are one-shot registration and (de)serialization TUs that run at startup or at scene load, never
# in a per-frame loop. Do NOT add a hot TU here to buy headroom — split the archive instead.
#
# Directory-scoped, like every source-file property: call it from the CMakeLists.txt that adds
# the sources to the target. FILES are relative to that directory (or absolute).
function(olo_exclude_from_whole_program_optimization)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
        # cl.exe takes the LAST of /GL and /GL-, and source-level COMPILE_OPTIONS land after the
        # target's flags on the command line (MSBuild appends them via AdditionalOptions), so
        # this reliably wins over the /GL that INTERPROCEDURAL_OPTIMIZATION adds.
        set(_olo_no_wpo "/GL-")
    else()
        # clang-cl, clang and GCC all spell it the same way, and all three ignore it harmlessly
        # in a build that never enabled LTO in the first place (Debug, or -DOLO_ENABLE_LTO=OFF).
        set(_olo_no_wpo "-fno-lto")
    endif()

    foreach(_olo_wpo_file ${ARGN})
        if(IS_ABSOLUTE "${_olo_wpo_file}")
            set(_olo_wpo_path "${_olo_wpo_file}")
        else()
            set(_olo_wpo_path "${CMAKE_CURRENT_SOURCE_DIR}/${_olo_wpo_file}")
        endif()
        if(NOT EXISTS "${_olo_wpo_path}")
            # A renamed or deleted TU must not silently stop being excluded — that would put the
            # archive back on course for the 4 GiB ceiling with nothing in the log to say so.
            message(FATAL_ERROR
                "olo_exclude_from_whole_program_optimization: no such source file "
                "'${_olo_wpo_path}'. Update the list in the caller, or drop the entry.")
        endif()
        # Absolute paths deliberately: a file moved into a FILE_SET (olo_bind_heavy_compile_pool)
        # is stored absolute, and matching the property key to it keeps the exclusion attached
        # under every generator rather than only the ones without the heavy-compile pool.
        set_source_files_properties("${_olo_wpo_path}" PROPERTIES COMPILE_OPTIONS "${_olo_no_wpo}")
    endforeach()
endfunction()

# Report how close a static archive is to the 4 GiB COFF ceiling after every build, and fail
# before lib.exe would (issue #762). No-op off MSVC — the limit is a property of the .lib format,
# and ELF/Mach-O archives have no comparable ceiling within reach.
#
# Must be called from the directory that created the target: add_custom_command(TARGET ...).
function(olo_check_archive_size target_name)
    if(NOT MSVC)
        return()
    endif()
    add_custom_command(TARGET ${target_name} POST_BUILD
        COMMAND ${CMAKE_COMMAND}
                -DOLO_ARCHIVE=$<TARGET_FILE:${target_name}>
                -DOLO_ARCHIVE_WARN_BYTES=${OLO_ARCHIVE_WARN_BYTES}
                -DOLO_ARCHIVE_FAIL_BYTES=${OLO_ARCHIVE_FAIL_BYTES}
                -P ${CMAKE_SOURCE_DIR}/cmake/CheckArchiveSize.cmake
        COMMENT "Checking ${target_name} archive size against the 4 GiB COFF limit"
        VERBATIM)
endfunction()
