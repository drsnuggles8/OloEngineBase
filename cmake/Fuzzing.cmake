# Fuzzing.cmake
# Centralises the libFuzzer + ASan + UBSan configuration for OloEngine.
#
# When `OLO_ENABLE_FUZZING=ON` is passed at configure time, this module:
#
#   1. Globally defines the umbrella `_DISABLE_STL_ANNOTATION`. The MSVC
#      STL annotates several containers for ASan container-overflow
#      detection (`string`, `vector`, `optional`, … and the family keeps
#      growing across toolset releases) and flips each one's ABI marker
#      between sanitised and non-sanitised TUs; when only some targets are
#      sanitised the linker fires `/failifmismatch` errors. The umbrella
#      macro disables the whole family (string + vector + optional + any
#      future one) in a single define, keeping every container's ABI
#      marker identical in every TU regardless of `-fsanitize=address`.
#      See the detailed note at the `add_compile_definitions` call below.
#
#   2. Builds libFuzzer from compiler-rt source (LLVM 19.1.7 release
#      tarball) into a static `olo_libfuzzer` target. We can't use stock
#      `clang_rt.fuzzer-x86_64.lib` because LLVM only ships it built /MT,
#      while the Vulkan SDK's prebuilt spirv-cross / shaderc are /MD —
#      switching the whole build to /MT to match libFuzzer would force
#      us to rebuild those vendor libs too. Building libFuzzer ourselves
#      with the project's /MD CRT is the smallest deviation.
#
#   3. Exposes two per-target helpers:
#        - `olo_apply_fuzz_sanitizer(TARGET)` — adds `-fsanitize=address,
#          undefined` instrumentation to the target, plus the runtime
#          libs (`clang_rt.asan_dynamic-x86_64.lib`, ubsan_standalone)
#          and `/wholearchive:asan_dynamic_runtime_thunk` link option.
#          Linkage of runtime libs uses the plain `target_link_libraries`
#          signature so OloEngine's CMakeLists doesn't refuse to mix
#          keyword + plain forms; that propagates to consumers
#          (OloEditor / OloRuntime / fuzz harnesses) so their link line
#          gets the import lib without needing the consumer to be
#          instrumented.
#        - `olo_apply_fuzzer_link(TARGET)` — for fuzz harnesses, on top
#          of `olo_apply_fuzz_sanitizer`: adds `-fsanitize=fuzzer`
#          coverage instrumentation and links our `olo_libfuzzer`.
#
# Why per-target instead of `add_compile_options(-fsanitize=...)` globally:
# build-time tools (OloHeaderTool, protoc) run during the build; if they
# were instrumented they'd also need `clang_rt.asan_dynamic-x86_64.dll`
# discoverable at run time. On GitHub-hosted runners that DLL name
# collides with MSVC's bundled ASan DLL on PATH (different exports →
# STATUS_ENTRYPOINT_NOT_FOUND, 0xC0000139). Limiting instrumentation to
# OloEngine and the harnesses keeps tools clean. Fuzz harnesses still
# need the DLL at run time; `.github/workflows/fuzz.yml` prepends the
# clang_rt dir to PATH in the run step, and devs can do the same locally.
#
# On non-Windows (clang on Linux/macOS), CMake drives the link via clang,
# so the per-target helpers just pass `-fsanitize=...` and the right
# libclang_rt.* gets picked up automatically — no clang_rt path lookup,
# no PATH dance, no from-source libFuzzer build.
#
# This module is a no-op when `OLO_ENABLE_FUZZING=OFF` (the default).
# =============================================================================

option(OLO_ENABLE_FUZZING "Build libFuzzer harnesses (Clang only)" OFF)
set(OLO_LIB_FUZZING_ENGINE "" CACHE STRING "External libFuzzer driver flag or archive (relative to the source root or absolute)")

# Which sanitiser the fuzz harnesses link against. We can't link ASan and
# UBSan together on Windows: compiler-rt ships
# `sanitizer_coverage_win_sections.cpp.obj` (defining the `__start___sancov_*`
# / `__stop___sancov_*` section markers) inside BOTH
# `clang_rt.asan_dynamic_runtime_thunk-x86_64.lib` AND
# `clang_rt.ubsan_standalone-x86_64.lib`, so a combined link line trips
# lld-link duplicate-symbol errors (LLVM 19 and LLVM 20 both affected).
# CI runs the harnesses twice — once with `asan` and once with `ubsan`
# (matrix in fuzz.yml) — so each link line only references one of the libs.
set(OLO_FUZZ_SANITIZER "asan" CACHE STRING "Which sanitiser fuzz harnesses link against (asan|ubsan)")
set_property(CACHE OLO_FUZZ_SANITIZER PROPERTY STRINGS asan ubsan)

if(NOT OLO_ENABLE_FUZZING)
    # Define the helpers as no-ops so callers don't have to gate every call.
    function(olo_apply_fuzz_sanitizer _target)
    endfunction()
    function(olo_apply_fuzzer_link _target)
    endfunction()
    return()
endif()

if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(STATUS "OloEngine fuzzing: OLO_ENABLE_FUZZING set but compiler is "
                   "'${CMAKE_CXX_COMPILER_ID}'. libFuzzer requires Clang. Skipping.")
    set(OLO_ENABLE_FUZZING OFF CACHE BOOL "" FORCE)
    function(olo_apply_fuzz_sanitizer _target)
    endfunction()
    function(olo_apply_fuzzer_link _target)
    endfunction()
    return()
endif()

if(NOT OLO_FUZZ_SANITIZER MATCHES "^(asan|ubsan)$")
    message(FATAL_ERROR "OloEngine fuzzing: OLO_FUZZ_SANITIZER must be 'asan' or "
        "'ubsan', got '${OLO_FUZZ_SANITIZER}'.")
endif()

message(STATUS "OloEngine fuzzing: enabled (Clang/libFuzzer + ${OLO_FUZZ_SANITIZER})")

# Force Tracy off in fuzz builds. Tracy's static-init does a lot of static-
# global registration / interning that interacts badly with ASan and UBSan
# instrumentation — empirically, turning it off moved UBSan from 5/7 to 3/7
# failures and fixed FuzzSpirvCross's ASan startup crash. Mirrors the
# existing TSan guard in cmake/Sanitizers.cmake. Setting the cache var here
# (before OloEngine/vendor's `option(TRACY_ENABLE …)` is evaluated) ensures
# the option() call leaves this value alone.
set(TRACY_ENABLE OFF CACHE BOOL "Disabled automatically because OLO_ENABLE_FUZZING=ON (Tracy's static-init globals conflict with ASan/UBSan instrumentation)." FORCE)

if(OLO_LIB_FUZZING_ENGINE)
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
        message(FATAL_ERROR "OLO_LIB_FUZZING_ENGINE is only supported on Linux")
    endif()
    if(NOT OLO_LIB_FUZZING_ENGINE STREQUAL "-fsanitize=fuzzer")
        cmake_path(ABSOLUTE_PATH OLO_LIB_FUZZING_ENGINE BASE_DIRECTORY "${CMAKE_SOURCE_DIR}"
            NORMALIZE OUTPUT_VARIABLE _olo_fuzz_engine_archive)
        if(NOT EXISTS "${_olo_fuzz_engine_archive}" OR IS_DIRECTORY "${_olo_fuzz_engine_archive}")
            message(FATAL_ERROR "libFuzzer archive not found: ${_olo_fuzz_engine_archive}")
        endif()
    endif()

    # Keep instrumentation on engine and harness targets. Configure probes and
    # build-time tools run without sanitizer runtimes or coverage callbacks.
    if(OLO_FUZZ_SANITIZER STREQUAL "asan")
        set(_olo_fuzz_flags -fsanitize=address -fsanitize-address-use-after-scope)
    else()
        set(_olo_fuzz_flags -fsanitize=undefined -fno-sanitize-recover=undefined)
    endif()
    function(olo_apply_fuzz_sanitizer _target)
        target_compile_options(${_target} PRIVATE
            ${_olo_fuzz_flags} -fsanitize=fuzzer-no-link -fno-omit-frame-pointer)
        target_link_options(${_target} INTERFACE ${_olo_fuzz_flags})
    endfunction()
    function(olo_apply_fuzzer_link _target)
        olo_apply_fuzz_sanitizer(${_target})
        target_link_options(${_target} PRIVATE ${_olo_fuzz_flags})
        if(OLO_LIB_FUZZING_ENGINE STREQUAL "-fsanitize=fuzzer")
            target_link_options(${_target} PRIVATE "${OLO_LIB_FUZZING_ENGINE}")
        else()
            target_link_options(${_target} PRIVATE -fsanitize=fuzzer-no-link)
            target_link_libraries(${_target} PRIVATE "${_olo_fuzz_engine_archive}")
        endif()
    endfunction()
    return()
endif()

# Force-disable MSVC STL container annotations across the whole build so each
# container's ABI marker (`annotate_string`, `annotate_vector`,
# `annotate_optional`, …) stays the same value in every TU regardless of
# whether `-fsanitize=address` was passed. Without this, linking a sanitised
# OloEngine into a non-sanitised OloEditor / olo_libfuzzer (or vice versa)
# fails with `/failifmismatch: mismatch detected for 'annotate_<container>'`.
#
# Use the umbrella `_DISABLE_STL_ANNOTATION` rather than the per-container
# `_DISABLE_STRING_ANNOTATION` / `_DISABLE_VECTOR_ANNOTATION` defines: the
# MSVC STL keeps *adding* new container annotations over time. Originally it
# annotated only `string` + `vector`; the VS 18 2026 toolset (MSVC 14.51,
# `--msvc-ver=1951`) added a third, `annotate_optional`, which the two
# per-container defines don't cover — so a build pinned to those two
# silently re-broke at link time (`annotate_optional` 1-vs-0 mismatch
# between ASan-instrumented OloEngine.lib and the non-instrumented
# olo_libfuzzer.lib). Disabling them one-by-one is whack-a-mole. The
# umbrella `_DISABLE_STL_ANNOTATION` (present in every supported toolset,
# back to 14.44) cascades to *all* current per-container disables and any
# future ones the STL adds — see
# `<VC>/Tools/MSVC/<ver>/include/__msvc_sanitizer_annotate_container.hpp`.
add_compile_definitions(_DISABLE_STL_ANNOTATION)

if(WIN32)
    # MSVC ASan runtime requires the release dynamic CRT (/MD). Mixing with
    # /MDd (debug CRT) causes `_ITERATOR_DEBUG_LEVEL` mismatches against the
    # shipped clang_rt.asan_dynamic-x86_64.lib, which is built /MD-only.
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")

    # ...so imported dependencies have to come from their RELEASE side too, or a
    # Debug fuzzing build links vcpkg's debug/ tree (gtest and friends) at
    # _ITERATOR_DEBUG_LEVEL 2 against these level-0 objects. Same reasoning and
    # same one-liner as cmake/Sanitizers.cmake (issue #1096) — duplicated rather
    # than shared because this block forces the CRT independently of
    # OLO_ENABLE_ASAN, so fuzzing-without-ASan would otherwise miss it. Whoever
    # forces the CRT owns the matching dependency mapping.
    set(CMAKE_MAP_IMPORTED_CONFIG_DEBUG "Release" "")

    # ASan is incompatible with /RTC1 and /ZI (Edit-and-Continue). Strip the
    # offenders out of the default Debug flags. Fuzzing.cmake is include()-d
    # (not added as a subdirectory) so we mutate the variables in the
    # top-level scope directly — no PARENT_SCOPE plumbing needed.
    foreach(_flag IN ITEMS CMAKE_CXX_FLAGS_DEBUG CMAKE_C_FLAGS_DEBUG)
        string(REPLACE "/RTC1" "" ${_flag} "${${_flag}}")
        string(REPLACE "/RTCs" "" ${_flag} "${${_flag}}")
        string(REPLACE "/RTCu" "" ${_flag} "${${_flag}}")
        string(REPLACE "/ZI"   "/Zi" ${_flag} "${${_flag}}")
    endforeach()
    add_link_options(/INCREMENTAL:NO)

    # Disable lld-link's Identical COMDAT Folding for fuzz builds. ASan's
    # global instrumentation emits a per-translation-unit descriptor in the
    # `__asan_globals` section listing each global's address and size. ICF
    # merges identical small globals across TUs (especially the size-1 `""`
    # empty-string literal that compiler-emitted format helpers / inline
    # template instantiations leave in many TUs). After ICF, the descriptors
    # from multiple TUs all point at the same surviving global, and ASan's
    # redzone bookkeeping ends up poisoning the global itself rather than
    # the padding around it — every 1-byte read of `""` triggers
    # `global-buffer-overflow` at startup before any test runs (observed in
    # FuzzAnimationBinary / FuzzMeshBinary / FuzzSceneYaml during the
    # restore on this branch). Cost of /OPT:NOICF is a slightly larger
    # binary; harmless for a fuzz-only build.
    add_link_options(/OPT:NOICF)

    # Locate the directory containing the ASan runtime libs. clang-cl
    # installations can use either of two layouts on Windows:
    #   - new per-target:  <prefix>/lib/clang/<ver>/lib/<triple>/
    #     (reported by `clang-cl -print-runtime-dir`, LLVM ≥ 16)
    #   - legacy per-arch: <prefix>/lib/clang/<ver>/lib/windows/
    #     (where LLVM's Windows installer / VS2022-bundled clang-cl puts
    #     them through at least LLVM 21)
    # find_path walks both candidates so we don't hardcode either.
    execute_process(
        COMMAND "${CMAKE_CXX_COMPILER}" -print-runtime-dir
        OUTPUT_VARIABLE _OLO_CLANG_RT_DIR_HINT
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    set(_OLO_CLANG_RT_LEGACY_HINT "${_OLO_CLANG_RT_DIR_HINT}/../windows")

    find_path(_OLO_CLANG_RT_DIR
        NAMES clang_rt.asan_dynamic-x86_64.lib
        HINTS "${_OLO_CLANG_RT_DIR_HINT}" "${_OLO_CLANG_RT_LEGACY_HINT}"
        NO_DEFAULT_PATH
    )
    if(NOT _OLO_CLANG_RT_DIR)
        message(FATAL_ERROR "OloEngine fuzzing: failed to locate "
            "clang_rt.asan_dynamic-x86_64.lib near `${_OLO_CLANG_RT_DIR_HINT}`. "
            "Install the Clang compiler-rt libraries (`compiler-rt` component "
            "in the LLVM installer / `Clang-cl runtime` in Visual Studio).")
    endif()
    if(NOT EXISTS "${_OLO_CLANG_RT_DIR}/clang_rt.asan_dynamic-x86_64.dll")
        message(FATAL_ERROR "OloEngine fuzzing: expected ASan runtime DLL at "
            "'${_OLO_CLANG_RT_DIR}/clang_rt.asan_dynamic-x86_64.dll' but it "
            "isn't there. Install the LLVM compiler-rt component.")
    endif()
    message(STATUS "OloEngine fuzzing: clang runtime dir = ${_OLO_CLANG_RT_DIR}")

    # CI's "Run fuzz smoke" step reads this file to learn the exact dir
    # CMake resolved, then prepends it to $env:PATH so the harnesses load
    # the matching ASan DLL at run time. Critical because GitHub runners
    # have multiple LLVMs on PATH whose `clang_rt.asan_dynamic-x86_64.dll`
    # files are name-collision-but-ABI-mismatched.
    file(WRITE "${CMAKE_BINARY_DIR}/olo_clang_rt_dir.txt"
         "${_OLO_CLANG_RT_DIR}\n")

    # --- Build libFuzzer from compiler-rt source ---
    # LLVM's stock `clang_rt.fuzzer-x86_64.lib` is built /MT; our build is
    # /MD (to match Vulkan SDK prebuilts) so the prebuilt lib trips
    # /failifmismatch: RuntimeLibrary. We compile the fuzzer sources
    # ourselves with our CRT settings to dodge that.
    #
    # Use file(DOWNLOAD) + file(ARCHIVE_EXTRACT) instead of FetchContent —
    # compiler-rt's own CMakeLists.txt has dependencies on LLVM helper
    # macros we don't have (e.g. extend_path from base-config-ix.cmake),
    # so FetchContent_MakeAvailable would try to add_subdirectory and
    # error immediately.
    # Normalise FETCHCONTENT_BASE_DIR — CI passes it with native Windows
    # backslashes (`D:\a\…`) and CMake later trips on the `\a` escape when
    # the path appears inside an `add_library(... ${src})` source list.
    file(TO_CMAKE_PATH "${FETCHCONTENT_BASE_DIR}" _OLO_FETCH_BASE)
    set(_OLO_FUZZER_DIR "${_OLO_FETCH_BASE}/compiler-rt-19.1.7.src")
    set(_OLO_FUZZER_TARBALL "${_OLO_FETCH_BASE}/compiler-rt-19.1.7.src.tar.xz")
    if(NOT EXISTS "${_OLO_FUZZER_DIR}/lib/fuzzer/FuzzerLoop.cpp")
        message(STATUS "OloEngine fuzzing: downloading compiler-rt 19.1.7 source")
        file(DOWNLOAD
            https://github.com/llvm/llvm-project/releases/download/llvmorg-19.1.7/compiler-rt-19.1.7.src.tar.xz
            "${_OLO_FUZZER_TARBALL}"
            EXPECTED_HASH SHA256=c12b6e764202c615c1a3af9a13d477846878757ae0e29e5f8979215a6958fffc
            SHOW_PROGRESS
        )
        file(ARCHIVE_EXTRACT
            INPUT "${_OLO_FUZZER_TARBALL}"
            DESTINATION "${FETCHCONTENT_BASE_DIR}"
        )
    endif()
    set(_OLO_FUZZER_SRC "${_OLO_FUZZER_DIR}/lib/fuzzer")

    # Windows-only source list (FuzzerIOPosix.cpp, FuzzerUtilLinux.cpp etc.
    # only compile on their respective platforms).
    set(_OLO_FUZZER_SOURCES
        ${_OLO_FUZZER_SRC}/FuzzerCrossOver.cpp
        ${_OLO_FUZZER_SRC}/FuzzerDataFlowTrace.cpp
        ${_OLO_FUZZER_SRC}/FuzzerDriver.cpp
        ${_OLO_FUZZER_SRC}/FuzzerExtFunctionsWindows.cpp
        ${_OLO_FUZZER_SRC}/FuzzerExtraCounters.cpp
        ${_OLO_FUZZER_SRC}/FuzzerExtraCountersWindows.cpp
        ${_OLO_FUZZER_SRC}/FuzzerFork.cpp
        ${_OLO_FUZZER_SRC}/FuzzerIO.cpp
        ${_OLO_FUZZER_SRC}/FuzzerIOWindows.cpp
        ${_OLO_FUZZER_SRC}/FuzzerLoop.cpp
        ${_OLO_FUZZER_SRC}/FuzzerMain.cpp
        ${_OLO_FUZZER_SRC}/FuzzerMerge.cpp
        ${_OLO_FUZZER_SRC}/FuzzerMutate.cpp
        ${_OLO_FUZZER_SRC}/FuzzerSHA1.cpp
        ${_OLO_FUZZER_SRC}/FuzzerTracePC.cpp
        ${_OLO_FUZZER_SRC}/FuzzerUtil.cpp
        ${_OLO_FUZZER_SRC}/FuzzerUtilWindows.cpp
    )

    add_library(olo_libfuzzer STATIC ${_OLO_FUZZER_SOURCES})
    target_include_directories(olo_libfuzzer PRIVATE ${_OLO_FUZZER_SRC})
    # libFuzzer's own code is C++17; the engine is C++23 but that doesn't
    # matter for this isolated static lib.
    target_compile_features(olo_libfuzzer PRIVATE cxx_std_17)
    # NEVER instrument libFuzzer with -fsanitize=fuzzer — that would
    # recursively coverage-trace the fuzzer itself. We also skip ASan/UBSan
    # on libFuzzer so its allocations don't get tracked (the fuzzer needs
    # to own the input buffer without ASan poisoning). libFuzzer detects
    # ASan at runtime via the `__asan_default_options` weak symbol, so no
    # compile-time defines are required here.
    set_target_properties(olo_libfuzzer PROPERTIES
        # Inherit the project's /MD CRT (set above) so the .obj files have
        # `MD_DynamicRelease` and match the rest of the link.
        MSVC_RUNTIME_LIBRARY "MultiThreadedDLL"
        FOLDER "Test/Fuzzing"
    )

    # --- Build minimal UBSan runtime from compiler-rt source ---
    # The stock `clang_rt.ubsan_standalone-x86_64.lib` is /MT and pulls in
    # `sanitizer_coverage_win_sections.cpp.obj`, which conflicts with our
    # libFuzzer setup. compiler-rt also ships a "minimal" UBSan runtime in
    # `lib/ubsan_minimal/` — a single self-contained file that defines all
    # the `__ubsan_handle_*_minimal[_abort]` ABI entry points and aborts on
    # the abort variants. We build that one ourselves with /MD.
    #
    # Pair it with `-fsanitize=undefined -fsanitize-minimal-runtime` on the
    # consumer's compile flags so clang emits calls to the `_minimal[_abort]`
    # entry points rather than the full standalone API. The `win_compat/`
    # include dir provides a `<unistd.h>` shim that maps `write` to MSVC's
    # `_write` (the source's only Windows-portability gap).
    set(_OLO_UBSAN_MIN_SRC "${_OLO_FUZZER_DIR}/lib/ubsan_minimal/ubsan_minimal_handlers.cpp")
    if(EXISTS "${_OLO_UBSAN_MIN_SRC}")
        add_library(olo_libubsan_minimal STATIC ${_OLO_UBSAN_MIN_SRC})
        target_include_directories(olo_libubsan_minimal PRIVATE
            "${_OLO_FUZZER_DIR}/lib"
            "${CMAKE_SOURCE_DIR}/OloEngine/tests/Fuzzing/win_compat"
        )
        target_compile_features(olo_libubsan_minimal PRIVATE cxx_std_17)
        set_target_properties(olo_libubsan_minimal PROPERTIES
            MSVC_RUNTIME_LIBRARY "MultiThreadedDLL"
            FOLDER "Test/Fuzzing"
        )
    endif()

    # Per-target sanitiser application. Linkage of the runtime libs uses
    # the plain `target_link_libraries(target ...)` signature (no PUBLIC /
    # PRIVATE keyword) because OloEngine's CMakeLists.txt uses plain calls
    # elsewhere, and CMake forbids mixing plain and keyword forms on the
    # same target. Plain-signature link libs propagate transitively to
    # consumers.
    #
    # Branches on `OLO_FUZZ_SANITIZER`: the per-build choice is ASan OR
    # UBSan, never both — see the header note on the
    # `sanitizer_coverage_win_sections.cpp.obj` duplicate-symbol issue.
    if(OLO_FUZZ_SANITIZER STREQUAL "asan")
        # `-mllvm -asan-stack=0` disables ASan's *stack-local* instrumentation
        # (the red-zones around stack variables). This is REQUIRED on the
        # Windows/clang-cl ASan path: ASan's stack instrumentation is
        # incompatible with MSVC C++ exception unwinding. When a C++ exception
        # whose object owns an STL container (e.g. yaml-cpp's `YAML::Exception`,
        # which derives from `std::runtime_error` and carries a `std::string`)
        # is thrown and then caught in an ASan-instrumented function, the
        # unwinder runs the catch/cleanup funclet, and under stack
        # instrumentation that funclet faults with an access-violation while
        # walking the parent frame — every malformed-YAML input that the
        # FuzzSceneYaml / FuzzInputActionYaml harnesses feed to the (correctly
        # `try`/`catch`-wrapped) deserializers crashes the process before
        # libFuzzer can continue. `int`-valued throws are unaffected; the
        # trigger is specifically the STL-bearing exception object. Reproduced
        # on a ~12-line standalone repro across LLVM 20.1.8 *and* 21.x, MSVC STL
        # 14.44 *and* 14.51, and both the static and dynamic ASan runtimes — so
        # it is a clang-cl/Windows-EH-funclet codegen limitation, not a version
        # quirk and not anything in OloEngine. We pay for green harnesses by
        # giving up *stack*-buffer-overflow detection only; heap-buffer-overflow,
        # heap-use-after-free, double-free and global-overflow detection (the
        # high-value checks for the heap-allocating deserializers we fuzz) all
        # remain active (verified). This is Windows-only — the Linux/macOS ASan
        # branch below keeps full stack instrumentation.
        function(olo_apply_fuzz_sanitizer _target)
            target_compile_options(${_target} PRIVATE
                -fsanitize=address -fno-omit-frame-pointer
                -mllvm -asan-stack=0
            )
            target_link_libraries(${_target}
                "${_OLO_CLANG_RT_DIR}/clang_rt.asan_dynamic-x86_64.lib"
            )
            # target_link_options has no plain form — must use a keyword.
            # INTERFACE so the flags only attach to consumers' link line, not
            # to OloEngine's archive step (static libs aren't linked, so
            # PRIVATE would do nothing useful; PUBLIC would duplicate at the
            # lib step).
            target_link_options(${_target} INTERFACE
                "/wholearchive:${_OLO_CLANG_RT_DIR}/clang_rt.asan_dynamic_runtime_thunk-x86_64.lib"
                "/INFERASANLIBS:NO"
            )
        endfunction()

        function(olo_apply_fuzzer_link _target)
            target_compile_options(${_target} PRIVATE
                -fsanitize=fuzzer,address -fno-omit-frame-pointer
                # Keep the harness TUs on the same `-asan-stack=0` footing as
                # OloEngine (see the note on olo_apply_fuzz_sanitizer above) so
                # an exception unwinding through a harness frame can't re-trip
                # the Windows-EH-funclet access-violation.
                -mllvm -asan-stack=0
            )
            target_link_libraries(${_target} PRIVATE olo_libfuzzer)
        endfunction()
    else() # ubsan
        # UBSan minimal runtime — we build `olo_libubsan_minimal` from source
        # (above) because stock `clang_rt.ubsan_standalone-x86_64.lib` is
        # /MT-built and trips /failifmismatch against our /MD build, AND it
        # bundles `sanitizer_coverage_win_sections.cpp.obj` which would
        # double-define section markers against our libFuzzer.
        #
        # IMPORTANT: clang refuses `-fsanitize=fuzzer` AND
        # `-fsanitize-minimal-runtime` on the same compile line ("invalid
        # argument '-fsanitize-minimal-runtime' not allowed with
        # '-fsanitize=fuzzer'"). So we split the scope:
        #   - OloEngine TUs get UBSan instrumentation + minimal-runtime →
        #     emit calls to `__ubsan_handle_*_minimal[_abort]`, provided by
        #     `olo_libubsan_minimal`.
        #   - Harness TUs get only `-fsanitize=fuzzer` (sancov coverage) —
        #     no UBSan, no minimal-runtime, no conflict. The deserialiser
        #     code we actually fuzz lives in OloEngine and IS UBSan-checked.
        # `-fno-sanitize-recover=undefined` makes every check fatal so
        # libFuzzer's signal handler catches the abort.
        function(olo_apply_fuzz_sanitizer _target)
            target_compile_options(${_target} PRIVATE
                -fsanitize=undefined -fsanitize-minimal-runtime
                -fno-sanitize-recover=undefined -fno-omit-frame-pointer
            )
            target_link_libraries(${_target} olo_libubsan_minimal)
        endfunction()

        function(olo_apply_fuzzer_link _target)
            target_compile_options(${_target} PRIVATE
                -fsanitize=fuzzer -fno-omit-frame-pointer
            )
            target_link_libraries(${_target} PRIVATE olo_libfuzzer)
            # olo_libubsan_minimal flows in via OloEngine's plain-signature
            # transitive linkage; harness .obj files have no __ubsan_*
            # refs of their own because we didn't pass `-fsanitize=undefined`
            # here.
        endfunction()
    endif()
else()
    # Linux/macOS: clang drives the link, so `-fsanitize=...` is honoured and
    # picks up the right libclang_rt.* automatically. No duplicate-symbol
    # mess (the Windows packaging bug doesn't apply), so OLO_FUZZ_SANITIZER
    # just selects which compile/link flag we pass.
    if(OLO_FUZZ_SANITIZER STREQUAL "asan")
        function(olo_apply_fuzz_sanitizer _target)
            target_compile_options(${_target} PRIVATE
                -fsanitize=address -fno-omit-frame-pointer
            )
            target_link_options(${_target} INTERFACE -fsanitize=address)
        endfunction()
        function(olo_apply_fuzzer_link _target)
            target_compile_options(${_target} PRIVATE
                -fsanitize=fuzzer,address -fno-omit-frame-pointer
            )
            target_link_options(${_target} PRIVATE -fsanitize=fuzzer,address)
        endfunction()
    else() # ubsan
        function(olo_apply_fuzz_sanitizer _target)
            target_compile_options(${_target} PRIVATE
                -fsanitize=undefined -fno-sanitize-recover=undefined
                -fno-omit-frame-pointer
            )
            target_link_options(${_target} INTERFACE -fsanitize=undefined)
        endfunction()
        function(olo_apply_fuzzer_link _target)
            target_compile_options(${_target} PRIVATE
                -fsanitize=fuzzer,undefined -fno-sanitize-recover=undefined
                -fno-omit-frame-pointer
            )
            target_link_options(${_target} PRIVATE -fsanitize=fuzzer,undefined)
        endfunction()
    endif()
endif()
