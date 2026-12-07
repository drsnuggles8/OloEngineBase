# Clang's -verify requires the unlocked diagnostic and rejects any unexpected
# diagnostics, including one on the matching locked access.
# Disable module scanning for this fixture. clang-scan-deps receives the compile flags
# and runs -verify without processing the fixture's expected-warning directive.
block()
    set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
    set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
    try_compile(thread_safety_verified
        SOURCES "${CMAKE_CURRENT_LIST_DIR}/CompileChecks/ThreadSafety.cpp"
        NO_CACHE
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CMAKE_FLAGS "-DINCLUDE_DIRECTORIES=${CMAKE_SOURCE_DIR}/OloEngine/src"
        COMPILE_DEFINITIONS -Wthread-safety -Wno-error=thread-safety-analysis -Xclang -verify
        LINK_LIBRARIES glm::glm spdlog::spdlog
        OUTPUT_VARIABLE thread_safety_output)
    if(NOT thread_safety_verified)
        message(FATAL_ERROR "Clang thread-safety compile check failed:\n${thread_safety_output}")
    endif()
    message(STATUS "Clang thread-safety compile check passed (locked access accepted, unlocked access diagnosed)")
endblock()
