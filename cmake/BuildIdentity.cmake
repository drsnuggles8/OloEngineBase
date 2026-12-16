cmake_minimum_required(VERSION 3.27)

# Run in the source root. Never borrow the enclosing repository's identity
# for a source archive, or publish a usable revision if the dirty check failed.
set(hash "unknown")
set(describe "unknown")
set(dirty 0)
if(GIT_EXECUTABLE AND EXISTS ".git")
    execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse --short=10 HEAD
        OUTPUT_VARIABLE revision OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE revision_result ERROR_QUIET)
    execute_process(COMMAND "${GIT_EXECUTABLE}" describe --tags --always --dirty
        OUTPUT_VARIABLE label OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE label_result ERROR_QUIET)
    # A clean tag can itself end in "-dirty". Check tracked files separately.
    # Compare content even when a locked index retains stale file timestamps.
    execute_process(COMMAND "${GIT_EXECUTABLE}" diff --no-ext-diff --quiet HEAD --
        RESULT_VARIABLE diff_result OUTPUT_QUIET ERROR_QUIET)
    if(revision_result STREQUAL "0" AND revision MATCHES "^[0-9a-f]+$"
       AND diff_result MATCHES "^[01]$")
        set(hash "${revision}")
        set(dirty "${diff_result}")
        if(label_result STREQUAL "0" AND NOT label STREQUAL "")
            # Tags may contain quotes and other characters unsafe in C literals.
            string(REGEX REPLACE "[^a-zA-Z0-9._+/-]" "" describe "${label}")
            if(describe STREQUAL "")
                set(describe "${hash}")
            endif()
        endif()
    endif()
endif()

# file(CONFIGURE) writes only when the contents change.
file(CONFIGURE OUTPUT "${OUTPUT}" CONTENT [=[
#define OLO_BUILD_GIT_HASH "@hash@"
#define OLO_BUILD_GIT_DESCRIBE "@describe@"
#define OLO_BUILD_GIT_DIRTY @dirty@
]=] @ONLY)
