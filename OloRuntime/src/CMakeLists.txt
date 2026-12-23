if(WIN32)
    add_executable(OloRuntime
        OloRuntimeApp.cpp
        "${CMAKE_CURRENT_SOURCE_DIR}/../Resources/OloRuntime.rc"
        "${CMAKE_CURRENT_SOURCE_DIR}/../Resources/OloRuntime.manifest"
    )
else()
    add_executable(OloRuntime
        OloRuntimeApp.cpp
    )
endif()

# Deploy the FFmpeg runtime libs next to the exe (no-op when OLO_VIDEO_FFMPEG=OFF).
# Must live in the same directory scope as add_executable — see the note on
# olo_copy_ffmpeg_runtime in cmake/CommonProperties.cmake.
olo_copy_ffmpeg_runtime(OloRuntime)

# Stage steam_api64.dll next to the exe (#644). No-op unless OLO_WITH_STEAM is on with the real
# SDK. A packaged game needs this beside the binary or the process fails to start.
olo_copy_steam_runtime(OloRuntime)
olo_copy_aftermath_runtime(OloRuntime)

if(MSVC)
    # The package stages runtime-adjacent DLLs. shaderc must follow the actual
    # import library selected by OloEngine, including the Debug fallback.
    get_target_property(shaderc_runtime OloEngine OLO_SHADERC_RUNTIME_DLL)
    add_custom_command(TARGET OloRuntime POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${shaderc_runtime}" "$<TARGET_FILE_DIR:OloRuntime>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/../Resources/ShaderCompilerNotices.txt"
            "$<TARGET_FILE_DIR:OloRuntime>/$<PATH:GET_FILENAME,${shaderc_runtime}>.LICENSE.txt"
        VERBATIM)
endif()

if(MSVC AND OLO_GAME_PROJECT)
    # A game project's package (scripts/steam) ships the VC++ runtime beside the
    # exe; GameBuildPipeline collects these redistributable DLLs with the other imports.
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP TRUE)
    include(InstallRequiredSystemLibraries)
    foreach(runtime_library IN LISTS CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS)
        add_custom_command(TARGET OloRuntime POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${runtime_library}" "$<TARGET_FILE_DIR:OloRuntime>"
            VERBATIM)
    endforeach()
endif()

