#include "OloEnginePCH.h"
#include <gtest/gtest.h>

// Unit tests for the pure reasoning behind olo_render_why_not_visible (issue #306
// item A, rendering half; the inspection counterpart called out by #316).
// The reasoning lives in a header-only free function with no EnTT / renderer /
// editor / GPU dependencies precisely so it can be exercised here without a live
// editor or GPU — the test binary compiles the MCP dispatch core but deliberately
// NOT McpTools.cpp (the editor-backed handler). The live tool is verified
// separately over the MCP attach loop; this pins the verdict cascade that maps
// gathered facts -> root-cause explanation.
#include "MCP/McpRenderExplain.h"

#include <algorithm>
#include <string>

namespace
{
    using OloEngine::MCP::RenderExplain::DecalModeNeedsItsMap;
    using OloEngine::MCP::RenderExplain::DecalUsesModeSpecificTexture;
    using OloEngine::MCP::RenderExplain::EntityRenderFacts;
    using OloEngine::MCP::RenderExplain::ExplainWhyNotVisible;
    using OloEngine::MCP::RenderExplain::SetDecalTextureFacts;
    using OloEngine::MCP::RenderExplain::WhyNotVisibleInput;
    using OloEngine::MCP::RenderExplain::WhyNotVisibleVerdict;

    // The canonical "this entity is fully set up to render AND is on screen" input.
    // A mesh with geometry, non-degenerate scale, clean shader, in front of the
    // camera and inside the frustum. Each test mutates exactly one field to isolate
    // a single branch of the cascade.
    WhyNotVisibleInput MakeVisible()
    {
        WhyNotVisibleInput in;
        in.SceneLoaded = true;
        in.CameraKnown = true;
        in.AnyShaderHasErrors = false;
        in.ShaderErrorCount = 0;

        EntityRenderFacts& e = in.Entity;
        e.EntityExists = true;
        e.HasRenderable = true;
        e.RenderableKind = "MeshComponent";
        e.GeometryRequired = true;
        e.GeometryPresent = true;
        e.HasVisibilityFlag = false;
        e.VisibilityFlagOn = true;
        e.ScaleDegenerate = false;
        e.HasMaterialShader = true;
        e.MaterialShaderName = "PBR";
        e.MaterialShaderHasErrors = false;
        e.BoundsKnown = true;
        e.BehindCamera = false;
        e.InFrustum = true;
        return in;
    }

    WhyNotVisibleInput MakeVisibleDecal()
    {
        WhyNotVisibleInput in = MakeVisible();
        EntityRenderFacts& e = in.Entity;
        e.RenderableKind = "DecalComponent";
        e.IsDecal = true;
        e.RenderingPath = "Deferred";
        e.DecalMode = "albedo";
        e.DecalTextureRequired = true;
        e.DecalTexturePresent = true;
        e.DecalTextureSlot = "AlbedoTexture";
        e.ReceiverIntersectionKnown = true;
        e.ReceiverIntersectsProjection = true;
        e.SubmissionKnown = true;
        e.Submitted = true;
        e.DrawIssuedKnown = true;
        e.DrawIssued = true;
        e.FragmentResultKnown = true;
        e.FragmentsSurvived = true;
        return in;
    }

    bool HasCheckContaining(const WhyNotVisibleVerdict& v, const std::string& needle)
    {
        return std::any_of(v.Checks.begin(), v.Checks.end(),
                           [&](const std::string& line)
                           { return line.find(needle) != std::string::npos; });
    }
} // namespace

TEST(McpRenderExplain, FullyConfiguredAndInViewShouldBeVisible)
{
    const WhyNotVisibleVerdict v = ExplainWhyNotVisible(MakeVisible());
    EXPECT_EQ("should_be_visible", v.ReasonCode);
    EXPECT_TRUE(v.RenderableConfigOk);
    EXPECT_TRUE(v.Visible);
    EXPECT_FALSE(v.Summary.empty());
    // No failing checks on the happy path.
    EXPECT_FALSE(HasCheckContaining(v, "[fail]"));
    // The frustum gate should have been recorded as passed.
    EXPECT_TRUE(HasCheckContaining(v, "[ok] the entity is inside the editor camera frustum"));
}

TEST(McpRenderExplain, NoSceneIsRejectedFirst)
{
    WhyNotVisibleInput in = MakeVisible();
    in.SceneLoaded = false;
    const WhyNotVisibleVerdict v = ExplainWhyNotVisible(in);
    EXPECT_EQ("no_scene", v.ReasonCode);
    EXPECT_FALSE(v.RenderableConfigOk);
    EXPECT_FALSE(v.Visible);
    // Rejected before any later checks were recorded.
    EXPECT_EQ(1u, v.Checks.size());
}

TEST(McpRenderExplain, EntityMissing)
{
    WhyNotVisibleInput in = MakeVisible();
    in.Entity.EntityExists = false;
    const WhyNotVisibleVerdict v = ExplainWhyNotVisible(in);
    EXPECT_EQ("entity_missing", v.ReasonCode);
    EXPECT_FALSE(v.RenderableConfigOk);
}

TEST(McpRenderExplain, NotRenderable)
{
    WhyNotVisibleInput in = MakeVisible();
    in.Entity.HasRenderable = false;
    const WhyNotVisibleVerdict v = ExplainWhyNotVisible(in);
    EXPECT_EQ("not_renderable", v.ReasonCode);
    EXPECT_FALSE(v.RenderableConfigOk);
}

TEST(McpRenderExplain, GeometryMissingReportedAfterRenderable)
{
    WhyNotVisibleInput in = MakeVisible();
    in.Entity.GeometryPresent = false;
    in.Entity.GeometryDetail = "the MeshComponent's MeshSource is null";
    const WhyNotVisibleVerdict v = ExplainWhyNotVisible(in);
    EXPECT_EQ("geometry_missing", v.ReasonCode);
    EXPECT_FALSE(v.RenderableConfigOk);
    EXPECT_TRUE(HasCheckContaining(v, "[ok] the entity has a renderable component (MeshComponent)"));
    // The handler-provided specifics are woven into the summary.
    EXPECT_NE(std::string::npos, v.Summary.find("MeshSource is null"));
}

TEST(McpRenderExplain, GeometryNotRequiredSkipsTheGeometryGate)
{
    // A sprite/circle/text renderable needs no asset — a "missing" asset must NOT
    // trip geometry_missing.
    WhyNotVisibleInput in = MakeVisible();
    in.Entity.RenderableKind = "SpriteRendererComponent";
    in.Entity.GeometryRequired = false;
    in.Entity.GeometryPresent = false; // ignored when GeometryRequired is false
    in.Entity.BoundsKnown = false;     // 2D renderables skip the camera checks
    const WhyNotVisibleVerdict v = ExplainWhyNotVisible(in);
    EXPECT_NE("geometry_missing", v.ReasonCode);
    EXPECT_EQ("should_be_visible", v.ReasonCode);
    EXPECT_TRUE(v.RenderableConfigOk);
}

TEST(McpRenderExplain, DecalIsAFirstClassRenderable)
{
    const WhyNotVisibleVerdict v = ExplainWhyNotVisible(MakeVisibleDecal());
    EXPECT_EQ("should_be_visible", v.ReasonCode);
    EXPECT_TRUE(v.RenderableConfigOk);
    EXPECT_TRUE(v.Visible);
    EXPECT_TRUE(HasCheckContaining(v, "renderable component (DecalComponent)"));
    EXPECT_TRUE(HasCheckContaining(v, "scene submitted this decal"));
    EXPECT_TRUE(HasCheckContaining(v, "decal render pass issued the draw"));
    EXPECT_TRUE(HasCheckContaining(v, "decal fragment survived"));
}

TEST(McpRenderExplain, DecalNotSubmittedIsDistinctFromNotRenderable)
{
    WhyNotVisibleInput in = MakeVisibleDecal();
    in.Entity.Submitted = false;
    const WhyNotVisibleVerdict v = ExplainWhyNotVisible(in);
    EXPECT_EQ("not_submitted", v.ReasonCode);
    EXPECT_NE("not_renderable", v.ReasonCode);
    EXPECT_TRUE(HasCheckContaining(v, "did not submit this decal"));
}

TEST(McpRenderExplain, DecalWithoutAReceivingSurfaceReportsProjectionFailure)
{
    WhyNotVisibleInput in = MakeVisibleDecal();
    in.Entity.ReceiverIntersectsProjection = false;
    const WhyNotVisibleVerdict v = ExplainWhyNotVisible(in);
    EXPECT_EQ("decal_no_receiver", v.ReasonCode);
    EXPECT_TRUE(HasCheckContaining(v, "projection box contains no receiving surface"));
}

TEST(McpRenderExplain, DecalMissingItsModeTextureIsNotGeometryMissing)
{
    WhyNotVisibleInput in = MakeVisibleDecal();
    in.Entity.DecalMode = "normal";
    in.Entity.DecalTextureSlot = "NormalTexture";
    in.Entity.DecalTexturePresent = false;
    const WhyNotVisibleVerdict v = ExplainWhyNotVisible(in);
    EXPECT_EQ("decal_texture_missing", v.ReasonCode);
    EXPECT_NE(std::string::npos, v.Summary.find("NormalTexture"));
}

// Without its map an albedo, RMA or emissive decal samples white, so its
// colour is what it writes; a normal decal samples a flat normal and changes
// nothing. Only the normal mode is reported as missing its map.
TEST(McpRenderExplain, OnlyANormalDecalNeedsItsMapToChangeAnything)
{
    EXPECT_TRUE(DecalModeNeedsItsMap("normal"));
    EXPECT_FALSE(DecalModeNeedsItsMap("albedo"));
    EXPECT_FALSE(DecalModeNeedsItsMap("rma"));
    EXPECT_FALSE(DecalModeNeedsItsMap("emissive"));
}

// The verdict a map-less decal of each mode gets through the facts the tool
// handler builds: only the normal decal is reported, and its summary says it
// draws but changes nothing.
TEST(McpRenderExplain, AMapLessDecalIsReportedOnlyWhenItsModeNeedsTheMap)
{
    for (const char* mode : { "albedo", "rma", "emissive" })
    {
        WhyNotVisibleInput in = MakeVisibleDecal();
        in.Entity.DecalMode = mode;
        SetDecalTextureFacts(in.Entity, mode, false);
        const WhyNotVisibleVerdict v = ExplainWhyNotVisible(in);
        EXPECT_NE("decal_texture_missing", v.ReasonCode) << mode;
    }

    WhyNotVisibleInput in = MakeVisibleDecal();
    in.Entity.DecalMode = "normal";
    in.Entity.DecalTextureSlot = "normal";
    SetDecalTextureFacts(in.Entity, "normal", false);
    const WhyNotVisibleVerdict v = ExplainWhyNotVisible(in);
    EXPECT_EQ("decal_texture_missing", v.ReasonCode);
    EXPECT_NE(std::string::npos, v.Summary.find("changes nothing on screen")) << v.Summary;

    // A loaded map clears it.
    SetDecalTextureFacts(in.Entity, "normal", true);
    EXPECT_NE("decal_texture_missing", ExplainWhyNotVisible(in).ReasonCode);
}

// A sample from before the decal query stopped for idleness describes an
// earlier frame: the verdict says so and draws no conclusion from it.
TEST(McpRenderExplain, ARetainedDecalSampleIsReportedAsEarlierAndNotUsed)
{
    WhyNotVisibleInput in = MakeVisibleDecal();
    in.Entity.DecalSampleRetained = true;
    in.Entity.SubmissionKnown = false;
    in.Entity.DrawIssuedKnown = false;
    in.Entity.ReceiverIntersectionKnown = false;
    in.Entity.FragmentResultKnown = false;
    const WhyNotVisibleVerdict v = ExplainWhyNotVisible(in);
    EXPECT_TRUE(HasCheckContaining(v, "from an earlier frame"));
    EXPECT_FALSE(HasCheckContaining(v, "[ok] at least one decal fragment survived"));
    // No verdict about the current frame: not "should be on screen".
    EXPECT_EQ("decal_sample_stale", v.ReasonCode);
    EXPECT_FALSE(v.Visible);
    EXPECT_NE(std::string::npos, v.Summary.find("ask again")) << v.Summary;
    EXPECT_EQ(std::string::npos, v.Summary.find("should be on screen")) << v.Summary;

    // A current sample (after a completed frame) keeps the normal verdict.
    in.Entity.DecalSampleRetained = false;
    in.Entity.SubmissionKnown = true;
    in.Entity.DrawIssuedKnown = true;
    in.Entity.FragmentResultKnown = true;
    EXPECT_NE("decal_sample_stale", ExplainWhyNotVisible(in).ReasonCode);
}

TEST(McpRenderExplain, ForwardAndTransparentDecalsIgnoreModeSpecificTextureSlots)
{
    EXPECT_FALSE(DecalUsesModeSpecificTexture("Forward", false));
    EXPECT_FALSE(DecalUsesModeSpecificTexture("Forward+", false));
    EXPECT_FALSE(DecalUsesModeSpecificTexture("Deferred", true));
    EXPECT_TRUE(DecalUsesModeSpecificTexture("Deferred", false));
}

TEST(McpRenderExplain, SubmittedDecalCanFailToIssueItsDraw)
{
    WhyNotVisibleInput in = MakeVisibleDecal();
    in.Entity.DrawIssued = false;
    const WhyNotVisibleVerdict v = ExplainWhyNotVisible(in);
    EXPECT_EQ("draw_not_issued", v.ReasonCode);
    EXPECT_TRUE(v.RenderableConfigOk);
    EXPECT_TRUE(HasCheckContaining(v, "did not issue a draw"));
}

TEST(McpRenderExplain, IssuedDecalWithZeroFragmentsIsReportedExactly)
{
    WhyNotVisibleInput in = MakeVisibleDecal();
    in.Entity.FragmentsSurvived = false;
    const WhyNotVisibleVerdict v = ExplainWhyNotVisible(in);
    EXPECT_EQ("zero_fragments", v.ReasonCode);
    EXPECT_TRUE(v.RenderableConfigOk);
    EXPECT_FALSE(v.Visible);
    EXPECT_TRUE(HasCheckContaining(v, "zero surviving fragments"));
    EXPECT_NE(std::string::npos, v.Summary.find("draw was issued"));
}

TEST(McpRenderExplain, DecalObservationFailuresDoNotPreemptDegenerateScale)
{
    WhyNotVisibleInput in = MakeVisibleDecal();
    in.Entity.ScaleDegenerate = true;
    in.Entity.Submitted = false;
    in.Entity.ReceiverIntersectsProjection = false;
    in.Entity.DrawIssued = false;
    in.Entity.FragmentsSurvived = false;
    const WhyNotVisibleVerdict v = ExplainWhyNotVisible(in);
    EXPECT_EQ("degenerate_scale", v.ReasonCode);
}

TEST(McpRenderExplain, DecalObservationFailuresDoNotPreemptOutsideFrustum)
{
    WhyNotVisibleInput in = MakeVisibleDecal();
    in.Entity.InFrustum = false;
    in.Entity.Submitted = false;
    in.Entity.ReceiverIntersectsProjection = false;
    in.Entity.DrawIssued = false;
    in.Entity.FragmentsSurvived = false;
    const WhyNotVisibleVerdict v = ExplainWhyNotVisible(in);
    EXPECT_EQ("outside_frustum", v.ReasonCode);
}

TEST(McpRenderExplain, UnknownDecalObservationsRemainWarningsNotFalseFailures)
{
    WhyNotVisibleInput in = MakeVisibleDecal();
    in.Entity.SubmissionKnown = false;
    in.Entity.ReceiverIntersectionKnown = false;
    in.Entity.DrawIssuedKnown = false;
    in.Entity.FragmentResultKnown = false;
    const WhyNotVisibleVerdict v = ExplainWhyNotVisible(in);
    EXPECT_EQ("should_be_visible", v.ReasonCode);
    EXPECT_TRUE(HasCheckContaining(v, "submission was not observed"));
    EXPECT_TRUE(HasCheckContaining(v, "intersection was not observed"));
    EXPECT_TRUE(HasCheckContaining(v, "draw issuance was not observed"));
    EXPECT_TRUE(HasCheckContaining(v, "fragments were not observed"));
}

TEST(McpRenderExplain, ComponentHidden)
{
    WhyNotVisibleInput in = MakeVisible();
    in.Entity.RenderableKind = "ModelComponent";
    in.Entity.HasVisibilityFlag = true;
    in.Entity.VisibilityFlagOn = false;
    in.Entity.VisibilityFlagName = "ModelComponent.m_Visible";
    const WhyNotVisibleVerdict v = ExplainWhyNotVisible(in);
    EXPECT_EQ("component_hidden", v.ReasonCode);
    EXPECT_FALSE(v.RenderableConfigOk);
    EXPECT_NE(std::string::npos, v.Summary.find("ModelComponent.m_Visible"));
}

TEST(McpRenderExplain, DegenerateScale)
{
    WhyNotVisibleInput in = MakeVisible();
    in.Entity.ScaleDegenerate = true;
    const WhyNotVisibleVerdict v = ExplainWhyNotVisible(in);
    EXPECT_EQ("degenerate_scale", v.ReasonCode);
    EXPECT_FALSE(v.RenderableConfigOk);
}

TEST(McpRenderExplain, ShaderCompileError)
{
    WhyNotVisibleInput in = MakeVisible();
    in.Entity.HasMaterialShader = true;
    in.Entity.MaterialShaderName = "CustomGlow";
    in.Entity.MaterialShaderHasErrors = true;
    const WhyNotVisibleVerdict v = ExplainWhyNotVisible(in);
    EXPECT_EQ("shader_compile_error", v.ReasonCode);
    EXPECT_FALSE(v.RenderableConfigOk);
    // The offending shader name should appear so the user can olo_shader_get it.
    EXPECT_NE(std::string::npos, v.Summary.find("CustomGlow"));
}

TEST(McpRenderExplain, UnresolvedMaterialShaderSkipsTheShaderGate)
{
    // Standard meshes carry no own shader (the shared PBR shader is used). A
    // missing material shader must NOT block — and global errors are only a hint.
    WhyNotVisibleInput in = MakeVisible();
    in.Entity.HasMaterialShader = false;
    in.Entity.MaterialShaderHasErrors = true; // ignored when HasMaterialShader is false
    const WhyNotVisibleVerdict v = ExplainWhyNotVisible(in);
    EXPECT_NE("shader_compile_error", v.ReasonCode);
    EXPECT_EQ("should_be_visible", v.ReasonCode);
}

TEST(McpRenderExplain, BehindCamera)
{
    WhyNotVisibleInput in = MakeVisible();
    in.Entity.BehindCamera = true;
    const WhyNotVisibleVerdict v = ExplainWhyNotVisible(in);
    EXPECT_EQ("behind_camera", v.ReasonCode);
    // The object is configured fine — it is just off-screen.
    EXPECT_TRUE(v.RenderableConfigOk);
    EXPECT_FALSE(v.Visible);
}

TEST(McpRenderExplain, OutsideFrustumReportedAfterBehindCamera)
{
    WhyNotVisibleInput in = MakeVisible();
    in.Entity.BehindCamera = false;
    in.Entity.InFrustum = false;
    const WhyNotVisibleVerdict v = ExplainWhyNotVisible(in);
    EXPECT_EQ("outside_frustum", v.ReasonCode);
    EXPECT_TRUE(v.RenderableConfigOk);
    EXPECT_FALSE(v.Visible);
    EXPECT_TRUE(HasCheckContaining(v, "[ok] the entity is in front of the editor camera"));
}

TEST(McpRenderExplain, CameraChecksSkippedWhenCameraUnknown)
{
    // Config is fine but no camera pose: report should_be_visible WITHOUT asserting
    // it is on screen (Visible stays false), and note the skipped camera checks.
    WhyNotVisibleInput in = MakeVisible();
    in.CameraKnown = false;
    in.Entity.BehindCamera = true; // must be ignored — camera checks can't run
    in.Entity.InFrustum = false;   // must be ignored
    const WhyNotVisibleVerdict v = ExplainWhyNotVisible(in);
    EXPECT_EQ("should_be_visible", v.ReasonCode);
    EXPECT_TRUE(v.RenderableConfigOk);
    EXPECT_FALSE(v.Visible);
    EXPECT_TRUE(HasCheckContaining(v, "camera-relative checks skipped"));
}

TEST(McpRenderExplain, CameraChecksSkippedWhenBoundsUnknown)
{
    WhyNotVisibleInput in = MakeVisible();
    in.Entity.BoundsKnown = false;
    in.Entity.BehindCamera = true; // must be ignored — no bounds to test
    in.Entity.InFrustum = false;
    const WhyNotVisibleVerdict v = ExplainWhyNotVisible(in);
    EXPECT_EQ("should_be_visible", v.ReasonCode);
    EXPECT_FALSE(v.Visible);
    EXPECT_TRUE(HasCheckContaining(v, "camera-relative checks skipped"));
}

TEST(McpRenderExplain, GlobalShaderErrorsAreAHintNotABlocker)
{
    // An otherwise-visible entity with global shader errors still reports
    // should_be_visible, but the summary/checks surface the broken shaders.
    WhyNotVisibleInput in = MakeVisible();
    in.AnyShaderHasErrors = true;
    in.ShaderErrorCount = 3;
    const WhyNotVisibleVerdict v = ExplainWhyNotVisible(in);
    EXPECT_EQ("should_be_visible", v.ReasonCode);
    EXPECT_TRUE(HasCheckContaining(v, "shader(s) currently fail to compile"));
    EXPECT_NE(std::string::npos, v.Summary.find("3 shader(s)"));
}

TEST(McpRenderExplain, ConfigGatesPrecedeCameraGates)
{
    // Both a config problem (degenerate scale) and a camera problem (behind
    // camera) present: the root cause must be the config gate, not the symptom.
    WhyNotVisibleInput in = MakeVisible();
    in.Entity.ScaleDegenerate = true;
    in.Entity.BehindCamera = true;
    const WhyNotVisibleVerdict v = ExplainWhyNotVisible(in);
    EXPECT_EQ("degenerate_scale", v.ReasonCode);
}

TEST(McpRenderExplain, ChecksAreOrderedAndPrefixed)
{
    const WhyNotVisibleVerdict v = ExplainWhyNotVisible(MakeVisible());
    ASSERT_FALSE(v.Checks.empty());
    // First recorded check is always the scene-loaded gate.
    EXPECT_NE(std::string::npos, v.Checks.front().find("active scene"));
    // Every line carries one of the status prefixes.
    for (const std::string& line : v.Checks)
    {
        const bool prefixed = line.rfind("[ok] ", 0) == 0 || line.rfind("[fail] ", 0) == 0 || line.rfind("[warn] ", 0) == 0;
        EXPECT_TRUE(prefixed) << "unprefixed check line: " << line;
    }
}
