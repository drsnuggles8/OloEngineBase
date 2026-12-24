#include "OloEnginePCH.h"
#include "OloEngine/Renderer/RayTracing/VegetationDiagnostics.h"
#include "StatisticsPanel.h"
#include "OloEngine/Animation/SkeletalDeformation.h"
#include "OloEngine/Core/Application.h"
#include "OloEngine/Audio/AudioEngine.h"
#include "OloEngine/Audio/VoiceManager.h"
#include "OloEngine/Debug/Profiler.h"
#include "OloEngine/Renderer/Renderer2D.h"
#include "OloEngine/Renderer/RayTracing/GroomProxyDiagnostics.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RendererAPI.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Renderer/Debug/DebugUtils.h"
#include "OloEngine/Renderer/Debug/RendererProfiler.h"
#include "OloEngine/Renderer/Debug/RendererMemoryTracker.h"
#include "OloEngine/Renderer/VirtualGeometry/VirtualMeshRegistry.h"
#include "OloEngine/Renderer/RayTracing/RayTracingScene.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Asset/MeshCache.h"
#include "OloEngine/Scene/Components.h"

#include <string>

#include <glad/gl.h>
#include <imgui.h>

#include <algorithm>
#include <utility>
#include <vector>

namespace OloEngine
{
    void StatisticsPanel::OnImGuiRender(bool* p_open)
    {
        OLO_PROFILE_FUNCTION();

        ImGui::SetNextWindowBgAlpha(0.6f);
        if (!ImGui::Begin("Statistics", p_open, ImGuiWindowFlags_NoFocusOnAppearing))
        {
            ImGui::End();
            return;
        }

        // FPS / Frame Time header (always visible)
        f32 const fps = ImGui::GetIO().Framerate;
        if (fps > 0.0f)
        {
            ImGui::Text("FPS: %.0f  (%.2f ms)", fps, 1000.0f / fps);
        }
        else
        {
            ImGui::Text("FPS: -  (- ms)");
        }

        // Hovered Entity
        std::string hoveredName = "None";
        if (m_HoveredEntity && m_Context && m_HoveredEntity.GetScene() == m_Context.get() && m_HoveredEntity.HasComponent<TagComponent>())
        {
            hoveredName = m_HoveredEntity.GetComponent<TagComponent>().Tag;
        }
        ImGui::Text("Hovered Entity: %s", hoveredName.c_str());

        // Entity count
        if (m_Context)
        {
            auto view = m_Context->GetAllEntitiesWith<TransformComponent>();
            ImGui::Text("Entities: %u", static_cast<u32>(view.size()));
        }
        else
        {
            ImGui::Text("Entities: -");
        }

        ImGui::Separator();

        if (ImGui::BeginTabBar("StatisticsTabs"))
        {
            if (ImGui::BeginTabItem("Renderer"))
            {
                DrawRendererTab();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Audio"))
            {
                DrawAudioTab();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Performance"))
            {
                DrawPerformanceTab();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Memory"))
            {
                DrawMemoryTab();
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }

        ImGui::End();
    }

    void StatisticsPanel::DrawRendererTab() const
    {
        OLO_PROFILE_FUNCTION();

        // GPU Info (queried from the GL driver directly — glGetString has no
        // Vulkan analogue, and on any non-GL backend the glad pointer is null:
        // this ran EVERY frame from the default-open Statistics panel, so it
        // was the first thing to crash a --rhi=vulkan editor session, #691).
        if (RendererAPI::GetAPI() == RendererAPI::API::OpenGL)
        {
            auto const* vendor = reinterpret_cast<const char*>(glGetString(GL_VENDOR));
            auto const* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
            auto const* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
            ImGui::Text("GPU: %s", renderer ? renderer : "Unknown");
            ImGui::Text("Vendor: %s", vendor ? vendor : "Unknown");
            ImGui::Text("GL Version: %s", version ? version : "Unknown");
        }
        else
        {
            ImGui::Text("GPU: (device info is OpenGL-only for now)");
            ImGui::Text("Backend: Vulkan");
        }

        // VSync
        auto& window = Application::Get().GetWindow();
        bool vsync = window.IsVSync();
        if (ImGui::Checkbox("VSync", &vsync))
        {
            window.SetVSync(vsync);
        }

        ImGui::Separator();

        // Renderer2D Stats
        auto const stats2D = Renderer2D::GetStats();
        if (ImGui::CollapsingHeader("Renderer2D", ImGuiTreeNodeFlags_DefaultOpen))
        {
            ImGui::Text("Draw Calls: %u", stats2D.DrawCalls);
            ImGui::Text("Quads: %u", stats2D.QuadCount);
            ImGui::Text("Vertices: %u", stats2D.GetTotalVertexCount());
            ImGui::Text("Indices: %u", stats2D.GetTotalIndexCount());
        }

        // Renderer3D Stats
        auto const& stats3D = Renderer3D::GetStats();
        if (ImGui::CollapsingHeader("Renderer3D", ImGuiTreeNodeFlags_DefaultOpen))
        {
            ImGui::Text("Total Meshes: %u", stats3D.TotalMeshes);
            ImGui::Text("Culled Meshes: %u", stats3D.CulledMeshes);
            ImGui::Text("Draw Calls: %u", stats3D.DrawCalls);
            ImGui::Text("Shader Binds: %u", stats3D.ShaderBinds);
            ImGui::Text("Texture Binds: %u", stats3D.TextureBinds);
            ImGui::Text("LOD Switches: %u", stats3D.LODSwitches);
            for (u32 i = 0; i < static_cast<u32>(stats3D.ObjectsPerLODLevel.Num()); ++i)
            {
                if (stats3D.ObjectsPerLODLevel[i] > 0)
                {
                    ImGui::Text("  LOD %u Objects: %u", i, stats3D.ObjectsPerLODLevel[i]);
                }
            }
            if (stats3D.TotalAnimatedMeshes > 0)
            {
                ImGui::Text("Animated Meshes: %u / %u", stats3D.RenderedAnimatedMeshes, stats3D.TotalAnimatedMeshes);
            }

            // Shared skeletal deformation (issue #1226). Last frame's counters,
            // not session totals. The interesting number is the second one:
            // skeletons advanced WITHOUT a genuine previous pose emit zero bone
            // motion, and a count that stays non-zero frame after frame means
            // something is dropping deformation history continuously — which on
            // screen is animation that never reaches the motion vectors.
            {
                const auto& deform = Animation::SkeletalDeformationSystem::GetStats();
                if (deform.SkeletonsAdvanced > 0)
                {
                    ImGui::Text("Skinned Skeletons: %u (%u bone matrices)",
                                deform.SkeletonsAdvanced, deform.BoneMatricesAdvanced);
                    const u32 withoutHistory = deform.SkeletonsAdvanced >= deform.SkeletonsWithHistory
                                                   ? deform.SkeletonsAdvanced - deform.SkeletonsWithHistory
                                                   : 0u;
                    // Resets are a session total; the rest is this frame.
                    if (withoutHistory > 0 || deform.HistoryResets > 0)
                    {
                        ImGui::Text("  No deform history: %u (resets total %u, last: %s)",
                                    withoutHistory, deform.HistoryResets,
                                    std::string(Animation::ToString(deform.LastResetCause)).c_str());
                    }
                }
                // The morph half of the same surface (#1227). "Rejected" is a
                // deliberate, per-frame refusal to reproject a surface that moved,
                // not an error; the malformed-input totals below it are.
                if (deform.MorphSurfacesAdvanced > 0)
                {
                    ImGui::Text("Morph Surfaces: %u (with history %u, rejected %u)",
                                deform.MorphSurfacesAdvanced, deform.MorphSurfacesWithHistory,
                                deform.MorphSurfacesRejected);
                    if (deform.MorphUnknownTargets > 0 || deform.MorphIncompatibleSets > 0 ||
                        deform.MorphBaseCacheInvalidations > 0)
                    {
                        ImGui::Text("  Refused morph input: %u unknown target(s), %u incompatible set(s), %u cache drop(s)",
                                    deform.MorphUnknownTargets, deform.MorphIncompatibleSets,
                                    deform.MorphBaseCacheInvalidations);
                    }
                }
            }
            if (stats3D.TotalEmitters > 0)
            {
                ImGui::Text("Emitters: %u (Culled: %u)", stats3D.TotalEmitters, stats3D.CulledEmitters);
            }
        }

        // Virtual Geometry (Nanite cluster LOD DAG, issue #629). Shown when virtual
        // meshes are registered/submitted this frame — or when the scene HAS virtual
        // meshes but submitted none of them, which is the state the panel most needs
        // to report (issue #864).
        {
            auto& vgRegistry = VirtualMeshRegistry::Get();
            const VirtualResidencyStats& residency = vgRegistry.GetResidencyStats();
            u32 const frameInstances = static_cast<u32>(vgRegistry.GetFrameInstances().size());
            // Issue #864: the section used to be shown only when something was ALREADY
            // drawing, so the one scene state worth shouting about — "this scene has
            // virtual meshes and drew none of them" — hid the very panel its own
            // documentation tells you to go and read. Show it whenever the scene ASKED
            // for virtual geometry, and let the panel explain the zero.
            const auto& vgDiagnostics = vgRegistry.GetSubmissionDiagnostics();

            // The diagnostics are filled by the Scene submission loop, which runs on the
            // DEFERRED path only — so on Forward/Forward+ every field stays 0 and the
            // section would vanish for a scene that is full of virtual meshes. That is the
            // same silent-zero in a different disguise, so ask the scene directly when the
            // path cannot answer. Only when the counters are empty: a frame that is already
            // drawing needs no scan.
            u32 sceneVirtualMeshes = 0;
            const bool pathIsDeferred = Renderer3D::GetRendererSettings().Path == RenderingPath::Deferred;
            if (!pathIsDeferred && m_Context && frameInstances == 0)
            {
                auto virtualMeshView = m_Context->GetAllEntitiesWith<VirtualMeshComponent>();
                for (auto entity : virtualMeshView)
                {
                    const auto& vm = virtualMeshView.get<VirtualMeshComponent>(entity);
                    // A zero handle is a component with no mesh assigned yet — normal
                    // authoring state, and the same exclusion the Scene loop applies.
                    if (vm.m_Enabled && static_cast<u64>(vm.m_MeshSource) != 0)
                    {
                        ++sceneVirtualMeshes;
                    }
                }
            }

            if (residency.TotalPages > 0 || frameInstances > 0 || vgDiagnostics.EnabledComponents > 0 ||
                sceneVirtualMeshes > 0)
            {
                if (ImGui::CollapsingHeader("Virtual Geometry (Nanite)", ImGuiTreeNodeFlags_DefaultOpen))
                {
                    // Wrong render path: the geometry is not being drawn virtually at all, and
                    // no counter below can say so because none of them ever ran.
                    if (sceneVirtualMeshes > 0)
                    {
                        ImGui::TextColored(ImVec4(1.0f, 0.65f, 0.2f, 1.0f),
                                           "%u VirtualMeshComponent(s) present, but the render path is not Deferred",
                                           sceneVirtualMeshes);
                        ImGui::TextWrapped("Virtual geometry submits on the Deferred path only, so every counter "
                                           "below reads 0. Switch to Deferred in Renderer Settings to exercise it.");
                        ImGui::Separator();
                    }
                    // Master switch off: the same geometry IS drawing, through the classic
                    // mesh path. Zero VG counters are the intended A/B baseline, not a fault.
                    else if (vgDiagnostics.FellBackToClassic && vgDiagnostics.EnabledComponents > 0)
                    {
                        ImGui::TextColored(ImVec4(0.6f, 0.8f, 1.0f, 1.0f),
                                           "Virtual geometry is OFF — %u component(s) drawn via the classic path",
                                           vgDiagnostics.EnabledComponents);
                        ImGui::TextWrapped("Zero counters below are expected: this is the baseline half of the "
                                           "A/B, not a broken scene.");
                        ImGui::Separator();
                    }
                    else if (vgDiagnostics.SilentlyDrewNothing())
                    {
                        ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f),
                                           "%u VirtualMeshComponent(s) submitted NOTHING",
                                           vgDiagnostics.EnabledComponents - vgDiagnostics.MorphFallbacks);
                        if (vgDiagnostics.UnresolvedAssets > 0)
                        {
                            ImGui::TextWrapped("%u mesh-source asset(s) did not load. If the mesh is a "
                                               "fetch-on-demand asset it is absent until you run "
                                               "scripts/Fetch-Assets.ps1 (see "
                                               "scripts/assets/asset-manifest.json).",
                                               vgDiagnostics.UnresolvedAssets);
                        }
                        if (vgDiagnostics.RegistrationFailures > 0)
                        {
                            ImGui::TextWrapped("%u mesh(es) resolved but their cluster DAG failed to "
                                               "build — see OloEngine.log.",
                                               vgDiagnostics.RegistrationFailures);
                        }
                        ImGui::TextWrapped("Every counter below reads 0 for that reason. Do not treat a "
                                           "virtual-geometry measurement taken on this scene as meaningful.");
                        ImGui::Separator();
                    }
                    if (vgDiagnostics.MorphFallbacks > 0)
                    {
                        ImGui::Text("Morph meshes drawn via the classic path: %u", vgDiagnostics.MorphFallbacks);
                    }
                    ImGui::Text("Instances this frame: %u", frameInstances);

                    // Ray-tracing coverage (issue #1144). Virtual geometry used
                    // to be absent from the TLAS entirely, which was invisible
                    // in the editor: a Nanite mesh simply cast no ray-traced
                    // shadow and the user had no way to learn why. Both halves
                    // are printed, always, so "all of it is proxied" and "none
                    // of it is" are different readings rather than one blank
                    // line.
                    //
                    // The counter measures STAGING — parts staged into the
                    // canonical GPU Scene as a proxy — not tracing. Those are
                    // different questions and the answer differs by backend:
                    // on OpenGL there is no ray tracing at all, so a staged
                    // proxy is in no TLAS however green this line looks.
                    // Saying "N / N in the TLAS" there would report the one
                    // failure this pair exists to surface as a success, so the
                    // capability is printed with it rather than assumed.
                    const u32 proxyParts = vgDiagnostics.ProxyParts;
                    const u32 proxylessParts = vgDiagnostics.ProxylessParts;
                    if (proxyParts > 0 || proxylessParts > 0)
                    {
                        ImGui::Text("Ray-tracing proxies staged: %u / %u parts", proxyParts,
                                    proxyParts + proxylessParts);
                        const auto rtCaps = RenderCommand::GetRayTracingCapabilities();
                        if (!rtCaps.Supported)
                        {
                            ImGui::TextDisabled("...but nothing traces them here: %s",
                                                std::string(rtCaps.ReasonText()).c_str());
                        }
                        if (proxylessParts > 0)
                        {
                            ImGui::TextColored(ImVec4(1.0f, 0.65f, 0.2f, 1.0f),
                                               "%u part(s) have NO ray-tracing proxy", proxylessParts);
                            ImGui::TextWrapped("They are absent from the TLAS: no ray-traced shadow, no ray-traced "
                                               "reflection, no path-traced hit. A part whose cluster DAG failed to "
                                               "build draws nothing at all and is counted here too. See "
                                               "OloEngine.log.");
                        }
                    }

                    ImGui::Separator();
                    ImGui::TextDisabled("Streaming residency");
                    ImGui::Text("Resident pages: %u / %u", residency.ResidentPages, residency.TotalPages);
                    ImGui::Text("Pinned pages: %u", residency.PinnedPages);
                    if (residency.BudgetSlots == 0)
                    {
                        ImGui::Text("Budget: unbounded (eager)");
                    }
                    else
                    {
                        ImGui::Text("Budget slots: %u", residency.BudgetSlots);
                    }
                    ImGui::Text("Page uploads: %llu", static_cast<unsigned long long>(residency.PageUploads));
                    ImGui::Text("Page evictions: %llu", static_cast<unsigned long long>(residency.PageEvictions));

                    // On-disk page streaming (issue #1151). Only shown when a backing store
                    // exists: on the default in-memory backing every number here is zero and a
                    // row of zeroes would read as "streaming is broken" rather than "off".
                    if (residency.StreamingFromDisk)
                    {
                        constexpr f64 kMiB = 1024.0 * 1024.0;
                        ImGui::Text("Backing: disk (%.1f MiB spilled)",
                                    static_cast<f64>(residency.PageBytesSpilled) / kMiB);
                        ImGui::Text("Page faults: %llu issued, %u in flight, %u staged",
                                    static_cast<unsigned long long>(residency.PageFaultsIssued),
                                    residency.PageFaultsInFlight, residency.PagesStaged);
                        ImGui::Text("Read back: %.1f MiB  ·  staging %.1f MiB (peak %.1f MiB)",
                                    static_cast<f64>(residency.PageBytesRead) / kMiB,
                                    static_cast<f64>(residency.PageStagingBytes) / kMiB,
                                    static_cast<f64>(residency.PageStagingPeakBytes) / kMiB);
                        ImGui::Text("Staged but dropped: %llu",
                                    static_cast<unsigned long long>(residency.PageStagedDiscards));
                        if (residency.PageReadFailures > 0 || residency.FailedPages > 0)
                        {
                            // A read that failed means that geometry is permanently stuck at a
                            // coarser DAG cut. That is a visible quality loss, so it gets the
                            // same red treatment as a shader error rather than a grey stat.
                            ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f),
                                               "Failed reads: %llu (%u page(s) permanently coarse)",
                                               static_cast<unsigned long long>(residency.PageReadFailures),
                                               residency.FailedPages);
                        }
                    }

                    // Cluster-cull stats need a small blocking GPU readback of the
                    // args buffer; only fetched here, inside the open header, so a
                    // collapsed section (or a scene without virtual meshes) pays
                    // nothing.
                    ImGui::Separator();
                    ImGui::TextDisabled("Cluster cull (this frame)");
                    VirtualCullStats const cull = vgRegistry.ReadFrameCullStats();
                    ImGui::Text("Tested clusters: %u", cull.TestedClusters);
                    ImGui::Text("DAG-cut selected: %u", cull.CutSelected);
                    ImGui::Text("Drawn: %u  (HW %u / SW %u)", cull.DrawnClusters(), cull.HardwareDraws,
                                cull.SoftwareRasterized);
                    // Two-phase occlusion (issue #682): clusters the previous
                    // frame's pyramid hid that this frame's recovered. A count
                    // that never leaves 0 while the camera moves means phase 1
                    // is not rejecting anything (HZB occlusion off / frame 0).
                    ImGui::Text("Phase-2 recovered: %u", cull.Phase2Recovered);

                    // Debug visualization: drives the "VirtualGeometryDebug"
                    // capture target (olo_render_capture_target / MCP inspection).
                    ImGui::Separator();
                    ImGui::TextDisabled("Debug capture (\"VirtualGeometryDebug\")");
                    static const char* const s_DebugModes[] = { "Off", "Cluster ID", "LOD level", "Overdraw" };
                    int debugMode = static_cast<int>(vgRegistry.GetDebugMode());
                    if (ImGui::Combo("Debug view##VirtualGeom", &debugMode, s_DebugModes, IM_ARRAYSIZE(s_DebugModes)))
                    {
                        vgRegistry.SetDebugMode(static_cast<VirtualDebugMode>(debugMode));
                    }
                }
            }
        }

        // --- Ray tracing (issue #978) --------------------------------------
        //
        // ALWAYS shown, unlike the Virtual Geometry block above which appears
        // only when the scene asked for it. The single most useful thing this
        // section can say is "your GPU has no ray tracing, and here is why",
        // and a header that hides itself when unsupported cannot say it — the
        // user would see nothing and conclude the counters were broken.
        {
            const RayTracing::Capabilities rtCapabilities = Renderer3D::GetRayTracingScene().GetCapabilities();
            const RayTracing::SceneStats& rt = Renderer3D::GetRayTracingStats();
            if (ImGui::CollapsingHeader("Ray Tracing", ImGuiTreeNodeFlags_DefaultOpen))
            {
                if (!rtCapabilities.Supported)
                {
                    ImGui::TextColored(ImVec4(1.0f, 0.65f, 0.2f, 1.0f), "Unavailable");
                    ImGui::TextWrapped("%s", std::string(rtCapabilities.ReasonText()).c_str());
                    ImGui::TextWrapped("The raster renderer is unaffected: no acceleration structure is built "
                                       "and nothing downstream changes.");
                }
                else
                {
                    ImGui::Text("Ray query: enabled%s",
                                rtCapabilities.RayTracingPipeline ? " (+ ray-tracing pipeline)" : "");
                    if (const RayTracing::Demand& demand = Renderer3D::GetRayTracingDemand(); demand.Any())
                    {
                        std::string consumers;
                        for (u32 i = 0; i < static_cast<u32>(RayTracing::Consumer::COUNT); ++i)
                        {
                            const auto consumer = static_cast<RayTracing::Consumer>(i);
                            if (!demand.Has(consumer))
                                continue;
                            consumers += consumers.empty() ? "" : ", ";
                            consumers += RayTracing::ToString(consumer);
                        }
                        ImGui::TextWrapped("Traced by: %s", consumers.c_str());
                    }
                    else
                    {
                        // Zeros below by design, not a fault (#2167).
                        ImGui::TextWrapped("Nothing traces rays this frame, so no acceleration structure is built.");
                    }
                    ImGui::Separator();

                    ImGui::TextDisabled("Acceleration structures (resident, one per geometry)");
                    ImGui::Text("Static: %u   Rigid: %u   Deformed: %u   Masked: %u",
                                rt.Resident.BlasByClass[static_cast<sizet>(RayTracing::GeometryClass::Static)],
                                rt.Resident.BlasByClass[static_cast<sizet>(RayTracing::GeometryClass::RigidDynamic)],
                                rt.Resident.BlasByClass[static_cast<sizet>(RayTracing::GeometryClass::Deformed)],
                                rt.Resident.BlasByClass[static_cast<sizet>(RayTracing::GeometryClass::Masked)]);
                    // Unsupported is a real, expected population — cloth and
                    // particle geometry never reach the canonical GPU Scene —
                    // so it is labelled rather than left to read as an error
                    // count.
                    ImGui::Text("Unsupported instances (raster only): %u", rt.Resident.UnsupportedInstances);
                    // The animated share, shown separately because it is the
                    // one row here that means "this should have been
                    // traceable". These surfaces are kept OUT of the TLAS
                    // rather than traced at their rest pose, which is what a
                    // reader needs to know before concluding a character is
                    // missing from a reflection by accident.
                    ImGui::Text("  of which animated (no deformed stream): %u",
                                rt.Resident.AnimatedInstancesRefused);
                    {
                        // The deformed-vertex producer behind the animated
                        // BLASes (#1229). Shown here rather than in its own
                        // header because the two are only meaningful together:
                        // "0 Deformed structures" is healthy in a scene with no
                        // characters and a defect in one full of them, and the
                        // producer's counters are what tells those apart.
                        const auto& deformed = Renderer3D::GetDeformedSurfaceCache().GetStats();
                        ImGui::Text("Deformed streams: %u resident (%.2f MB)   dispatched %u (%u verts)",
                                    deformed.ResidentSurfaces,
                                    static_cast<f64>(deformed.ResidentBytes) / (1024.0 * 1024.0),
                                    deformed.Dispatched, deformed.VerticesDeformed);
                        ImGui::Text("  idle (skipped): %u   alloc %u   realloc %u   retired %u   refused %u",
                                    deformed.SkippedUnchanged, deformed.Allocated, deformed.Reallocated,
                                    deformed.Retired, deformed.Refused);
                    }
                    bool forceDetailed = RayTracing::VegetationDiagnostics::GetForceDetailed();
                    if (ImGui::Checkbox("Force detailed vegetation updates (diagnostic)", &forceDetailed))
                        RayTracing::VegetationDiagnostics::SetForceDetailed(forceDetailed);
                    const auto& vegetation = Renderer3D::GetVegetationSurfaceCache().GetStats();
                    ImGui::Text("Vegetation: %u detailed / %u temporal groups (%u plants)",
                                vegetation.DetailedGroups, vegetation.ProxyGroups, vegetation.PlantsRepresented);
                    ImGui::Text("  %.2f MB, %u updates in %u dispatches, %u reused, %u refused",
                                static_cast<f64>(vegetation.ResidentBytes) / (1024.0 * 1024.0),
                                vegetation.Dispatched, vegetation.DispatchBatches, vegetation.SnapshotsReused, vegetation.Refused);
                    // #1354: what pressure pushed vegetation below its request,
                    // what it got instead, and how far the fallback is from
                    // recovering. The divisor is the stress lever behind it.
                    i32 budgetDivisor = static_cast<i32>(RayTracing::VegetationDiagnostics::GetBudgetDivisor());
                    if (ImGui::SliderInt("Vegetation budget divisor (diagnostic)", &budgetDivisor, 1, 64))
                        RayTracing::VegetationDiagnostics::SetBudgetDivisor(static_cast<u32>(budgetDivisor));
                    ImGui::Text("  pressure: %s   casters as cards %u / %u (nearest %.1f m)   held %u   deferred %u",
                                RayTracing::ToString(vegetation.DominantPressure()), vegetation.CastingFallbackGroups,
                                vegetation.CastingGroupsPlanned, vegetation.NearestCastingFallback, vegetation.CadenceHolds,
                                vegetation.DeferredReflectionGroups);
                    const auto recovery = Renderer3D::GetRayTracingScene().GetVegetationRecovery();
                    if (!Renderer3D::GetRayTracingScene().IsVegetationReady())
                        ImGui::TextColored(ImVec4(1.0f, 0.65f, 0.2f, 1.0f),
                                           "Vegetation incomplete: hybrid raster fallback (recovers after %u complete frames)",
                                           recovery.FramesRemaining);
                    // Groom coat proxies (#1253). Criterion 4 asks for proxy
                    // error, update time, memory and unsupported cases to be
                    // reported; the first three are here and the fourth is the
                    // refusal line below, which names the DOMINANT reason
                    // rather than the last symptom.
                    // The two live A/B levers (#1253). Every Vulkan cell of this
                    // feature is live-only — the headless fixtures need a GL 4.6
                    // context — so the comparison has to be doable against a
                    // RUNNING editor rather than by rebuilding per arm.
                    bool groomProxiesOff = RayTracing::GroomProxyDiagnostics::GetDisabled();
                    if (ImGui::Checkbox("Disable groom RT proxies (diagnostic)", &groomProxiesOff))
                        RayTracing::GroomProxyDiagnostics::SetDisabled(groomProxiesOff);
                    {
                        const auto forced = RayTracing::GroomProxyDiagnostics::GetForcedTier();
                        i32 tierChoice = !forced.has_value()                   ? 0
                                         : *forced == GroomProxyTier::Detailed ? 1
                                                                               : 2;
                        if (ImGui::Combo("Groom proxy tier (diagnostic)", &tierChoice,
                                         "By apparent size\0Force detailed\0Force proxy\0"))
                        {
                            RayTracing::GroomProxyDiagnostics::SetForcedTier(
                                tierChoice == 0   ? std::optional<GroomProxyTier>{}
                                : tierChoice == 1 ? std::optional<GroomProxyTier>{ GroomProxyTier::Detailed }
                                                  : std::optional<GroomProxyTier>{ GroomProxyTier::Proxy });
                        }
                    }
                    const auto& grooms = Renderer3D::GetGroomSurfaceCache().GetStats();
                    ImGui::Text("Groom proxies: %u detailed / %u proxy of %u coats (%llu triangles resident)",
                                grooms.ByTier[static_cast<sizet>(GroomProxyTier::Detailed)],
                                grooms.ByTier[static_cast<sizet>(GroomProxyTier::Proxy)], grooms.GroomsConsidered,
                                static_cast<unsigned long long>(grooms.ResidentTriangles));
                    ImGui::Text("  %.2f MB, %u rebuilt, %u reused, %u tier changes, %.2f ms",
                                static_cast<f64>(grooms.ResidentBytes) / (1024.0 * 1024.0), grooms.Rebuilds,
                                grooms.Reused, grooms.TierChanges,
                                static_cast<f64>(grooms.UpdateMicroseconds) / 1000.0);
                    // A coat still in the scene, still occluding, holding a
                    // structure a frame or more old because the per-frame
                    // budget was spent. Not a refusal, so it is not in the
                    // line below — but a number that stays high means this
                    // scene has more animated coats than the budget covers.
                    if (grooms.RefreshDeferred > 0)
                    {
                        ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.35f, 1.0f),
                                           "  %u coat(s) held a stale structure: per-frame budget spent",
                                           grooms.RefreshDeferred);
                    }
                    // A compensation AT the cap means that coat is thinner in
                    // ray space than it is on screen — the one way this
                    // representation loses coverage silently, so it is shown
                    // next to the cap rather than clamped out of sight.
                    if (grooms.MaxWidthCompensation > 0.0f)
                    {
                        ImGui::Text("  widest compensation: %.1fx of %.1fx cap",
                                    static_cast<f64>(grooms.MaxWidthCompensation),
                                    static_cast<f64>(grooms.WidthCompensationCap));
                    }
                    if (grooms.GroomsRefused > 0)
                    {
                        const auto reason = grooms.DominantRefusalReason();
                        ImGui::TextColored(ImVec4(1.0f, 0.65f, 0.2f, 1.0f), "  %u coat(s) not in the RT scene: %s",
                                           grooms.GroomsRefused, std::string(Describe(reason)).c_str());
                    }
                    ImGui::Text("TLAS instances: %u", rt.Resident.TlasInstances);

                    ImGui::Separator();
                    ImGui::TextDisabled("Memory");
                    ImGui::Text("Acceleration structures: %.2f MB",
                                static_cast<f64>(rt.Resident.AccelerationStructureBytes) / (1024.0 * 1024.0));
                    ImGui::Text("Build scratch (pooled): %.2f MB",
                                static_cast<f64>(rt.Resident.ScratchBytes) / (1024.0 * 1024.0));
                    ImGui::Text("Compaction saved: %.2f MB",
                                static_cast<f64>(rt.Resident.CompactionSavedBytes) / (1024.0 * 1024.0));

                    ImGui::Separator();
                    ImGui::TextDisabled("This frame");
                    ImGui::Text("BLAS builds: %u   refits: %u   compactions: %u   retired: %u", rt.Frame.BlasBuilds,
                                rt.Frame.BlasRefits, rt.Frame.BlasCompactions, rt.Frame.BlasRetired);
                    ImGui::Text("TLAS: %s (%s)", rt.Frame.TlasBuilds > 0 ? "rebuilt" : "updated",
                                std::string(RayTracing::ToString(rt.LastTlasReason)).c_str());
                    ImGui::Text("Instances traced: %u   skipped: %u", rt.Frame.InstancesTraced,
                                rt.Frame.InstancesSkipped);
                    // This row used to read BlasBuildGpuNs/TlasBuildGpuNs and
                    // hide them behind `if (> 0)`. Nothing ever wrote either
                    // counter, so the guard was always false and the panel said
                    // "no sample resolved yet" forever — a wrong answer that
                    // looked like a patient one (#1337 criterion 3). The
                    // builds ARE timed, through the pass timer; name the
                    // channel instead of implying one that does not exist.
                    ImGui::TextDisabled("GPU time: see the AccelerationStructureBuild sub-pass in Pass Timings");
                }
            }
        }

        // RendererProfiler key counters
        auto const& profilerFrame = RendererProfiler::GetInstance().GetCurrentFrameData();
        if (ImGui::CollapsingHeader("Renderer Profiler"))
        {
            ImGui::Text("Frame Time: %.2f ms", profilerFrame.m_FrameTime);
            ImGui::Text("CPU Time: %.2f ms", profilerFrame.m_CPUTime);
            ImGui::Text("State Changes: %u", profilerFrame.m_StateChanges);
            ImGui::Text("Buffer Binds: %u", profilerFrame.m_BufferBinds);
            ImGui::Text("Vertices Rendered: %u", profilerFrame.m_VerticesRendered);
            ImGui::Text("Triangles Rendered: %u", profilerFrame.m_TrianglesRendered);
            ImGui::Text("Command Packets: %u", profilerFrame.m_CommandPackets);
        }
    }

    void StatisticsPanel::DrawAudioTab()
    {
        OLO_PROFILE_FUNCTION();

        auto const stats = AudioEngine::GetStats();

        ImGui::Text("Sample Rate: %u Hz", stats.SampleRate);
        ImGui::Text("Audio Thread: %s", stats.AudioThreadRunning ? "Running" : "Stopped");
        ImGui::TextColored(stats.ReverbAvailable ? ImVec4(0.4f, 1.0f, 0.4f, 1.0f) : ImVec4(1.0f, 0.4f, 0.4f, 1.0f),
                           "Reverb: %s", stats.ReverbAvailable ? "Available" : "Unavailable");
        ImGui::TextColored(stats.SpatializerAvailable ? ImVec4(0.4f, 1.0f, 0.4f, 1.0f) : ImVec4(1.0f, 0.4f, 0.4f, 1.0f),
                           "Spatializer: %s", stats.SpatializerAvailable ? "Available" : "Unavailable");

        // Voice budget (issue #730). "Virtual" voices are logically running but inaudible
        // because higher-scoring voices hold every slot; they keep advancing their playback
        // position so they resume in phase, and Steals counts how often that swap happened.
        ImGui::Separator();
        auto& voiceManager = Audio::VoiceManager::Get();
        const auto voices = voiceManager.GetStats();
        ImGui::Text("Voices: %u / %u audible", voices.Playing, voices.MaxVoices);
        ImGui::Text("Virtualized: %u", voices.Virtual);
        ImGui::Text("Steals: %llu   Completions: %llu",
                    static_cast<unsigned long long>(voices.Steals),
                    static_cast<unsigned long long>(voices.Completions));

        if (int maxVoices = static_cast<int>(voices.MaxVoices);
            ImGui::DragInt("Max Voices", &maxVoices, 1.0f, 1, 512))
        {
            voiceManager.SetMaxVoices(static_cast<u32>(std::max(maxVoices, 1)));
        }
        ImGui::SetItemTooltip("Concurrent-voice cap. Lowering it below the current audible count immediately\n"
                              "virtualizes the lowest-scoring voices rather than cutting them off.");

        // Count audio source entities in the scene
        if (m_Context)
        {
            auto audioSources = m_Context->GetAllEntitiesWith<AudioSourceComponent>();
            auto audioListeners = m_Context->GetAllEntitiesWith<AudioListenerComponent>();
            ImGui::Separator();
            ImGui::Text("Audio Sources: %u", static_cast<u32>(audioSources.size()));
            ImGui::Text("Audio Listeners: %u", static_cast<u32>(audioListeners.size()));
        }
    }

    void StatisticsPanel::DrawPerformanceTab() const
    {
        OLO_PROFILE_FUNCTION();

        auto const& frameData = Application::Get().GetProfilerPreviousFrameData();

        if (frameData.empty())
        {
            ImGui::TextDisabled("No performance data yet.");
            return;
        }

        // Sort by time descending for readability
        std::vector<std::pair<std::string, PerFrameData>> sorted(frameData.begin(), frameData.end());
        std::ranges::sort(sorted, [](const auto& a, const auto& b)
                          { return a.second.Time > b.second.Time; });

        // Table header
        if (ImGui::BeginTable("PerfTable", 3, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable))
        {
            ImGui::TableSetupColumn("Scope", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Time (ms)", ImGuiTableColumnFlags_WidthFixed, 80.0f);
            ImGui::TableSetupColumn("Calls", ImGuiTableColumnFlags_WidthFixed, 50.0f);
            ImGui::TableHeadersRow();

            for (auto const& [name, data] : sorted)
            {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextUnformatted(name.c_str());
                ImGui::TableSetColumnIndex(1);
                ImGui::Text("%.3f", data.Time);
                ImGui::TableSetColumnIndex(2);
                ImGui::Text("%u", data.Samples);
            }

            ImGui::EndTable();
        }
    }

    void StatisticsPanel::DrawMemoryTab() const
    {
        OLO_PROFILE_FUNCTION();

        const auto& tracker = RendererMemoryTracker::GetInstance();

        // GPU and CPU bytes are separate quantities and never share a total (#1342). The full
        // physical report — owners, capacity rows, reconciliation — is the Renderer Memory
        // Tracker window. Building it walks every allocation and runs every owner's capacity
        // reporter, so this tab refreshes its copy once a second, not every frame.
        static RendererMemoryReport s_Report;
        static f64 s_ReportTime = -1.0;
        if (const f64 now = DebugUtils::GetCurrentTimeSeconds(); s_ReportTime < 0.0 || now - s_ReportTime >= 1.0)
        {
            s_Report = tracker.BuildReport();
            s_ReportTime = now;
        }
        RendererMemoryReport const& report = s_Report;
        ImGui::Text("GPU resident: %s (live %s, retiring %s)",
                    DebugUtils::FormatMemorySize(static_cast<sizet>(report.Gpu.ResidentBytes())).c_str(),
                    DebugUtils::FormatMemorySize(static_cast<sizet>(report.Gpu.LiveBytes)).c_str(),
                    DebugUtils::FormatMemorySize(static_cast<sizet>(report.Gpu.RetiringBytes)).c_str());
        ImGui::Text("GPU peak: %s", DebugUtils::FormatMemorySize(static_cast<sizet>(report.Gpu.PeakBytes)).c_str());
        // Whether the frame renders what was asked for (#1343). The settings panels show the
        // REQUEST; under a memory budget the renderer may be drawing less, and this says so.
        if (!report.Admission)
        {
            ImGui::TextDisabled("Quality: as requested (memory admission is not running)");
        }
        else if (report.Admission->IsReduced())
        {
            ImGui::TextColored(ImVec4(1.0f, 0.65f, 0.2f, 1.0f), "Quality: REDUCED by the memory budget (%s, level %u of %u)",
                               ToString(report.Admission->Reason), report.Admission->Level, report.Admission->FloorLevel);
        }
        else
        {
            ImGui::TextUnformatted("Quality: as requested");
        }
        ImGui::Text("CPU tracked: %s", DebugUtils::FormatMemorySize(static_cast<sizet>(report.Cpu.ResidentBytes())).c_str());
        ImGui::Text("Reconciliation: %s   Residency: %s", ToString(report.Reconciliation.Status),
                    ToString(report.Observation.Residency));

        // Mesh asset cache on disk
        {
            auto cacheSize = MeshCache::GetTotalCacheSize();
            ImGui::Text("Mesh Cache (disk): %s", DebugUtils::FormatMemorySize(cacheSize).c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton("Clear##MeshCache"))
            {
                MeshCache::ClearCache();
            }
        }

        ImGui::Separator();

        // Per-resource-type breakdown
        if (ImGui::BeginTable("MemTable", 3, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg))
        {
            ImGui::TableSetupColumn("Resource Type", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Usage", ImGuiTableColumnFlags_WidthFixed, 100.0f);
            ImGui::TableSetupColumn("Count", ImGuiTableColumnFlags_WidthFixed, 60.0f);
            ImGui::TableHeadersRow();

            for (u8 i = 0; i < std::to_underlying(RendererMemoryTracker::ResourceType::COUNT); ++i)
            {
                auto const type = static_cast<RendererMemoryTracker::ResourceType>(i);
                sizet const usage = tracker.GetMemoryUsage(type);
                u32 const count = tracker.GetAllocationCount(type);
                if (count == 0 && usage == 0)
                {
                    continue;
                }

                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                static constexpr const char* s_TypeNames[] = {
                    "Vertex Buffer", "Index Buffer", "Uniform Buffer", "Storage Buffer",
                    "Texture 2D", "Texture Cubemap", "Framebuffer", "Shader",
                    "Render Target", "Command Buffer", "Acceleration Structure", "Other"
                };
                static_assert(std::size(s_TypeNames) == static_cast<size_t>(std::to_underlying(RendererMemoryTracker::ResourceType::COUNT)),
                              "s_TypeNames must match RendererMemoryTracker::ResourceType::COUNT");
                ImGui::TextUnformatted(s_TypeNames[i]);
                ImGui::TableSetColumnIndex(1);
                ImGui::Text("%s", DebugUtils::FormatMemorySize(usage).c_str());
                ImGui::TableSetColumnIndex(2);
                ImGui::Text("%u", count);
            }

            ImGui::EndTable();
        }

        // Leak detection summary
        auto const leaks = tracker.DetectLeaks();
        if (!leaks.IsEmpty())
        {
            ImGui::Separator();
            ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "Potential Leaks: %u", static_cast<u32>(leaks.Num()));
        }
    }

} // namespace OloEngine
