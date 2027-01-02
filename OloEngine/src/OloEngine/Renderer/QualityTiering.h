#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/MaterialFiltering.h"
#include "OloEngine/Renderer/MountainShadeQuality.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/Shadow/ShadowMap.h"

#include <string_view>

namespace OloEngine
{
    enum class QualityPreset : u8
    {
        Low,
        Medium,
        High,
        Ultra,
        Custom
    };

    struct QualityTieringSettings
    {
        QualityPreset Preset = QualityPreset::High;

        // Shadow
        u32 ShadowResolution = 4096;
        f32 ShadowSoftness = 1.0f;
        bool ShadowEnabled = true;
        // Percentage-Closer Soft Shadows (contact-hardening variable penumbra).
        // Ultra-tier only — PCSS measured as the single largest scene-pass cost
        // (SponzaCSM A/B, 2026-07-02), so Low/Medium/High use hardware PCF.
        bool SoftShadows = false;

        // AO
        AOTechnique AO = AOTechnique::GTAO;
        i32 SSAOSamples = 32;
        f32 SSAORadius = 0.5f;
        f32 SSAOBias = 0.025f;
        i32 GTAODenoisePasses = 3;
        f32 GTAORadius = 0.5f;
        f32 GTAOWideRadius = 9.0f;
        f32 GTAOPower = 2.2f;

        // Post-process toggles
        bool BloomEnabled = true;
        i32 BloomIterations = 5;
        bool FXAAEnabled = true;
        bool DOFEnabled = false;
        bool MotionBlurEnabled = false;
        bool VignetteEnabled = false;
        bool ChromaticAberrationEnabled = false;

        // Multi-animal scheduling budget (issue #1258). The per-frame
        // allowance the population scheduler shares out, in AnimalCostModel's
        // calibrated units (one unit is one microsecond on the calibration
        // machine). Applied to RendererSettings via
        // ApplyTieringToRendererSettings alongside the DDGI knobs, and
        // one-directional for the same reason: RendererSettings is a runtime
        // knob set, not part of the per-scene PostProcessSettings overlay that
        // StripTieringOverlay round-trips.
        //
        // A TIER IS A BUDGET, NOT A QUALITY SWITCH, and that is criterion 4's
        // axis made concrete: the same population is scheduled against a
        // different allowance on Low than on Ultra, so the tiers differ by how
        // much work the herd may spend rather than by a feature being turned
        // off. What the budget must never buy back is the hero, which is why
        // AnimalProtectHero is not a tiered field.
        //
        // These struct defaults ARE the High-tier values, matching every other
        // field here.
        bool AnimalSchedulingEnabled = true;
        f32 AnimalFrameBudgetUnits = 6000.0f;

        // Groom detail bias (issue #1616): divides every groom pixel threshold
        // (see RendererSettings::GroomDetailBias). A tier trades groom detail
        // for frame time with it the way it trades the herd's with the budget
        // above; High is 1, the bias that leaves every coat as authored.
        f32 GroomDetailBias = 1.0f;

        // Snow surface detail 0..2 (issue #2165), see RendererSettings::SnowDetail.
        i32 SnowDetail = 2;

        // Material texture anisotropy (issue #2168), see
        // RendererSettings::MaterialAnisotropy.
        u32 MaterialAnisotropy = kMaterialAnisotropyDefault;
        // Shade between mountains (issue #2173), applied to RendererSettings like the
        // bias above. The Low tier keeps it: one texture read, and it is the only
        // shadow that tier has.
        MountainShadeQuality MountainShade = MountainShadeQuality::High;

        // Realtime DDGI (issue #632). Applied to RendererSettings via
        // ApplyTieringToRendererSettings — one-directional (not part of the
        // per-scene PP overlay StripTieringOverlay round-trips), since
        // RendererSettings::EnableDDGI/DDGIBudgetScale are runtime knobs.
        bool DDGIEnabled = true;
        f32 DDGIBudgetScale = 1.0f;

        // Canonical High-preset defaults (single source of truth for struct initializers).
        [[nodiscard]] static QualityTieringSettings HighDefaults();
    };

    // Return the canonical preset values for a named tier (Custom returns High defaults).
    [[nodiscard]] QualityTieringSettings GetPresetSettings(QualityPreset preset);

    // Write tiering values into the runtime structs.
    void ApplyTieringToSettings(const QualityTieringSettings& tiering, PostProcessSettings& pp, ShadowSettings& shadow);

    // Write the tier's realtime-DDGI knobs into RendererSettings (issue #632).
    // Separate from ApplyTieringToSettings because RendererSettings is not part
    // of the per-scene PP overlay round-trip — call it alongside at apply sites.
    struct RendererSettings;
    void ApplyTieringToRendererSettings(const QualityTieringSettings& tiering, RendererSettings& renderer);

    // The groom LOD console variables: views of RendererSettings fields, not
    // second copies of them, so a preset applied after a console write wins and
    // the console reads back what the frame uses. Each refuses an unusable
    // value by name. Idempotent: registered once for the process, whoever calls
    // first (Renderer3D::Init).
    //   OLO_GROOM_DETAIL_BIAS            GroomDetailBias (#1616), a finite number
    //                                    in [kGroomDetailBiasMin, kGroomDetailBiasMax]
    //   OLO_GROOM_LOD_CROSSFADE_FRAMES   GroomLodCrossFadeFrames (#1612), 0..120
    //   OLO_GROOM_LOD_MAX_CROSSFADES     GroomLodMaxCrossFades (#1612), 0..64
    void RegisterGroomCVars();

    // OLO_MATERIAL_ANISOTROPY: a view of RendererSettings::MaterialAnisotropy (#2168),
    // a whole number in [kMaterialAnisotropyMin, kMaterialAnisotropyMax]. Same rules as
    // the groom variables above.
    void RegisterMaterialFilteringCVars();

    // Copy tier-owned PP fields from tiering into pp (single mapping used by Apply and Strip).
    void CopyTierPPFields(const QualityTieringSettings& tiering, PostProcessSettings& pp);

    // Build a saveable PP by taking user-edited non-tier fields from rendererPP
    // while preserving tier-owned fields from scenePP (the un-tiered original).
    [[nodiscard]] PostProcessSettings StripTieringOverlay(const PostProcessSettings& rendererPP, const PostProcessSettings& scenePP);

    // String conversions
    [[nodiscard]] std::string_view QualityPresetToString(QualityPreset preset);
    [[nodiscard]] QualityPreset QualityPresetFromString(std::string_view str);

} // namespace OloEngine
