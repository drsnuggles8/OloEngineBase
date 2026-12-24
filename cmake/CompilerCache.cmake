# CompilerCache.cmake
# Optional compiler caching (sccache / ccache) to speed up rebuilds by reusing
# object files. The big win is CI: object files are cached across runs, so a
# push only recompiles the translation units that actually changed.
#
# Enable with -DOLO_ENABLE_COMPILER_CACHE=ON (CI does this). Off by default for
# local dev so a plain configure behaves exactly as before.
#
# IMPORTANT — generator support: compiler launchers
# (CMAKE_<LANG>_COMPILER_LAUNCHER) are honored ONLY by the Ninja and Makefile
# generators. The Visual Studio (MSBuild) generator IGNORES them, so caching
# has NO effect there. Use a Ninja-based configuration to benefit — CI's Windows
# job switched to "Ninja Multi-Config" for exactly this reason, and the local
# `clangcl` preset is already Ninja-based.
#
# This module is included AFTER cmake/SetupConfigurations.cmake on purpose: that
# file sets CMAKE_MSVC_DEBUG_INFORMATION_FORMAT to ProgramDatabase (/Zi), and the
# Embedded (/Z7) override below must run later to win.

option(OLO_ENABLE_COMPILER_CACHE "Use sccache/ccache as a compiler launcher when available (Ninja/Makefiles only)" OFF)

# CodeView hashes preserve type information and /Z7 cacheability. Opt-in: on the
# full-input test link they moved peak working set by under 1% and slowed the
# Release link by 14% (#1386, docs/agent-rules/windows-link-measurements.md). This
# lives outside the cache-enabled branch so uncached measurement builds can price it.
option(OLO_CODEVIEW_GHASH "Precompute CodeView type hashes for clang-cl/lld-link" OFF)
if(OLO_CODEVIEW_GHASH)
    get_filename_component(_olo_linker_name "${CMAKE_LINKER}" NAME_WE)
    if(NOT MSVC OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang"
       OR NOT _olo_linker_name STREQUAL "lld-link")
        message(FATAL_ERROR "OLO_CODEVIEW_GHASH requires Windows clang-cl and lld-link; MSVC link.exe and DWARF are not supported")
    endif()
    add_compile_options("$<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<CONFIG:Debug,Release>>:-gcodeview-ghash>")
    add_link_options("$<$<CONFIG:Debug,Release>:/DEBUG:GHASH>")
    unset(_olo_linker_name)
endif()

# Stops the configure when a target definition names this worktree. The command line is
# part of the compiler cache's direct-mode key, and ccache's base_dir rewrites the paths of
# files it recognises but no -D value. Such a definition costs every TU of the target its
# direct hit from another worktree, and a TU that expands it is compiled again in each one
# (measured on OloEngine-Tests: docs/analysis/build-layers-and-rebuilds-1574.md). Put it on
# the one source file that needs it, as OloEngine/tests/CMakeLists.txt does for TestPaths.cpp.
# Checked with the cache off too, so the msvc preset finds it before a cached tree pays for it.
function(olo_refuse_worktree_paths_in_definitions)
    foreach(_target IN LISTS ARGN)
        if(NOT TARGET ${_target})
            continue()
        endif()
        get_target_property(_definitions ${_target} COMPILE_DEFINITIONS)
        foreach(_definition IN LISTS _definitions)
            string(FIND "${_definition}" "${CMAKE_SOURCE_DIR}" _source_at)
            if(NOT _source_at EQUAL -1 OR _definition MATCHES "\\$<TARGET_[A-Z_]*(FILE|DIR)")
                message(FATAL_ERROR
                    "${_target} is compiled with '${_definition}', which names this worktree. Every "
                    "object of the target then misses the compiler cache's direct lookup in other "
                    "worktrees. Set it with set_property(SOURCE <file> APPEND PROPERTY "
                    "COMPILE_DEFINITIONS ...) on the file that needs it.")
            endif()
        endforeach()
    endforeach()
endfunction()

if(OLO_ENABLE_COMPILER_CACHE)
    # Honor an explicit -DOLO_COMPILER_CACHE_TOOL=... ; otherwise prefer sccache and
    # fall back to ccache.
    #
    # The original reason for preferring sccache — "the only one with a usable
    # GitHub Actions cache backend" — is OBSOLETE: every CI job now uses a
    # local-disk SCCACHE_DIR persisted as a single actions/cache entry, precisely
    # because the GHA backend stores one entry PER OBJECT FILE and blew the cache
    # cap (see asan.yml's header). The order is kept anyway because the Linux CI
    # jobs and Windows.yml are green on sccache today, and selection order is not
    # worth destabilising for a preference that only matters locally.
    #
    # WINDOWS CAVEAT, worth knowing before you rely on sccache locally: the Windows
    # sccache server has a real crash mode under clang-cl — asan.yml's Windows job
    # disables sccache outright for it ("reliably crashes ... removes the crash
    # entirely"). For local Windows dev prefer ccache, pinned explicitly:
    #
    #     -DOLO_COMPILER_CACHE_TOOL=<absolute path to ccache.exe>
    #
    # Pin by ABSOLUTE PATH rather than trusting PATH: a bare "ccache" can resolve to
    # an unrelated bundled copy (on the maintainer's box C:\Strawberry\c\bin — which
    # also ships ninja/ctest/nasm — precedes LLVM and CMake on PATH). A machine-local
    # CMakeUserPresets.json is the right place for that absolute path; it is
    # gitignored.
    #
    # Cross-machine/worktree sharing needs the TOOL configured too, not just selected:
    # ccache wants base_dir=<worktree root> + hash_dir=false; sccache's equivalent is
    # SCCACHE_BASEDIRS, which unlike ccache's single base_dir accepts several paths
    # (";"-separated on Windows) — useful if worktrees span more than one drive.
    #
    # THAT SINGLE base_dir IS A HARD CONSTRAINT ON WHERE WORKTREES MAY LIVE, and getting it
    # wrong is silent. base_dir only rewrites absolute paths UNDER it, and the /Z7 override
    # below bakes the source path into every object — so the path is part of the hash and a
    # worktree outside base_dir shares with nobody. It still caches its OWN rebuilds, which
    # is exactly why the failure hides: the cache looks alive, just never warm.
    #
    # Measured 2026-08-20 with base_dir=D:\repos while /start-work was placing worktrees on
    # E:, real flags: D:->D: HIT, D:->E: MISS, and E:->E: SIBLINGS also MISS. Two pieces of
    # our own tooling disagreed about where worktrees live, so cross-worktree caching was
    # off for every worktree that command had ever created. base_dir is now C:\repos and
    # /start-work puts worktrees there; the two MUST be changed together.
    # An ENVIRONMENT variable is honoured between the explicit -D and PATH discovery.
    # This is what lets a machine pin the right binary ONCE and have every worktree
    # inherit it: a CMakeUserPresets.json is gitignored, so it does not propagate to a
    # new worktree, and PATH is not trustworthy for this (see the absolute-path note
    # below). Set OLO_COMPILER_CACHE_TOOL in the user environment and every configure,
    # in every worktree, picks the same tool without any per-tree setup.
    # Resolution order: explicit -D  >  environment  >  PATH discovery.
    #
    # Discovery deliberately lands in a SEPARATE cache entry. find_program() writes
    # its result into the cache under the variable it is given, so if it wrote to
    # OLO_COMPILER_CACHE_TOOL directly, the first configure's PATH pick would make
    # that variable permanently truthy — and every later configure would skip the
    # environment branch and silently keep using the stale tool. (Observed exactly
    # that: a first configure cached C:/Strawberry/c/bin/ccache.exe and the env var
    # was ignored from then on. Same family as
    # docs/agent-rules/configure-time-variable-visibility.md, inverted: not "unset on
    # the first configure" but "set forever after it".)
    if(NOT OLO_COMPILER_CACHE_TOOL)
        # NOT `if(DEFINED ENV{...})`: that is TRUE for a variable that exists with an
        # EMPTY value, which then sets the tool to "" and silently disables caching
        # instead of falling through to discovery. An empty value is how a shell
        # "clears" the variable in practice (PowerShell's SetEnvironmentVariable($null)
        # leaves it present-but-empty), so the empty case is the common one, not exotic.
        if(NOT "$ENV{OLO_COMPILER_CACHE_TOOL}" STREQUAL "")
            set(OLO_COMPILER_CACHE_TOOL "$ENV{OLO_COMPILER_CACHE_TOOL}")
        else()
            # NO_CACHE so the sccache-before-ccache preference is re-evaluated on EVERY
            # configure. A cached find_program result is sticky: install ccache after a
            # configure that already found sccache and the switch would never happen —
            # the same "set forever after the first configure" trap described above, one
            # level down. The unset() clears an entry written by an earlier revision of
            # this file, which did let find_program cache it.
            unset(OLO_COMPILER_CACHE_TOOL_DISCOVERED CACHE)
            find_program(OLO_COMPILER_CACHE_TOOL_DISCOVERED NAMES sccache ccache NO_CACHE)
            set(OLO_COMPILER_CACHE_TOOL "${OLO_COMPILER_CACHE_TOOL_DISCOVERED}")
        endif()
    endif()

    # Whatever we ended up with must actually exist — an env var pointing at an
    # upgraded-away path (the winget package directory embeds the VERSION) would
    # otherwise configure "successfully" and silently build uncached.
    if(OLO_COMPILER_CACHE_TOOL AND NOT EXISTS "${OLO_COMPILER_CACHE_TOOL}")
        find_program(_olo_cache_resolved NAMES "${OLO_COMPILER_CACHE_TOOL}")
        if(_olo_cache_resolved)
            set(OLO_COMPILER_CACHE_TOOL "${_olo_cache_resolved}")
        else()
            message(WARNING
                "OLO_COMPILER_CACHE_TOOL is set to '${OLO_COMPILER_CACHE_TOOL}' but that does "
                "not exist and is not on PATH — building WITHOUT a compiler cache. If this is a "
                "stale absolute path, a tool upgrade probably moved it.")
            set(OLO_COMPILER_CACHE_TOOL "")
        endif()
    endif()

    if(OLO_COMPILER_CACHE_TOOL)
        message(STATUS "Compiler cache enabled: ${OLO_COMPILER_CACHE_TOOL}")

        if(CMAKE_GENERATOR MATCHES "Visual Studio")
            message(WARNING
                "OLO_ENABLE_COMPILER_CACHE is ON but the Visual Studio generator "
                "ignores CMAKE_<LANG>_COMPILER_LAUNCHER, so no caching will occur. "
                "Configure with a Ninja-based generator to benefit from "
                "'${OLO_COMPILER_CACHE_TOOL}'.")
        endif()

        # Set as normal (non-cache) variables in the top-level scope so they
        # propagate into every add_subdirectory() child that creates targets,
        # without sticking in the cache across an OLO_ENABLE_COMPILER_CACHE=OFF
        # reconfigure.
        set(CMAKE_C_COMPILER_LAUNCHER   "${OLO_COMPILER_CACHE_TOOL}")
        set(CMAKE_CXX_COMPILER_LAUNCHER "${OLO_COMPILER_CACHE_TOOL}")

        # MAKE THE OBJECT INDEPENDENT OF THE DIRECTORY THAT BUILT IT. Without this,
        # sharing a cache across trees is a choice between a cold cache and wrong
        # debug info, and the note above about base_dir/SCCACHE_BASEDIRS is only
        # half a mechanism: those make two trees HASH alike, they do not stop the
        # stored object from recording the absolute path of whichever tree compiled
        # it first. DW_AT_comp_dir is the one that survives -- base_dir already
        # relativises DW_AT_name as a side effect of rewriting the command line.
        #
        # That matters most where a cache is shared by construction: the two
        # self-hosted olo-ci runner slots share one CCACHE_DIR (see
        # .github/actions/setup-linux-build), and a sanitizer stack symbolised
        # against another slot's path is the failure this prevents. Locally it is
        # what makes the `cache` preset's cross-worktree sharing honest.
        #
        # /olo IS A HARDCODED LITERAL AND MUST STAY ONE. ccache does not
        # distinguish two different prefix-map TARGETS once base_dir has rewritten
        # the argument: measured on ccache 4.11.3, two trees passing /olo1 and
        # /olo2 still HIT each other, and the object served carried /olo1. So a
        # placeholder derived from anything tree-specific would silently stamp
        # every object with some other tree's value and never miss to reveal it.
        # One constant, shared by every consumer of the cache.
        #
        # MSVC has no equivalent flag and clang-cl would need it spelled
        # `/clang:-ffile-prefix-map=`; neither is wired up because no Windows job
        # shares a cache directory with another tree today (OLO_WINDOWS_SELF_HOSTED
        # is unset, and each hosted run gets a fresh workspace). Revisit together
        # with SCCACHE_BASEDIRS if a self-hosted Windows runner ever lands.
        if(CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang|AppleClang)$"
           AND NOT CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
            add_compile_options("-ffile-prefix-map=${CMAKE_SOURCE_DIR}=/olo")
            # A build tree INSIDE the source tree (CI's `cmake -B build`) is
            # already covered by the map above. One outside it needs its own, and
            # a separate non-overlapping prefix so the two cannot race for which
            # -ffile-prefix-map wins: generated sources and vcpkg_installed
            # headers live there, and an unmapped build root puts it straight back
            # into DW_AT_comp_dir.
            string(FIND "${CMAKE_BINARY_DIR}/" "${CMAKE_SOURCE_DIR}/" _olo_bin_under_src)
            if(NOT _olo_bin_under_src EQUAL 0)
                add_compile_options("-ffile-prefix-map=${CMAKE_BINARY_DIR}=/olo-build")
            endif()
            unset(_olo_bin_under_src)
        endif()

        # MSVC with /Zi or /ZI (ProgramDatabase) writes debug info to a *shared*
        # .pdb. That output is not a pure function of a single TU's inputs, so
        # sccache/ccache refuse to cache it (near-zero hit rate). /Z7 (Embedded)
        # puts the debug info inside each .obj, making every object
        # self-contained and cacheable. SetupConfigurations.cmake set the default
        # to ProgramDatabase above; override it here (this include runs later).
        if(MSVC)
            set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "$<$<CONFIG:Debug,Release>:Embedded>")
        endif()

        # Dependency scanning MUST go through /showIncludes when a launcher is in
        # front of clang-cl. This is issue #858, and it is the reason the cached tree
        # could serve a stale object forever.
        #
        # CMake's Platform/Windows-Clang.cmake deliberately prefers clang-cl's
        # gcc-style depfile over cl-style /showIncludes:
        #
        #     set(CMAKE_DEPFILE_FLAGS_<lang> "-clang:-MD -clang:-MT<DEP_TARGET> -clang:-MF<DEP_FILE>")
        #     unset(CMAKE_<lang>_DEPFILE_FORMAT)
        #
        # which makes ninja use `deps = gcc` and read the .d file the compiler writes.
        # ccache does not understand the `-clang:` PASS-THROUGH spelling of -MD/-MF, so
        # it never learns that the compile produces a dependency file, never stores one
        # in the cache entry, and never writes one back on a hit. Ninja then finds no
        # depfile, records the object with ZERO header dependencies, and that TU is
        # never rebuilt again when a header it includes changes.
        #
        # Measured in this worktree BEFORE the fix: 699 of 701 dependency records in
        # .ninja_deps carried `#deps 0` — a warm cache means almost every object is a
        # direct hit, so almost the whole tree was frozen. The lucky outcome is a link
        # error; the normal one is objects compiled against different versions of the
        # same header (see docs/agent-rules/incremental-build-odr-staleness.md).
        #
        # Reduced to a two-file ninja project, the two spellings behave like this
        # (clang-cl 21, ccache 4.13.6, cold miss then the same object served from cache):
        #
        #     -clang:-MD -clang:-MF<file>  ->  cold `#deps 2`, from cache `#deps 0`   BROKEN
        #     /showIncludes                ->  cold `#deps 1`, from cache `#deps 1`   OK
        #
        # ccache's `depend_mode = true` — the direction the issue guessed at — does NOT
        # help: it was measured on that same harness and still yields `#deps 0` from
        # cache, because depend mode also relies on ccache recognising the depfile
        # option it cannot parse. Do not re-try it.
        #
        # /showIncludes is what ccache and sccache both already handle (they parse and
        # replay that output, which is how the MSVC cl.exe path — the one CI uses — has
        # always been correct). Set it for every MSVC-frontend compiler; for real cl.exe
        # these two lines are what Windows-MSVC.cmake already set, so this is a no-op
        # there and an actual fix only for clang-cl.
        #
        # Only meaningful under a generator that honours the launcher: the Visual Studio
        # generator does not run ccache at all, so leave its dependency scanning alone.
        if(NOT CMAKE_GENERATOR MATCHES "Visual Studio")
            foreach(_olo_dep_lang C CXX)
                if(CMAKE_${_olo_dep_lang}_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
                    set(CMAKE_DEPFILE_FLAGS_${_olo_dep_lang} "/showIncludes")
                    set(CMAKE_${_olo_dep_lang}_DEPFILE_FORMAT msvc)
                endif()
            endforeach()
            unset(_olo_dep_lang)
        endif()

        # CMake spells C++23 for clang-cl as -clang:-std=c++23, and ccache 4.14 refuses to
        # cache any compile with a -clang: option it does not know: 27,359 of 27,647 calls on
        # one machine, with nothing in the build log to show it. clang-cl's own spelling of the
        # same standard is cacheable and reaches the frontend as the same -std=c++23. Tested,
        # not assumed: an older clang-cl ignores the flag with a warning. The compiler is asked
        # directly, because check_cxx_source_compiles adds CMAKE_CXX_STANDARD and CMAKE_CXX_FLAGS
        # (CMP0067), and with a C++23 flag from there an ignored one passes.
        if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
            set(_olo_probe_dir "${CMAKE_BINARY_DIR}/CMakeFiles/olo-cxx23-flag-probe")
            file(WRITE "${_olo_probe_dir}/probe.cpp"
                "#if __cplusplus < 202302L\n#error the flag did not select C++23\n#endif\n")
            execute_process(
                COMMAND "${CMAKE_COMMAND}" -E env --unset=CL --unset=_CL_
                        "${CMAKE_CXX_COMPILER}" -std:c++23preview -Zs probe.cpp
                WORKING_DIRECTORY "${_olo_probe_dir}"
                RESULT_VARIABLE _olo_probe_result
                OUTPUT_QUIET ERROR_QUIET)
            if(_olo_probe_result EQUAL 0)
                set(CMAKE_CXX23_STANDARD_COMPILE_OPTION "-std:c++23preview")
                set(CMAKE_CXX23_EXTENSION_COMPILE_OPTION "-std:c++23preview")
                message(STATUS "clang-cl C++23 flag: -std:c++23preview")
            else()
                message(STATUS "clang-cl C++23 flag: CMake's own, this compiler does not know -std:c++23preview")
            endif()
            unset(_olo_probe_dir)
            unset(_olo_probe_result)
        endif()

        # A cache that refuses every compile looks like a slow build. Ask it once, with the
        # flag every engine file gets.
        if(OLO_COMPILER_CACHE_TOOL MATCHES "[/\\\\]ccache[^/\\\\]*$" AND CMAKE_CXX23_STANDARD_COMPILE_OPTION
           AND NOT CMAKE_GENERATOR MATCHES "Visual Studio")
            set(_olo_probe_dir "${CMAKE_BINARY_DIR}/CMakeFiles/olo-compiler-cache-probe")
            file(REMOVE_RECURSE "${_olo_probe_dir}")
            file(WRITE "${_olo_probe_dir}/probe.cpp" "int main() { return 0; }\n")
            execute_process(
                COMMAND "${CMAKE_COMMAND}" -E env "CCACHE_STATSLOG=${_olo_probe_dir}/stats.log"
                        "${OLO_COMPILER_CACHE_TOOL}" "${CMAKE_CXX_COMPILER}" ${CMAKE_CXX23_STANDARD_COMPILE_OPTION}
                        -c probe.cpp
                WORKING_DIRECTORY "${_olo_probe_dir}"
                OUTPUT_QUIET ERROR_QUIET)
            set(_olo_probe_log "")
            if(EXISTS "${_olo_probe_dir}/stats.log")
                file(READ "${_olo_probe_dir}/stats.log" _olo_probe_log)
            endif()
            if(_olo_probe_log MATCHES "unsupported_[a-z_]+")
                message(WARNING
                    "The compiler cache refuses every C++ compile of this tree (${CMAKE_MATCH_0}, flag "
                    "'${CMAKE_CXX23_STANDARD_COMPILE_OPTION}'), so each build compiles everything itself. See "
                    "docs/agent-rules/compiler-cache-uncacheable-compiles.md.")
            endif()
            unset(_olo_probe_dir)
            unset(_olo_probe_log)
        endif()

        # Disable precompiled headers while caching — but ONLY where a PCH is actually
        # uncacheable, which is not everywhere (issue #1314).
        #
        # The rule this replaces was unconditional, and its own reason string named the
        # constraint it was enforcing: "MSVC PCH (/Fp) is non-cacheable under
        # sccache/ccache". That is true for the MSVC frontend — cl.exe and clang-cl both
        # spell a PCH /Yc /Yu /Fp, and the cache reports those TUs non-cacheable — and it
        # is NOT true for a GNU-frontend clang, where ccache caches PCH-using compiles
        # given the right sloppiness. This repo already established that:
        # docs/agent-rules/compiler-cache-uncacheable-compiles.md says "clang needs nothing
        # beyond what CMake emits", and .github/actions/setup-linux-build ALREADY exports
        # CCACHE_SLOPPINESS=pch_defines,time_macros,... on both self-hosted setups with the
        # comment "every engine target uses one". The CI action was configured for a PCH
        # the CMake then turned off.
        #
        # So the disable now tracks the reason instead of outliving it. Three cases:
        #
        #   MSVC frontend (cl.exe, clang-cl)  -> OFF. /Fp is genuinely non-cacheable.
        #   GNU clang/GCC WITHOUT the required ccache sloppiness -> OFF, and say why:
        #       every engine compile would go uncached, which is far worse than a cold
        #       re-parse. This is the case a Linux developer hits without the CI env.
        #   GNU clang/GCC WITH it -> leave OLO_ENABLE_PCH alone (defaults ON).
        #
        # The second half of the original argument is general rather than MSVC-specific
        # and is NOT dismissed here: "PCH speeds a cold compile; the cache makes a warm
        # compile a near-instant hit". The reason to expect them to compose on clang is
        # that the PCH's constituent headers are inputs to the cache key either way, so
        # enabling it should not add invalidation. That is a prediction, not a result —
        # #1305's build-memory workflow is the instrument, and #1314 tracks pricing it.
        # If a warm-cache regression shows up, this block is the one conditional to flip.
        set(_olo_pch_uncacheable TRUE)
        set(_olo_pch_reason "the MSVC frontend spells a PCH /Fp /Yu, which sccache/ccache report as non-cacheable")
        if(NOT CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
            # ccache needs pch_defines AND time_macros before it will cache a PCH-using
            # compile (ccache manual, "Precompiled headers"). Checked rather than assumed:
            # turning PCH on without them makes EVERY engine TU uncacheable, which is the
            # failure docs/agent-rules/compiler-cache-uncacheable-compiles.md measured at
            # 1417/1417 objects.
            set(_olo_pch_sloppiness "$ENV{CCACHE_SLOPPINESS}")
            if(_olo_pch_sloppiness MATCHES "pch_defines" AND _olo_pch_sloppiness MATCHES "time_macros")
                set(_olo_pch_uncacheable FALSE)
            else()
                set(_olo_pch_reason
                    "CCACHE_SLOPPINESS does not contain both pch_defines and time_macros, so every PCH-using compile would be uncacheable (got '${_olo_pch_sloppiness}')")
            endif()
        endif()

        if(_olo_pch_uncacheable)
            # Every engine TU #includes OloEnginePCH.h explicitly, so dropping the
            # precompile (and its force-include) is safe. OLO_ENABLE_PCH is an option()
            # in the top-level CMakeLists; override it here.
            set(OLO_ENABLE_PCH OFF CACHE BOOL "Disabled: ${_olo_pch_reason}" FORCE)
            message(STATUS "Precompiled headers: OFF while caching — ${_olo_pch_reason}.")
        else()
            message(STATUS
                "Precompiled headers: left enabled alongside the compiler cache — a GNU-frontend "
                "clang PCH is cacheable and CCACHE_SLOPPINESS carries pch_defines,time_macros "
                "(issue #1314).")

            # A CACHED PCH MUST NOT CROSS CHECKOUT ROOTS (issue #1460). With base_dir set, as
            # it is for the two olo-ci runner slots, ccache stored both slots' .pch under ONE
            # result key, and a slot's own direct-mode hit then served the other slot's .pch.
            # Clang records absolute header paths in a PCH, so the next consumer that missed
            # failed with "redefinition of 'ArraySize'" against the other slot's Base.h. The
            # launcher clears base_dir for the PCH-producing compile only; the script's header
            # has the mechanism, and scripts/check-ccache-pch-two-root.sh reproduces it.
            #
            # POSIX hosts only: it is a /bin/sh script, and Windows ccache does not relativise
            # the preprocessed include paths that make the two keys collide in the first place.
            get_filename_component(_olo_cache_tool_name "${OLO_COMPILER_CACHE_TOOL}" NAME)
            if(CMAKE_HOST_UNIX AND _olo_cache_tool_name MATCHES "^ccache")
                set(_olo_pch_launcher "${CMAKE_CURRENT_LIST_DIR}/../scripts/ccache-pch-launcher.sh")
                cmake_path(NORMAL_PATH _olo_pch_launcher)
                set(CMAKE_C_COMPILER_LAUNCHER   /bin/sh "${_olo_pch_launcher}" "${OLO_COMPILER_CACHE_TOOL}")
                set(CMAKE_CXX_COMPILER_LAUNCHER /bin/sh "${_olo_pch_launcher}" "${OLO_COMPILER_CACHE_TOOL}")
                message(STATUS "Compiler launcher: ${_olo_pch_launcher} (PCH compiles hashed without base_dir, issue #1460)")
                unset(_olo_pch_launcher)
            endif()
            unset(_olo_cache_tool_name)
        endif()
        unset(_olo_pch_uncacheable)
        unset(_olo_pch_reason)
        unset(_olo_pch_sloppiness)

        # Disable unity (jumbo) builds while caching — same reasoning as PCH above, opposite
        # trade-off. Unity batches 16 TUs into one object; editing a single line in any file
        # of a batch changes that whole jumbo object's inputs, so its cache key misses and all
        # 16 TUs recompile. On CI's common case (incremental push = warm cache) that turns a
        # 1-TU recompile into a 16-TU recompile — a net loss. Unity speeds *cold* builds (it
        # amortizes header re-parsing across the batch); the cache speeds *warm* builds. They
        # optimize opposite cases and don't compose, so when caching is on the cache wins and
        # unity is forced off. OLO_ENABLE_UNITY_BUILD is an option() in the top-level
        # CMakeLists; override it here (mirrors the PCH override above).
        set(OLO_ENABLE_UNITY_BUILD OFF CACHE BOOL "Disabled: jumbo TUs bust the per-object cache key under sccache/ccache" FORCE)

        # NOTE: a few vendored libraries force MSVC /Zi + a separate PDB regardless
        # of the format above, which sccache/ccache cannot cache. Those are turned
        # off (only when caching) next to their other options in
        # OloEngine/vendor/CMakeLists.txt — search OLO_ENABLE_COMPILER_CACHE there.
    else()
        message(WARNING
            "OLO_ENABLE_COMPILER_CACHE is ON but neither 'sccache' nor 'ccache' "
            "was found on PATH — building without a compiler cache.")
    endif()
endif()
