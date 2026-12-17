// Deterministic sample publications for the management-screen fixture.
#include "OloEnginePCH.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Scene.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Core/Application.h"
#include <GLFW/glfw3.h>
#include "OloEngine/Renderer/Debug/GPUPassTimerPool.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/UI/UIDataLayer.h"

#include <cmath>
#include <fstream>

namespace UIData
{
    // One writer for the standalone fixture process. Join the two frame
    // columns after capture: the GPU query resolves several frames later.
    static void Record(OloEngine::Scene& scene)
    {
        // A non-parallel module system runs on the main thread. The standalone
        // launcher requests client pixels, never the outer window dimensions.
        static bool configured = false;
        if (!configured)
        {
            configured = true;
            if (const auto height = OloEngine::Env::Get("UI_DATA_HEIGHT"); height && (*height == "1080" || *height == "1440"))
            {
                auto* window = static_cast<GLFWwindow*>(OloEngine::Application::Get().GetWindow().GetNativeWindow());
                if (window)
                {
                    glfwRestoreWindow(window);
                    glfwSetWindowSize(window, *height == "1080" ? 1920 : 2560, *height == "1080" ? 1080 : 1440);
                }
            }
        }
        static const auto mode = OloEngine::Env::Get("UI_DATA_MEASURE");
        if (!mode || (*mode != "on" && *mode != "off"))
            return;
        auto& ui = scene.GetUIData();
        ui.Measure = true;
        ui.Enabled = *mode == "on";
        const auto& cpu = ui.LastSample;
        static u64 previous = 0;
        if (!cpu.Frame || cpu.Frame == previous)
            return;
        previous = cpu.Frame;
        static std::ofstream output("ui-" + *mode + ".csv");
        if (output.tellp() == std::streampos(0))
            output << "frame,width,height,path,refreshed,update_ms,draw_ms,gpu_frame,composite_ms,dropped,unstamped\n";
        const auto gpu = OloEngine::GPUPassTimerPool::GetInstance().GetLastFrameTimings();
        output << cpu.Frame << ',' << scene.GetViewportWidth() << ',' << scene.GetViewportHeight() << ','
               << static_cast<int>(OloEngine::Renderer3D::GetRendererSettings().Path) << ',' << cpu.Refreshed
               << ',' << cpu.UpdateMs << ',' << cpu.DrawMs << ',' << gpu.FrameNumber << ',';
        for (const auto& pass : gpu.Passes)
        {
            if (!gpu.IsStale() && pass.Name.ToView() == "UICompositePass" && pass.Sample.IsValid())
            {
                output << pass.Sample.ValueOr(-1);
                break;
            }
        }
        output << ',' << gpu.DroppedSlots << ',' << gpu.UnstampedFrames << '\n';
    }
} // namespace UIData

void OloEngine::RegisterGameModule(GameModuleRegistry& registry)
{
    RegisterGeneratedGameComponents(registry);
    registry.AddStateView({ "Traffic", { { "Route", GameViewColumnType::U64 }, { "Waiting", GameViewColumnType::I32 }, { "Change", GameViewColumnType::I32 } } });
    registry.AddStateView({ "History", { { "Flow", GameViewColumnType::F32 } } });
    registry.AddSystem("UIData.Publish", [](Scene& scene, Timestep)
                       {
        UIData::Record(scene);
        auto& store = scene.GetGameState().Views;
        const auto second = static_cast<u32>(scene.GetSimulationTime());
        // The last publication's first value is its clock. No global
        // counter to reset between Play sessions or share across scenes.
        if (const auto ids = store.GetColumn<i32>("Traffic","Waiting"); !ids.empty() && ids.front() == static_cast<i32>(second % 211))
            return;

        auto traffic = store.BeginPublish("Traffic",200);
        const auto routes = traffic.Column<u64>("Route");
        const auto waiting = traffic.Column<i32>("Waiting");
        const auto change = traffic.Column<i32>("Change");
        for (u32 i = 0; i < 200; ++i)
        {
            routes[i] = 1001+i;
            waiting[i] = static_cast<i32>((second + i * 41) % 211);
            change[i] = static_cast<i32>((i * 13 + second * 3) % 23) - 11;
        }
        auto history = store.BeginPublish("History",36);
        const auto flow = history.Column<f32>("Flow");
        for (u32 i = 0; i < 36; ++i)
        {
            const f32 t = static_cast<f32>(i+second);
            flow[i] = 25.0f*std::sin(t*0.28f) + 10.0f*std::cos(t*0.76f);
        } })
        .Writes("UIData.Views");
}
