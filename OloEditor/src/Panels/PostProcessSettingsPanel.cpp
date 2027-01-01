#include "OloEnginePCH.h"
#include "PostProcessSettingsPanel.h"
#include "SettingsChangeLog.h"
#include "OloEngine/Accessibility/AccessibilitySettings.h"
#include "OloEngine/Renderer/DisplayOutput.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/Passes/RayTracedReflectionPass.h"
#include "OloEngine/Renderer/Passes/GpuPathTracerPass.h"
#include "OloEngine/Renderer/Passes/GroomRenderPass.h"
#include "OloEngine/Renderer/Passes/ReSTIRDIPass.h"
#include "OloEngine/Renderer/Passes/ReSTIRGIPass.h"
#include "OloEngine/Renderer/Passes/ReSTIRPTPass.h"
#include "OloEngine/Renderer/SphereProxyAO.h"
#include "OloEngine/Renderer/Upscaling/TemporalUpscalePolicy.h"
#include "OloEngine/Precipitation/PrecipitationSystem.h"
#include "OloEngine/Precipitation/ScreenSpacePrecipitation.h"
#include "../UndoRedo/SpecializedCommands.h"

#include <imgui.h>
#include <imgui_internal.h>
#include <glm/gtc/type_ptr.hpp>
#include <sstream>
#include <string>
#include <vector>

namespace OloEngine
{
    namespace
    {
        const char* AOTechniqueName(const AOTechnique technique)
        {
            switch (technique)
            {
                case AOTechnique::None:
                    return "None";
                case AOTechnique::SSAO:
                    return "SSAO";
                case AOTechnique::GTAO:
                    return "GTAO";
                default:
                    return "Unknown";
            }
        }

        const char* TonemapOperatorName(const TonemapOperator op)
        {
            switch (op)
            {
                case TonemapOperator::None:
                    return "None";
                case TonemapOperator::Reinhard:
                    return "Reinhard";
                case TonemapOperator::ACES:
                    return "ACES";
                case TonemapOperator::Uncharted2:
                    return "Uncharted2";
                case TonemapOperator::AgX:
                    return "AgX";
                default:
                    return "Unknown";
            }
        }

        void LogPostProcessSettingsChanges(const PostProcessSettings& before, const PostProcessSettings& after)
        {
            using SettingsChangeLog::AppendChange;

            std::vector<std::string> changes;
            changes.reserve(48);

            if (before.Tonemap != after.Tonemap)
            {
                std::ostringstream oss;
                oss << "Tonemap: " << TonemapOperatorName(before.Tonemap)
                    << " -> " << TonemapOperatorName(after.Tonemap);
                changes.emplace_back(oss.str());
            }
            AppendChange(changes, "Exposure", before.Exposure, after.Exposure);
            AppendChange(changes, "Gamma", before.Gamma, after.Gamma);

            // ReSTIR DI (#1140). Logged like every other tier so an undo step
            // names what moved rather than "post-process settings changed".
            AppendChange(changes, "ReSTIRDIEnabled", before.ReSTIRDI.Enabled, after.ReSTIRDI.Enabled);
            AppendChange(changes, "ReSTIRDIInitialCandidates", before.ReSTIRDI.InitialCandidates,
                         after.ReSTIRDI.InitialCandidates);
            AppendChange(changes, "ReSTIRDIVisibilityReuse", before.ReSTIRDI.VisibilityReuse,
                         after.ReSTIRDI.VisibilityReuse);
            AppendChange(changes, "ReSTIRDITemporalReuse", before.ReSTIRDI.TemporalReuse,
                         after.ReSTIRDI.TemporalReuse);
            AppendChange(changes, "ReSTIRDITemporalMCap", before.ReSTIRDI.TemporalMCap,
                         after.ReSTIRDI.TemporalMCap);
            AppendChange(changes, "ReSTIRDISpatialReuse", before.ReSTIRDI.SpatialReuse,
                         after.ReSTIRDI.SpatialReuse);
            AppendChange(changes, "ReSTIRDISpatialNeighbours", before.ReSTIRDI.SpatialNeighbours,
                         after.ReSTIRDI.SpatialNeighbours);
            AppendChange(changes, "ReSTIRDISpatialRadiusPixels", before.ReSTIRDI.SpatialRadiusPixels,
                         after.ReSTIRDI.SpatialRadiusPixels);
            AppendChange(changes, "ReSTIRDISpatialPasses", before.ReSTIRDI.SpatialPasses,
                         after.ReSTIRDI.SpatialPasses);
            if (before.ReSTIRDI.BiasMode != after.ReSTIRDI.BiasMode)
            {
                std::ostringstream oss;
                oss << "ReSTIRDIBiasMode: " << ToString(before.ReSTIRDI.BiasMode) << " -> "
                    << ToString(after.ReSTIRDI.BiasMode);
                changes.emplace_back(oss.str());
            }
            AppendChange(changes, "ReSTIRDIEngagementMargin", before.ReSTIRDI.EngagementMargin,
                         after.ReSTIRDI.EngagementMargin);
            AppendChange(changes, "ReSTIRDIMaxRadianceClamp", before.ReSTIRDI.MaxRadianceClamp,
                         after.ReSTIRDI.MaxRadianceClamp);
            AppendChange(changes, "ReSTIRDIRayOriginNormalBias", before.ReSTIRDI.RayOriginNormalBias,
                         after.ReSTIRDI.RayOriginNormalBias);
            AppendChange(changes, "ReSTIRPTEnabled", before.ReSTIRPT.Enabled, after.ReSTIRPT.Enabled);
            AppendChange(changes, "ReSTIRPTTemporalReuse", before.ReSTIRPT.TemporalReuse, after.ReSTIRPT.TemporalReuse);
            AppendChange(changes, "ReSTIRPTSpatialReuse", before.ReSTIRPT.SpatialReuse, after.ReSTIRPT.SpatialReuse);
            AppendChange(changes, "ReSTIRPTInitialCandidates", before.ReSTIRPT.InitialCandidates, after.ReSTIRPT.InitialCandidates);
            AppendChange(changes, "ReSTIRPTMappingMask", before.ReSTIRPT.MappingMask, after.ReSTIRPT.MappingMask);
            AppendChange(changes, "ReSTIRPTSeed", before.ReSTIRPT.Seed, after.ReSTIRPT.Seed);
            AppendChange(changes, "ReSTIRPTSpatialRadius", before.ReSTIRPT.SpatialRadius, after.ReSTIRPT.SpatialRadius);
            AppendChange(changes, "ReSTIRPTConfidenceCap", before.ReSTIRPT.ConfidenceCap, after.ReSTIRPT.ConfidenceCap);
            AppendChange(changes, "ReSTIRPTRayEpsilon", before.ReSTIRPT.RayEpsilon, after.ReSTIRPT.RayEpsilon);
            AppendChange(changes, "ReSTIRPTNormalBias", before.ReSTIRPT.NormalBias, after.ReSTIRPT.NormalBias);
            AppendChange(changes, "ReSTIRPTMaxRayDistance", before.ReSTIRPT.MaxRayDistance, after.ReSTIRPT.MaxRayDistance);
            AppendChange(changes, "ReSTIRPTRadianceClamp", before.ReSTIRPT.RadianceClamp, after.ReSTIRPT.RadianceClamp);
            AppendChange(changes, "ReSTIRPTDebugView", static_cast<u32>(before.ReSTIRPT.DebugView), static_cast<u32>(after.ReSTIRPT.DebugView));
            AppendChange(changes, "ReSTIRGIEnabled", before.ReSTIRGI.Enabled, after.ReSTIRGI.Enabled);
            AppendChange(changes, "ReSTIRGIInitialCandidates", before.ReSTIRGI.InitialCandidates,
                         after.ReSTIRGI.InitialCandidates);
            AppendChange(changes, "ReSTIRGIDDGITail", before.ReSTIRGI.DDGITail, after.ReSTIRGI.DDGITail);
            AppendChange(changes, "ReSTIRGITemporalReuse", before.ReSTIRGI.TemporalReuse,
                         after.ReSTIRGI.TemporalReuse);
            AppendChange(changes, "ReSTIRGITemporalMCap", before.ReSTIRGI.TemporalMCap,
                         after.ReSTIRGI.TemporalMCap);
            AppendChange(changes, "ReSTIRGIMaxSampleAge", before.ReSTIRGI.MaxSampleAge,
                         after.ReSTIRGI.MaxSampleAge);
            AppendChange(changes, "ReSTIRGISpatialReuse", before.ReSTIRGI.SpatialReuse,
                         after.ReSTIRGI.SpatialReuse);
            AppendChange(changes, "ReSTIRGISpatialNeighbours", before.ReSTIRGI.SpatialNeighbours,
                         after.ReSTIRGI.SpatialNeighbours);
            AppendChange(changes, "ReSTIRGISpatialRadiusPixels", before.ReSTIRGI.SpatialRadiusPixels,
                         after.ReSTIRGI.SpatialRadiusPixels);
            AppendChange(changes, "ReSTIRGISpatialPasses", before.ReSTIRGI.SpatialPasses,
                         after.ReSTIRGI.SpatialPasses);
            AppendChange(changes, "ReSTIRGIReconnectionVisibility", before.ReSTIRGI.ReconnectionVisibility,
                         after.ReSTIRGI.ReconnectionVisibility);
            AppendChange(changes, "ReSTIRGISpatialReconnectionVisibility",
                         before.ReSTIRGI.SpatialReconnectionVisibility,
                         after.ReSTIRGI.SpatialReconnectionVisibility);
            AppendChange(changes, "ReSTIRGIMinReconnectionDistance", before.ReSTIRGI.MinReconnectionDistance,
                         after.ReSTIRGI.MinReconnectionDistance);
            AppendChange(changes, "ReSTIRGIMaxBounceDistance", before.ReSTIRGI.MaxBounceDistance,
                         after.ReSTIRGI.MaxBounceDistance);
            AppendChange(changes, "ReSTIRGIMaxRadianceClamp", before.ReSTIRGI.MaxRadianceClamp,
                         after.ReSTIRGI.MaxRadianceClamp);
            AppendChange(changes, "ReSTIRGIRayOriginNormalBias", before.ReSTIRGI.RayOriginNormalBias,
                         after.ReSTIRGI.RayOriginNormalBias);
            if (before.ReSTIRGI.BiasMode != after.ReSTIRGI.BiasMode)
            {
                std::ostringstream oss;
                oss << "ReSTIRGIBiasMode: " << ToString(before.ReSTIRGI.BiasMode) << " -> "
                    << ToString(after.ReSTIRGI.BiasMode);
                changes.push_back(oss.str());
            }
            if (before.ReSTIRGI.DebugView != after.ReSTIRGI.DebugView)
            {
                std::ostringstream oss;
                oss << "ReSTIRGIDebugView: " << ToString(before.ReSTIRGI.DebugView) << " -> "
                    << ToString(after.ReSTIRGI.DebugView);
                changes.push_back(oss.str());
            }
            if (before.ReSTIRDI.DebugView != after.ReSTIRDI.DebugView)
            {
                std::ostringstream oss;
                oss << "ReSTIRDIDebugView: " << ToString(before.ReSTIRDI.DebugView) << " -> "
                    << ToString(after.ReSTIRDI.DebugView);
                changes.emplace_back(oss.str());
            }
            AppendChange(changes, "AutoExposureEnabled", before.AutoExposureEnabled, after.AutoExposureEnabled);
            AppendChange(changes, "AutoExposureMinLogLuminance", before.AutoExposureMinLogLuminance, after.AutoExposureMinLogLuminance);
            AppendChange(changes, "AutoExposureMaxLogLuminance", before.AutoExposureMaxLogLuminance, after.AutoExposureMaxLogLuminance);
            AppendChange(changes, "AutoExposureSpeedUp", before.AutoExposureSpeedUp, after.AutoExposureSpeedUp);
            AppendChange(changes, "AutoExposureSpeedDown", before.AutoExposureSpeedDown, after.AutoExposureSpeedDown);
            AppendChange(changes, "AutoExposureCompensation", before.AutoExposureCompensation, after.AutoExposureCompensation);
            AppendChange(changes, "AutoExposureMinExposure", before.AutoExposureMinExposure, after.AutoExposureMinExposure);
            AppendChange(changes, "AutoExposureMaxExposure", before.AutoExposureMaxExposure, after.AutoExposureMaxExposure);

            AppendChange(changes, "BloomEnabled", before.BloomEnabled, after.BloomEnabled);
            AppendChange(changes, "BloomThreshold", before.BloomThreshold, after.BloomThreshold);
            AppendChange(changes, "BloomIntensity", before.BloomIntensity, after.BloomIntensity);
            AppendChange(changes, "BloomIterations", before.BloomIterations, after.BloomIterations);

            AppendChange(changes, "VignetteEnabled", before.VignetteEnabled, after.VignetteEnabled);
            AppendChange(changes, "VignetteIntensity", before.VignetteIntensity, after.VignetteIntensity);
            AppendChange(changes, "VignetteSmoothness", before.VignetteSmoothness, after.VignetteSmoothness);

            AppendChange(changes, "ChromaticAberrationEnabled", before.ChromaticAberrationEnabled, after.ChromaticAberrationEnabled);
            AppendChange(changes, "ChromaticAberrationIntensity", before.ChromaticAberrationIntensity, after.ChromaticAberrationIntensity);

            AppendChange(changes, "FXAAEnabled", before.FXAAEnabled, after.FXAAEnabled);
            AppendChange(changes, "CloudGroundFade", before.CloudGroundFade, after.CloudGroundFade);

            AppendChange(changes, "DOFEnabled", before.DOFEnabled, after.DOFEnabled);
            AppendChange(changes, "DOFFocusDistance", before.DOFFocusDistance, after.DOFFocusDistance);
            AppendChange(changes, "DOFFocusRange", before.DOFFocusRange, after.DOFFocusRange);
            AppendChange(changes, "DOFBokehRadius", before.DOFBokehRadius, after.DOFBokehRadius);

            AppendChange(changes, "MotionBlurEnabled", before.MotionBlurEnabled, after.MotionBlurEnabled);
            AppendChange(changes, "MotionBlurStrength", before.MotionBlurStrength, after.MotionBlurStrength);
            AppendChange(changes, "MotionBlurSamples", before.MotionBlurSamples, after.MotionBlurSamples);

            AppendChange(changes, "TAAEnabled", before.TAAEnabled, after.TAAEnabled);
            AppendChange(changes, "TAAFeedback", before.TAAFeedback, after.TAAFeedback);
            AppendChange(changes, "TAASharpness", before.TAASharpness, after.TAASharpness);

            AppendChange(changes, "CASEnabled", before.CASEnabled, after.CASEnabled);
            AppendChange(changes, "CASSharpness", before.CASSharpness, after.CASSharpness);

            if (before.Upscale != after.Upscale)
                AppendChange(changes, "Upscale", static_cast<i32>(before.Upscale), static_cast<i32>(after.Upscale));
            AppendChange(changes, "RCASSharpness", before.RCASSharpness, after.RCASSharpness);
            if (before.Technique != after.Technique)
                AppendChange(changes, "UpscaleTechnique", static_cast<i32>(before.Technique), static_cast<i32>(after.Technique));
            AppendChange(changes, "FSR2SharpeningEnabled", before.FSR2SharpeningEnabled, after.FSR2SharpeningEnabled);
            AppendChange(changes, "FSR2Sharpness", before.FSR2Sharpness, after.FSR2Sharpness);

            AppendChange(changes, "ColorGradingEnabled", before.ColorGradingEnabled, after.ColorGradingEnabled);

            if (before.ActiveAOTechnique != after.ActiveAOTechnique)
            {
                std::ostringstream oss;
                oss << "ActiveAOTechnique: " << AOTechniqueName(before.ActiveAOTechnique)
                    << " -> " << AOTechniqueName(after.ActiveAOTechnique);
                changes.emplace_back(oss.str());
            }

            AppendChange(changes, "SSAOEnabled", before.SSAOEnabled, after.SSAOEnabled);
            AppendChange(changes, "SSAORadius", before.SSAORadius, after.SSAORadius);
            AppendChange(changes, "SSAOBias", before.SSAOBias, after.SSAOBias);
            AppendChange(changes, "SSAOIntensity", before.SSAOIntensity, after.SSAOIntensity);
            AppendChange(changes, "SSAOSamples", before.SSAOSamples, after.SSAOSamples);
            AppendChange(changes, "SSAODebugView", before.SSAODebugView, after.SSAODebugView);

            AppendChange(changes, "GTAOEnabled", before.GTAOEnabled, after.GTAOEnabled);
            AppendChange(changes, "GTAORadius", before.GTAORadius, after.GTAORadius);
            AppendChange(changes, "GTAOPower", before.GTAOPower, after.GTAOPower);
            AppendChange(changes, "GTAODenoiseEnabled", before.GTAODenoiseEnabled, after.GTAODenoiseEnabled);
            AppendChange(changes, "GTAODenoisePasses", before.GTAODenoisePasses, after.GTAODenoisePasses);
            AppendChange(changes, "GTAODebugView", before.GTAODebugView, after.GTAODebugView);

            AppendChange(changes, "SphereProxyAOEnabled", before.SphereProxyAOEnabled, after.SphereProxyAOEnabled);
            AppendChange(changes, "SphereProxyAOStrength", before.SphereProxyAOStrength, after.SphereProxyAOStrength);
            AppendChange(changes, "SphereProxyAOMaxProxies", before.SphereProxyAOMaxProxies, after.SphereProxyAOMaxProxies);
            AppendChange(changes, "SphereProxyAOMaxRadius", before.SphereProxyAOMaxRadius, after.SphereProxyAOMaxRadius);
            AppendChange(changes, "SphereProxyAOInfluenceScale", before.SphereProxyAOInfluenceScale, after.SphereProxyAOInfluenceScale);
            AppendChange(changes, "SphereProxyAOMaxOcclusion", before.SphereProxyAOMaxOcclusion, after.SphereProxyAOMaxOcclusion);
            AppendChange(changes, "SphereProxyAODebugView", before.SphereProxyAODebugView, after.SphereProxyAODebugView);

            AppendChange(changes, "VRCSEnabled", before.VRCSEnabled, after.VRCSEnabled);
            AppendChange(changes, "VRCSGTAO", before.VRCSGTAO, after.VRCSGTAO);
            AppendChange(changes, "VRCSAllow4x4", before.VRCSAllow4x4, after.VRCSAllow4x4);
            AppendChange(changes, "VRCSDepthThreshold", before.VRCSDepthThreshold, after.VRCSDepthThreshold);
            AppendChange(changes, "VRCSNormalThreshold", before.VRCSNormalThreshold, after.VRCSNormalThreshold);
            AppendChange(changes, "VRCSLumaThreshold", before.VRCSLumaThreshold, after.VRCSLumaThreshold);
            AppendChange(changes, "VRCS4x4ToleranceScale", before.VRCS4x4ToleranceScale,
                         after.VRCS4x4ToleranceScale);
            AppendChange(changes, "VRCSDebugOverlay", before.VRCSDebugOverlay, after.VRCSDebugOverlay);

            AppendChange(changes, "SSREnabled", before.SSREnabled, after.SSREnabled);
            AppendChange(changes, "SSRIntensity", before.SSRIntensity, after.SSRIntensity);
            AppendChange(changes, "SSRMaxDistance", before.SSRMaxDistance, after.SSRMaxDistance);
            AppendChange(changes, "SSRThickness", before.SSRThickness, after.SSRThickness);
            AppendChange(changes, "SSRStride", before.SSRStride, after.SSRStride);
            AppendChange(changes, "SSRMaxSteps", before.SSRMaxSteps, after.SSRMaxSteps);
            AppendChange(changes, "SSRBinarySearchSteps", before.SSRBinarySearchSteps, after.SSRBinarySearchSteps);
            AppendChange(changes, "SSRMaxRoughness", before.SSRMaxRoughness, after.SSRMaxRoughness);
            AppendChange(changes, "SSREdgeFade", before.SSREdgeFade, after.SSREdgeFade);
            AppendChange(changes, "SSRDebugView", before.SSRDebugView, after.SSRDebugView);
            AppendChange(changes, "SSRTemporalResolve", before.SSRTemporalResolve, after.SSRTemporalResolve);
            AppendChange(changes, "SSRTemporalFeedback", before.SSRTemporalFeedback, after.SSRTemporalFeedback);
            AppendChange(changes, "SSRPreBlurRadius", before.SSRPreBlurRadius, after.SSRPreBlurRadius);
            AppendChange(changes, "SSRPostBlurRadius", before.SSRPostBlurRadius, after.SSRPostBlurRadius);

            AppendChange(changes, "SSGIEnabled", before.SSGIEnabled, after.SSGIEnabled);
            AppendChange(changes, "SSGIIntensity", before.SSGIIntensity, after.SSGIIntensity);
            AppendChange(changes, "SSGIMaxDistance", before.SSGIMaxDistance, after.SSGIMaxDistance);
            AppendChange(changes, "SSGIThickness", before.SSGIThickness, after.SSGIThickness);
            AppendChange(changes, "SSGIStride", before.SSGIStride, after.SSGIStride);
            AppendChange(changes, "SSGIMaxSteps", before.SSGIMaxSteps, after.SSGIMaxSteps);
            AppendChange(changes, "SSGIRayCount", before.SSGIRayCount, after.SSGIRayCount);
            AppendChange(changes, "SSGIEdgeFade", before.SSGIEdgeFade, after.SSGIEdgeFade);
            AppendChange(changes, "SSGIDebugView", before.SSGIDebugView, after.SSGIDebugView);
            AppendChange(changes, "SSGITemporalResolve", before.SSGITemporalResolve, after.SSGITemporalResolve);
            AppendChange(changes, "SSGITemporalFeedback", before.SSGITemporalFeedback, after.SSGITemporalFeedback);
            AppendChange(changes, "SSGIHalfResolution", before.SSGIHalfResolution, after.SSGIHalfResolution);
            AppendChange(changes, "SSGIRayDistribution", before.SSGIRayDistribution, after.SSGIRayDistribution);
            AppendChange(changes, "SSGIPreBlurRadius", before.SSGIPreBlurRadius, after.SSGIPreBlurRadius);
            AppendChange(changes, "SSGIPostBlurRadius", before.SSGIPostBlurRadius, after.SSGIPostBlurRadius);

            AppendChange(changes, "ContactShadowEnabled", before.ContactShadowEnabled, after.ContactShadowEnabled);
            AppendChange(changes, "ContactShadowIntensity", before.ContactShadowIntensity, after.ContactShadowIntensity);
            AppendChange(changes, "ContactShadowMaxDistance", before.ContactShadowMaxDistance, after.ContactShadowMaxDistance);
            AppendChange(changes, "ContactShadowThickness", before.ContactShadowThickness, after.ContactShadowThickness);
            AppendChange(changes, "ContactShadowStride", before.ContactShadowStride, after.ContactShadowStride);
            AppendChange(changes, "ContactShadowMaxSteps", before.ContactShadowMaxSteps, after.ContactShadowMaxSteps);
            AppendChange(changes, "ContactShadowBias", before.ContactShadowBias, after.ContactShadowBias);
            AppendChange(changes, "ContactShadowEdgeFade", before.ContactShadowEdgeFade, after.ContactShadowEdgeFade);
            AppendChange(changes, "ContactShadowDebugView", before.ContactShadowDebugView, after.ContactShadowDebugView);

            SettingsChangeLog::EmitLog("PostProcessSettingsPanel", changes);
        }
    } // namespace

    void PostProcessSettingsPanel::OnImGuiRender(bool* p_open)
    {
        OLO_PROFILE_FUNCTION();

        ImGui::Begin("Post Processing", p_open);

        const PostProcessSettings settingsBefore = Renderer3D::GetPostProcessSettings();

        // Snapshot all renderer settings before any UI for undo tracking
        if (m_CommandHistory && !m_IsEditing)
        {
            m_Snapshot = PostProcessFullSnapshot::Capture();
        }

        DrawToneMappingSection();
        DrawAOSection();
        DrawSSRSection();
        DrawSSGISection();
        DrawContactShadowSection();
        DrawSkinDiffusionSection();
        DrawSnowSection();
        DrawWindSection();
        DrawSnowAccumulationSection();
        DrawSnowEjectaSection();
        DrawPrecipitationSection();
        DrawFogSection();
        DrawBloomSection();
        DrawVignetteSection();
        DrawChromaticAberrationSection();
        DrawColorGradingSection();
        DrawFXAASection();
        DrawCloudSection();
        DrawTAASection();
        DrawUpscaleSection();
        DrawCASSection();
        DrawDOFSection();
        DrawMotionBlurSection();
        DrawAccessibilitySection();
        DrawDisplayOutputSection();

        // Forward+ controls moved to RendererSettingsPanel

        // Undo tracking: detect changes and push command when editing ends
        if (m_CommandHistory && m_Snapshot)
        {
            auto current = PostProcessFullSnapshot::Capture();
            const bool changed = (*m_Snapshot != current);

            if (changed && !m_IsEditing)
            {
                m_IsEditing = true;
            }

            if (m_IsEditing && ::GImGui->ActiveId == 0)
            {
                if (changed)
                {
                    m_CommandHistory->PushAlreadyExecuted(
                        std::make_unique<PostProcessFullChangeCommand>(*m_Snapshot, current));
                }
                m_IsEditing = false;
            }
        }

        const PostProcessSettings settingsAfter = Renderer3D::GetPostProcessSettings();
        LogPostProcessSettingsChanges(settingsBefore, settingsAfter);

        ImGui::End();
    }

    void PostProcessSettingsPanel::DrawToneMappingSection() const
    {
        auto& settings = Renderer3D::GetPostProcessSettings();

        if (ImGui::CollapsingHeader("Tone Mapping", ImGuiTreeNodeFlags_DefaultOpen))
        {
            ImGui::Indent();

            const char* tonemapItems[] = { "None", "Reinhard", "ACES", "Uncharted2", "AgX" };
            if (int currentTonemap = static_cast<int>(std::to_underlying(settings.Tonemap)); ImGui::Combo("Operator", &currentTonemap, tonemapItems, IM_ARRAYSIZE(tonemapItems)))
            {
                settings.Tonemap = static_cast<TonemapOperator>(currentTonemap);
            }

            ImGui::BeginDisabled(settings.AutoExposureEnabled);
            ImGui::DragFloat("Exposure", &settings.Exposure, 0.01f, 0.0f, 20.0f, "%.2f");
            ImGui::EndDisabled();
            ImGui::DragFloat("Gamma", &settings.Gamma, 0.01f, 0.1f, 5.0f, "%.2f");

            ImGui::Separator();
            ImGui::Checkbox("Auto Exposure (Eye Adaptation)", &settings.AutoExposureEnabled);
            if (settings.AutoExposureEnabled)
            {
                ImGui::Indent();
                ImGui::TextDisabled("Histogram metering drives exposure; the manual Exposure value is ignored.");
                ImGui::DragFloat("EV Compensation", &settings.AutoExposureCompensation, 0.05f, -8.0f, 8.0f, "%.2f EV");
                // AlwaysClamp so Ctrl+Click text entry can't push a value past
                // its sibling-derived bound and invert min/max.
                ImGui::DragFloat("Min Log Luminance", &settings.AutoExposureMinLogLuminance, 0.1f, -16.0f, settings.AutoExposureMaxLogLuminance - 0.1f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
                ImGui::DragFloat("Max Log Luminance", &settings.AutoExposureMaxLogLuminance, 0.1f, settings.AutoExposureMinLogLuminance + 0.1f, 16.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
                ImGui::DragFloat("Adapt Speed (brighten)", &settings.AutoExposureSpeedUp, 0.05f, 0.0f, 20.0f, "%.2f");
                ImGui::DragFloat("Adapt Speed (darken)", &settings.AutoExposureSpeedDown, 0.05f, 0.0f, 20.0f, "%.2f");
                ImGui::DragFloat("Min Exposure", &settings.AutoExposureMinExposure, 0.005f, 0.001f, settings.AutoExposureMaxExposure, "%.3f", ImGuiSliderFlags_AlwaysClamp);
                ImGui::DragFloat("Max Exposure", &settings.AutoExposureMaxExposure, 0.05f, settings.AutoExposureMinExposure, 64.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                ImGui::Unindent();
            }

            ImGui::Unindent();
        }
    }

    void PostProcessSettingsPanel::DrawBloomSection() const
    {
        auto& settings = Renderer3D::GetPostProcessSettings();

        if (ImGui::CollapsingHeader("Bloom"))
        {
            ImGui::Indent();

            ImGui::Checkbox("Enable##Bloom", &settings.BloomEnabled);

            if (settings.BloomEnabled)
            {
                ImGui::DragFloat("Threshold", &settings.BloomThreshold, 0.01f, 0.0f, 10.0f, "%.2f");
                ImGui::DragFloat("Intensity##Bloom", &settings.BloomIntensity, 0.01f, 0.0f, 5.0f, "%.2f");
                ImGui::SliderInt("Iterations", &settings.BloomIterations, 1, 8);
            }

            ImGui::Unindent();
        }
    }

    void PostProcessSettingsPanel::DrawSSRSection() const
    {
        auto& settings = Renderer3D::GetPostProcessSettings();

        if (ImGui::CollapsingHeader("Screen-Space Reflections"))
        {
            ImGui::Indent();

            ImGui::Checkbox("Enable##SSR", &settings.SSREnabled);
            ImGui::TextDisabled("Deferred rendering path only");

            if (settings.SSREnabled)
            {
                ImGui::DragFloat("Intensity##SSR", &settings.SSRIntensity, 0.01f, 0.0f, 4.0f, "%.2f");
                ImGui::DragFloat("Max Distance##SSR", &settings.SSRMaxDistance, 0.5f, 0.1f, 500.0f, "%.1f");
                ImGui::DragFloat("Thickness##SSR", &settings.SSRThickness, 0.01f, 0.001f, 10.0f, "%.3f");
                ImGui::DragFloat("Stride##SSR", &settings.SSRStride, 0.01f, 0.001f, 5.0f, "%.3f");
                ImGui::SliderInt("Max Steps##SSR", &settings.SSRMaxSteps, 1, 256);
                ImGui::SliderInt("Refine Steps##SSR", &settings.SSRBinarySearchSteps, 0, 16);
                ImGui::SliderFloat("Max Roughness##SSR", &settings.SSRMaxRoughness, 0.0f, 1.0f, "%.2f");
                ImGui::SliderFloat("Edge Fade##SSR", &settings.SSREdgeFade, 0.0f, 0.5f, "%.2f");
                ImGui::Checkbox("Debug View (reflection only)##SSR", &settings.SSRDebugView);
                ImGui::Checkbox("Temporal Resolve##SSR", &settings.SSRTemporalResolve);
                // AlwaysClamp so Ctrl+Click text entry cannot push feedback past the
                // 0.98 ceiling OloTemporalBlend enforces anyway.
                ImGui::SliderFloat("Temporal Feedback##SSR", &settings.SSRTemporalFeedback, 0.0f, 0.98f,
                                   "%.2f", ImGuiSliderFlags_AlwaysClamp);

                // Denoiser chain (issue #708). SSR takes only the two spatial
                // stages; SSRRenderPass's header says which of the other three
                // did not transfer from SSGI and why.
                ImGui::SeparatorText("Denoiser chain");
                ImGui::SliderFloat("Pre-Blur Radius##SSR", &settings.SSRPreBlurRadius, 0.0f,
                                   kScreenSpaceMaxDenoiseRadius, "%.1f px", ImGuiSliderFlags_AlwaysClamp);
                ImGui::SliderFloat("Post-Blur Radius##SSR", &settings.SSRPostBlurRadius, 0.0f,
                                   kScreenSpaceMaxDenoiseRadius, "%.1f px", ImGuiSliderFlags_AlwaysClamp);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Both radii are scaled per pixel by ROUGHNESS, so a mirror is\n"
                                      "never filtered no matter what these say.");
            }

            // The ray-query tier (issue #1057) lives under the SSR header
            // because it is the tier immediately BELOW SSR in the hierarchy of
            // ADR 0020, and it only means anything next to it: it answers
            // exactly the pixels SSR cannot (off-screen and occluded) and
            // composites UNDER SSR, so a pixel SSR already owns is untouched.
            ImGui::SeparatorText("Ray-query tier (hardware RT)");
            auto& rt = settings.RayTracedReflection;
            ImGui::Checkbox("Enable##RTReflection", &rt.Enabled);
            ImGui::TextDisabled("Deferred path + a ray-tracing device only");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Fills the gap SSR structurally cannot: reflections of\n"
                                  "geometry that is off screen or hidden behind something.\n"
                                  "Where it is unavailable the hierarchy collapses to exactly\n"
                                  "today's SSR + probe/IBL and says why in the log.");

            if (rt.Enabled)
            {
                ImGui::DragFloat("Intensity##RTReflection", &rt.Intensity, 0.01f, 0.0f, 4.0f, "%.2f");
                ImGui::DragFloat("Max Ray Distance##RTReflection", &rt.MaxRayDistance, 0.5f, 0.1f, 500.0f, "%.1f m");
                ImGui::DragFloat("Normal Bias##RTReflection", &rt.RayOriginNormalBias, 0.001f, 0.0f, 1.0f, "%.3f m");

                ImGui::SliderFloat("Roughness Gate Start##RTReflection", &rt.RoughnessGateStart, 0.0f, 1.0f,
                                   "%.2f", ImGuiSliderFlags_AlwaysClamp);
                ImGui::SliderFloat("Roughness Gate End##RTReflection", &rt.RoughnessGateEnd, 0.0f, 1.0f,
                                   "%.2f", ImGuiSliderFlags_AlwaysClamp);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Rays are spent only where the specular lobe is narrow\n"
                                      "enough for one of them to mean something. Above the end\n"
                                      "of the gate the tier reports zero confidence and the\n"
                                      "probes answer, which is the right trade: a ray budget\n"
                                      "buys nothing on a rough surface.");

                ImGui::Checkbox("Trace Sun Shadow Ray##RTReflection", &rt.TraceSunShadowRay);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("A second visibility ray per hit, so a reflected surface\n"
                                      "standing in shadow is not lit as if it were in the open.\n"
                                      "Off roughly halves the tier's ray count.");

                ImGui::SliderFloat("Sky Ambient LOD##RTReflection", &rt.SkyAmbientLod, 0.0f, 8.0f, "%.1f",
                                   ImGuiSliderFlags_AlwaysClamp);

                ImGui::Checkbox("Tier Debug View##RTReflection", &rt.TierDebugView);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Which tier answered each pixel:\n"
                                      "  magenta = planar     green = SSR\n"
                                      "  orange  = ray query  blue  = probe/IBL\n"
                                      "Needs SSR enabled: the view is composited in SSR's\n"
                                      "composite draw, the one point in the frame where every\n"
                                      "tier's confidence is known at once.");

                // What the tier actually did last frame. Read only while the
                // tier is ENABLED: a disabled pass may not execute at all, so
                // its stats would be whatever the last armed frame left, and a
                // stale "stood down" shown while the feature is off reads as a
                // live failure. Same rule the ray-traced shadow counters follow.
                if (const RayTracedReflectionPass* pass = Renderer3D::GetRayTracedReflectionPass();
                    pass != nullptr)
                {
                    const ReflectionTierStats& stats = pass->GetStats();
                    ImGui::Separator();
                    if (stats.RayQueryTierActive)
                    {
                        // An upper bound, and labelled as one: pixels above the
                        // roughness gate or at sky depth dispatch no ray, and
                        // only a GPU counter could say how many actually did.
                        ImGui::Text("reflection rays <= %llu / frame",
                                    static_cast<unsigned long long>(stats.ReflectionRaysDispatchedUpperBound));
                    }
                    else
                    {
                        ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "stood down - %s",
                                           std::string(ToString(stats.Fallback)).c_str());
                    }
                }

                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Hits use material maps filtered by the ray footprint.\n"
                                      "Hit lighting includes emission, the sun and diffuse sky light.");
            }

            ImGui::Unindent();
        }
    }

    void PostProcessSettingsPanel::DrawSSGISection() const
    {
        auto& settings = Renderer3D::GetPostProcessSettings();

        // The GPU reference path tracer (issue #1055). Its own header rather
        // than a tier under SSR: it is not a tier at all, it REPLACES the
        // rasterised colour with the oracle the tiers are measured against.
        if (ImGui::CollapsingHeader("GPU Path Tracer (reference)"))
        {
            ImGui::Indent();
            auto& pt = settings.GpuPathTracer;
            ImGui::Checkbox("Enable##GpuPathTracer", &pt.Enabled);
            ImGui::TextDisabled("A ray-tracing device only; replaces the scene colour");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("A progressive ray-query path tracer structured to match the\n"
                                  "CPU reference tracer term by term. Not a shipping tier: the\n"
                                  "oracle the roadmap's later tiers are validated against.\n"
                                  "Where it is unavailable the rasterised frame shows and the\n"
                                  "log says why.");

            if (pt.Enabled)
            {
                // A u32 drag over the WHOLE u32 range. DragInt would clamp the
                // default seed (0x9e3779b9 > INT32_MAX) and rewrite it on the
                // first touch — a silently different sequence from the CPU
                // reference the seed is meant to share.
                const auto dragU32 = [](const char* label, u32& value, u32 lo, u32 hi)
                {
                    ImGui::DragScalar(label, ImGuiDataType_U32, &value, 1.0f, &lo, &hi, "%u",
                                      ImGuiSliderFlags_AlwaysClamp);
                };
                using namespace GpuPathTracerLimits;

                dragU32("Samples / Frame##GpuPathTracer", pt.SamplesPerFrame, 1u, kGpuPathTracerMaxSamplesPerFrame);
                dragU32("Max Samples (0 = unbounded)##GpuPathTracer", pt.MaxSamples, 0u, kMaxSamplesCap);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("A fixed cap makes a run reproducible: N frames at 1 spp and\n"
                                      "1 frame at N spp accumulate the SAME sample indices.");
                dragU32("Max Bounces##GpuPathTracer", pt.MaxBounces, 1u, kGpuPathTracerMaxBounces);
                dragU32("Russian Roulette Start (0 = off)##GpuPathTracer", pt.RussianRouletteStartBounce, 0u,
                        kGpuPathTracerMaxBounces);
                dragU32("Seed##GpuPathTracer", pt.Seed, 0u, UINT32_MAX);
                ImGui::Checkbox("Next-Event Estimation##GpuPathTracer", &pt.EnableNextEventEstimation);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Off is pure BSDF sampling: still unbiased, far noisier,\n"
                                      "and the cross-check that proves the MIS weights are not biased.");
                ImGui::Checkbox("Sample Material Textures##GpuPathTracer", &pt.SampleTextures);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Albedo, metallic-roughness, normal and emissive maps at level 0, and\n"
                                      "alpha MASK on the ray. Off shades from the material factors alone:\n"
                                      "the A/B for a texture disagreement with the CPU reference.");
                // AlwaysClamp on every drag here: Ctrl+Click text entry must
                // not push a value past the limits the sanitizer enforces on
                // load, or the panel would show a number the tracer never uses.
                ImGui::DragFloat("Radiance Clamp (0 = off)##GpuPathTracer", &pt.MaxRadianceClamp, 0.1f, 0.0f,
                                 kMaxRadianceClamp, "%.1f", ImGuiSliderFlags_AlwaysClamp);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("A clamp is a BIAS. Keep it off for anything that claims to be ground truth.");
                ImGui::DragFloat("Ray Epsilon##GpuPathTracer", &pt.RayEpsilon, 0.0001f, kMinRayEpsilon, kMaxRayEpsilon,
                                 "%.5f m", ImGuiSliderFlags_AlwaysClamp);
                ImGui::DragFloat("Max Ray Distance##GpuPathTracer", &pt.MaxRayDistance, 10.0f, kMinRayDistance,
                                 kMaxRayDistance, "%.0f m", ImGuiSliderFlags_AlwaysClamp);
                ImGui::ColorEdit3("Uniform Environment##GpuPathTracer", &pt.UniformEnvironmentRadiance.x,
                                  ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Radiance arriving from every direction a ray escapes into —\n"
                                      "the furnace lever, and the only environment the CPU reference has.");
                ImGui::DragFloat("Environment Cube Intensity##GpuPathTracer", &pt.EnvironmentCubeIntensity, 0.01f,
                                 0.0f, kMaxEnvironmentCubeIntensity, "%.2f", ImGuiSliderFlags_AlwaysClamp);

                // The names come from the enum's own ToString, so a view added
                // there shows up here without a second list to keep in step.
                if (ImGui::BeginCombo("View##GpuPathTracer", std::string(ToString(pt.DebugView)).c_str()))
                {
                    for (u32 i = 0; i < std::to_underlying(GpuPathTracerDebugView::Count); ++i)
                    {
                        const auto view = static_cast<GpuPathTracerDebugView>(i);
                        if (ImGui::Selectable(std::string(ToString(view)).c_str(), view == pt.DebugView))
                            pt.DebugView = view;
                    }
                    ImGui::EndCombo();
                }
                if (pt.DebugView == GpuPathTracerDebugView::SampleCount)
                    ImGui::DragFloat("Sample Count Scale##GpuPathTracer", &pt.SampleCountDisplayScale, 0.0001f, 0.0f,
                                     kMaxSampleCountDisplayScale, "%.5f", ImGuiSliderFlags_AlwaysClamp);
                if (pt.DebugView == GpuPathTracerDebugView::Variance)
                    ImGui::DragFloat("Variance Scale##GpuPathTracer", &pt.VarianceDisplayScale, 1.0f, 0.0f,
                                     kMaxVarianceDisplayScale, "%.0f", ImGuiSliderFlags_AlwaysClamp);

                // What the tracer actually did last frame. Read only while it
                // is ENABLED, for the reason the tiers give: a disabled pass
                // may not execute at all and its counters would be stale.
                if (const GpuPathTracerPass* pass = Renderer3D::GetGpuPathTracerPass(); pass != nullptr)
                {
                    const GpuPathTracerStats& stats = pass->GetStats();
                    ImGui::Separator();
                    if (stats.Active)
                    {
                        ImGui::Text("%u samples / pixel accumulated (+%u this frame)",
                                    stats.AccumulatedSamplesPerPixel, stats.SamplesTracedThisFrame);
                        ImGui::Text("rays <= %llu / frame", static_cast<unsigned long long>(stats.RaysDispatchedUpperBound));
                        ImGui::Text("%u emissive triangles (%.2f m^2), %u punctual lights, %u sphere lights",
                                    stats.EmissiveTriangles, stats.EmissiveTotalArea, stats.PunctualLights,
                                    stats.SphereAreaLights);
                        if (stats.ConsecutiveRestarts > 1)
                            ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f),
                                               "restarted %u frames in a row - something invalidates it every frame",
                                               stats.ConsecutiveRestarts);
                        if (stats.PunctualLightsBeyondShaderBound > 0)
                            ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f),
                                               "%u punctual lights past the shader's %u-slot bound are NOT traced",
                                               stats.PunctualLightsBeyondShaderBound, kGpuPathTracerMaxLights);
                        if (stats.EmissiveTableUnaddressable)
                            ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f),
                                               "emissive table has no device address - NEE sees no area lights");
                        if (stats.TexturesAvailable)
                            ImGui::Text("material textures sampled (level 0), alpha mask honoured");
                        if (stats.HitsShadedUntextured)
                            ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f),
                                               "hits shaded UNTEXTURED - textures off or the backend cannot index the heap");
                        if (stats.MaskedGeometryTracedAsSolid)
                            ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "masked geometry traced as solid");
                        if (stats.MaterialTexturesUnresolved > 0)
                            ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f),
                                               "%u material textures could not be resolved to the heap and shade flat",
                                               stats.MaterialTexturesUnresolved);
                    }
                    else
                    {
                        ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "stood down - %s",
                                           std::string(ToString(stats.Fallback)).c_str());
                    }
                }
            }
            ImGui::Unindent();
        }

        // ReSTIR DI (issue #1140, #979 Phase 3). Its own header, above SSGI,
        // because it is a DIRECT lighting tier: it replaces the deferred
        // lighting pass's punctual and area-light loop, and everything below
        // here is a different term.
        if (ImGui::CollapsingHeader("ReSTIR Direct Illumination"))
        {
            ImGui::Indent();
            auto& restir = settings.ReSTIRDI;
            ImGui::Checkbox("Enable##ReSTIRDI", &restir.Enabled);
            ImGui::TextDisabled("Deferred path, ray-tracing device only; replaces the direct term");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Screen-space reservoir resampling over the whole emitter set, for\n"
                                  "many-light and emissive direct illumination. It still stands DOWN\n"
                                  "unless the scene has more emitters than clustered lighting can\n"
                                  "sample; the reason is printed below. Clustered lighting, shadow\n"
                                  "maps, DDGI and SSGI all stay where they are.");

            if (restir.Enabled)
            {
                const auto dragU32 = [](const char* label, u32& value, u32 lo, u32 hi)
                {
                    ImGui::DragScalar(label, ImGuiDataType_U32, &value, 1.0f, &lo, &hi, "%u",
                                      ImGuiSliderFlags_AlwaysClamp);
                };

                dragU32("Initial Candidates##ReSTIRDI", restir.InitialCandidates, 1u,
                        kReSTIRDIMaxInitialCandidates);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("RIS candidates drawn per pixel per frame. THE knob this tier exists\n"
                                      "for: it is what lets a thousand-light scene cost what a\n"
                                      "thirty-two-light one does.");

                ImGui::Checkbox("Visibility Reuse##ReSTIRDI", &restir.VisibilityReuse);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("One shadow ray on the surviving candidate. OFF LEAKS LIGHT through\n"
                                      "occluders, because the target function is unshadowed and the\n"
                                      "unshadowed sample then propagates through temporal and spatial\n"
                                      "reuse. It exists to isolate the resampling cost when profiling.");

                ImGui::Separator();
                ImGui::Checkbox("Temporal Reuse##ReSTIRDI", &restir.TemporalReuse);
                if (restir.TemporalReuse)
                {
                    ImGui::DragFloat("M Cap##ReSTIRDI", &restir.TemporalMCap, 1.0f, 1.0f,
                                     kReSTIRDIMaxTemporalMCap, "%.0f", ImGuiSliderFlags_AlwaysClamp);
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("Bounds how long a stale sample survives a change in the scene.\n"
                                          "Too high and the lighting visibly lags a light that moves under\n"
                                          "a still camera - the one event the #976 validity layer cannot\n"
                                          "catch, because the receiving surface did not change.");
                }

                ImGui::Separator();
                ImGui::Checkbox("Spatial Reuse##ReSTIRDI", &restir.SpatialReuse);
                if (restir.SpatialReuse)
                {
                    dragU32("Neighbours##ReSTIRDI", restir.SpatialNeighbours, 0u, kReSTIRDIMaxSpatialNeighbours);
                    ImGui::DragFloat("Radius (px)##ReSTIRDI", &restir.SpatialRadiusPixels, 0.5f, 1.0f, 128.0f,
                                     "%.1f", ImGuiSliderFlags_AlwaysClamp);
                    dragU32("Passes##ReSTIRDI", restir.SpatialPasses, 1u, 4u);
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("Two passes at a small radius reach further than one at a large\n"
                                          "radius, and keep the shift Jacobian better conditioned.");
                }

                ImGui::Separator();
                // The names come from the enum's own ToString, so a mode added
                // there shows up here without a second list to keep in step.
                if (ImGui::BeginCombo("Bias Mode##ReSTIRDI", std::string(ToString(restir.BiasMode)).c_str()))
                {
                    for (u32 i = 0; i < std::to_underlying(ReSTIR::BiasMode::Count); ++i)
                    {
                        const auto mode = static_cast<ReSTIR::BiasMode>(i);
                        if (ImGui::Selectable(std::string(ToString(mode)).c_str(), mode == restir.BiasMode))
                            restir.BiasMode = mode;
                    }
                    ImGui::EndCombo();
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("1/M is cheap and BIASED wherever the combined reservoirs do not\n"
                                      "share a domain - which spatial neighbours never do. The bias\n"
                                      "darkens exactly the pixels reuse helps most, so it is not an\n"
                                      "offset an exposure tweak could hide. The MIS-weighted mode is\n"
                                      "the generalised balance heuristic: unbiased, and one target\n"
                                      "evaluation per neighbour PAIR.");

                dragU32("Engagement Margin##ReSTIRDI", restir.EngagementMargin, 0u, 4096u);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("How many emitters beyond what clustered lighting samples the scene\n"
                                      "needs before this tier engages. The hysteresis that stops it\n"
                                      "toggling as one light drifts across the threshold.");

                ImGui::DragFloat("Radiance Clamp (0 = off)##ReSTIRDI", &restir.MaxRadianceClamp, 0.1f, 0.0f,
                                 1.0e6f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("A clamp is a BIAS. Keep it off for anything compared against the\n"
                                      "path tracer.");
                ImGui::DragFloat("Ray Normal Bias##ReSTIRDI", &restir.RayOriginNormalBias, 0.001f, 0.0f, 1.0f,
                                 "%.3f m", ImGuiSliderFlags_AlwaysClamp);

                if (ImGui::BeginCombo("View##ReSTIRDI", std::string(ToString(restir.DebugView)).c_str()))
                {
                    for (u32 i = 0; i < std::to_underlying(ReSTIRDIDebugView::Count); ++i)
                    {
                        const auto view = static_cast<ReSTIRDIDebugView>(i);
                        if (ImGui::Selectable(std::string(ToString(view)).c_str(), view == restir.DebugView))
                            restir.DebugView = view;
                    }
                    ImGui::EndCombo();
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Raw candidate, history validity, variance, reservoir M and W,\n"
                                      "sample family, and where the Jacobian or the clamp intervened.\n"
                                      "The roadmap's non-goal is explicit: a tier whose intermediate\n"
                                      "state cannot be looked at is one noisy sample plus an opaque\n"
                                      "denoiser.");

                // What the tier actually did last frame. Read only while it is
                // ENABLED, for the reason the tiers above give: a disabled pass
                // may not execute at all and its counters would be stale.
                if (const ReSTIRDIPass* pass = Renderer3D::GetReSTIRDIPass(); pass != nullptr)
                {
                    const ReSTIRDIStats& stats = pass->GetStats();
                    ImGui::Separator();
                    ImGui::Text("%u candidate emitters (%u punctual, %u sphere, %u emissive triangles)",
                                stats.Engagement.CandidateLightCount, stats.PunctualLights,
                                stats.SphereAreaLights, stats.EmissiveTriangles);
                    ImGui::Text("this tier draws %u candidates per pixel; it engages only above that plus the margin",
                                stats.Engagement.CandidateBudget);
                    if (stats.Active)
                    {
                        ImGui::Text("%s, reservoir layout v%u", std::string(ToString(stats.BiasMode)).c_str(),
                                    stats.ReservoirLayoutVersion);
                        ImGui::Text("%u initial candidates/px, %u spatial neighbours x %u pass(es)",
                                    stats.InitialCandidatesPerPixel, stats.SpatialNeighboursPerPixel,
                                    stats.SpatialPasses);
                        ImGui::Text("rays <= %llu / frame",
                                    static_cast<unsigned long long>(stats.RaysDispatchedUpperBound));
                        if (!stats.TemporalReuseRan)
                            ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f),
                                               "no reservoir history this frame - every pixel restarted");
                        if (!stats.VisibilityReuseRan)
                            ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f),
                                               "visibility reuse OFF - light leaks through occluders");
                        if (stats.LightsBeyondShaderBound > 0)
                            ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f),
                                               "%u lights past the shader's slot bound are NOT resampled",
                                               stats.LightsBeyondShaderBound);
                        if (stats.SettingsClamped > 0)
                            ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f),
                                               "settings were CLAMPED - the frame did less than was asked");
                    }
                    else
                    {
                        ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "stood down - %s",
                                           std::string(ToString(stats.Fallback)).c_str());
                    }
                }
            }
            ImGui::Unindent();
        }

        // ReSTIR GI (issue #1169, #979 Phase 3, second half). Its own header,
        // directly ABOVE the SSGI one, because the two own the SAME TERM: when
        // this tier is live it stands SSGI down, and putting them next to each
        // other is what makes that visible to someone dragging the SSGI slider
        // and seeing nothing happen.
        if (ImGui::CollapsingHeader("ReSTIR Path Tracing (experimental)"))
        {
            auto& pt = settings.ReSTIRPT;
            ImGui::Checkbox("Enable##ReSTIRPT", &pt.Enabled);
            ImGui::TextWrapped("Deferred Vulkan ray tracing. Three secondary vertices; replaces indirect diffuse and specular lighting. Transmission and sphere-area lights are unsupported.");
            ImGui::Checkbox("Temporal reuse##ReSTIRPT", &pt.TemporalReuse);
            ImGui::Checkbox("Spatial reuse##ReSTIRPT", &pt.SpatialReuse);
            int candidates = static_cast<int>(pt.InitialCandidates);
            if (ImGui::SliderInt("Candidates##ReSTIRPT", &candidates, 1, 8))
                pt.InitialCandidates = static_cast<u32>(candidates);
            const char* mappingNames[] = { "Reconnection", "Random replay", "Hybrid" };
            for (u32 i = 0; i < 3u; ++i)
            {
                bool enabled = (pt.MappingMask & (1u << i)) != 0u;
                if (ImGui::Checkbox(mappingNames[i], &enabled))
                    pt.MappingMask = enabled ? pt.MappingMask | (1u << i) : pt.MappingMask & ~(1u << i);
            }
            ImGui::SliderFloat("Spatial radius##ReSTIRPT", &pt.SpatialRadius, 1.0f, 32.0f);
            ImGui::SliderFloat("Confidence cap##ReSTIRPT", &pt.ConfidenceCap, 1.0f, 32.0f);
            ImGui::DragFloat("Biased radiance clamp (0 off)##ReSTIRPT", &pt.RadianceClamp, 0.1f, 0.0f, 1000000.0f);
            int view = static_cast<int>(pt.DebugView);
            if (ImGui::Combo("View##ReSTIRPT", &view, "Radiance\0Raw initial\0History validity\0Raw candidate variance\0Lineage\0Conditioning\0Clamp\0"))
                pt.DebugView = static_cast<ReSTIRPTDebugView>(view);
            pt = SanitizeReSTIRPTSettings(pt);
            if (const auto* pass = Renderer3D::GetReSTIRPTPass())
            {
                const auto& stats = pass->GetStats();
                ImGui::Text("%s", stats.Active ? "Active" : std::string(stats.FallbackReason).c_str());
                if (stats.CountersValid)
                    ImGui::Text("Frame %u: %u rays, %u shadow rays; %u nonfinite", stats.CounterFrame,
                                stats.Counters[0], stats.Counters[1], stats.Counters[13]);
            }
        }

        if (ImGui::CollapsingHeader("ReSTIR Global Illumination"))
        {
            ImGui::Indent();
            auto& gi = settings.ReSTIRGI;
            ImGui::Checkbox("Enable##ReSTIRGI", &gi.Enabled);
            ImGui::TextDisabled("Deferred path, ray-tracing device only; replaces the diffuse ambient");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("One-bounce diffuse indirect by reservoir reuse. It replaces the WHOLE\n"
                                  "diffuse ambient - the probe rung, the baked-lightmap rung and the\n"
                                  "sky-irradiance rung - and stands SSGI down while it runs, because\n"
                                  "all four estimate the same integral. DDGI is not switched off: the\n"
                                  "probe cache moves to the BOUNCE VERTEX and keeps supplying bounces\n"
                                  "2 and beyond, which one bounce cannot.");

            if (gi.Enabled)
            {
                const auto dragU32 = [](const char* label, u32& value, u32 lo, u32 hi)
                {
                    ImGui::DragScalar(label, ImGuiDataType_U32, &value, 1.0f, &lo, &hi, "%u",
                                      ImGuiSliderFlags_AlwaysClamp);
                };

                dragU32("Bounce Rays##ReSTIRGI", gi.InitialCandidates, 1u, kReSTIRGIMaxInitialCandidates);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Bounce rays per pixel per frame. Each costs a BOUNCE ray plus an\n"
                                      "NEE shadow ray at the vertex it finds, which is why the default\n"
                                      "is 1 where the DI tier's is 32: reuse, not candidate count, is\n"
                                      "what lowers the variance here.");

                ImGui::Checkbox("DDGI Tail##ReSTIRGI", &gi.DDGITail);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Read the probe cache AT THE BOUNCE VERTEX, as bounces 2 and\n"
                                      "beyond. Off makes this tier strictly one bounce: an indoor scene\n"
                                      "loses its multi-bounce fill and reads darker. A quality choice,\n"
                                      "never a correctness one - the cache is read at x1, never at the\n"
                                      "pixel, so it cannot double-count either way.");

                ImGui::Separator();
                ImGui::Checkbox("Temporal Reuse##ReSTIRGI", &gi.TemporalReuse);
                if (gi.TemporalReuse)
                {
                    ImGui::DragFloat("M Cap##ReSTIRGI", &gi.TemporalMCap, 1.0f, 1.0f,
                                     kReSTIRGIMaxTemporalMCap, "%.0f", ImGuiSliderFlags_AlwaysClamp);
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("How much of a pixel's estimate a stale sample can still claim.");
                    dragU32("Max Sample Age##ReSTIRGI", gi.MaxSampleAge, 1u,
                            ReSTIR::kMaxSampleAgeFrames);
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("Frames a sample may survive - a SECOND bound, not the same as\n"
                                          "the M cap. The history-validity test only looks at the\n"
                                          "RECEIVING surface, so a sample whose own vertex moved or was\n"
                                          "re-lit passes it every frame. Watch the Sample Age view.");
                }

                ImGui::Separator();
                ImGui::Checkbox("Spatial Reuse##ReSTIRGI", &gi.SpatialReuse);
                if (gi.SpatialReuse)
                {
                    dragU32("Neighbours##ReSTIRGI", gi.SpatialNeighbours, 0u, kReSTIRGIMaxSpatialNeighbours);
                    ImGui::DragFloat("Radius (px)##ReSTIRGI", &gi.SpatialRadiusPixels, 0.5f, 1.0f, 128.0f,
                                     "%.0f", ImGuiSliderFlags_AlwaysClamp);
                    dragU32("Passes##ReSTIRGI", gi.SpatialPasses, 1u, 4u);
                    ImGui::Checkbox("Per-Neighbour Reconnection Ray##ReSTIRGI",
                                    &gi.SpatialReconnectionVisibility);
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("Test each neighbour's sample vertex for visibility from THIS\n"
                                          "pixel. Costs one ray per neighbour and removes the residual\n"
                                          "light leak the default arm has - reuse can otherwise light a\n"
                                          "surface through a wall the neighbour's path never approached,\n"
                                          "smoothly, because reuse is spatially coherent.");
                }

                ImGui::Separator();
                if (ImGui::BeginCombo("Bias Mode##ReSTIRGI", std::string(ToString(gi.BiasMode)).c_str()))
                {
                    for (u32 i = 0; i < std::to_underlying(ReSTIR::BiasMode::Count); ++i)
                    {
                        const auto mode = static_cast<ReSTIR::BiasMode>(i);
                        const bool selected = gi.BiasMode == mode;
                        if (ImGui::Selectable(std::string(ToString(mode)).c_str(), selected))
                            gi.BiasMode = mode;
                        if (selected)
                            ImGui::SetItemDefaultFocus();
                    }
                    ImGui::EndCombo();
                }

                ImGui::Checkbox("Reconnection Ray##ReSTIRGI", &gi.ReconnectionVisibility);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("One ray from the pixel to its surviving sample's VERTEX. That\n"
                                      "segment never existed in the path that produced the sample, so\n"
                                      "without it reuse lights surfaces through walls. Off is for\n"
                                      "isolating the ray cost when profiling, not for shipping.");

                ImGui::DragFloat("Min Reconnection Distance##ReSTIRGI", &gi.MinReconnectionDistance, 0.005f,
                                 0.0f, 10.0f, "%.3f m", ImGuiSliderFlags_AlwaysClamp);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Below this a reuse is REJECTED rather than scaled: the squared\n"
                                      "distance to the vertex is in the Jacobian's denominator, so a\n"
                                      "vertex a centimetre away produces a firefly that temporal reuse\n"
                                      "then keeps alive. Watch the Reconnection Length view.");

                ImGui::DragFloat("Max Bounce Distance##ReSTIRGI", &gi.MaxBounceDistance, 1.0f, 0.1f,
                                 1.0e6f, "%.0f m", ImGuiSliderFlags_AlwaysClamp);
                ImGui::DragFloat("Radiance Clamp (0 = off)##ReSTIRGI", &gi.MaxRadianceClamp, 0.1f, 0.0f,
                                 1.0e6f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("A clamp is a BIAS. Leave it at 0 for anything compared against\n"
                                      "the path tracer.");
                ImGui::DragFloat("Ray Normal Bias##ReSTIRGI", &gi.RayOriginNormalBias, 0.001f, 0.0f, 1.0f,
                                 "%.3f", ImGuiSliderFlags_AlwaysClamp);

                if (ImGui::BeginCombo("View##ReSTIRGI", std::string(ToString(gi.DebugView)).c_str()))
                {
                    for (u32 i = 0; i < std::to_underlying(ReSTIRGIDebugView::Count); ++i)
                    {
                        const auto view = static_cast<ReSTIRGIDebugView>(i);
                        const bool selected = gi.DebugView == view;
                        if (ImGui::Selectable(std::string(ToString(view)).c_str(), selected))
                            gi.DebugView = view;
                        if (selected)
                            ImGui::SetItemDefaultFocus();
                    }
                    ImGui::EndCombo();
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("What lands on screen instead of the resampled radiance: the raw\n"
                                      "un-reused bounce, the history verdict, variance, reservoir\n"
                                      "lineage (M, W and AGE), the vertex's own radiance, how far the\n"
                                      "reconnection reaches, and where the Jacobian, the domain gate or\n"
                                      "the clamp intervened. The roadmap's non-goal is explicit: a tier\n"
                                      "whose intermediate state cannot be looked at is one noisy sample\n"
                                      "plus an opaque denoiser.");

                // What the tier actually did last frame. Read only while it is
                // ENABLED, for the reason the tiers above give: a disabled pass
                // may not execute at all and its counters would be stale.
                if (const ReSTIRGIPass* pass = Renderer3D::GetReSTIRGIPass(); pass != nullptr)
                {
                    const ReSTIRGIStats& stats = pass->GetStats();
                    ImGui::Separator();
                    ImGui::Text("%u lights, %u emissive triangles, environment %s",
                                stats.Engagement.LightCount, stats.Engagement.EmissiveTriangles,
                                stats.Engagement.EnvironmentAvailable ? "yes" : "no");
                    if (stats.Active)
                    {
                        ImGui::Text("%s, reservoir layout v%u", std::string(ToString(stats.BiasMode)).c_str(),
                                    stats.ReservoirLayoutVersion);
                        ImGui::Text("%u bounce rays/px, %u spatial neighbours x %u pass(es)",
                                    stats.InitialCandidatesPerPixel, stats.SpatialNeighboursPerPixel,
                                    stats.SpatialPasses);
                        ImGui::Text("rays <= %llu / frame",
                                    static_cast<unsigned long long>(stats.RaysDispatchedUpperBound));
                        // THE HAND-OFF, said in one line, because it is the thing
                        // a user staring at a too-bright or too-dark room needs.
                        ImGui::Text("indirect diffuse: %s at the pixel, probe cache %s",
                                    stats.Sources.ReSTIRGIAtPrimary ? "ReSTIR GI" : "probe ladder",
                                    stats.Sources.DDGIAtSecondary ? "at the bounce vertex"
                                                                  : "not read");
                        if (stats.SSGIStoodDown > 0)
                            ImGui::TextColored(ImVec4(0.6f, 0.8f, 1.0f, 1.0f),
                                               "SSGI stood down - this tier owns the term");
                        if (!stats.TemporalReuseRan)
                            ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f),
                                               "no reservoir history this frame - every pixel restarted");
                        if (!stats.ReconnectionVisibilityRan)
                            ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f),
                                               "reconnection ray OFF - reuse lights through walls");
                        if (stats.SettingsClamped > 0)
                            ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f),
                                               "settings were CLAMPED - the frame did less than was asked");
                    }
                    else
                    {
                        ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "stood down - %s",
                                           std::string(ToString(stats.Fallback)).c_str());
                    }
                }
            }
            ImGui::Unindent();
        }

        if (ImGui::CollapsingHeader("Screen-Space Global Illumination"))
        {
            ImGui::Indent();

            ImGui::Checkbox("Enable##SSGI", &settings.SSGIEnabled);
            ImGui::TextDisabled("Deferred rendering path only");

            if (settings.SSGIEnabled)
            {
                ImGui::DragFloat("Intensity##SSGI", &settings.SSGIIntensity, 0.01f, 0.0f, 8.0f, "%.2f");
                ImGui::DragFloat("Max Distance##SSGI", &settings.SSGIMaxDistance, 0.1f, 0.1f, 100.0f, "%.1f");
                ImGui::DragFloat("Thickness##SSGI", &settings.SSGIThickness, 0.01f, 0.001f, 10.0f, "%.3f");
                ImGui::DragFloat("Stride##SSGI", &settings.SSGIStride, 0.01f, 0.001f, 5.0f, "%.3f");
                ImGui::SliderInt("Max Steps##SSGI", &settings.SSGIMaxSteps, 1, 64);
                ImGui::SliderInt("Rays##SSGI", &settings.SSGIRayCount, 1, 32);
                ImGui::SliderFloat("Edge Fade##SSGI", &settings.SSGIEdgeFade, 0.0f, 0.5f, "%.2f");
                ImGui::Checkbox("Debug View (indirect only)##SSGI", &settings.SSGIDebugView);
                ImGui::Checkbox("Temporal Resolve##SSGI", &settings.SSGITemporalResolve);
                // AlwaysClamp so Ctrl+Click text entry cannot push feedback past the
                // 0.98 ceiling OloTemporalBlend enforces anyway.
                ImGui::SliderFloat("Temporal Feedback##SSGI", &settings.SSGITemporalFeedback, 0.0f, 0.98f,
                                   "%.2f", ImGuiSliderFlags_AlwaysClamp);

                // Denoiser chain (issue #708). Grouped and labelled by stage so
                // the A/B the acceptance criteria ask for is one panel away:
                // zero both radii and turn half resolution off, and the pass is
                // the pre-#708 trace -> resolve -> composite again.
                ImGui::SeparatorText("Denoiser chain");
                ImGui::Checkbox("Half Resolution##SSGI", &settings.SSGIHalfResolution);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Trace and denoise at half resolution, then guided-upscale.\n"
                                      "Resizes the SSGI histories, so toggling it drops them.");
                ImGui::Checkbox("Ray Distribution##SSGI", &settings.SSGIRayDistribution);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Each pixel of a 2x2 quad takes a different quarter of the ray\n"
                                      "strata, so the pre-blur that averages them sees ~4x the rays.");
                ImGui::SliderFloat("Pre-Blur Radius##SSGI", &settings.SSGIPreBlurRadius, 0.0f,
                                   kScreenSpaceMaxDenoiseRadius, "%.1f px", ImGuiSliderFlags_AlwaysClamp);
                ImGui::SliderFloat("Post-Blur Radius##SSGI", &settings.SSGIPostBlurRadius, 0.0f,
                                   kScreenSpaceMaxDenoiseRadius, "%.1f px", ImGuiSliderFlags_AlwaysClamp);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Maximum radius. The per-pixel radius runs from 0 to this,\n"
                                      "driven by the accumulated variance and history length.");
            }

            ImGui::Unindent();
        }
    }

    void PostProcessSettingsPanel::DrawContactShadowSection() const
    {
        auto& settings = Renderer3D::GetPostProcessSettings();

        if (ImGui::CollapsingHeader("Screen-Space Contact Shadows"))
        {
            ImGui::Indent();

            ImGui::Checkbox("Enable##ContactShadow", &settings.ContactShadowEnabled);
            ImGui::TextDisabled("Deferred rendering path only");

            if (settings.ContactShadowEnabled)
            {
                ImGui::DragFloat("Intensity##ContactShadow", &settings.ContactShadowIntensity, 0.01f, 0.0f, 1.0f, "%.2f");
                ImGui::DragFloat("Max Distance##ContactShadow", &settings.ContactShadowMaxDistance, 0.01f, 0.01f, 10.0f, "%.2f");
                ImGui::DragFloat("Thickness##ContactShadow", &settings.ContactShadowThickness, 0.01f, 0.001f, 10.0f, "%.3f");
                ImGui::DragFloat("Stride##ContactShadow", &settings.ContactShadowStride, 0.005f, 0.001f, 1.0f, "%.3f");
                ImGui::SliderInt("Max Steps##ContactShadow", &settings.ContactShadowMaxSteps, 1, 128);
                ImGui::SliderFloat("Bias##ContactShadow", &settings.ContactShadowBias, 0.0f, 0.2f, "%.3f");
                ImGui::SliderFloat("Edge Fade##ContactShadow", &settings.ContactShadowEdgeFade, 0.0f, 0.5f, "%.2f");
                ImGui::Checkbox("Debug View (shadow factor)##ContactShadow", &settings.ContactShadowDebugView);
            }

            ImGui::Unindent();
        }
    }

    void PostProcessSettingsPanel::DrawVignetteSection() const
    {
        auto& settings = Renderer3D::GetPostProcessSettings();

        if (ImGui::CollapsingHeader("Vignette"))
        {
            ImGui::Indent();

            ImGui::Checkbox("Enable##Vignette", &settings.VignetteEnabled);

            if (settings.VignetteEnabled)
            {
                ImGui::DragFloat("Intensity##Vignette", &settings.VignetteIntensity, 0.01f, 0.0f, 2.0f, "%.2f");
                ImGui::DragFloat("Smoothness", &settings.VignetteSmoothness, 0.01f, 0.0f, 2.0f, "%.2f");
            }

            ImGui::Unindent();
        }
    }

    void PostProcessSettingsPanel::DrawAccessibilitySection()
    {
        if (!ImGui::CollapsingHeader("Accessibility (issue #458)"))
            return;

        ImGui::Indent();

        // Edit a copy and publish through Accessibility::Set, which sanitizes.
        // Writing to the live global field-by-field would let an intermediate
        // ImGui state (a half-typed value in a DragFloat) reach the shader.
        AccessibilitySettings settings = Accessibility::Get();
        bool changed = false;

        ImGui::TextUnformatted("Player preferences — global, not per-scene, and not saved into the scene file.");
        ImGui::Separator();

        if (ImGui::TreeNodeEx("Subtitles", ImGuiTreeNodeFlags_DefaultOpen))
        {
            changed |= ImGui::Checkbox("Enable##Subtitles", &settings.SubtitlesEnabled);
            if (settings.SubtitlesEnabled)
            {
                changed |= ImGui::Checkbox("Show speaker name", &settings.SubtitleShowSpeaker);
                changed |= ImGui::DragFloat("Font size##Subtitles", &settings.SubtitleFontSize, 0.5f, 8.0f, 200.0f, "%.0f px");
                changed |= ImGui::SliderFloat("Backing opacity", &settings.SubtitleBackgroundOpacity, 0.0f, 1.0f, "%.2f");
            }
            ImGui::TreePop();
        }

        if (ImGui::TreeNodeEx("UI text scale", ImGuiTreeNodeFlags_DefaultOpen))
        {
            changed |= ImGui::SliderFloat("Scale##UIText", &settings.UITextScale, kMinUITextScale, kMaxUITextScale, "%.2fx");
            changed |= ImGui::DragFloat("Minimum size", &settings.MinimumFontSize, 0.5f, 0.0f, kMaxMinimumFontSize, "%.0f px");
            if (settings.MinimumFontSize <= 0.0f)
            {
                ImGui::SameLine();
                if (ImGui::SmallButton("Use 12 px"))
                {
                    settings.MinimumFontSize = kRecommendedMinimumFontSize;
                    changed = true;
                }
            }
            ImGui::TextDisabled("0 = off. A floor enlarges labels authored below it, and layout rects do");
            ImGui::TextDisabled("not reflow on font size, so both it and large scales can overflow a box.");
            ImGui::TreePop();
        }

        if (ImGui::TreeNodeEx("Colour vision", ImGuiTreeNodeFlags_DefaultOpen))
        {
            static constexpr const char* kModeNames[] = { "None", "Protanopia (red)", "Deuteranopia (green)", "Tritanopia (blue)" };
            static constexpr const char* kMethodNames[] = { "Correct (daltonize)", "Simulate (authoring preview)" };

            if (i32 mode = static_cast<i32>(settings.ColorBlind);
                ImGui::Combo("Mode##ColorBlind", &mode, kModeNames, IM_ARRAYSIZE(kModeNames)))
            {
                settings.ColorBlind = static_cast<ColorBlindMode>(mode);
                changed = true;
            }

            if (settings.ColorBlind != ColorBlindMode::None)
            {
                if (i32 method = static_cast<i32>(settings.ColorBlindMethod);
                    ImGui::Combo("Method##ColorBlind", &method, kMethodNames, IM_ARRAYSIZE(kMethodNames)))
                {
                    settings.ColorBlindMethod = static_cast<ColorBlindAdaptation>(method);
                    changed = true;
                }
                changed |= ImGui::SliderFloat("Severity##ColorBlind", &settings.ColorBlindSeverity, 0.0f, 1.0f, "%.2f");
                ImGui::TextDisabled("Runs after the UI composite, so the HUD is adapted too. Never quality-tiered.");
                ImGui::TextDisabled("Display gamma is taken from Tone Mapping above — there is no second copy.");
            }
            ImGui::TreePop();
        }

        if (changed)
            Accessibility::Set(settings);

        ImGui::Separator();
        if (ImGui::Button("Save preferences"))
        {
            if (!Accessibility::SaveToFile(Accessibility::DefaultSettingsPath()))
                OLO_CORE_ERROR("Accessibility: failed to save '{}'", Accessibility::DefaultSettingsPath().string());
        }
        ImGui::SameLine();
        if (ImGui::Button("Reload preferences"))
        {
            (void)Accessibility::LoadFromFile(Accessibility::DefaultSettingsPath());
        }
        ImGui::SameLine();
        if (ImGui::Button("Reset to defaults"))
        {
            Accessibility::Reset();
        }

        ImGui::Unindent();
    }

    void PostProcessSettingsPanel::DrawDisplayOutputSection()
    {
        if (!ImGui::CollapsingHeader("Display Output (HDR, issue #1353)"))
            return;

        ImGui::Indent();
        ImGui::TextUnformatted("Per-machine preferences (config/display.yaml) — not saved into the scene.");
        ImGui::Separator();

        // Edit a copy and publish through SetSettings, which sanitizes; the
        // presenting backend re-selects its swapchain at the next frame
        // boundary, and recreates it only when the MODE changes.
        DisplayOutputSettings settings = DisplayOutput::GetSettings();
        bool changed = false;

        static constexpr const char* kPreferenceNames[] = { "Auto (follow the OS)", "SDR", "HDR10 (PQ, Rec.2020)",
                                                            "scRGB (linear, Rec.709)" };
        if (i32 preference = static_cast<i32>(settings.Preference);
            ImGui::Combo("Output##Display", &preference, kPreferenceNames, IM_ARRAYSIZE(kPreferenceNames)))
        {
            settings.Preference = static_cast<DisplayOutputPreference>(preference);
            changed = true;
        }
        changed |= ImGui::SliderFloat("Paper white##Display", &settings.PaperWhiteNits, kMinWhiteNits, kMaxWhiteNits, "%.0f nits");
        ImGui::TextDisabled("The scene's reference white on an HDR display; exposure 1.0 lands here.");
        changed |= ImGui::SliderFloat("UI white##Display", &settings.UIWhiteNits, kMinWhiteNits, kMaxWhiteNits, "%.0f nits");
        ImGui::TextDisabled("The UI's white, independent of the scene and its exposure.");
        changed |= ImGui::DragFloat("Peak override##Display", &settings.PeakNitsOverride, 5.0f, 0.0f, kMaxPqNits, "%.0f nits");
        ImGui::TextDisabled("0 = the peak the display reports (1000 nits when it reports none).");
        if (changed)
            DisplayOutput::SetSettings(settings);

        // The diagnosed state the backend selected: what it chose, and why.
        const DisplayOutputSelection& active = DisplayOutput::GetActiveSelection();
        const DisplayCapabilities& caps = DisplayOutput::GetActiveCapabilities();
        const DisplayMapping mapping = DisplayOutput::GetActiveMapping();
        ImGui::Separator();
        ImGui::Text("Active: %s", ToString(active.Mode));
        if (active.PreferenceNotHonoured)
        {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "(preference not honoured)");
        }
        ImGui::TextWrapped("Why: %s", *active.Reason);
        ImGui::Text("Display: %s", caps.DisplayName.IsEmpty() ? "unknown" : *caps.DisplayName);
        ImGui::Text("OS HDR: %s   Surface offers: HDR10 %s, scRGB %s", ToString(caps.OsHdr), caps.OffersHDR10 ? "yes" : "no",
                    caps.OffersScRGB ? "yes" : "no");
        ImGui::Text("Reported: peak %.1f, full-frame %.1f, black %.4f nits", caps.PeakNits, caps.MaxFullFrameNits, caps.MinNits);
        if (mapping.IsHdr())
        {
            ImGui::Text("Mapping: paper white %.0f, UI white %.0f, peak %.0f, black %.4f nits", mapping.PaperWhiteNits,
                        mapping.UIWhiteNits, mapping.PeakNits, mapping.MinNits);
        }
        if (!caps.BackendHasHdrRoute && !caps.NoRouteReason.IsEmpty())
            ImGui::TextWrapped("No HDR route: %s", *caps.NoRouteReason);

        ImGui::Separator();
        if (ImGui::Button("Save##Display"))
        {
            if (!DisplayOutput::SaveToFile(DisplayOutput::DefaultSettingsPath()))
                OLO_CORE_ERROR("DisplayOutput: failed to save '{}'", DisplayOutput::DefaultSettingsPath().string());
        }
        ImGui::SameLine();
        if (ImGui::Button("Reload##Display"))
        {
            (void)DisplayOutput::LoadFromFile(DisplayOutput::DefaultSettingsPath());
        }
        ImGui::SameLine();
        if (ImGui::Button("Reset to defaults##Display"))
        {
            DisplayOutput::SetSettings(DisplayOutputSettings{});
        }

        ImGui::Unindent();
    }

    void PostProcessSettingsPanel::DrawChromaticAberrationSection() const
    {
        auto& settings = Renderer3D::GetPostProcessSettings();

        if (ImGui::CollapsingHeader("Chromatic Aberration"))
        {
            ImGui::Indent();

            ImGui::Checkbox("Enable##ChromAb", &settings.ChromaticAberrationEnabled);

            if (settings.ChromaticAberrationEnabled)
            {
                ImGui::DragFloat("Intensity##ChromAb", &settings.ChromaticAberrationIntensity, 0.001f, 0.0f, 0.1f, "%.3f");
            }

            ImGui::Unindent();
        }
    }

    void PostProcessSettingsPanel::DrawColorGradingSection() const
    {
        auto& settings = Renderer3D::GetPostProcessSettings();

        if (ImGui::CollapsingHeader("Color Grading"))
        {
            ImGui::Indent();

            ImGui::Checkbox("Enable##ColorGrading", &settings.ColorGradingEnabled);

            if (settings.ColorGradingEnabled)
            {
                ImGui::TextDisabled("LUT texture selection coming soon");
            }

            ImGui::Unindent();
        }
    }

    void PostProcessSettingsPanel::DrawFXAASection() const
    {
        auto& settings = Renderer3D::GetPostProcessSettings();

        if (ImGui::CollapsingHeader("FXAA"))
        {
            ImGui::Indent();

            ImGui::Checkbox("Enable##FXAA", &settings.FXAAEnabled);

            ImGui::Unindent();
        }
    }

    void PostProcessSettingsPanel::DrawCloudSection() const
    {
        auto& settings = Renderer3D::GetPostProcessSettings();

        if (ImGui::CollapsingHeader("Clouds"))
        {
            ImGui::Indent();

            // Ctrl+click text entry is not bounded by the drag range.
            if (ImGui::DragFloat("Ground Fade##Clouds", &settings.CloudGroundFade, 0.01f, 0.0f, 1.0f, "%.2f"))
                SanitizeCloudGroundFade(settings);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Fades the volumetric clouds between a camera inside or above the cloud layer and the scene.\n"
                                  "Clouds against the sky stay, and a camera below the layer sees no change.");

            ImGui::Unindent();
        }
    }

    void PostProcessSettingsPanel::DrawDOFSection() const
    {
        auto& settings = Renderer3D::GetPostProcessSettings();

        if (ImGui::CollapsingHeader("Depth of Field"))
        {
            ImGui::Indent();

            ImGui::Checkbox("Enable##DOF", &settings.DOFEnabled);

            if (settings.DOFEnabled)
            {
                ImGui::DragFloat("Focus Distance", &settings.DOFFocusDistance, 0.1f, 0.0f, 1000.0f, "%.1f");
                ImGui::DragFloat("Focus Range", &settings.DOFFocusRange, 0.1f, 0.0f, 100.0f, "%.1f");
                ImGui::DragFloat("Bokeh Radius", &settings.DOFBokehRadius, 0.1f, 0.0f, 20.0f, "%.1f");
            }

            ImGui::Unindent();
        }
    }

    void PostProcessSettingsPanel::DrawMotionBlurSection() const
    {
        auto& settings = Renderer3D::GetPostProcessSettings();

        if (ImGui::CollapsingHeader("Motion Blur"))
        {
            ImGui::Indent();

            ImGui::Checkbox("Enable##MotionBlur", &settings.MotionBlurEnabled);

            if (settings.MotionBlurEnabled)
            {
                ImGui::DragFloat("Strength", &settings.MotionBlurStrength, 0.01f, 0.0f, 2.0f, "%.2f");
                ImGui::SliderInt("Samples", &settings.MotionBlurSamples, 1, 32);
            }

            ImGui::Unindent();
        }
    }

    void PostProcessSettingsPanel::DrawTAASection() const
    {
        auto& settings = Renderer3D::GetPostProcessSettings();

        if (ImGui::CollapsingHeader("Temporal Anti-Aliasing (TAA)"))
        {
            ImGui::Indent();

            ImGui::Checkbox("Enable##TAA", &settings.TAAEnabled);

            // The scene can run TAA for itself (#1429): a groom on stochastic
            // composition renders bald without a resolve. Say so under the
            // checkbox, or it reads "off" over a frame that is plainly resolved.
            // Each line states what the FRAME did, read from the groom pass and
            // the upscaler, not what the request asked for: FSR2 can own the
            // resolve instead, and a TAA pass that is not ready grants nothing.
            const bool engineTaaRuns = TemporalUpscalePolicy::ShouldRunEngineTAA(
                Renderer3D::IsEngineTAAWanted(), Renderer3D::IsTemporalUpscaleActive());
            if (const u32 requesting = Renderer3D::GetSceneTemporalResolveGrooms();
                requesting > 0u && !settings.TAAEnabled)
            {
                const GroomRenderPass* groomPass = Renderer3D::GetGroomRenderPass();
                const u32 bald = groomPass != nullptr && !Renderer3D::GetGroomStrandRequests().IsEmpty()
                                     ? groomPass->GetStats().Composition.ByReason[static_cast<sizet>(
                                           GroomCompositionFallbackReason::TemporalResolveUnavailable)]
                                     : 0u;
                if (bald > 0u)
                {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.3f, 1.0f));
                    ImGui::TextWrapped("%u stochastic groom(s) have no temporal resolve and render bald. Tick TAA, "
                                       "or re-enable 'Honour scene temporal resolve requests' in Renderer Settings.",
                                       bald);
                    ImGui::PopStyleColor();
                }
                else if (Renderer3D::IsTemporalUpscaleActive())
                {
                    ImGui::TextWrapped("The scene's %u stochastic groom(s) are resolved by the temporal upscaler.",
                                       requesting);
                }
                else if (engineTaaRuns)
                {
                    ImGui::TextWrapped("Running anyway: the scene requests a temporal resolve for %u stochastic "
                                       "groom(s). Untick 'Honour scene temporal resolve requests' in Renderer "
                                       "Settings to see them without it (they render bald).",
                                       requesting);
                }
            }

            if (settings.TAAEnabled || engineTaaRuns)
            {
                ImGui::DragFloat("History Feedback", &settings.TAAFeedback, 0.01f, 0.0f, 0.98f, "%.2f");
                ImGui::DragFloat("Sharpness", &settings.TAASharpness, 0.01f, 0.0f, 1.0f, "%.2f");
                ImGui::TextWrapped("Deferred: consumes G-Buffer velocity (RT3). Forward / Forward+: reconstructs camera-motion velocity from depth \u2014 moving objects will ghost. Projection jitter is not injected; sub-pixel AA quality is reduced but temporal stability still works.");
            }

            ImGui::Unindent();
        }
    }

    void PostProcessSettingsPanel::DrawUpscaleSection() const
    {
        auto& settings = Renderer3D::GetPostProcessSettings();

        if (ImGui::CollapsingHeader("Upscaling"))
        {
            ImGui::Indent();

            // Two orthogonal choices, in the order they matter: HOW FAR below
            // display resolution to render, then WHICH algorithm reconstructs it.
            constexpr const char* kModeNames[] = { "Off (Native)", "Quality", "Balanced", "Performance", "Ultra Performance" };
            int mode = static_cast<int>(settings.Upscale);
            if (mode < 0 || mode > static_cast<int>(UpscaleMode::UltraPerformance))
                mode = 0;
            if (ImGui::Combo("Mode", &mode, kModeNames, IM_ARRAYSIZE(kModeNames)))
            {
                settings.Upscale = static_cast<UpscaleMode>(mode);
                SanitizeUpscale(settings);
            }

            if (settings.Upscale != UpscaleMode::Off)
            {
                const f32 scale = UpscaleModeToRenderScale(settings.Upscale);
                ImGui::Text("Render scale: %.0f%% (%.2fx)", scale * 100.0f, scale);

                constexpr const char* kTechniqueNames[] = { "Spatial (FSR1 EASU + RCAS)", "Temporal (FSR2)" };
                int technique = static_cast<int>(settings.Technique);
                if (technique < 0 || technique > static_cast<int>(UpscalerTechnique::Temporal))
                    technique = 0;
                if (ImGui::Combo("Technique", &technique, kTechniqueNames, IM_ARRAYSIZE(kTechniqueNames)))
                {
                    settings.Technique = static_cast<UpscalerTechnique>(technique);
                    SanitizeUpscale(settings);
                }

                if (settings.Technique == UpscalerTechnique::Temporal)
                {
                    if (ImGui::Checkbox("FSR2 Sharpening", &settings.FSR2SharpeningEnabled))
                        SanitizeUpscale(settings);
                    if (settings.FSR2SharpeningEnabled)
                    {
                        // DragFloat's min/max bound the drag but not manual entry,
                        // so re-sanitize on edit.
                        if (ImGui::DragFloat("FSR2 Sharpness", &settings.FSR2Sharpness, 0.01f, 0.0f, 1.0f, "%.2f"))
                            SanitizeUpscale(settings);
                    }
                    ImGui::TextWrapped("FSR2 (FidelityFX Super Resolution 2). Accumulates jittered frames through "
                                       "the motion-vector buffer, so it reconstructs sub-pixel detail FSR1 cannot. "
                                       "It replaces engine TAA while active (running both would resolve the same "
                                       "history twice) and does its own RCAS sharpen on HDR before tone mapping.");
                    ImGui::TextWrapped("Not available with MSAA, on the Vulkan backend, or on non-Windows builds — "
                                       "the spatial path is used instead and OloEngine.log says which.");
                }
                else
                {
                    if (ImGui::DragFloat("RCAS Sharpness", &settings.RCASSharpness, 0.01f, 0.0f, 1.0f, "%.2f"))
                        SanitizeUpscale(settings);
                    ImGui::TextWrapped("FSR1 (FidelityFX Super Resolution 1). The scene renders at the reduced "
                                       "render scale; EASU reconstructs display resolution early (before Bloom/DOF) "
                                       "and RCAS sharpens after tone mapping. Trades a little image quality for GPU time.");
                }
            }

            ImGui::Unindent();
        }
    }

    void PostProcessSettingsPanel::DrawCASSection() const
    {
        auto& settings = Renderer3D::GetPostProcessSettings();

        if (ImGui::CollapsingHeader("Sharpening (CAS)"))
        {
            ImGui::Indent();

            ImGui::Checkbox("Enable##CAS", &settings.CASEnabled);

            if (settings.CASEnabled)
            {
                // DragFloat's min/max bound the drag but not manual (Ctrl+click)
                // text entry, so re-run the shared sanitizer on edit to keep a
                // typed out-of-range / NaN value out of the UBO.
                if (ImGui::DragFloat("Sharpness", &settings.CASSharpness, 0.01f, 0.0f, 1.0f, "%.2f"))
                    SanitizeCAS(settings);
                ImGui::TextWrapped("Contrast Adaptive Sharpening (FidelityFX). Runs after tone mapping on the LDR image; sharpens low-contrast edges while backing off on high-contrast ones to avoid ringing. First slice of the FSR1 spatial upscaler.");
            }

            ImGui::Unindent();
        }
    }

    void PostProcessSettingsPanel::DrawAOSection() const
    {
        auto& settings = Renderer3D::GetPostProcessSettings();

        if (ImGui::CollapsingHeader("Ambient Occlusion"))
        {
            ImGui::Indent();

            // AO Technique selector
            static constexpr const char* aoTechniqueNames[] = { "None", "SSAO", "GTAO" };
            if (int currentTechnique = static_cast<int>(std::to_underlying(settings.ActiveAOTechnique)); ImGui::Combo("Technique##AO", &currentTechnique, aoTechniqueNames, IM_ARRAYSIZE(aoTechniqueNames)))
            {
                settings.ActiveAOTechnique = static_cast<AOTechnique>(currentTechnique);
                settings.m_AOTechniqueOverride = true;
                switch (settings.ActiveAOTechnique)
                {
                    case AOTechnique::None:
                        settings.SSAOEnabled = false;
                        settings.GTAOEnabled = false;
                        break;
                    case AOTechnique::SSAO:
                        settings.SSAOEnabled = true;
                        settings.GTAOEnabled = false;
                        break;
                    case AOTechnique::GTAO:
                        settings.SSAOEnabled = false;
                        settings.GTAOEnabled = true;
                        break;
                }
                // Technique change affects graph topology
                // (only the active technique's pass is registered). Trigger a
                // ConfigureRenderGraph rebuild via ApplyRendererSettings.
                Renderer3D::ApplyRendererSettings();
            }

            // SSAO settings
            if (settings.ActiveAOTechnique == AOTechnique::SSAO)
            {
                ImGui::Checkbox("Enable##SSAO", &settings.SSAOEnabled);

                if (settings.SSAOEnabled)
                {
                    ImGui::DragFloat("Radius##SSAO", &settings.SSAORadius, 0.01f, 0.01f, 5.0f, "%.2f");
                    ImGui::DragFloat("Bias##SSAO", &settings.SSAOBias, 0.001f, 0.0f, 0.1f, "%.3f");
                    ImGui::DragFloat("Intensity##SSAO", &settings.SSAOIntensity, 0.01f, 0.0f, 3.0f, "%.2f");
                    ImGui::SliderInt("Samples##SSAO", &settings.SSAOSamples, 4, 64);
                    ImGui::Checkbox("Show AO Only##SSAO", &settings.SSAODebugView);
                }
            }

            // GTAO settings
            if (settings.ActiveAOTechnique == AOTechnique::GTAO)
            {
                ImGui::Checkbox("Enable##GTAO", &settings.GTAOEnabled);

                if (settings.GTAOEnabled)
                {
                    ImGui::DragFloat("Radius##GTAO", &settings.GTAORadius, 0.01f, 0.01f, 5.0f, "%.2f");
                    ImGui::DragFloat("Power##GTAO", &settings.GTAOPower, 0.01f, 0.1f, 10.0f, "%.2f");
                    ImGui::DragFloat("Falloff Range##GTAO", &settings.GTAOFalloffRange, 0.01f, 0.01f, 1.0f, "%.3f");
                    ImGui::DragFloat("Sample Distribution##GTAO", &settings.GTAOSampleDistribution, 0.01f, 1.0f, 5.0f, "%.2f");
                    ImGui::DragFloat("Thin Compensation##GTAO", &settings.GTAOThinCompensation, 0.01f, 0.0f, 1.0f, "%.2f");
                    ImGui::DragFloat("Depth Mip Offset##GTAO", &settings.GTAODepthMipOffset, 0.1f, 0.0f, 10.0f, "%.1f");

                    ImGui::Separator();
                    ImGui::Checkbox("Denoise##GTAO", &settings.GTAODenoiseEnabled);
                    if (settings.GTAODenoiseEnabled)
                    {
                        ImGui::SliderInt("Denoise Passes##GTAO", &settings.GTAODenoisePasses, 1, 8);
                        ImGui::DragFloat("Denoise Beta##GTAO", &settings.GTAODenoiseBeta, 0.01f, 0.1f, 5.0f, "%.2f");
                    }

                    ImGui::Checkbox("Show AO Only##GTAO", &settings.GTAODebugView);

                    // Analytic sphere-proxy AO (issue #710). Nested under GTAO
                    // because it multiplies into GTAO's AO buffer and does
                    // nothing without it — the pass declines under SSAO.
                    ImGui::Separator();
                    ImGui::Checkbox("Sphere Proxy AO##SPA", &settings.SphereProxyAOEnabled);
                    if (settings.SphereProxyAOEnabled)
                    {
                        ImGui::DragFloat("Strength##SPA", &settings.SphereProxyAOStrength, 0.01f, 0.0f, 1.0f, "%.2f");
                        ImGui::SliderInt("Max Proxies##SPA", &settings.SphereProxyAOMaxProxies, 0,
                                         static_cast<i32>(SphereProxyAO::kMaxProxies));
                        // Ranges match SanitizeSphereProxyAO and the MCP field
                        // registry exactly — a narrower drag range here would
                        // silently truncate a value the other two accept.
                        ImGui::DragFloat("Max Proxy Radius##SPA", &settings.SphereProxyAOMaxRadius, 0.5f, 0.0f, 1000.0f, "%.1f");
                        ImGui::DragFloat("Influence Scale##SPA", &settings.SphereProxyAOInfluenceScale, 0.1f, 1.0f, 64.0f, "%.1f");
                        ImGui::DragFloat("Max Occlusion##SPA", &settings.SphereProxyAOMaxOcclusion, 0.01f, 0.0f, 1.0f, "%.2f");
                        ImGui::Checkbox("Show Proxy Term Only##SPA", &settings.SphereProxyAODebugView);
                    }

                    // Variable Rate Compute Shading (issue #683). Lives under
                    // GTAO because GTAO is currently its only consumer; the
                    // global kill switch is separate from the per-pass opt-in
                    // so a second consumer can be added without moving these.
                    ImGui::Separator();
                    if (ImGui::Checkbox("Variable Rate (VRCS)##GTAO", &settings.VRCSEnabled))
                    {
                        // Both VRCS gates are hashed into the blackboard
                        // fingerprint, and GTAORenderPass::Setup declares a
                        // different set of Read edges depending on them — so a
                        // flip has to rebuild the render graph the same way an
                        // AO-technique change does.
                        Renderer3D::ApplyRendererSettings();
                    }
                    if (settings.VRCSEnabled)
                    {
                        if (ImGui::Checkbox("  Apply to GTAO##VRCS", &settings.VRCSGTAO))
                        {
                            Renderer3D::ApplyRendererSettings();
                        }
                        ImGui::Checkbox("  Allow 4x4 tiles##VRCS", &settings.VRCSAllow4x4);
                        ImGui::DragFloat("  Depth Threshold##VRCS", &settings.VRCSDepthThreshold, 0.001f, 0.0f,
                                         0.25f, "%.4f");
                        ImGui::DragFloat("  Normal Threshold##VRCS", &settings.VRCSNormalThreshold, 0.001f, 0.0f,
                                         0.5f, "%.4f");
                        ImGui::DragFloat("  Luma Threshold##VRCS", &settings.VRCSLumaThreshold, 0.01f, 0.0f, 4.0f,
                                         "%.2f");
                        ImGui::DragFloat("  4x4 Tolerance Scale##VRCS", &settings.VRCS4x4ToleranceScale, 0.01f,
                                         0.01f, 1.0f, "%.2f");
                        ImGui::Checkbox("  Rate Heatmap##VRCS", &settings.VRCSDebugOverlay);
                        ImGui::TextDisabled("Heatmap needs 'Show AO Only' to be visible.");
                    }
                }
            }

            ImGui::Unindent();
        }
    }

    void PostProcessSettingsPanel::DrawSkinDiffusionSection() const
    {
        OLO_PROFILE_FUNCTION();

        auto& settings = Renderer3D::GetSkinDiffusionSettings();

        if (!ImGui::CollapsingHeader("Skin Diffusion"))
            return;

        // Said plainly, because it is the thing users get wrong about this
        // feature: the switch below decides whether the PASS RUNS. Which heads
        // are diffused is decided by each .oloskin's own transport version, and
        // turning this on cannot restate a profile authored against version 0.
        ImGui::TextWrapped("Screen-space diffusion of the separated diffuse half (issue #1241). "
                           "A material is diffused only when its .oloskin profile is authored at "
                           "transport version 1 (ScreenSpaceDiffusion) — this switch only decides "
                           "whether the pass runs at all.");
        ImGui::Separator();

        ImGui::Checkbox("Enable##SkinDiffusion", &settings.Enabled);
        if (!settings.Enabled)
            return;

        i32 quality = static_cast<i32>(std::to_underlying(settings.Quality));
        const char* qualityNames[] = { "Low (9 taps)", "Medium (17 taps)", "High (25 taps)" };
        if (ImGui::Combo("Quality##SkinDiffusion", &quality, qualityNames, IM_ARRAYSIZE(qualityNames)))
        {
            if (IsValidSkinDiffusionQuality(quality))
                settings.Quality = static_cast<SkinDiffusionQuality>(quality);
        }
        ImGui::SetItemTooltip("Taps per axis. The pass is separable, so a tier costs 2N fetches per "
                              "skin pixel, not N squared.");

        ImGui::DragFloat("Radius Scale##SkinDiffusion", &settings.RadiusScale, 0.01f, 0.0f, 4.0f, "%.2f");
        ImGui::SetItemTooltip("Art-direction multiplier on the physically derived radius. 1.0 is the "
                              "profile's own answer.");

        ImGui::DragFloat("Depth Rejection##SkinDiffusion", &settings.DepthRejectionScale, 0.05f, 0.1f, 8.0f, "%.2f");
        ImGui::SetItemTooltip("How far, in multiples of the kernel's own world-space support, a "
                              "neighbouring pixel may be before it is treated as another surface. "
                              "Below ~0.5 the filter starts rejecting the curvature of the cheek itself.");
    }

    void PostProcessSettingsPanel::DrawSnowSection() const
    {
        OLO_PROFILE_FUNCTION();

        auto& settings = Renderer3D::GetSnowSettings();

        if (ImGui::CollapsingHeader("Snow"))
        {
            ImGui::Indent();

            ImGui::Checkbox("Enable##Snow", &settings.Enabled);

            if (settings.Enabled)
            {
                ImGui::SeparatorText("Coverage");
                ImGui::DragFloat("Height Start##Snow", &settings.HeightStart, 0.5f, -100.0f, 500.0f, "%.1f");
                ImGui::DragFloat("Height Full##Snow", &settings.HeightFull, 0.5f, -100.0f, 500.0f, "%.1f");
                ImGui::DragFloat("Slope Start##Snow", &settings.SlopeStart, 0.01f, 0.0f, 1.0f, "%.2f");
                ImGui::DragFloat("Slope Full##Snow", &settings.SlopeFull, 0.01f, 0.0f, 1.0f, "%.2f");
                // Enforce valid intervals
                if (settings.HeightFull < settings.HeightStart)
                {
                    settings.HeightFull = settings.HeightStart;
                }
                if (settings.SlopeFull > settings.SlopeStart)
                {
                    settings.SlopeFull = settings.SlopeStart;
                }

                ImGui::SeparatorText("Material");
                ImGui::ColorEdit3("Albedo##Snow", &settings.Albedo.x);
                ImGui::DragFloat("Roughness##Snow", &settings.Roughness, 0.01f, 0.0f, 1.0f, "%.2f");

                ImGui::SeparatorText("Subsurface Scattering");
                ImGui::ColorEdit3("SSS Color##Snow", &settings.SSSColor.x);
                ImGui::DragFloat("SSS Intensity##Snow", &settings.SSSIntensity, 0.01f, 0.0f, 2.0f, "%.2f");
                ImGui::Checkbox("SSS Blur##Snow", &settings.SSSBlurEnabled);
                if (settings.SSSBlurEnabled)
                {
                    ImGui::DragFloat("Blur Radius##Snow", &settings.SSSBlurRadius, 0.1f, 0.5f, 10.0f, "%.1f");
                    ImGui::DragFloat("Blur Falloff##Snow", &settings.SSSBlurFalloff, 0.1f, 0.1f, 10.0f, "%.1f");
                }

                ImGui::SeparatorText("Sparkle");
                ImGui::DragFloat("Intensity##SnowSparkle", &settings.SparkleIntensity, 0.01f, 0.0f, 3.0f, "%.2f");
                ImGui::DragFloat("Density##SnowSparkle", &settings.SparkleDensity, 1.0f, 1.0f, 500.0f, "%.0f");
                ImGui::DragFloat("Scale##SnowSparkle", &settings.SparkleScale, 0.1f, 0.1f, 10.0f, "%.1f");

                ImGui::SeparatorText("Normal Detail");
                ImGui::DragFloat("Perturbation##Snow", &settings.NormalPerturbStrength, 0.01f, 0.0f, 1.0f, "%.2f");

                ImGui::SeparatorText("Wind Drift");
                ImGui::DragFloat("Drift Factor##Snow", &settings.WindDriftFactor, 0.01f, 0.0f, 1.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("How much wind direction affects snow coverage.\n"
                                      "Windward surfaces accumulate more snow, leeward less.");
            }

            // Snow from a map the game publishes (issue #2165). Independent of
            // the procedural cover above.
            auto& surface = settings.Surface;
            ImGui::SeparatorText("Simulated Snow");
            ImGui::Checkbox("Use the game's snow map##SnowSurface", &surface.Enabled);
            if (surface.Enabled)
            {
                if (!Renderer3D::GetSnowSurface())
                    ImGui::TextDisabled("The open scene publishes no snow map right now.");
                const auto look = [](const char* name, SnowSurfaceLook& value)
                {
                    if (!ImGui::TreeNode(name))
                        return;
                    ImGui::ColorEdit3("Albedo", &value.Albedo.x);
                    ImGui::DragFloat("Roughness", &value.Roughness, 0.01f, 0.05f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                    ImGui::DragFloat("Relief", &value.Relief, 0.01f, 0.0f, 4.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                    ImGui::TreePop();
                };
                look("Powder##SnowSurface", surface.Powder);
                look("Packed##SnowSurface", surface.Packed);
                look("Groomed##SnowSurface", surface.Groomed);
                look("Tracked##SnowSurface", surface.Tracked);
                look("Ice##SnowSurface", surface.Ice);
                look("Wet##SnowSurface", surface.Wet);
                ImGui::DragFloat("Slope Start##SnowSurface", &surface.SlopeStart, 0.01f, 0.01f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                ImGui::DragFloat("Slope Full##SnowSurface", &surface.SlopeFull, 0.01f, 0.0f, 0.99f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                surface.SlopeFull = std::min(surface.SlopeFull, surface.SlopeStart - 0.01f);
                ImGui::DragFloat("Half Cover Depth (m)##SnowSurface", &surface.HalfCoverDepth, 0.001f, 0.001f, 2.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
                ImGui::DragFloat("Wind Direction##SnowSurface", &surface.WindDirectionDegrees, 1.0f, -360.0f, 360.0f, "%.0f deg", ImGuiSliderFlags_AlwaysClamp);
                ImGui::DragFloat("Corduroy Spacing (m)##SnowSurface", &surface.CorduroySpacing, 0.001f, 0.01f, 1.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
                ImGui::DragFloat("Groomer Width (m)##SnowSurface", &surface.GroomerWidth, 0.1f, 1.0f, 20.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
                ImGui::SliderFloat("Snow on Trees##SnowSurface", &surface.TreeSnow, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                ImGui::ColorEdit3("Tree Snow Albedo##SnowSurface", &surface.TreeAlbedo.x);
            }

            ImGui::Unindent();
        }
    }

    void PostProcessSettingsPanel::DrawWindSection() const
    {
        OLO_PROFILE_FUNCTION();

        auto& settings = Renderer3D::GetWindSettings();

        if (ImGui::CollapsingHeader("Wind"))
        {
            ImGui::Indent();

            ImGui::Checkbox("Enable##Wind", &settings.Enabled);

            if (settings.Enabled)
            {
                ImGui::SeparatorText("Direction & Speed");
                if (ImGui::DragFloat3("Direction##Wind", &settings.Direction.x, 0.01f, -1.0f, 1.0f, "%.2f"))
                {
                    // Normalize direction only when the user actually edits it
                    float len = glm::length(settings.Direction);
                    if (len > 0.001f)
                    {
                        settings.Direction /= len;
                    }
                    else
                    {
                        settings.Direction = glm::vec3(1.0f, 0.0f, 0.0f);
                    }
                }
                ImGui::DragFloat("Speed (m/s)##Wind", &settings.Speed, 0.1f, 0.0f, 50.0f, "%.1f");

                ImGui::SeparatorText("Gusts");
                ImGui::DragFloat("Strength##Gust", &settings.GustStrength, 0.01f, 0.0f, 5.0f, "%.2f");
                ImGui::DragFloat("Frequency (Hz)##Gust", &settings.GustFrequency, 0.01f, 0.01f, 5.0f, "%.2f");

                ImGui::SeparatorText("Turbulence");
                ImGui::DragFloat("Intensity##Turb", &settings.TurbulenceIntensity, 0.01f, 0.0f, 2.0f, "%.2f");
                ImGui::DragFloat("Scale##Turb", &settings.TurbulenceScale, 0.005f, 0.01f, 1.0f, "%.3f");

                ImGui::SeparatorText("Grid");
                ImGui::DragFloat("World Size (m)##Grid", &settings.GridWorldSize, 1.0f, 10.0f, 1000.0f, "%.0f");

                // Grid resolution selector (power of 2)
                static constexpr u32 resValues[] = { 64, 128 };
                if (settings.GridResolution != resValues[0] && settings.GridResolution != resValues[1])
                {
                    settings.GridResolution = (settings.GridResolution <= 64) ? resValues[0] : resValues[1];
                }
                const char* resItems[] = { "64", "128" };
                int current = (settings.GridResolution <= 64) ? 0 : 1;
                if (ImGui::Combo("Resolution##Grid", &current, resItems, IM_ARRAYSIZE(resItems)))
                {
                    settings.GridResolution = resValues[current];
                }
            }

            ImGui::Unindent();
        }
    }

    void PostProcessSettingsPanel::DrawSnowAccumulationSection() const
    {
        OLO_PROFILE_FUNCTION();

        auto& settings = Renderer3D::GetSnowAccumulationSettings();

        if (ImGui::CollapsingHeader("Snow Accumulation"))
        {
            ImGui::Indent();

            ImGui::Checkbox("Enable##SnowAccum", &settings.Enabled);

            if (settings.Enabled)
            {
                ImGui::SeparatorText("Accumulation");
                ImGui::DragFloat("Rate (m/s)##SnowAccum", &settings.AccumulationRate, 0.001f, 0.0f, 1.0f, "%.3f");
                ImGui::DragFloat("Max Depth (m)##SnowAccum", &settings.MaxDepth, 0.01f, 0.01f, 5.0f, "%.2f");
                ImGui::DragFloat("Melt Rate (m/s)##SnowAccum", &settings.MeltRate, 0.001f, 0.0f, 1.0f, "%.3f");
                ImGui::DragFloat("Restoration Rate (m/s)##SnowAccum", &settings.RestorationRate, 0.001f, 0.0f, 1.0f, "%.3f");

                ImGui::SeparatorText("Displacement");
                ImGui::DragFloat("Scale##SnowDisp", &settings.DisplacementScale, 0.01f, 0.0f, 5.0f, "%.2f");
                ImGui::DragFloat("Density##SnowDens", &settings.SnowDensity, 0.01f, 0.0f, 1.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("0 = light powder, 1 = packed ice");

                ImGui::SeparatorText("Clipmap");
                ImGui::DragFloat("Extent (m)##SnowClip", &settings.ClipmapExtent, 1.0f, 1.0f, 500.0f, "%.0f");
                if (int rings = static_cast<int>(settings.NumClipmapRings); ImGui::SliderInt("Rings##SnowClip", &rings, 1, 3))
                {
                    settings.NumClipmapRings = static_cast<u32>(rings);
                }

                if (ImGui::Button("Reset Snow Depth##SnowAccum"))
                {
                    SnowAccumulationSystem::Reset();
                }
            }

            ImGui::Unindent();
        }
    }

    void PostProcessSettingsPanel::DrawSnowEjectaSection() const
    {
        OLO_PROFILE_FUNCTION();

        auto& settings = Renderer3D::GetSnowEjectaSettings();

        if (ImGui::CollapsingHeader("Snow Ejecta"))
        {
            ImGui::Indent();

            ImGui::Checkbox("Enable##SnowEjecta", &settings.Enabled);

            if (settings.Enabled)
            {
                ImGui::SeparatorText("Emission");
                if (int ppd = static_cast<int>(settings.ParticlesPerDeform); ImGui::DragInt("Particles/Stamp##Ejecta", &ppd, 1, 1, 128))
                {
                    settings.ParticlesPerDeform = static_cast<u32>(std::clamp(ppd, 1, 128));
                }
                ImGui::DragFloat("Speed (m/s)##Ejecta", &settings.EjectaSpeed, 0.1f, 0.0f, 50.0f, "%.1f");
                ImGui::DragFloat("Speed Variance##Ejecta", &settings.SpeedVariance, 0.01f, 0.0f, 1.0f, "%.2f");
                ImGui::DragFloat("Upward Bias##Ejecta", &settings.UpwardBias, 0.01f, 0.0f, 1.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Fraction of velocity directed upward vs outward");
                ImGui::DragFloat("Velocity Threshold##Ejecta", &settings.VelocityThreshold, 0.01f, 0.0f, 10.0f, "%.2f");

                ImGui::SeparatorText("Particle Properties");
                ImGui::DragFloat("Lifetime Min##Ejecta", &settings.LifetimeMin, 0.01f, 0.01f, 10.0f, "%.2f");
                ImGui::DragFloat("Lifetime Max##Ejecta", &settings.LifetimeMax, 0.01f, 0.01f, 10.0f, "%.2f");
                if (settings.LifetimeMax < settings.LifetimeMin)
                {
                    settings.LifetimeMax = settings.LifetimeMin;
                }
                ImGui::DragFloat("Initial Size##Ejecta", &settings.InitialSize, 0.001f, 0.001f, 1.0f, "%.3f");
                ImGui::DragFloat("Size Variance##Ejecta", &settings.SizeVariance, 0.001f, 0.0f, 0.5f, "%.3f");
                ImGui::ColorEdit4("Color##Ejecta", &settings.Color.x);

                ImGui::SeparatorText("Physics");
                ImGui::DragFloat("Gravity Scale##Ejecta", &settings.GravityScale, 0.01f, 0.0f, 5.0f, "%.2f");
                ImGui::DragFloat("Drag##Ejecta", &settings.DragCoefficient, 0.1f, 0.0f, 20.0f, "%.1f");

                ImGui::SeparatorText("Advanced Simulation");
                ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "Modify with care — may cause visual artifacts");
                ImGui::DragFloat("Wind Influence##Ejecta", &settings.WindInfluence, 0.01f, 0.0f, 1.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("How strongly wind affects snow puffs (0=none, 1=full)");
                ImGui::DragFloat("Noise Strength##Ejecta", &settings.NoiseStrength, 0.01f, 0.0f, 5.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Turbulence intensity for organic motion");
                ImGui::DragFloat("Noise Frequency##Ejecta", &settings.NoiseFrequency, 0.1f, 0.0f, 20.0f, "%.1f");
                ImGui::DragFloat("Ground Y##Ejecta", &settings.GroundY, 0.1f, -1000.0f, 1000.0f, "%.1f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Y height of the ground plane for particle collision");
                ImGui::DragFloat("Collision Bounce##Ejecta", &settings.CollisionBounce, 0.01f, 0.0f, 1.0f, "%.2f");
                ImGui::DragFloat("Collision Friction##Ejecta", &settings.CollisionFriction, 0.01f, 0.0f, 1.0f, "%.2f");

                if (ImGui::Button("Reset Ejecta##SnowEjecta"))
                {
                    SnowEjectaSystem::Reset();
                }
            }

            ImGui::Unindent();
        }
    }

    void PostProcessSettingsPanel::DrawPrecipitationSection() const
    {
        OLO_PROFILE_FUNCTION();

        auto& settings = Renderer3D::GetPrecipitationSettings();

        if (ImGui::CollapsingHeader("Precipitation"))
        {
            ImGui::Indent();

            ImGui::Checkbox("Enable##Precipitation", &settings.Enabled);

            // Type selector
            constexpr std::array typeNames = { "Snow", "Rain", "Hail", "Sleet" };
            const int typeCount = static_cast<int>(typeNames.size());

            // Normalize Type into valid range before any use
            settings.Type = static_cast<PrecipitationType>(std::clamp(static_cast<int>(std::to_underlying(settings.Type)), 0, typeCount - 1));

            if (int typeIdx = static_cast<int>(std::to_underlying(settings.Type)); ImGui::Combo("Type##Precip", &typeIdx, typeNames.data(), typeCount))
            {
                settings.Type = static_cast<PrecipitationType>(std::clamp(typeIdx, 0, typeCount - 1));
            }
            ImGui::SameLine();
            if (ImGui::Button("Apply Defaults##Precip"))
            {
                bool wasEnabled = settings.Enabled;
                f32 prevIntensity = settings.Intensity;
                settings = PrecipitationSettings::GetDefaultsForType(settings.Type);
                settings.Enabled = wasEnabled;
                settings.Intensity = prevIntensity;
                PrecipitationSystem::Reset();
                ScreenSpacePrecipitation::Reset();
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Reset parameters to defaults for this type (preserving Enabled and Intensity)");

            if (settings.Enabled)
            {
                // Intensity slider with preset buttons
                ImGui::SeparatorText("Intensity");
                ImGui::SliderFloat("Intensity##Precip", &settings.Intensity, 0.0f, 1.0f, "%.2f");
                if (ImGui::Button("Light##Precip"))
                    settings.Intensity = 0.15f;
                ImGui::SameLine();
                if (ImGui::Button("Moderate##Precip"))
                    settings.Intensity = 0.4f;
                ImGui::SameLine();
                if (ImGui::Button("Heavy##Precip"))
                    settings.Intensity = 0.7f;
                ImGui::SameLine();
                if (ImGui::Button("Blizzard##Precip"))
                    settings.Intensity = 1.0f;
                ImGui::DragFloat("Transition Speed##Precip", &settings.TransitionSpeed, 0.01f, 0.01f, 10.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("How quickly intensity ramps to target (higher = faster)");

                ImGui::SeparatorText("Emission");
                settings.BaseEmissionRate = static_cast<u32>(std::clamp(static_cast<int>(settings.BaseEmissionRate), 100, 50000));
                if (int baseRate = static_cast<int>(settings.BaseEmissionRate); ImGui::DragInt("Base Rate##Precip", &baseRate, 50, 100, 50000))
                {
                    settings.BaseEmissionRate = static_cast<u32>(std::clamp(baseRate, 100, 50000));
                }

                ImGui::SeparatorText("Near Field");
                ImGui::DragFloat3("Extent##NearPrecip", &settings.NearFieldExtent.x, 0.5f, 1.0f, 100.0f, "%.1f");
                ImGui::DragFloat("Particle Size##NearPrecip", &settings.NearFieldParticleSize, 0.001f, 0.001f, 0.5f, "%.3f");
                ImGui::DragFloat("Size Variance##NearPrecip", &settings.NearFieldSizeVariance, 0.001f, 0.0f, 0.1f, "%.3f");
                ImGui::DragFloat("Speed Min##NearPrecip", &settings.NearFieldSpeedMin, 0.1f, 0.0f, 20.0f, "%.1f");
                ImGui::DragFloat("Speed Max##NearPrecip", &settings.NearFieldSpeedMax, 0.1f, 0.0f, 20.0f, "%.1f");
                settings.NearFieldSpeedMax = std::max(settings.NearFieldSpeedMax, settings.NearFieldSpeedMin);
                ImGui::DragFloat("Lifetime##NearPrecip", &settings.NearFieldLifetime, 0.1f, 0.1f, 30.0f, "%.1f");

                ImGui::SeparatorText("Far Field");
                ImGui::DragFloat3("Extent##FarPrecip", &settings.FarFieldExtent.x, 1.0f, 10.0f, 500.0f, "%.0f");
                ImGui::DragFloat("Particle Size##FarPrecip", &settings.FarFieldParticleSize, 0.001f, 0.001f, 0.3f, "%.3f");
                ImGui::DragFloat("Speed Min##FarPrecip", &settings.FarFieldSpeedMin, 0.1f, 0.0f, 15.0f, "%.1f");
                ImGui::DragFloat("Speed Max##FarPrecip", &settings.FarFieldSpeedMax, 0.1f, 0.0f, 15.0f, "%.1f");
                settings.FarFieldSpeedMax = std::max(settings.FarFieldSpeedMax, settings.FarFieldSpeedMin);
                ImGui::DragFloat("Lifetime##FarPrecip", &settings.FarFieldLifetime, 0.1f, 0.1f, 60.0f, "%.1f");
                ImGui::DragFloat("Alpha Multiplier##FarPrecip", &settings.FarFieldAlphaMultiplier, 0.01f, 0.0f, 1.0f, "%.2f");

                ImGui::SeparatorText("Physics");
                ImGui::DragFloat("Gravity Scale##Precip", &settings.GravityScale, 0.01f, 0.0f, 5.0f, "%.2f");
                ImGui::DragFloat("Wind Influence##Precip", &settings.WindInfluence, 0.01f, 0.0f, 2.0f, "%.2f");
                ImGui::DragFloat("Wind Drift Limit (m/s, 0 = none)##Precip", &settings.WindDriftLimit, 0.05f, 0.0f, 20.0f, "%.2f");
                ImGui::Checkbox("Falls Down The Screen##Precip", &settings.FallsDownTheScreen);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("For a camera that looks down: no particle climbs the picture, at any tilt and while the camera moves");
                ImGui::DragFloat("Snow Fall Speed (m/s, 0 = gravity and drag)##Precip", &settings.SnowFallSpeed, 0.05f, 0.0f, 20.0f, "%.2f");
                ImGui::Checkbox("Motion Streaks##Precip", &settings.MotionStreaks);

                ImGui::SeparatorText("Storm (grows with the intensity of snow)");
                ImGui::DragFloat("Flake Size##Storm", &settings.StormFlakeSize, 0.05f, 0.1f, 5.0f, "%.2f x");
                ImGui::DragFloat("Falling Snow in the Distance##Storm", &settings.StormVeil, 0.01f, 0.0f, 1.0f, "%.2f");
                ImGui::DragFloat("Banks of Haze##Storm", &settings.StormHaze, 0.05f, 0.0f, 10.0f, "%.2f x");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("How many times more haze a bank adds to the scene's fog. This and the snow in the distance need the fog switched on");

                ImGui::SeparatorText("Movement");
                ImGui::DragFloat("Drag##Precip", &settings.DragCoefficient, 0.1f, 0.0f, 10.0f, "%.1f");
                ImGui::DragFloat("Turbulence##Precip", &settings.TurbulenceStrength, 0.01f, 0.0f, 5.0f, "%.2f");
                ImGui::DragFloat("Turbulence Freq##Precip", &settings.TurbulenceFrequency, 0.1f, 0.0f, 20.0f, "%.1f");

                ImGui::SeparatorText("Ground Interaction");
                ImGui::Checkbox("Ground Collision##Precip", &settings.GroundCollisionEnabled);
                ImGui::DragFloat("Ground Y##Precip", &settings.GroundY, 0.1f, -1000.0f, 1000.0f, "%.1f");
                ImGui::DragFloat("Bounce##Precip", &settings.CollisionBounce, 0.01f, 0.0f, 1.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("0 = stick/splash, >0 = bounce (hail)");
                ImGui::DragFloat("Friction##Precip", &settings.CollisionFriction, 0.01f, 0.0f, 1.0f, "%.2f");
                ImGui::Checkbox("Feed Accumulation##Precip", &settings.FeedAccumulation);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Landed particles contribute to snow depth clipmap (Snow/Sleet only)");
                ImGui::DragFloat("Feed Rate##Precip", &settings.AccumulationFeedRate, 0.0001f, 0.0f, 1.0f, "%.4f");

                ImGui::SeparatorText("Screen Effects");
                ImGui::Checkbox("Screen Streaks##Precip", &settings.ScreenStreaksEnabled);
                ImGui::DragFloat("Streak Intensity##Precip", &settings.ScreenStreakIntensity, 0.01f, 0.0f, 1.0f, "%.2f");
                ImGui::DragFloat("Streak Length##Precip", &settings.ScreenStreakLength, 0.01f, 0.0f, 2.0f, "%.2f");
                ImGui::Checkbox("Lens Impacts##Precip", &settings.LensImpactsEnabled);
                ImGui::DragFloat("Impact Rate##Precip", &settings.LensImpactRate, 0.1f, 0.0f, 20.0f, "%.1f");
                ImGui::DragFloat("Impact Lifetime##Precip", &settings.LensImpactLifetime, 0.1f, 0.1f, 10.0f, "%.1f");
                ImGui::DragFloat("Impact Size##Precip", &settings.LensImpactSize, 0.001f, 0.001f, 0.3f, "%.3f");

                ImGui::SeparatorText("LOD & Budget");
                ImGui::DragFloat("LOD Near##Precip", &settings.LODNearDistance, 1.0f, 1.0f, 100.0f, "%.0f");
                ImGui::DragFloat("LOD Far##Precip", &settings.LODFarDistance, 1.0f, 10.0f, 500.0f, "%.0f");
                settings.LODFarDistance = std::max(settings.LODFarDistance, settings.LODNearDistance + 1.0f);
                ImGui::DragFloat("Frame Budget (ms)##Precip", &settings.FrameBudgetMs, 0.1f, 0.1f, 5.0f, "%.1f");

                ImGui::SeparatorText("Visual");
                ImGui::ColorEdit4("Particle Color##Precip", &settings.ParticleColor.x);
                ImGui::DragFloat("Color Variance##Precip", &settings.ColorVariance, 0.01f, 0.0f, 1.0f, "%.2f");
                ImGui::DragFloat("Rotation Speed##Precip", &settings.RotationSpeed, 0.1f, 0.0f, 10.0f, "%.1f");

                ImGui::SeparatorText("Statistics");
                auto stats = PrecipitationSystem::GetStatistics();
                ImGui::Text("Effective Emission Rate: %.0f", stats.EffectiveEmissionRate);
                ImGui::Text("GPU Time: %.2f ms", stats.GPUTimeMs);
                ImGui::Text("Current Intensity: %.2f", PrecipitationSystem::GetCurrentIntensity());
                ImGui::Text("Active Lens Impacts: %u", ScreenSpacePrecipitation::GetActiveLensImpactCount());

                if (ImGui::Button("Reset Precipitation##Precip"))
                {
                    PrecipitationSystem::Reset();
                    ScreenSpacePrecipitation::Reset();
                }
            }

            ImGui::Unindent();
        }
    }

    void PostProcessSettingsPanel::DrawFogSection() const
    {
        if (ImGui::CollapsingHeader("Fog & Atmosphere"))
        {
            ImGui::Indent();

            auto& fog = Renderer3D::GetFogSettings();

            ImGui::Checkbox("Enable Fog", &fog.Enabled);

            if (fog.Enabled)
            {
                // Fog mode dropdown
                const char* fogModes[] = { "Linear", "Exponential", "Exponential\xc2\xb2" };
                if (int currentMode = static_cast<int>(std::to_underlying(fog.Mode)); ImGui::Combo("Fog Mode", &currentMode, fogModes, IM_ARRAYSIZE(fogModes)))
                {
                    fog.Mode = static_cast<FogMode>(currentMode);
                }

                ImGui::ColorEdit3("Fog Color", glm::value_ptr(fog.Color));
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Used in a scene without a computed sky. With a Procedural Sky or a Time Of Day component the fog takes the sky's own colour.");

                if (fog.Mode == FogMode::Linear)
                {
                    ImGui::DragFloat("Start Distance", &fog.Start, 1.0f, 0.0f, 5000.0f, "%.1f");
                    ImGui::DragFloat("End Distance", &fog.End, 1.0f, 0.0f, 10000.0f, "%.1f");
                    if (fog.End < fog.Start)
                    {
                        fog.End = fog.Start + 1.0f;
                    }
                }
                else
                {
                    ImGui::SliderFloat("Density", &fog.Density, 0.0f, 0.5f, "%.7f", ImGuiSliderFlags_Logarithmic);
                }
                ImGui::SliderFloat("Clean Air", &fog.AirShare, 0.0f, 1.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("How blue the distance turns. 0 = mist: every colour fades alike.\nNo effect with volumetric fog.");
                ImGui::SliderFloat("Low Sun Density", &fog.LowSunDensity, 0.0f, 5.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Times the density in the morning, evening and night. Needs a Time of Day component.");

                ImGui::Separator();
                ImGui::Text("Height Fog");
                ImGui::SliderFloat("Height Falloff", &fog.HeightFalloff, 0.0001f, 1.0f, "%.4f", ImGuiSliderFlags_Logarithmic);
                ImGui::DragFloat("Height Offset", &fog.HeightOffset, 0.5f, -10000.0f, 10000.0f, "%.1f");

                ImGui::Separator();
                ImGui::SliderFloat("Max Opacity", &fog.MaxOpacity, 0.0f, 1.0f, "%.2f");

                // Atmospheric scattering sub-section
                ImGui::Separator();
                DrawAtmosphericScatteringSection(fog);

                // Volumetric fog sub-section
                ImGui::Separator();
                DrawVolumetricFogSection(fog);
            }

            ImGui::Unindent();
        }
    }

    void PostProcessSettingsPanel::DrawAtmosphericScatteringSection(FogSettings& fog)
    {
        if (ImGui::TreeNode("Atmospheric Scattering"))
        {
            ImGui::Checkbox("Enable Scattering", &fog.EnableScattering);

            if (fog.EnableScattering)
            {
                ImGui::ColorEdit3("Rayleigh Color", glm::value_ptr(fog.RayleighColor));
                ImGui::SliderFloat("Rayleigh Strength", &fog.RayleighStrength, 0.0f, 5.0f, "%.2f");
                ImGui::SliderFloat("Mie Strength", &fog.MieStrength, 0.0f, 0.1f, "%.4f");
                ImGui::SliderFloat("Mie Directionality", &fog.MieDirectionality, 0.0f, 0.99f, "%.2f");
                ImGui::SliderFloat("Sun Intensity", &fog.SunIntensity, 0.0f, 100.0f, "%.1f");
            }

            ImGui::TreePop();
        }
    }

    void PostProcessSettingsPanel::DrawVolumetricFogSection(FogSettings& fog)
    {
        if (ImGui::TreeNode("Volumetric Fog"))
        {
            ImGui::Checkbox("Enable Volumetric", &fog.EnableVolumetric);

            if (fog.EnableVolumetric)
            {
                ImGui::SliderInt("Ray-March Samples", &fog.VolumetricSamples, 4, 128);
                ImGui::SliderFloat("Absorption", &fog.AbsorptionCoefficient, 0.0f, 0.2f, "%.4f");

                ImGui::Separator();
                ImGui::Checkbox("Enable Noise", &fog.EnableNoise);
                if (fog.EnableNoise)
                {
                    ImGui::SliderFloat("Noise Scale", &fog.NoiseScale, 0.001f, 0.1f, "%.4f");
                    ImGui::SliderFloat("Noise Speed", &fog.NoiseSpeed, 0.0f, 2.0f, "%.2f");
                    ImGui::SliderFloat("Noise Intensity", &fog.NoiseIntensity, 0.0f, 1.0f, "%.2f");
                }

                ImGui::Separator();
                ImGui::Checkbox("Enable Light Shafts", &fog.EnableLightShafts);
                if (fog.EnableLightShafts)
                {
                    ImGui::SliderFloat("Light Shaft Intensity", &fog.LightShaftIntensity, 0.0f, 5.0f, "%.2f");
                }

                ImGui::Separator();
                ImGui::Checkbox("Enable Self-Shadowing", &fog.EnableVolumetricSelfShadow);
                if (ImGui::IsItemHovered())
                {
                    ImGui::SetTooltip("The fog occludes light along its OWN depth (issue #723).\n"
                                      "Light shafts above are occlusion by SCENE geometry;\n"
                                      "this is the medium shadowing itself, which is what gives a\n"
                                      "dense fog volume a lit face and a dark interior.");
                }
                if (fog.EnableVolumetricSelfShadow)
                {
                    ImGui::SliderFloat("Self-Shadow Strength", &fog.VolumetricSelfShadowStrength, 0.0f, 1.0f, "%.2f");
                    ImGui::DragFloat("Self-Shadow Extent", &fog.VolumetricSelfShadowExtent, 5.0f, 4.0f, 20000.0f, "%.0f m");
                    if (ImGui::IsItemHovered())
                    {
                        ImGui::SetTooltip("World extent of the shadow volume's camera-centered window.\n"
                                          "Fog volumes reaching outside it still widen the volume, up to 4x this.");
                    }
                }
            }

            ImGui::TreePop();
        }
    }
} // namespace OloEngine
