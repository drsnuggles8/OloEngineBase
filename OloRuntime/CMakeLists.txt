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

# In Dist (distribution) builds, hide the console window — players should only
# see the game window.  We keep the standard main() entry point via /ENTRY.
if(WIN32 AND MSVC)
    target_link_options(OloRuntime PRIVATE
        $<$<CONFIG:Dist>:/SUBSYSTEM:WINDOWS>
        $<$<CONFIG:Dist>:/ENTRY:mainCRTStartup>
    )
endif()
