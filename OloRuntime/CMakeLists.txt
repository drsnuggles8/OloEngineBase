project(OloRuntime
        VERSION 0.0.1
        LANGUAGES CXX)

add_subdirectory(src)

# Configure the OloRuntime target using our common properties
olo_configure_app(OloRuntime)

# Set up common include directories
olo_set_common_include_directories(OloRuntime)

target_link_libraries(OloRuntime
                    OloEngine
)

if(WIN32 AND OLO_GAME_PROJECT STREQUAL "KestrelProject")
    target_sources(OloRuntime PRIVATE
        "${CMAKE_SOURCE_DIR}/OloEditor/KestrelProject/Source/Kestrel/Playtest/PlaytestShell.cpp")
    target_compile_definitions(OloRuntime PRIVATE OLO_KESTREL_PLAYTEST=1)
endif()

# FOLDER is assigned at the root CMakeLists.txt to keep app folder grouping in one place.

# In Dist (distribution) builds, hide the console window — players should only
# see the game window.  We keep the standard main() entry point via /ENTRY.
if(WIN32 AND MSVC)
    target_link_options(OloRuntime PRIVATE
        $<$<CONFIG:Dist>:/SUBSYSTEM:WINDOWS>
        $<$<CONFIG:Dist>:/ENTRY:mainCRTStartup>
    )
endif()
