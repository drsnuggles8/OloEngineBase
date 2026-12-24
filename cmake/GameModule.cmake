# Native game modules (issue #1731, ADR 0027 §4).
#
# A project under OloEditor/ may own a C++ target: `OloEditor/<Project>/Source/CMakeLists.txt`.
# Configuring with -DOLO_GAME_PROJECT=<Project> builds that directory as a static library, the
# project's GAME MODULE, and links it into OloEditor, OloRuntime and OloServer. Without the
# option nothing here runs and the apps are built exactly as before.
#
# The module's CMakeLists.txt is one call:
#
#   olo_add_game_module(Kestrel
#       NAMESPACE Kestrel
#       SOURCES Kestrel/KestrelModule.cpp ...
#       TEST_MAIN Tests/KestrelTestMain.cpp
#       TEST_SOURCES Tests/KestrelProbeSceneTest.cpp ...)
#
# TEST_MAIN alone is compiled with OLO_TEST_EDITOR_ROOT and OLO_GAME_PROJECT_DIR, and hands those
# paths to the other tests through functions.
#
# which creates
#
#   <Name>-GenerateBindings   OloHeaderTool in module mode over the module's headers. It writes
#                             the module's OWN generated files and nothing else: no game type ever
#                             reaches OloEngine's generated sources or OloEngine-ScriptCore.
#   <Name>-GameModule         the static library, linking OloEngine PUBLIC.
#   <Name>-Tests              a GoogleTest executable (only with BUILD_TESTS and TEST_MAIN).
#                             OloEngine-Tests never depends on it or on the module.
#
# What belongs in a module and what belongs in OloEngine/: docs/guides/native-game-module.md.

# The one module of this build tree. Set by olo_add_game_module, read by the root CMakeLists.txt
# to link the apps.
define_property(GLOBAL PROPERTY OLO_GAME_MODULE_TARGET
    BRIEF_DOCS "The static library target of the configured native game module"
    FULL_DOCS "Set by olo_add_game_module(); empty when OLO_GAME_PROJECT is not set.")

# Validates OLO_GAME_PROJECT and adds the project's Source/ directory. Called once from the
# root CMakeLists.txt, after the OloEngine target exists and before the apps link.
function(olo_add_game_project project)
    if(project MATCHES "[/\\\\]" OR project STREQUAL "." OR project STREQUAL "..")
        message(FATAL_ERROR
            "OLO_GAME_PROJECT='${project}' must be the NAME of a project directory under OloEditor/ "
            "(for example KestrelProject), not a path.")
    endif()
    set(_source_dir "${CMAKE_SOURCE_DIR}/OloEditor/${project}/Source")
    if(NOT EXISTS "${_source_dir}/CMakeLists.txt")
        message(FATAL_ERROR
            "OLO_GAME_PROJECT='${project}', but ${_source_dir}/CMakeLists.txt does not exist. A project "
            "with a native game module has a Source/ directory whose CMakeLists.txt calls "
            "olo_add_game_module(). Unset OLO_GAME_PROJECT to build without a game module.")
    endif()

    add_subdirectory("${_source_dir}" "${CMAKE_BINARY_DIR}/GameModule/${project}")

    get_property(_module GLOBAL PROPERTY OLO_GAME_MODULE_TARGET)
    if(NOT _module)
        message(FATAL_ERROR
            "${_source_dir}/CMakeLists.txt did not call olo_add_game_module(), so OLO_GAME_PROJECT="
            "'${project}' produced no game module to link.")
    endif()
    message(STATUS "Native game module: ${_module} (OLO_GAME_PROJECT=${project})")
endfunction()

# See the header comment. Must be called from the module's own Source/CMakeLists.txt: every path
# below is relative to that directory, which is also the module's header scan root and its include
# root (so a component in Source/Kestrel/Probe/Foo.h is included as "Kestrel/Probe/Foo.h").
function(olo_add_game_module name)
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "NAMESPACE;SCRIPT_GENERATED_DIR;TEST_MAIN" "SOURCES;TEST_SOURCES")
    if(arg_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "olo_add_game_module(${name}): unknown arguments: ${arg_UNPARSED_ARGUMENTS}")
    endif()
    if(NOT name MATCHES "^[A-Za-z][A-Za-z0-9_-]*$")
        message(FATAL_ERROR
            "olo_add_game_module(${name}): the module name is what a project file asks for in "
            "`GameModule:`; it must start with a letter and use only letters, digits, '_' and '-'.")
    endif()
    if(NOT arg_SOURCES)
        message(FATAL_ERROR "olo_add_game_module(${name}): SOURCES is required")
    endif()
    if(BUILD_TESTS AND arg_TEST_SOURCES AND NOT arg_TEST_MAIN)
        message(FATAL_ERROR
            "olo_add_game_module(${name}): TEST_SOURCES needs TEST_MAIN, the file with main() and the "
            "tests' path functions")
    endif()
    if(NOT arg_NAMESPACE)
        if(NOT name MATCHES "^[A-Za-z_][A-Za-z0-9_]*$")
            message(FATAL_ERROR
                "olo_add_game_module(${name}): the module name is not a C++ identifier, so it cannot be the "
                "namespace of the module's components too; pass NAMESPACE <identifier>.")
        endif()
        set(arg_NAMESPACE "${name}")
    elseif(NOT arg_NAMESPACE MATCHES "^[A-Za-z_][A-Za-z0-9_]*$")
        message(FATAL_ERROR
            "olo_add_game_module(${name}): NAMESPACE '${arg_NAMESPACE}' is not a single C++ identifier.")
    endif()
    get_property(_existing GLOBAL PROPERTY OLO_GAME_MODULE_TARGET)
    if(_existing)
        message(FATAL_ERROR
            "olo_add_game_module(${name}): this build tree already has the game module '${_existing}'. "
            "A binary links one game module.")
    endif()

    set(_source_dir "${CMAKE_CURRENT_SOURCE_DIR}")
    set(_cpp_out "${_source_dir}/Generated")
    if(arg_SCRIPT_GENERATED_DIR)
        cmake_path(ABSOLUTE_PATH arg_SCRIPT_GENERATED_DIR BASE_DIRECTORY "${_source_dir}" NORMALIZE
                   OUTPUT_VARIABLE _cs_out)
    else()
        # The project's C# assembly compiles Assets/Scripts/Source/**/*.cs, so the generated
        # classes join it with no csproj edit.
        cmake_path(SET _cs_out NORMALIZE "${_source_dir}/../Assets/Scripts/Source/Generated")
    endif()
    set(_generated_cpp "${_cpp_out}/GameModuleComponents.Generated.cpp")

    # ── Codegen ──────────────────────────────────────────────────────────────────────────────
    # The same shape as the engine's GenerateBindings rule (tools/OloHeaderTool/CMakeLists.txt,
    # which explains every choice): the declared OUTPUT is a stamp, because the generated files
    # are tracked in git and only rewritten when their content changes; edits to a scanned
    # header arrive through the depfile; and an added or deleted header arrives through a
    # manifest of the header set, because a depfile cannot name a file that did not exist.
    set(_stamp   "${CMAKE_CURRENT_BINARY_DIR}/${name}-GenerateBindings.stamp")
    set(_depfile "${CMAKE_CURRENT_BINARY_DIR}/${name}-GenerateBindings.d")

    file(GLOB_RECURSE _module_headers CONFIGURE_DEPENDS "${_source_dir}/*.h" "${_source_dir}/*.hpp")
    list(SORT _module_headers)
    set(_manifest "${CMAKE_CURRENT_BINARY_DIR}/${name}-GenerateBindingsInputs.manifest")
    string(REPLACE ";" "\n" _manifest_body "${_module_headers}")
    file(WRITE "${_manifest}.in" "${_manifest_body}\n")
    configure_file("${_manifest}.in" "${_manifest}" COPYONLY)

    # A path with '#' or '$' cannot survive CMake's depfile transform; track those directly.
    set(_unrepresentable "")
    foreach(_header IN LISTS _module_headers)
        if(_header MATCHES "[#$]")
            list(APPEND _unrepresentable "${_header}")
        endif()
    endforeach()

    # The engine's own header-set manifest: module output depends on engine types (an enum a
    # game component uses), so an added or removed engine header re-runs this rule too.
    get_target_property(_engine_manifest GenerateBindings OLO_INPUT_MANIFEST)
    if(NOT _engine_manifest)
        message(FATAL_ERROR
            "olo_add_game_module(${name}): the GenerateBindings target has no OLO_INPUT_MANIFEST "
            "property (tools/OloHeaderTool/CMakeLists.txt sets it).")
    endif()
    # Engine headers whose path the depfile cannot carry ('#' or '$'), tracked directly.
    get_target_property(_engine_unrepresentable GenerateBindings OLO_DEPFILE_UNREPRESENTABLE)
    if(NOT _engine_unrepresentable)
        set(_engine_unrepresentable "")
    endif()
    # The engine scan root those two describe: the module rule must read the same tree, or a
    # header added under the tree it actually reads would change neither input.
    get_target_property(_engine_scan GenerateBindings OLO_SCAN_DIR)
    if(NOT _engine_scan)
        message(FATAL_ERROR
            "olo_add_game_module(${name}): the GenerateBindings target has no OLO_SCAN_DIR property "
            "(tools/OloHeaderTool/CMakeLists.txt sets it).")
    endif()

    add_custom_command(
        OUTPUT "${_stamp}"
        COMMAND OloHeaderTool
                --module "${name}"
                --namespace "${arg_NAMESPACE}"
                --engine-scan "${_engine_scan}"
                --module-scan "${_source_dir}"
                --cpp-out "${_cpp_out}"
                --cs-out "${_cs_out}"
                --depfile "${_depfile}" --stamp "${_stamp}"
        DEPENDS OloHeaderTool "${_manifest}" "${_engine_manifest}" ${_unrepresentable} ${_engine_unrepresentable}
        DEPFILE "${_depfile}"
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        COMMENT "Running OloHeaderTool (module mode) for the '${name}' game module..."
        VERBATIM
    )
    add_custom_target(${name}-GenerateBindings DEPENDS "${_stamp}")
    set_target_properties(${name}-GenerateBindings PROPERTIES FOLDER "Game" OLO_STAMP "${_stamp}")

    # The generated translation unit is tracked, so it normally exists. On the very first
    # configure of a new module it does not; give the build graph a file to depend on. The
    # library depends on the codegen target, so the tool replaces this before it is compiled.
    if(NOT EXISTS "${_generated_cpp}")
        file(WRITE "${_generated_cpp}"
            "// Placeholder written at configure time; OloHeaderTool (module mode) replaces it on the first build.\n")
    endif()
    # The generated translation unit is rewritten by the codegen rule, which does not declare
    # it (a tracked file must not be a cleanable output; see tools/OloHeaderTool/CMakeLists.txt).
    # Without a file-level edge, Ninja decides at the start of a build that its object is up to
    # date and does not look again after codegen rewrote it: a newly added component would be
    # missing from the native library until the next build, while its C# is already there. The
    # stamp, which the rule refreshes every time it runs, is that edge.
    set_source_files_properties("${_generated_cpp}" PROPERTIES OBJECT_DEPENDS "${_stamp}")

    # ── The module library ───────────────────────────────────────────────────────────────────
    add_library(${name}-GameModule STATIC ${arg_SOURCES} "${_generated_cpp}")
    add_dependencies(${name}-GameModule ${name}-GenerateBindings)
    olo_set_compiler_options(${name}-GameModule)
    olo_set_common_definitions(${name}-GameModule)
    olo_enable_lto(${name}-GameModule)
    olo_set_common_include_directories(${name}-GameModule)
    target_include_directories(${name}-GameModule PUBLIC "${_source_dir}")
    target_link_libraries(${name}-GameModule PUBLIC OloEngine)
    # INTERFACE, deliberately not PUBLIC: this is how an app's entry translation unit learns it
    # was linked with a module and under which name (GameModuleLink.h). The module's own code
    # never needs it; the name a project file asks for is decided here, in CMake, and nowhere
    # in C++.
    target_compile_definitions(${name}-GameModule INTERFACE "OLO_GAME_MODULE_NAME=\"${name}\"")
    set_target_properties(${name}-GameModule PROPERTIES FOLDER "Game")
    set_property(GLOBAL PROPERTY OLO_GAME_MODULE_TARGET "${name}-GameModule")

    # The project's C# assembly compiles the generated classes, so it must build after codegen.
    # Its target is created later (olo_add_project_assemblies, cmake/CSharpAssembly.cmake), which
    # reads these and adds both the ordering edge and a file-level dependency on the stamp: the
    # generated .cs are not declared outputs, so only the stamp tells the C# rule to re-run in
    # the same build (see OLO_STAMP in tools/OloHeaderTool/CMakeLists.txt).
    set_property(GLOBAL PROPERTY OLO_GAME_MODULE_CODEGEN_TARGET "${name}-GenerateBindings")
    set_property(GLOBAL PROPERTY OLO_GAME_MODULE_CODEGEN_STAMP "${_stamp}")
    set_property(GLOBAL PROPERTY OLO_GAME_MODULE_SCRIPT_GENERATED_DIR "${_cs_out}")

    # ── The module's tests ───────────────────────────────────────────────────────────────────
    if(BUILD_TESTS AND arg_TEST_MAIN)
        find_package(GTest CONFIG REQUIRED)
        add_executable(${name}-Tests "${arg_TEST_MAIN}" ${arg_TEST_SOURCES}
            # A crash writes a dump and never opens a window (every test executable has this).
            "${CMAKE_SOURCE_DIR}/OloEngine/tests/CrashDialogGuard.cpp"
            "${CMAKE_SOURCE_DIR}/OloEngine/tests/CrashDialogGuardTest.cpp")
        olo_set_compiler_options(${name}-Tests)
        olo_set_common_definitions(${name}-Tests)
        olo_set_common_include_directories(${name}-Tests)
        target_link_libraries(${name}-Tests PRIVATE ${name}-GameModule GTest::gtest)
        target_compile_definitions(${name}-Tests PRIVATE _CRT_SECURE_NO_WARNINGS)
        # Where the editor's asset root and the repository are, so a test never depends on the
        # working directory it was started from (ADR 0003). For TEST_MAIN alone: on the target they
        # would cost every test object its direct compiler-cache hit from another worktree (#1574).
        set_property(SOURCE "${arg_TEST_MAIN}" APPEND PROPERTY COMPILE_DEFINITIONS
            "OLO_TEST_EDITOR_ROOT=\"${CMAKE_SOURCE_DIR}/OloEditor\""
            "OLO_GAME_PROJECT_DIR=\"${CMAKE_SOURCE_DIR}/OloEditor/${OLO_GAME_PROJECT}\"")
        if(MSVC)
            target_link_options(${name}-Tests PRIVATE $<$<CONFIG:Release>:/DEBUG>)
        endif()
        # The engine's runtime DLLs are static imports of anything that links OloEngine, so
        # without them next to the executable the process dies in the loader.
        olo_copy_ffmpeg_runtime(${name}-Tests)
        olo_copy_steam_runtime(${name}-Tests)
        olo_copy_aftermath_runtime(${name}-Tests)
        set_target_properties(${name}-Tests PROPERTIES FOLDER "Game")

        # A test that loads the project's C# assembly needs it built first; the edge is added
        # where that assembly's target is created (olo_add_project_assemblies).
        set_property(GLOBAL PROPERTY OLO_GAME_MODULE_TESTS_TARGET "${name}-Tests")

        include(GoogleTest)
        gtest_discover_tests(${name}-Tests
            WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/OloEditor"
            DISCOVERY_TIMEOUT 120
            DISCOVERY_MODE PRE_TEST)
    endif()
endfunction()
