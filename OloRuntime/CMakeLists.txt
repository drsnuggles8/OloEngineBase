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

# A game's front end (a launcher, a playtest shell) lives in its game module and
# reaches this app only through GameModuleRegistry::SetAppShell (issue #1983):
# nothing under OloRuntime/ names a game. The runtime-names-no-game pre-commit
# check (scripts/check_runtime_names_no_game.py) enforces it.

# FOLDER is assigned at the root CMakeLists.txt to keep app folder grouping in one place.

# A packaged game (Release and Dist, what GameBuildPipeline ships) is a Windows-subsystem
# program: no console window opens beside the game, where closing it would end the game and
# selecting text in it would freeze the log and then the game (#2163). The log goes to
# OloEngine.log; `--console` attaches a console at run time (OloEngine/Core/ProcessConsole.h).
# /ENTRY keeps the shared main() from EntryPoint.h. A Debug build keeps its console.
if(WIN32 AND MSVC)
    target_link_options(OloRuntime PRIVATE
        $<$<CONFIG:Release,Dist>:/SUBSYSTEM:WINDOWS>
        $<$<CONFIG:Release,Dist>:/ENTRY:mainCRTStartup>
    )
endif()
