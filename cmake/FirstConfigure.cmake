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

# Both kinds of seeding set cache variables for one configure only. Left in the cache,
# VCPKG_MANIFEST_INSTALL=OFF would make later configures ignore a changed vcpkg.json, and
# FETCHCONTENT_SOURCE_DIR_<NAME> a changed pin.
function(olo_forget_first_configure)
    if(OLO_VCPKG_INSTALL_SKIPPED)
        set(VCPKG_MANIFEST_INSTALL ON CACHE BOOL "Install the dependencies listed in your manifest" FORCE)
        unset(OLO_VCPKG_INSTALL_SKIPPED CACHE)
    endif()
    foreach(_name IN LISTS OLO_SEEDED_SOURCES)
        unset(FETCHCONTENT_SOURCE_DIR_${_name} CACHE)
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
    # The check asks vcpkg with the preset's arguments. These would change the answer.
    foreach(_variable VCPKG_INSTALL_OPTIONS VCPKG_FEATURE_FLAGS VCPKG_MANIFEST_NO_DEFAULT_FEATURES)
        if(${_variable})
            message(STATUS "vcpkg packages: not looking in other worktrees, because ${_variable} is set")
            return()
        endif()
    endforeach()
    if("${VCPKG_TARGET_TRIPLET}" STREQUAL "" OR (DEFINED VCPKG_INSTALLED_DIR AND NOT VCPKG_INSTALLED_DIR STREQUAL _installed)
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
        set(VCPKG_MANIFEST_INSTALL OFF CACHE BOOL "Install the dependencies listed in your manifest" FORCE)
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
    if(NOT CMAKE_HOST_WIN32 OR NOT "$ENV{CI}" STREQUAL "")
        return()
    endif()
    file(GLOB _sources LIST_DIRECTORIES TRUE "${FETCHCONTENT_BASE_DIR}/*-src")
    if(OLO_SEED_FROM_WORKTREES AND OLO_PWSH AND NOT _sources)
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
        string(APPEND _pins "${_text}")
    endforeach()
    include(FetchContent)
    file(GLOB _markers "${FETCHCONTENT_BASE_DIR}/*-src/.git/olo-pin")
    set(_seeded "")
    foreach(_marker IN LISTS _markers)
        cmake_path(GET _marker PARENT_PATH _source)
        cmake_path(GET _source PARENT_PATH _source)
        cmake_path(GET _source FILENAME _name)
        string(REGEX REPLACE "-src$" "" _name "${_name}")
        string(TOUPPER "${_name}" _upper)
        file(READ "${_marker}" _commit)
        # Someone who points FetchContent at a directory of their own keeps it.
        if(NOT _pins MATCHES "GIT_TAG[ \t]+${_commit}" OR FETCHCONTENT_SOURCE_DIR_${_upper})
            continue()
        endif()
        if(_pins MATCHES "CPMAddPackage\\([^()]*GIT_TAG[ \t]+${_commit}[^()]*DOWNLOAD_ONLY YES")
            # CPM downloads these with a direct FetchContent_Populate() call, which ignores
            # FETCHCONTENT_SOURCE_DIR_<NAME>. It makes none for content that is there already.
            FetchContent_SetPopulated(${_name} SOURCE_DIR "${_source}" BINARY_DIR "${FETCHCONTENT_BASE_DIR}/${_name}-build")
        else()
            set(FETCHCONTENT_SOURCE_DIR_${_upper} "${_source}" CACHE PATH "" FORCE)
            list(APPEND _seeded "${_upper}")
        endif()
    endforeach()
    if(_seeded)
        set(OLO_SEEDED_SOURCES "${_seeded}" CACHE INTERNAL "FETCHCONTENT_SOURCE_DIR_<NAME> set for this configure")
        cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL olo_forget_first_configure)
    endif()
endfunction()
