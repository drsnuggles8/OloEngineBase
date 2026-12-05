# Fails the build when a project assembly does not compile the C# a native game module
# generates into its directory (issue #1731).
#
# Run by olo_add_csharp_assembly (cmake/CSharpAssembly.cmake) right before `dotnet build`
# of the assembly that owns the module's generated directory, so after codegen has
# written the files and for the configuration actually being built. It asks MSBuild for
# the evaluated Compile items (`dotnet msbuild -getItem:Compile`), so conditions,
# wildcards and ;-lists mean exactly what they mean to the build that follows: a
# .csproj that sits above the directory can still leave the files out (a Compile
# Remove, default items off with an Include that does not reach them), and a script
# using a generated class would then fail to compile far from the cause.
#
#   cmake -DOLO_DOTNET=<dotnet> -DOLO_CSPROJ=<project> -DOLO_GENERATED_DIR=<dir>
#         -DOLO_CONFIG=<configuration> -P CheckGameModuleCompileItems.cmake

cmake_minimum_required(VERSION 3.25)
cmake_policy(VERSION 3.25...4.2)

foreach(_required IN ITEMS OLO_DOTNET OLO_CSPROJ OLO_GENERATED_DIR OLO_CONFIG)
    if(NOT DEFINED ${_required} OR "${${_required}}" STREQUAL "")
        message(FATAL_ERROR "CheckGameModuleCompileItems.cmake: ${_required} is not set")
    endif()
endforeach()

set(_generated_files "")
foreach(_name IN ITEMS Components.Generated.cs InternalCalls.Generated.cs)
    if(NOT EXISTS "${OLO_GENERATED_DIR}/${_name}")
        message(FATAL_ERROR
            "${OLO_GENERATED_DIR}/${_name} does not exist. The game module's codegen runs before this "
            "assembly and writes it; build <Module>-GenerateBindings and look at its output.")
    endif()
    file(REAL_PATH "${OLO_GENERATED_DIR}/${_name}" _real)
    list(APPEND _generated_files "${_real}")
endforeach()

execute_process(
    COMMAND "${OLO_DOTNET}" msbuild "${OLO_CSPROJ}" -getItem:Compile -nologo "-property:Configuration=${OLO_CONFIG}"
    RESULT_VARIABLE _result
    OUTPUT_VARIABLE _json
    ERROR_VARIABLE _error)
if(NOT _result EQUAL 0)
    message(FATAL_ERROR
        "Could not evaluate the Compile items of ${OLO_CSPROJ} (${OLO_CONFIG}) with "
        "`${OLO_DOTNET} msbuild -getItem:Compile`:\n${_json}${_error}")
endif()

string(JSON _count ERROR_VARIABLE _json_error LENGTH "${_json}" Items Compile)
if(_json_error)
    set(_count 0)
endif()
set(_compiled "")
if(_count GREATER 0)
    math(EXPR _last "${_count} - 1")
    foreach(_i RANGE ${_last})
        string(JSON _path GET "${_json}" Items Compile ${_i} FullPath)
        file(TO_CMAKE_PATH "${_path}" _path)
        file(REAL_PATH "${_path}" _path)
        list(APPEND _compiled "${_path}")
    endforeach()
endif()

foreach(_file IN LISTS _generated_files)
    if(NOT _file IN_LIST _compiled)
        message(FATAL_ERROR
            "${OLO_CSPROJ} does not compile ${_file} in its ${OLO_CONFIG} configuration (MSBuild's evaluated "
            "Compile items leave it out). It is a file the native game module generates; scripts could not use "
            "the module's components. Make the project's Compile items include it.")
    endif()
endforeach()
