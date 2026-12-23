# Gets a Windows development tree's vcpkg packages quickly (issue #2212).
#
# Two things made a first configure take 20 to 65 minutes on a busy PC: vcpkg runs its children
# at idle priority, and every worktree unpacked the same 4.7 GB again, one after the other behind
# one lock. So before project() starts vcpkg:
#
#   1. scripts/Set-ConfigurePriority.ps1 makes vcpkg's children run at this configure's priority.
#   2. When this tree has no packages yet, scripts/Seed-VcpkgPackages.ps1 links them from another
#      worktree, if vcpkg's own ABI hashes say they are the same. Otherwise vcpkg installs them.
#
# Neither changes which packages a tree gets. Linux and CI (the CI environment variable) do
# neither.
option(OLO_SEED_VCPKG_PACKAGES
    "Take the vcpkg packages of a new build tree from another worktree when vcpkg's ABI hashes match" ON)

# Seeding turns VCPKG_MANIFEST_INSTALL off for one configure. vcpkg.cmake writes the value back to
# the cache, where OFF would make every later configure ignore a changed vcpkg.json.
function(olo_restore_vcpkg_install)
    if(OLO_VCPKG_INSTALL_SKIPPED)
        set(VCPKG_MANIFEST_INSTALL ON CACHE BOOL "Install the dependencies listed in your manifest" FORCE)
        unset(OLO_VCPKG_INSTALL_SKIPPED CACHE)
    endif()
endfunction()

# Call before project(), after VCPKG_MANIFEST_FEATURES is complete.
function(olo_prepare_vcpkg_packages)
    # Left over from a configure that stopped on an error.
    olo_restore_vcpkg_install()

    if(NOT CMAKE_HOST_WIN32 OR NOT "$ENV{CI}" STREQUAL "" OR NOT CMAKE_TOOLCHAIN_FILE MATCHES "vcpkg\\.cmake$")
        return()
    endif()
    # Switched off by hand: vcpkg does not run at all.
    if(DEFINED VCPKG_MANIFEST_INSTALL AND NOT VCPKG_MANIFEST_INSTALL)
        return()
    endif()

    find_program(OLO_PWSH NAMES pwsh DOC "PowerShell 7, for the vcpkg package scripts")
    mark_as_advanced(OLO_PWSH)
    if(NOT OLO_PWSH)
        message(WARNING
            "PowerShell 7 (pwsh) is not on PATH, so vcpkg runs at idle priority and installs every "
            "package itself. That can take an hour on a busy PC. Install it with "
            "`winget install Microsoft.PowerShell`.")
        return()
    endif()
    set(_script_dir "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../scripts")
    set(_pwsh "${OLO_PWSH}" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File)

    execute_process(COMMAND ${_pwsh} "${_script_dir}/Set-ConfigurePriority.ps1" RESULT_VARIABLE _result)
    if(NOT _result EQUAL 0)
        message(WARNING "Could not raise vcpkg's priority (${_result}); it runs at idle priority and can be very slow.")
    endif()

    set(_installed "${CMAKE_BINARY_DIR}/vcpkg_installed")
    if(NOT OLO_SEED_VCPKG_PACKAGES OR EXISTS "${_installed}/vcpkg/status")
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
        COMMAND ${_pwsh} "${_script_dir}/Seed-VcpkgPackages.ps1"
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
        cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL olo_restore_vcpkg_install)
        # vcpkg.cmake adds this only after an install.
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/vcpkg.json")
    elseif(NOT _result EQUAL 2)
        message(WARNING "Taking the vcpkg packages from another worktree failed (${_result}); vcpkg installs them.")
    endif()
endfunction()
