# Makes the first configure of a new worktree quick on a Windows development PC (issue #2212).
#
# It took 20 to 65 minutes on a busy PC, before a single file was compiled, for three reasons:
#
#   1. vcpkg runs its children at idle priority, so other programs starve them.
#      scripts/Set-ConfigurePriority.ps1 makes them run at this configure's priority.
#   2. Every worktree unpacked the same 4.7 GB of packages again, one after the other behind one
#      lock. scripts/Seed-VcpkgPackages.ps1 links them from another worktree, if vcpkg's own ABI
#      hashes say they are the same. Otherwise vcpkg installs them.
#   3. FetchContent runs a sub-build of some 25 processes for each fetched repository.
#      scripts/Seed-VendoredSources.ps1 clones them from another worktree at the pinned commit.
#
# None of it changes what a tree gets. Linux and CI (the CI environment variable) do none of it.
option(OLO_SEED_FROM_WORKTREES
    "Take a new worktree's vcpkg packages and fetched sources from another worktree that has the same ones" ON)

# Both kinds of seeding override cache variables for one configure only. Left in the cache,
# VCPKG_MANIFEST_INSTALL=OFF would make later configures ignore a changed vcpkg.json, and
# FETCHCONTENT_SOURCE_DIR_<NAME> a changed pin.
function(olo_forget_first_configure)
    if(OLO_VCPKG_INSTALL_SKIPPED)
        # Preserve an explicit -DVCPKG_MANIFEST_INSTALL=OFF passed on a retry after a failed
        # configure: CMake replaces the cache entry's HELPSTRING when -D sets it on the CLI.
        get_property(_vcpkg_help CACHE VCPKG_MANIFEST_INSTALL PROPERTY HELPSTRING)
        if(NOT _vcpkg_help STREQUAL "No help, variable specified on the command line.")
            set(VCPKG_MANIFEST_INSTALL ON CACHE BOOL "Install the dependencies listed in your manifest" FORCE)
        endif()
        unset(OLO_VCPKG_INSTALL_SKIPPED CACHE)
    endif()
    foreach(_name IN LISTS OLO_SEEDED_SOURCES)
        # Preserve an explicit -DFETCHCONTENT_SOURCE_DIR_<NAME>=... passed on a retry after a
        # failed configure: CMake replaces the cache entry's HELPSTRING when -D sets it on the CLI.
        get_property(_src_help CACHE FETCHCONTENT_SOURCE_DIR_${_name} PROPERTY HELPSTRING)
        if(_src_help STREQUAL "Seeded by OloEngine for one configure")
            unset(FETCHCONTENT_SOURCE_DIR_${_name} CACHE)
        endif()
    endforeach()
    unset(OLO_SEEDED_SOURCES CACHE)
endfunction()

# Call before project(), after VCPKG_MANIFEST_FEATURES is complete.
function(olo_prepare_vcpkg_packages)
    # Left over from a configure that stopped on an error.
    olo_forget_first_configure()

    if(NOT CMAKE_HOST_WIN32 OR NOT "$ENV{CI}" STREQUAL "" OR NOT CMAKE_TOOLCHAIN_FILE MATCHES "vcpkg\\.cmake$")
        return()
    endif()
    # Switched off by hand: vcpkg does not run at all.
    if(DEFINED VCPKG_MANIFEST_INSTALL AND NOT VCPKG_MANIFEST_INSTALL)
        return()
    endif()

    find_program(OLO_PWSH NAMES pwsh DOC "PowerShell 7, for the first-configure scripts")
    mark_as_advanced(OLO_PWSH)
    if(NOT OLO_PWSH)
        message(WARNING
            "PowerShell 7 (pwsh) is not on PATH, so vcpkg runs at idle priority and nothing is taken "
            "from other worktrees. That can take an hour on a busy PC. Install it with "
            "`winget install Microsoft.PowerShell`.")
        return()
    endif()

    execute_process(
        COMMAND "${OLO_PWSH}" -NoProfile -NonInteractive -ExecutionPolicy Bypass
            -File "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../scripts/Set-ConfigurePriority.ps1"
        RESULT_VARIABLE _result)
    if(NOT _result EQUAL 0)
        message(WARNING "Could not raise vcpkg's priority (${_result}); it runs at idle priority and can be very slow.")
    endif()

    set(_installed "${CMAKE_BINARY_DIR}/vcpkg_installed")
    if(NOT OLO_SEED_FROM_WORKTREES OR EXISTS "${_installed}/vcpkg/status")
        return()
    endif()
    # Set to force a cold build or to test one binary cache, so vcpkg has to do the install.
    if(NOT "$ENV{VCPKG_BINARY_SOURCES}" STREQUAL "")
        message(STATUS "vcpkg packages: not looking in other worktrees, because the environment sets VCPKG_BINARY_SOURCES")
        return()
    endif()
    # The check asks vcpkg with the preset's arguments. These would change the answer.
    foreach(_variable VCPKG_INSTALL_OPTIONS VCPKG_FEATURE_FLAGS VCPKG_MANIFEST_NO_DEFAULT_FEATURES)
        if(${_variable})
            message(STATUS "vcpkg packages: not looking in other worktrees, because ${_variable} is set")
            return()
        endif()
    endforeach()
    set(_effective_installed "${_installed}")
    if(DEFINED VCPKG_INSTALLED_DIR)
        set(_effective_installed "${VCPKG_INSTALLED_DIR}")
    elseif(DEFINED _VCPKG_INSTALLED_DIR)
        set(_effective_installed "${_VCPKG_INSTALLED_DIR}")
    endif()
    if("${VCPKG_TARGET_TRIPLET}" STREQUAL "" OR NOT _effective_installed STREQUAL _installed
       OR (DEFINED VCPKG_MANIFEST_DIR AND NOT VCPKG_MANIFEST_DIR STREQUAL CMAKE_SOURCE_DIR))
        message(STATUS "vcpkg packages: not looking in other worktrees, because this tree does not use a preset's triplet and directories")
        return()
    endif()

    cmake_path(GET CMAKE_TOOLCHAIN_FILE PARENT_PATH _vcpkg_root)
    cmake_path(SET _vcpkg_root NORMALIZE "${_vcpkg_root}/../..")
    execute_process(
        COMMAND "${OLO_PWSH}" -NoProfile -NonInteractive -ExecutionPolicy Bypass
            -File "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../scripts/Seed-VcpkgPackages.ps1"
            -InstalledDir "${_installed}"
            -VcpkgRoot "${_vcpkg_root}"
            -ManifestDir "${CMAKE_SOURCE_DIR}"
            -TargetTriplet "${VCPKG_TARGET_TRIPLET}"
            -HostTriplet "${VCPKG_HOST_TRIPLET}"
            -OverlayPorts "${VCPKG_OVERLAY_PORTS}"
            -OverlayTriplets "${VCPKG_OVERLAY_TRIPLETS}"
            -Features "${VCPKG_MANIFEST_FEATURES}"
        RESULT_VARIABLE _result)
    if(_result EQUAL 0)
        # Keep the cache ON before project() and shadow it with a normal variable for project().
        # vcpkg.cmake's CMAKE_DEPENDENT_OPTION copies the shadowed OFF into the cache during
        # project(), so keep OLO_VCPKG_INSTALL_SKIPPED cached until restored (or until a retry
        # recovers from a failure during/after project()).
        set(VCPKG_MANIFEST_INSTALL ON CACHE BOOL "Install the dependencies listed in your manifest")
        set(VCPKG_MANIFEST_INSTALL OFF PARENT_SCOPE)
        set(OLO_VCPKG_INSTALL_SKIPPED ON CACHE INTERNAL "This configure took its packages from another worktree")
        cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL olo_forget_first_configure)
        # vcpkg.cmake adds this only after an install.
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/vcpkg.json")
    elseif(NOT _result EQUAL 2)
        message(WARNING "Taking the vcpkg packages from another worktree failed (${_result}); vcpkg installs them.")
    endif()
endfunction()

# Call after FETCHCONTENT_BASE_DIR is set and before the first FetchContent or CPM declaration.
# The arguments are the CMake files that pin repositories.
function(olo_prepare_fetched_sources)
    # Restore VCPKG_MANIFEST_INSTALL once project() has finished so a failure later in configure
    # does not leave the cache disabled.
    if(OLO_VCPKG_INSTALL_SKIPPED)
        set(VCPKG_MANIFEST_INSTALL ON CACHE BOOL "Install the dependencies listed in your manifest" FORCE)
        unset(OLO_VCPKG_INSTALL_SKIPPED CACHE)
    endif()
    if(NOT CMAKE_HOST_WIN32 OR NOT "$ENV{CI}" STREQUAL "" OR NOT OLO_SEED_FROM_WORKTREES)
        return()
    endif()
    file(GLOB _sources LIST_DIRECTORIES TRUE "${FETCHCONTENT_BASE_DIR}/*-src")
    if(OLO_PWSH AND NOT _sources)
        execute_process(
            COMMAND "${OLO_PWSH}" -NoProfile -NonInteractive -ExecutionPolicy Bypass
                -File "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../scripts/Seed-VendoredSources.ps1"
                -BaseDir "${FETCHCONTENT_BASE_DIR}"
                -SourceDir "${CMAKE_SOURCE_DIR}"
                -PinFiles "${ARGN}"
            RESULT_VARIABLE _result)
        if(NOT _result EQUAL 0)
            message(WARNING "Taking the fetched sources from another worktree failed (${_result}); fetching them.")
        endif()
    endif()

    # Every configure: a source that was seeded and is still at the commit the CMake files pin needs
    # no sub-build. After a pin changes, FetchContent replaces the directory.
    set(_pins "")
    foreach(_file IN LISTS ARGN)
        file(READ "${_file}" _text)
        # Before 4.1, CMake rejects \1 when the group did not take part in the match.
        if(CMAKE_VERSION VERSION_LESS 4.1)
            string(REGEX REPLACE "#[^\n]*" "" _text "${_text}")
        else()
            string(REGEX REPLACE "(\"[^\"\\\\]*(\\\\.[^\"\\\\]*)*\")|#[^\n]*" "\\1" _text "${_text}")
        endif()
        string(APPEND _pins "${_text}\n")
    endforeach()
    string(TOLOWER "${_pins}" _pins_lower)
    include(FetchContent)
    # CPM reads CPM_<name>_SOURCE from the cache or a normal variable, with the name spelled as in
    # CPMAddPackage. The directories are in lower case.
    set(_local_checkouts "")
    get_cmake_property(_variables VARIABLES)
    foreach(_variable IN LISTS _variables)
        # Reading some of the others makes CMake warn about a policy, so look at the value second.
        if(_variable MATCHES "^CPM_(.+)_SOURCE$")
            string(TOLOWER "${CMAKE_MATCH_1}" _local_checkout)
            if(NOT "${${_variable}}" STREQUAL "")
                list(APPEND _local_checkouts "${_local_checkout}")
            endif()
        endif()
    endforeach()
    file(GLOB _markers "${FETCHCONTENT_BASE_DIR}/*-src/.git/olo-pin")
    set(_seeded "")
    foreach(_marker IN LISTS _markers)
        cmake_path(GET _marker PARENT_PATH _source)
        cmake_path(GET _source PARENT_PATH _source)
        cmake_path(GET _source FILENAME _name)
        string(REGEX REPLACE "-src$" "" _name "${_name}")
        string(TOLOWER "${_name}" _name_lower)
        string(TOUPPER "${_name}" _upper)
        # Someone who points FetchContent or CPM at a directory of their own keeps it.
        if(FETCHCONTENT_SOURCE_DIR_${_upper} OR _name_lower IN_LIST _local_checkouts)
            continue()
        endif()
        file(READ "${_marker}" _commit)
        string(STRIP "${_commit}" _commit)
        string(TOLOWER "${_commit}" _commit_lower)
        string(REGEX REPLACE "\\." "\\\\." _name_rx "${_name_lower}")
        string(REGEX MATCH "cpmaddpackage[ \t\r\n]*\\([ \t\r\n]*name[ \t\r\n]+${_name_rx}[ \t\r\n]+[^()\"]*(\"[^\"\\\\]*(\\\\.[^\"\\\\]*)*\"[^()\"]*)*\\)" _cpm_call "${_pins_lower}")
        if(_cpm_call AND _cpm_call MATCHES "(^|[ \t\r\n])git_tag[ \t\r\n]+${_commit_lower}([ \t\r\n)]|$)"
           AND NOT _cpm_call MATCHES "(^|[ \t\r\n])(patch_command|patches|source_dir|git_submodules)([ \t\r\n)]|$)")
            if(_cpm_call MATCHES "(^|[ \t\r\n])download_only[ \t\r\n]+(yes|on|true|1)([ \t\r\n)]|$)")
                # CPM downloads these with a direct FetchContent_Populate() call, which ignores
                # FETCHCONTENT_SOURCE_DIR_<NAME>. It makes none for content that is there already.
                FetchContent_SetPopulated(${_name} SOURCE_DIR "${_source}" BINARY_DIR "${FETCHCONTENT_BASE_DIR}/${_name}-build")
            else()
                set(FETCHCONTENT_SOURCE_DIR_${_upper} "${_source}" CACHE PATH "Seeded by OloEngine for one configure" FORCE)
                list(APPEND _seeded "${_upper}")
            endif()
            continue()
        endif()
        string(REGEX MATCH "fetchcontent_declare[ \t\r\n]*\\([ \t\r\n]*${_name_rx}[ \t\r\n]+[^()\"]*(\"[^\"\\\\]*(\\\\.[^\"\\\\]*)*\"[^()\"]*)*\\)" _fc_call "${_pins_lower}")
        if(_fc_call AND _fc_call MATCHES "(^|[ \t\r\n])git_tag[ \t\r\n]+${_commit_lower}([ \t\r\n)]|$)"
           AND NOT _fc_call MATCHES "(^|[ \t\r\n])(patch_command|patches|source_dir|git_submodules)([ \t\r\n)]|$)")
            set(FETCHCONTENT_SOURCE_DIR_${_upper} "${_source}" CACHE PATH "Seeded by OloEngine for one configure" FORCE)
            list(APPEND _seeded "${_upper}")
        endif()
    endforeach()
    if(_seeded)
        set(OLO_SEEDED_SOURCES "${_seeded}" CACHE INTERNAL "FETCHCONTENT_SOURCE_DIR_<NAME> set for this configure")
        cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL olo_forget_first_configure)
    endif()
endfunction()
