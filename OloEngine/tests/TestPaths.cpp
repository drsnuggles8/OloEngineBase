#include "TestPaths.h"

// Set for this file alone, by OloEngine/tests/CMakeLists.txt and, for the shipped
// programs, by the root CMakeLists.txt.
#ifndef OLO_TEST_PATH_EDITOR_ROOT
#error "OLO_TEST_PATH_EDITOR_ROOT must be defined for TestPaths.cpp by OloEngine/tests/CMakeLists.txt"
#endif
#ifndef OLO_TEST_PATH_SELF_EXE
#error "OLO_TEST_PATH_SELF_EXE must be defined for TestPaths.cpp by OloEngine/tests/CMakeLists.txt"
#endif
#ifndef OLO_TEST_PATH_HEADERTOOL_EXE
#error "OLO_TEST_PATH_HEADERTOOL_EXE must be defined for TestPaths.cpp by OloEngine/tests/CMakeLists.txt"
#endif

// A program this configuration has no target for (the editor on Linux) has no path.
#ifndef OLO_TEST_PATH_OLOSERVER_EXE
#define OLO_TEST_PATH_OLOSERVER_EXE ""
#endif
#ifndef OLO_TEST_PATH_OLOEDITOR_EXE
#define OLO_TEST_PATH_OLOEDITOR_EXE ""
#endif
#ifndef OLO_TEST_PATH_OLORUNTIME_EXE
#define OLO_TEST_PATH_OLORUNTIME_EXE ""
#endif
#ifndef OLO_TEST_PATH_OLOCTL_EXE
#define OLO_TEST_PATH_OLOCTL_EXE ""
#endif

namespace OloEngine::Tests::Paths
{
    const char* EditorRoot()
    {
        return OLO_TEST_PATH_EDITOR_ROOT;
    }

    const char* TestBinary()
    {
        return OLO_TEST_PATH_SELF_EXE;
    }

    const char* HeaderTool()
    {
        return OLO_TEST_PATH_HEADERTOOL_EXE;
    }

    const char* ServerApp()
    {
        return OLO_TEST_PATH_OLOSERVER_EXE;
    }

    const char* EditorApp()
    {
        return OLO_TEST_PATH_OLOEDITOR_EXE;
    }

    const char* RuntimeApp()
    {
        return OLO_TEST_PATH_OLORUNTIME_EXE;
    }

    const char* ControlApp()
    {
        return OLO_TEST_PATH_OLOCTL_EXE;
    }
} // namespace OloEngine::Tests::Paths
