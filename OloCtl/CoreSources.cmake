# The transport-free oloctl core, listed ONCE.
#
# Two targets compile these: the `oloctl` executable, and OloEngine-Tests — which
# pulls them in by path so the tests can drive the REAL RunCli against a bare
# AutomationRegistry, the same way it pulls in the editor's MCP dispatch core.
#
# Included by both rather than duplicated, because the failure mode of a
# duplicated list is silent: a new core source added to only one of them still
# builds, and the half that lacks it just stops covering whatever moved into it.
#
# CMAKE_CURRENT_LIST_DIR (not CMAKE_CURRENT_SOURCE_DIR) so the paths resolve
# against THIS file's directory no matter which directory includes it.
#
# McpHttpCommandSource.cpp is deliberately absent: it needs a socket and belongs to
# the executable alone.
set(OLOCTL_CORE_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/src/OloCtl/ArgumentBinder.cpp
    ${CMAKE_CURRENT_LIST_DIR}/src/OloCtl/CliRunner.cpp
    ${CMAKE_CURRENT_LIST_DIR}/src/OloCtl/CommandCatalogue.cpp
    ${CMAKE_CURRENT_LIST_DIR}/src/OloCtl/CommandTree.cpp
    ${CMAKE_CURRENT_LIST_DIR}/src/OloCtl/EditorDiscovery.cpp
    ${CMAKE_CURRENT_LIST_DIR}/src/OloCtl/EventsFollow.cpp
    ${CMAKE_CURRENT_LIST_DIR}/src/OloCtl/HelpText.cpp
    ${CMAKE_CURRENT_LIST_DIR}/src/OloCtl/RelaySession.cpp
    ${CMAKE_CURRENT_LIST_DIR}/src/OloCtl/RelayStdio.cpp
)

# The relay's HTTP half (#2160). Apart from the core because it includes httplib,
# but compiled into OloEngine-Tests too: the restart test runs the relay against a
# real McpServer, and a fake there would hide exactly the statuses and connection
# failures the relay decides on.
set(OLOCTL_RELAY_HTTP_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/src/OloCtl/HttpEditorTransport.cpp
)

set(OLOCTL_INCLUDE_DIR ${CMAKE_CURRENT_LIST_DIR}/src)
