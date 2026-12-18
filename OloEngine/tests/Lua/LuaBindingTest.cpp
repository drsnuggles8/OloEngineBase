#include "OloEnginePCH.h"
#include <gtest/gtest.h>

#include <sol/sol.hpp>

#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneCamera.h"
#include "OloEngine/Core/KeyCodes.h"
#include "OloEngine/Core/InputActionManager.h"
#include "OloEngine/Core/MouseCodes.h"
#include "OloEngine/Animation/AnimatedMeshComponents.h"
#include "OloEngine/Animation/AnimationClip.h"
#include "OloEngine/Animation/IKTargetComponent.h"
#include "OloEngine/Animation/SpringBoneComponent.h"
#include "OloEngine/Audio/AudioSource.h"
#include "OloEngine/Particle/ParticleSystem.h"
#include "OloEngine/Particle/ParticleEmitter.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Scene/Streaming/StreamingSettings.h"
#include "OloEngine/Scene/Streaming/StreamingVolumeComponent.h"
#include "OloEngine/AI/AIComponents.h"
#include "OloEngine/Gameplay/Inventory/InventoryComponents.h"
#include "OloEngine/Gameplay/Quest/QuestComponents.h"
#include "OloEngine/Gameplay/Abilities/AbilityComponents.h"
#include "OloEngine/Gameplay/Combat/CombatComponents.h"
#include "OloEngine/Gameplay/Progression/ExperienceCurve.h"
#include "OloEngine/Gameplay/Progression/ProgressionComponents.h"
#include "OloEngine/Scripting/Lua/LuaScriptGlue.h"
#include "OloEngine/Networking/Core/NetworkManager.h"
#include "OloEngine/Networking/Transport/NetworkServer.h"

#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scripting/C#/ScriptEngine.h"

// Some components (TextComponent, UITextComponent, UIInputFieldComponent,
// UIDropdownComponent) default-initialise a `Ref<Font>` member via
// Font::GetDefault(), which eagerly creates GPU textures through
// SlugFontProcessor::Process(). Without a GL context those calls access-
// violate, so the tests that instantiate those components must first
// ensure a GPU is available (or skip).
#include "PropertyTests/RenderPropertyTest.h"

#include "OloEngine/Core/Input.h"
#include "OloEngine/Core/SyntheticInput.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <string>

using namespace OloEngine; // NOLINT(google-build-using-namespace) — test file

// =============================================================================
// Lua Binding Test Fixture
// =============================================================================
// Uses the real production bindings from LuaScriptGlue::RegisterAllTypes().
// Engine services (ScriptEngine, Application, AssetManager) are not initialised,
// so only component-property round-trips and table-existence checks are safe.
// Runtime-only lambdas (entity_utils helpers, Input, etc.) are registered but
// never invoked — they guard with null checks at call time.

class LuaBindingTest : public ::testing::Test
{
  protected:
    sol::state lua;

    void SetUp() override
    {
        lua.open_libraries(sol::lib::base, sol::lib::math);
        LuaScriptGlue::RegisterAllTypes(lua);
    }
};

TEST_F(LuaBindingTest, InputRequestRebindMenuCarriesAuthoredContextToHost)
{
    InputActionManager::Init();

    auto result = lua.script("return Input.RequestRebindMenu(InputContext.Vehicle)");
    EXPECT_TRUE(result.get<bool>());
    const auto request = InputActionManager::ConsumeRebindMenuRequest();
    ASSERT_TRUE(request.has_value());
    EXPECT_EQ(*request, InputContextType::Vehicle);

    InputActionManager::Shutdown();
}

// Lua scripts tick on the fixed simulation step (#1753): Input.IsKeyJustPressed
// reports a tap that began and ended between two script ticks, once.
TEST_F(LuaBindingTest, InputIsKeyJustPressedIsPerScriptTick)
{
    Input::Update();
    Input::EndScriptTick();
    SyntheticInput::SetKey(Key::Space, true);
    Input::Update();
    SyntheticInput::SetKey(Key::Space, false);
    Input::Update(); // the tap is over; no script has ticked yet

    const std::string query = "return Input.IsKeyJustPressed(" + std::to_string(static_cast<int>(Key::Space)) + ")";
    EXPECT_TRUE(lua.script(query).get<bool>());
    Input::EndScriptTick();
    EXPECT_FALSE(lua.script(query).get<bool>()) << "a second tick does not see it again";

    Input::Update();
    Input::EndScriptTick();
    SyntheticInput::Reset();
}

TEST_F(LuaBindingTest, UIButtonStateConstantsMatchComponentStateValues)
{
    auto result = lua.script("return UIButtonState.Normal, UIButtonState.Hovered, "
                             "UIButtonState.Pressed, UIButtonState.Disabled");
    const auto values = result.get<std::tuple<i32, i32, i32, i32>>();
    EXPECT_EQ(std::get<0>(values), static_cast<i32>(UIButtonState::Normal));
    EXPECT_EQ(std::get<1>(values), static_cast<i32>(UIButtonState::Hovered));
    EXPECT_EQ(std::get<2>(values), static_cast<i32>(UIButtonState::Pressed));
    EXPECT_EQ(std::get<3>(values), static_cast<i32>(UIButtonState::Disabled));
}

// =============================================================================
// GLM vector constructors and access
// =============================================================================

TEST_F(LuaBindingTest, Vec2_ConstructAndAccess)
{
    auto result = lua.script("local v = vec2.new(4.0, 5.0); return v.x, v.y");
    EXPECT_FLOAT_EQ(result.get<f32>(0), 4.0f);
    EXPECT_FLOAT_EQ(result.get<f32>(1), 5.0f);
}

TEST_F(LuaBindingTest, Vec3_ConstructAndAccess)
{
    auto result = lua.script("local v = vec3.new(1.0, 2.0, 3.0); return v.x, v.y, v.z");
    EXPECT_FLOAT_EQ(result.get<f32>(0), 1.0f);
    EXPECT_FLOAT_EQ(result.get<f32>(1), 2.0f);
    EXPECT_FLOAT_EQ(result.get<f32>(2), 3.0f);
}

TEST_F(LuaBindingTest, Vec4_ConstructAndAccess)
{
    auto result = lua.script("local v = vec4.new(1.0, 2.0, 3.0, 4.0); return v.x, v.y, v.z, v.w");
    EXPECT_FLOAT_EQ(result.get<f32>(0), 1.0f);
    EXPECT_FLOAT_EQ(result.get<f32>(1), 2.0f);
    EXPECT_FLOAT_EQ(result.get<f32>(2), 3.0f);
    EXPECT_FLOAT_EQ(result.get<f32>(3), 4.0f);
}

// The bare-call spelling every Lua author reaches for first. Before
// sol::call_constructor was registered alongside the constructor list, only
// `.new(...)` existed and `vec3(1, 2, 3)` raised "attempt to call a table
// value" — a dead end that reads like the type is missing rather than the
// call form being unbound.
TEST_F(LuaBindingTest, Vectors_ConstructViaBareCall)
{
    auto v2 = lua.script("local v = vec2(4.0, 5.0); return v.x, v.y");
    EXPECT_FLOAT_EQ(v2.get<f32>(0), 4.0f);
    EXPECT_FLOAT_EQ(v2.get<f32>(1), 5.0f);

    auto v3 = lua.script("local v = vec3(1.0, 2.0, 3.0); return v.x, v.y, v.z");
    EXPECT_FLOAT_EQ(v3.get<f32>(0), 1.0f);
    EXPECT_FLOAT_EQ(v3.get<f32>(1), 2.0f);
    EXPECT_FLOAT_EQ(v3.get<f32>(2), 3.0f);

    auto v4 = lua.script("local v = vec4(1.0, 2.0, 3.0, 4.0); return v.x, v.y, v.z, v.w");
    EXPECT_FLOAT_EQ(v4.get<f32>(0), 1.0f);
    EXPECT_FLOAT_EQ(v4.get<f32>(1), 2.0f);
    EXPECT_FLOAT_EQ(v4.get<f32>(2), 3.0f);
    EXPECT_FLOAT_EQ(v4.get<f32>(3), 4.0f);

    // The single-argument form broadcasts, so check all three components --
    // checking only z would still pass if the scalar reached one lane.
    auto broadcast = lua.script("local v = vec3(7.0); return v.x, v.y, v.z");
    EXPECT_FLOAT_EQ(broadcast.get<f32>(0), 7.0f);
    EXPECT_FLOAT_EQ(broadcast.get<f32>(1), 7.0f);
    EXPECT_FLOAT_EQ(broadcast.get<f32>(2), 7.0f);

    // The zero-argument constructor reaches through the same metamethod, so it
    // is worth proving it is callable -- but NOT worth asserting its contents.
    // This project does not define GLM_FORCE_CTOR_INIT, so glm::vec3() leaves
    // its members uninitialized; asserting zeros here would read indeterminate
    // values and pass or fail by luck. Assign, then read back instead.
    auto defaulted = lua.script("local v = vec3(); v.x = 2.0; v.y = 3.0; v.z = 4.0; return v.x, v.y, v.z");
    EXPECT_FLOAT_EQ(defaulted.get<f32>(0), 2.0f);
    EXPECT_FLOAT_EQ(defaulted.get<f32>(1), 3.0f);
    EXPECT_FLOAT_EQ(defaulted.get<f32>(2), 4.0f);

    // `.new(...)` must keep working beside the bare call.
    auto viaNew = lua.script("local v = vec3.new(1.0, 2.0, 3.0); return v.x, v.y, v.z");
    EXPECT_FLOAT_EQ(viaNew.get<f32>(0), 1.0f);
    EXPECT_FLOAT_EQ(viaNew.get<f32>(1), 2.0f);
    EXPECT_FLOAT_EQ(viaNew.get<f32>(2), 3.0f);
}

// =============================================================================
// TransformComponent
// =============================================================================

TEST_F(LuaBindingTest, TransformComponent_TranslationRoundTrip)
{
    TransformComponent tc;
    lua["tc"] = &tc;

    lua.script("tc.translation = vec3.new(1.0, 2.0, 3.0)");
    EXPECT_FLOAT_EQ(tc.Translation.x, 1.0f);
    EXPECT_FLOAT_EQ(tc.Translation.y, 2.0f);
    EXPECT_FLOAT_EQ(tc.Translation.z, 3.0f);

    auto result = lua.script("return tc.translation.x, tc.translation.y, tc.translation.z");
    EXPECT_FLOAT_EQ(result.get<f32>(0), 1.0f);
    EXPECT_FLOAT_EQ(result.get<f32>(1), 2.0f);
    EXPECT_FLOAT_EQ(result.get<f32>(2), 3.0f);
}

TEST_F(LuaBindingTest, TransformComponent_ScaleRoundTrip)
{
    TransformComponent tc;
    lua["tc"] = &tc;

    lua.script("tc.scale = vec3.new(2.0, 3.0, 4.0)");
    EXPECT_FLOAT_EQ(tc.Scale.x, 2.0f);
    EXPECT_FLOAT_EQ(tc.Scale.y, 3.0f);
    EXPECT_FLOAT_EQ(tc.Scale.z, 4.0f);
}

TEST_F(LuaBindingTest, TransformComponent_RotationRoundTrip)
{
    TransformComponent tc;
    lua["tc"] = &tc;

    lua.script("tc.rotation = vec3.new(0.1, 0.2, 0.3)");
    auto euler = tc.GetRotationEuler();
    EXPECT_NEAR(euler.x, 0.1f, 1e-5f);
    EXPECT_NEAR(euler.y, 0.2f, 1e-5f);
    EXPECT_NEAR(euler.z, 0.3f, 1e-5f);
}

TEST_F(LuaBindingTest, WeaponComponent_MuzzleOffsetRejectsNonFiniteVector)
{
    WeaponComponent weapon;
    weapon.m_MuzzleOffset = { 1.0f, 2.0f, 3.0f };
    lua["weapon"] = &weapon;

    lua.script("weapon.muzzleOffset = vec3.new(4.0, 5.0, 6.0)");
    EXPECT_FLOAT_EQ(weapon.m_MuzzleOffset.x, 4.0f);
    EXPECT_FLOAT_EQ(weapon.m_MuzzleOffset.y, 5.0f);
    EXPECT_FLOAT_EQ(weapon.m_MuzzleOffset.z, 6.0f);

    lua.script("weapon.muzzleOffset = vec3.new(1.0/0.0, 8.0, 9.0)");
    EXPECT_FLOAT_EQ(weapon.m_MuzzleOffset.x, 4.0f);
    EXPECT_FLOAT_EQ(weapon.m_MuzzleOffset.y, 5.0f);
    EXPECT_FLOAT_EQ(weapon.m_MuzzleOffset.z, 6.0f);

    auto result = lua.script("return weapon.muzzleOffset.x, weapon.muzzleOffset.y, weapon.muzzleOffset.z");
    EXPECT_FLOAT_EQ(result.get<f32>(0), 4.0f);
    EXPECT_FLOAT_EQ(result.get<f32>(1), 5.0f);
    EXPECT_FLOAT_EQ(result.get<f32>(2), 6.0f);
}

TEST_F(LuaBindingTest, PlayerRespawnComponent_SpawnPointRejectsNonFiniteVector)
{
    PlayerRespawnComponent respawn;
    respawn.m_SpawnPoint = { 1.0f, 2.0f, 3.0f };
    lua["respawn"] = &respawn;

    lua.script("respawn.spawnPoint = vec3.new(4.0, 5.0, 6.0)");
    EXPECT_FLOAT_EQ(respawn.m_SpawnPoint.x, 4.0f);
    EXPECT_FLOAT_EQ(respawn.m_SpawnPoint.y, 5.0f);
    EXPECT_FLOAT_EQ(respawn.m_SpawnPoint.z, 6.0f);

    lua.script("respawn.spawnPoint = vec3.new(7.0, 0.0/0.0, 9.0)");
    EXPECT_FLOAT_EQ(respawn.m_SpawnPoint.x, 4.0f);
    EXPECT_FLOAT_EQ(respawn.m_SpawnPoint.y, 5.0f);
    EXPECT_FLOAT_EQ(respawn.m_SpawnPoint.z, 6.0f);

    auto result = lua.script("return respawn.spawnPoint.x, respawn.spawnPoint.y, respawn.spawnPoint.z");
    EXPECT_FLOAT_EQ(result.get<f32>(0), 4.0f);
    EXPECT_FLOAT_EQ(result.get<f32>(1), 5.0f);
    EXPECT_FLOAT_EQ(result.get<f32>(2), 6.0f);
}

// =============================================================================
// Rigidbody2DComponent
// =============================================================================

TEST_F(LuaBindingTest, Rigidbody2D_PropertyRoundTrip)
{
    Rigidbody2DComponent rb;
    lua["rb"] = &rb;

    lua.script("rb.fixedRotation = true");
    EXPECT_TRUE(rb.FixedRotation);

    lua.script("rb.angularVelocity = 5.0");
    EXPECT_FLOAT_EQ(rb.AngularVelocity, 5.0f);

    lua.script("rb.linearVelocity = vec2.new(1.0, 2.0)");
    EXPECT_FLOAT_EQ(rb.LinearVelocity.x, 1.0f);
    EXPECT_FLOAT_EQ(rb.LinearVelocity.y, 2.0f);
}

// =============================================================================
// BoxCollider2DComponent
// =============================================================================

TEST_F(LuaBindingTest, BoxCollider2D_PropertyRoundTrip)
{
    BoxCollider2DComponent bc;
    lua["bc"] = &bc;

    lua.script("bc.offset = vec2.new(0.5, 0.5)");
    EXPECT_FLOAT_EQ(bc.Offset.x, 0.5f);
    EXPECT_FLOAT_EQ(bc.Offset.y, 0.5f);

    lua.script("bc.size = vec2.new(1.0, 2.0)");
    EXPECT_FLOAT_EQ(bc.Size.x, 1.0f);
    EXPECT_FLOAT_EQ(bc.Size.y, 2.0f);

    lua.script("bc.density = 2.0; bc.friction = 0.3; bc.restitution = 0.7; bc.restitutionThreshold = 1.0");
    EXPECT_FLOAT_EQ(bc.Density, 2.0f);
    EXPECT_FLOAT_EQ(bc.Friction, 0.3f);
    EXPECT_FLOAT_EQ(bc.Restitution, 0.7f);
    EXPECT_FLOAT_EQ(bc.RestitutionThreshold, 1.0f);
}

TEST_F(LuaBindingTest, BoxCollider2D_RejectsInvalidInputs)
{
    BoxCollider2DComponent bc;
    lua["bc"] = &bc;

    bc.Size = { 1.0f, 1.0f };
    lua.script("bc.size = vec2.new(-1.0, 1.0)"); // negative size rejected
    EXPECT_FLOAT_EQ(bc.Size.x, 1.0f);
    EXPECT_FLOAT_EQ(bc.Size.y, 1.0f);

    bc.Density = 1.0f;
    lua.script("bc.density = -0.5"); // negative density rejected
    EXPECT_FLOAT_EQ(bc.Density, 1.0f);

    bc.Friction = 0.5f;
    lua.script("bc.friction = 1.0/0.0"); // inf rejected
    EXPECT_FLOAT_EQ(bc.Friction, 0.5f);

    lua.script("bc.friction = 1.5"); // clamped to [0,1]
    EXPECT_FLOAT_EQ(bc.Friction, 1.0f);

    lua.script("bc.restitution = -0.1"); // clamped to [0,1]
    EXPECT_FLOAT_EQ(bc.Restitution, 0.0f);
}

// =============================================================================
// CircleCollider2DComponent
// =============================================================================

TEST_F(LuaBindingTest, CircleCollider2D_PropertyRoundTrip)
{
    CircleCollider2DComponent cc;
    lua["cc"] = &cc;

    lua.script("cc.radius = 2.0; cc.offset = vec2.new(0.1, 0.2)");
    EXPECT_FLOAT_EQ(cc.Radius, 2.0f);
    EXPECT_FLOAT_EQ(cc.Offset.x, 0.1f);
    EXPECT_FLOAT_EQ(cc.Offset.y, 0.2f);

    lua.script("cc.density = 1.5; cc.friction = 0.8");
    EXPECT_FLOAT_EQ(cc.Density, 1.5f);
    EXPECT_FLOAT_EQ(cc.Friction, 0.8f);
}

TEST_F(LuaBindingTest, CircleCollider2D_RejectsInvalidInputs)
{
    CircleCollider2DComponent cc;
    lua["cc"] = &cc;

    cc.Radius = 1.0f;
    lua.script("cc.radius = -1.0"); // negative radius rejected
    EXPECT_FLOAT_EQ(cc.Radius, 1.0f);

    lua.script("cc.radius = 0.0/0.0"); // NaN rejected
    EXPECT_FLOAT_EQ(cc.Radius, 1.0f);
}

// =============================================================================
// CameraComponent + SceneCamera
// =============================================================================

TEST_F(LuaBindingTest, CameraComponent_PrimaryRoundTrip)
{
    CameraComponent cam;
    lua["cam"] = &cam;

    lua.script("cam.primary = false");
    EXPECT_FALSE(cam.Primary);

    lua.script("cam.primary = true");
    EXPECT_TRUE(cam.Primary);
}

TEST_F(LuaBindingTest, CameraComponent_SceneCameraProperties)
{
    CameraComponent cam;
    lua["cam"] = &cam;

    lua.script("cam.camera.perspectiveFOV = 1.0");
    EXPECT_FLOAT_EQ(cam.Camera.GetPerspectiveVerticalFOV(), 1.0f);

    lua.script("cam.camera.orthographicSize = 20.0");
    EXPECT_FLOAT_EQ(cam.Camera.GetOrthographicSize(), 20.0f);

    lua.script("cam.camera.perspectiveNearClip = 0.1; cam.camera.perspectiveFarClip = 500.0");
    EXPECT_FLOAT_EQ(cam.Camera.GetPerspectiveNearClip(), 0.1f);
    EXPECT_FLOAT_EQ(cam.Camera.GetPerspectiveFarClip(), 500.0f);
}

// =============================================================================
// SpriteRendererComponent
// =============================================================================

TEST_F(LuaBindingTest, SpriteRenderer_PropertyRoundTrip)
{
    SpriteRendererComponent sr;
    lua["sr"] = &sr;

    lua.script("sr.color = vec4.new(0.5, 0.6, 0.7, 0.8)");
    EXPECT_FLOAT_EQ(sr.Color.r, 0.5f);
    EXPECT_FLOAT_EQ(sr.Color.g, 0.6f);
    EXPECT_FLOAT_EQ(sr.Color.b, 0.7f);
    EXPECT_FLOAT_EQ(sr.Color.a, 0.8f);

    lua.script("sr.tilingFactor = 3.0");
    EXPECT_FLOAT_EQ(sr.TilingFactor, 3.0f);
}

// =============================================================================
// CircleRendererComponent
// =============================================================================

TEST_F(LuaBindingTest, CircleRenderer_PropertyRoundTrip)
{
    CircleRendererComponent cr;
    lua["cr"] = &cr;

    lua.script("cr.color = vec4.new(1.0, 0.0, 0.0, 1.0)");
    EXPECT_FLOAT_EQ(cr.Color.r, 1.0f);
    EXPECT_FLOAT_EQ(cr.Color.g, 0.0f);

    lua.script("cr.thickness = 0.5; cr.fade = 0.01");
    EXPECT_FLOAT_EQ(cr.Thickness, 0.5f);
    EXPECT_FLOAT_EQ(cr.Fade, 0.01f);
}

// =============================================================================
// TextComponent
// =============================================================================

TEST_F(LuaBindingTest, TextComponent_StringRoundTrip)
{
    // TextComponent eagerly loads the default font (GPU textures) in its
    // default member initialiser, so we need a live GL context.
    OLO_ENSURE_GPU_OR_SKIP();

    TextComponent tc;
    lua["tc"] = &tc;

    lua.script("tc.text = 'Hello, World!'");
    EXPECT_EQ(tc.TextString, "Hello, World!");

    auto result = lua.script("return tc.text");
    EXPECT_EQ(result.get<std::string>(), "Hello, World!");
}

TEST_F(LuaBindingTest, TextComponent_PropertyRoundTrip)
{
    OLO_ENSURE_GPU_OR_SKIP(); // see TextComponent_StringRoundTrip

    TextComponent tc;
    lua["tc"] = &tc;

    lua.script("tc.color = vec4.new(0.0, 1.0, 0.0, 1.0)");
    EXPECT_FLOAT_EQ(tc.Color.g, 1.0f);

    lua.script("tc.kerning = 1.5; tc.lineSpacing = 2.0; tc.maxWidth = 300.0");
    EXPECT_FLOAT_EQ(tc.Kerning, 1.5f);
    EXPECT_FLOAT_EQ(tc.LineSpacing, 2.0f);
    EXPECT_FLOAT_EQ(tc.MaxWidth, 300.0f);

    lua.script("tc.dropShadow = true; tc.shadowDistance = 0.05");
    EXPECT_TRUE(tc.DropShadow);
    EXPECT_FLOAT_EQ(tc.ShadowDistance, 0.05f);
}

// =============================================================================
// MeshComponent
// =============================================================================

TEST_F(LuaBindingTest, MeshComponent_PrimitiveRoundTrip)
{
    MeshComponent mc;
    lua["mc"] = &mc;
    mc.m_Primitive = MeshPrimitive::Cube;

    auto result = lua.script("return mc.primitive");
    EXPECT_EQ(result.get<MeshPrimitive>(), MeshPrimitive::Cube);
}

// =============================================================================
// BoneAttachmentComponent (issue #1533)
// =============================================================================

TEST_F(LuaBindingTest, BoneAttachmentComponent_PropertyRoundTrip)
{
    BoneAttachmentComponent attachment("Head");
    lua["attachment"] = &attachment;

    EXPECT_EQ(lua.script("return attachment.boneName").get<std::string>(), "Head");
    EXPECT_TRUE(lua.script("return attachment.enabled").get<bool>());

    // A script re-targets a prop to another bone and switches it off.
    lua.script("attachment.boneName = 'b_Hand_R'; attachment.enabled = false");
    EXPECT_EQ(attachment.m_BoneName, "b_Hand_R");
    EXPECT_FALSE(attachment.m_Enabled);
}

// =============================================================================
// UI Components
// =============================================================================

TEST_F(LuaBindingTest, UICanvasComponent_PropertyRoundTrip)
{
    UICanvasComponent canvas;
    lua["c"] = &canvas;

    lua.script("c.sortOrder = 5");
    EXPECT_EQ(canvas.m_SortOrder, 5);

    lua.script("c.referenceResolution = vec2.new(1280.0, 720.0)");
    EXPECT_FLOAT_EQ(canvas.m_ReferenceResolution.x, 1280.0f);
    EXPECT_FLOAT_EQ(canvas.m_ReferenceResolution.y, 720.0f);
}

TEST_F(LuaBindingTest, UIRectTransformComponent_PropertyRoundTrip)
{
    UIRectTransformComponent rect;
    lua["r"] = &rect;

    lua.script("r.anchorMin = vec2.new(0.0, 0.0); r.anchorMax = vec2.new(1.0, 1.0)");
    EXPECT_FLOAT_EQ(rect.m_AnchorMin.x, 0.0f);
    EXPECT_FLOAT_EQ(rect.m_AnchorMin.y, 0.0f);
    EXPECT_FLOAT_EQ(rect.m_AnchorMax.x, 1.0f);
    EXPECT_FLOAT_EQ(rect.m_AnchorMax.y, 1.0f);

    lua.script("r.anchoredPosition = vec2.new(10.0, 20.0)");
    EXPECT_FLOAT_EQ(rect.m_AnchoredPosition.x, 10.0f);
    EXPECT_FLOAT_EQ(rect.m_AnchoredPosition.y, 20.0f);

    lua.script("r.sizeDelta = vec2.new(200.0, 50.0)");
    EXPECT_FLOAT_EQ(rect.m_SizeDelta.x, 200.0f);
    EXPECT_FLOAT_EQ(rect.m_SizeDelta.y, 50.0f);

    lua.script("r.pivot = vec2.new(0.0, 1.0)");
    EXPECT_FLOAT_EQ(rect.m_Pivot.x, 0.0f);
    EXPECT_FLOAT_EQ(rect.m_Pivot.y, 1.0f);

    lua.script("r.rotation = 45.0; r.scale = vec2.new(2.0, 2.0)");
    EXPECT_FLOAT_EQ(rect.m_Rotation, 45.0f);
    EXPECT_FLOAT_EQ(rect.m_Scale.x, 2.0f);
    EXPECT_FLOAT_EQ(rect.m_Scale.y, 2.0f);
}

TEST_F(LuaBindingTest, UIShapeProperties)
{
    UIPanelComponent panel;
    UIButtonComponent button;
    UIImageComponent icon;
    UIProgressBarComponent bar;
    lua["panel"] = &panel;
    lua["button"] = &button;
    lua["icon"] = &icon;
    lua["bar"] = &bar;
    lua.script(R"(
        panel.cornerRadii = vec4.new(10, 8, 6, 4)
        panel.shadowBlur = 12
        panel.shadowBlur = 0/0
        button.selected = true
        button.pill = true
        button.borderWidth = 2
        icon.iconName = "lift"
        bar.segments = 18
        bar.segments = 9999
        bar.segmentGap = 2
        assert(panel.cornerRadii.z == 6 and button.pill and icon.iconName == "lift")
    )");
    EXPECT_FLOAT_EQ(panel.m_ShadowBlur, 12.0f);
    EXPECT_TRUE(button.m_Selected);
    EXPECT_FLOAT_EQ(button.m_BorderWidth, 2.0f);
    EXPECT_EQ(bar.m_Segments, 18);
    EXPECT_FLOAT_EQ(bar.m_SegmentGap, 2.0f);
}

TEST_F(LuaBindingTest, UIImageComponent_PropertyRoundTrip)
{
    UIImageComponent img;
    lua["i"] = &img;

    lua.script("i.color = vec4.new(1.0, 0.0, 0.0, 0.5)");
    EXPECT_FLOAT_EQ(img.m_Color.r, 1.0f);
    EXPECT_FLOAT_EQ(img.m_Color.g, 0.0f);
    EXPECT_FLOAT_EQ(img.m_Color.b, 0.0f);
    EXPECT_FLOAT_EQ(img.m_Color.a, 0.5f);

    lua.script("i.borderInsets = vec4.new(1.0, 2.0, 3.0, 4.0)");
    EXPECT_FLOAT_EQ(img.m_BorderInsets.x, 1.0f);
    EXPECT_FLOAT_EQ(img.m_BorderInsets.y, 2.0f);
    EXPECT_FLOAT_EQ(img.m_BorderInsets.z, 3.0f);
    EXPECT_FLOAT_EQ(img.m_BorderInsets.w, 4.0f);
}

TEST_F(LuaBindingTest, UIPanelComponent_PropertyRoundTrip)
{
    UIPanelComponent panel;
    lua["p"] = &panel;

    lua.script("p.backgroundColor = vec4.new(0.1, 0.2, 0.3, 0.9)");
    EXPECT_FLOAT_EQ(panel.m_BackgroundColor.r, 0.1f);
    EXPECT_FLOAT_EQ(panel.m_BackgroundColor.g, 0.2f);
    EXPECT_FLOAT_EQ(panel.m_BackgroundColor.b, 0.3f);
    EXPECT_FLOAT_EQ(panel.m_BackgroundColor.a, 0.9f);
}

TEST_F(LuaBindingTest, UITextComponent_PropertyRoundTrip)
{
    // UITextComponent owns a default Ref<Font> that creates GPU textures.
    OLO_ENSURE_GPU_OR_SKIP();

    UITextComponent text;
    lua["t"] = &text;

    lua.script("t.text = 'UI Label'; t.fontSize = 24.0");
    EXPECT_EQ(text.m_Text, "UI Label");
    EXPECT_FLOAT_EQ(text.m_FontSize, 24.0f);

    lua.script("t.color = vec4.new(0.0, 0.0, 0.0, 1.0)");
    EXPECT_FLOAT_EQ(text.m_Color.r, 0.0f);
    EXPECT_FLOAT_EQ(text.m_Color.g, 0.0f);
    EXPECT_FLOAT_EQ(text.m_Color.b, 0.0f);
    EXPECT_FLOAT_EQ(text.m_Color.a, 1.0f);

    lua.script("t.kerning = 0.5; t.lineSpacing = 1.2");
    EXPECT_FLOAT_EQ(text.m_Kerning, 0.5f);
    EXPECT_FLOAT_EQ(text.m_LineSpacing, 1.2f);
}

TEST_F(LuaBindingTest, UIButtonComponent_PropertyRoundTrip)
{
    UIButtonComponent btn;
    lua["b"] = &btn;

    lua.script("b.interactable = false");
    EXPECT_FALSE(btn.m_Interactable);

    lua.script("b.normalColor = vec4.new(0.5, 0.5, 0.5, 1.0)");
    EXPECT_FLOAT_EQ(btn.m_NormalColor.r, 0.5f);
    EXPECT_FLOAT_EQ(btn.m_NormalColor.g, 0.5f);
    EXPECT_FLOAT_EQ(btn.m_NormalColor.b, 0.5f);
    EXPECT_FLOAT_EQ(btn.m_NormalColor.a, 1.0f);

    lua.script("b.hoveredColor = vec4.new(0.6, 0.6, 0.6, 1.0)");
    EXPECT_FLOAT_EQ(btn.m_HoveredColor.r, 0.6f);
    EXPECT_FLOAT_EQ(btn.m_HoveredColor.g, 0.6f);
    EXPECT_FLOAT_EQ(btn.m_HoveredColor.b, 0.6f);
    EXPECT_FLOAT_EQ(btn.m_HoveredColor.a, 1.0f);

    // state is readonly
    auto result = lua.script("return b.state");
    EXPECT_EQ(result.get<UIButtonState>(), UIButtonState::Normal);
}

TEST_F(LuaBindingTest, UISliderComponent_PropertyRoundTrip)
{
    UISliderComponent slider;
    lua["s"] = &slider;

    lua.script("s.value = 0.5; s.minValue = 0.0; s.maxValue = 100.0");
    EXPECT_FLOAT_EQ(slider.m_Value, 0.5f);
    EXPECT_FLOAT_EQ(slider.m_MinValue, 0.0f);
    EXPECT_FLOAT_EQ(slider.m_MaxValue, 100.0f);

    lua.script("s.interactable = false");
    EXPECT_FALSE(slider.m_Interactable);

    lua.script("s.fillColor = vec4.new(0.0, 1.0, 0.0, 1.0)");
    EXPECT_FLOAT_EQ(slider.m_FillColor.r, 0.0f);
    EXPECT_FLOAT_EQ(slider.m_FillColor.g, 1.0f);
    EXPECT_FLOAT_EQ(slider.m_FillColor.b, 0.0f);
    EXPECT_FLOAT_EQ(slider.m_FillColor.a, 1.0f);
}

TEST_F(LuaBindingTest, UICheckboxComponent_PropertyRoundTrip)
{
    UICheckboxComponent cb;
    lua["c"] = &cb;

    lua.script("c.isChecked = true");
    EXPECT_TRUE(cb.m_IsChecked);

    lua.script("c.interactable = false");
    EXPECT_FALSE(cb.m_Interactable);

    lua.script("c.checkedColor = vec4.new(0.0, 0.8, 0.0, 1.0)");
    EXPECT_FLOAT_EQ(cb.m_CheckedColor.r, 0.0f);
    EXPECT_FLOAT_EQ(cb.m_CheckedColor.g, 0.8f);
    EXPECT_FLOAT_EQ(cb.m_CheckedColor.b, 0.0f);
    EXPECT_FLOAT_EQ(cb.m_CheckedColor.a, 1.0f);
}

TEST_F(LuaBindingTest, UIProgressBarComponent_PropertyRoundTrip)
{
    UIProgressBarComponent pb;
    lua["p"] = &pb;

    lua.script("p.value = 75.0; p.minValue = 0.0; p.maxValue = 100.0");
    EXPECT_FLOAT_EQ(pb.m_Value, 75.0f);
    EXPECT_FLOAT_EQ(pb.m_MinValue, 0.0f);
    EXPECT_FLOAT_EQ(pb.m_MaxValue, 100.0f);

    lua.script("p.fillColor = vec4.new(0.2, 0.8, 0.2, 1.0)");
    EXPECT_FLOAT_EQ(pb.m_FillColor.r, 0.2f);
    EXPECT_FLOAT_EQ(pb.m_FillColor.g, 0.8f);
    EXPECT_FLOAT_EQ(pb.m_FillColor.b, 0.2f);
    EXPECT_FLOAT_EQ(pb.m_FillColor.a, 1.0f);
}

TEST_F(LuaBindingTest, UIInputFieldComponent_PropertyRoundTrip)
{
    // UIInputFieldComponent owns a default Ref<Font> that creates GPU textures.
    OLO_ENSURE_GPU_OR_SKIP();

    UIInputFieldComponent input;
    lua["i"] = &input;

    lua.script("i.text = 'typed text'; i.placeholder = 'Enter...'");
    EXPECT_EQ(input.m_Text, "typed text");
    EXPECT_EQ(input.m_Placeholder, "Enter...");

    lua.script("i.fontSize = 16.0; i.characterLimit = 50; i.interactable = false");
    EXPECT_FLOAT_EQ(input.m_FontSize, 16.0f);
    EXPECT_EQ(input.m_CharacterLimit, 50);
    EXPECT_FALSE(input.m_Interactable);
}

TEST_F(LuaBindingTest, UIScrollViewComponent_PropertyRoundTrip)
{
    UIScrollViewComponent sv;
    lua["s"] = &sv;

    lua.script("s.scrollPosition = vec2.new(10.0, 20.0)");
    EXPECT_FLOAT_EQ(sv.m_ScrollPosition.x, 10.0f);
    EXPECT_FLOAT_EQ(sv.m_ScrollPosition.y, 20.0f);

    lua.script("s.contentSize = vec2.new(800.0, 2000.0)");
    EXPECT_FLOAT_EQ(sv.m_ContentSize.x, 800.0f);
    EXPECT_FLOAT_EQ(sv.m_ContentSize.y, 2000.0f);

    lua.script("s.scrollSpeed = 2.5");
    EXPECT_FLOAT_EQ(sv.m_ScrollSpeed, 2.5f);

    lua.script("s.showHorizontalScrollbar = false; s.showVerticalScrollbar = true");
    EXPECT_FALSE(sv.m_ShowHorizontalScrollbar);
    EXPECT_TRUE(sv.m_ShowVerticalScrollbar);
}

TEST_F(LuaBindingTest, UIDropdownComponent_PropertyRoundTrip)
{
    // UIDropdownComponent owns a default Ref<Font> that creates GPU textures.
    OLO_ENSURE_GPU_OR_SKIP();

    UIDropdownComponent dd;
    lua["d"] = &dd;

    lua.script("d.selectedIndex = 3; d.fontSize = 18.0; d.itemHeight = 30.0");
    EXPECT_EQ(dd.m_SelectedIndex, 3);
    EXPECT_FLOAT_EQ(dd.m_FontSize, 18.0f);
    EXPECT_FLOAT_EQ(dd.m_ItemHeight, 30.0f);

    lua.script("d.interactable = false");
    EXPECT_FALSE(dd.m_Interactable);
}

TEST_F(LuaBindingTest, UIGridLayoutComponent_PropertyRoundTrip)
{
    UIGridLayoutComponent grid;
    lua["g"] = &grid;

    lua.script("g.cellSize = vec2.new(64.0, 64.0); g.spacing = vec2.new(4.0, 4.0)");
    EXPECT_FLOAT_EQ(grid.m_CellSize.x, 64.0f);
    EXPECT_FLOAT_EQ(grid.m_CellSize.y, 64.0f);
    EXPECT_FLOAT_EQ(grid.m_Spacing.x, 4.0f);
    EXPECT_FLOAT_EQ(grid.m_Spacing.y, 4.0f);

    lua.script("g.constraintCount = 4");
    EXPECT_EQ(grid.m_ConstraintCount, 4);
}

TEST_F(LuaBindingTest, UIToggleComponent_PropertyRoundTrip)
{
    UIToggleComponent toggle;
    lua["t"] = &toggle;

    lua.script("t.isOn = true; t.interactable = false");
    EXPECT_TRUE(toggle.m_IsOn);
    EXPECT_FALSE(toggle.m_Interactable);

    lua.script("t.onColor = vec4.new(0.0, 1.0, 0.0, 1.0)");
    EXPECT_FLOAT_EQ(toggle.m_OnColor.r, 0.0f);
    EXPECT_FLOAT_EQ(toggle.m_OnColor.g, 1.0f);
    EXPECT_FLOAT_EQ(toggle.m_OnColor.b, 0.0f);
    EXPECT_FLOAT_EQ(toggle.m_OnColor.a, 1.0f);

    lua.script("t.knobColor = vec4.new(1.0, 1.0, 1.0, 1.0)");
    EXPECT_FLOAT_EQ(toggle.m_KnobColor.r, 1.0f);
    EXPECT_FLOAT_EQ(toggle.m_KnobColor.g, 1.0f);
    EXPECT_FLOAT_EQ(toggle.m_KnobColor.b, 1.0f);
    EXPECT_FLOAT_EQ(toggle.m_KnobColor.a, 1.0f);
}

// =============================================================================
// ParticleSystem + ParticleEmitter
// =============================================================================

TEST_F(LuaBindingTest, ParticleSystem_PropertyRoundTrip)
{
    ParticleSystem ps;
    lua["ps"] = &ps;

    lua.script("ps.playing = false; ps.looping = false; ps.duration = 10.0");
    EXPECT_FALSE(ps.Playing);
    EXPECT_FALSE(ps.Looping);
    EXPECT_FLOAT_EQ(ps.Duration, 10.0f);

    lua.script("ps.playbackSpeed = 2.0; ps.windInfluence = 0.5");
    EXPECT_FLOAT_EQ(ps.PlaybackSpeed, 2.0f);
    EXPECT_FLOAT_EQ(ps.WindInfluence, 0.5f);
}

TEST_F(LuaBindingTest, ParticleEmitter_PropertyRoundTrip)
{
    ParticleEmitter emitter;
    lua["e"] = &emitter;

    lua.script("e.rateOverTime = 50.0; e.initialSpeed = 10.0; e.speedVariance = 2.0");
    EXPECT_FLOAT_EQ(emitter.RateOverTime, 50.0f);
    EXPECT_FLOAT_EQ(emitter.InitialSpeed, 10.0f);
    EXPECT_FLOAT_EQ(emitter.SpeedVariance, 2.0f);

    lua.script("e.lifetimeMin = 0.5; e.lifetimeMax = 3.0");
    EXPECT_FLOAT_EQ(emitter.LifetimeMin, 0.5f);
    EXPECT_FLOAT_EQ(emitter.LifetimeMax, 3.0f);

    lua.script("e.initialSize = 2.0; e.sizeVariance = 0.5");
    EXPECT_FLOAT_EQ(emitter.InitialSize, 2.0f);
    EXPECT_FLOAT_EQ(emitter.SizeVariance, 0.5f);

    lua.script("e.initialColor = vec4.new(1.0, 0.0, 0.0, 1.0)");
    EXPECT_FLOAT_EQ(emitter.InitialColor.r, 1.0f);
    EXPECT_FLOAT_EQ(emitter.InitialColor.g, 0.0f);
}

TEST_F(LuaBindingTest, ParticleSystem_RejectsInvalidInputs)
{
    ParticleSystem ps;
    lua["ps"] = &ps;

    ps.Duration = 5.0f;
    lua.script("ps.duration = -1.0"); // negative rejected
    EXPECT_FLOAT_EQ(ps.Duration, 5.0f);

    lua.script("ps.duration = 1.0/0.0"); // inf rejected
    EXPECT_FLOAT_EQ(ps.Duration, 5.0f);

    ps.PlaybackSpeed = 1.0f;
    lua.script("ps.playbackSpeed = 0.0/0.0"); // NaN rejected
    EXPECT_FLOAT_EQ(ps.PlaybackSpeed, 1.0f);
}

TEST_F(LuaBindingTest, ParticleEmitter_RejectsInvalidInputs)
{
    ParticleEmitter emitter;
    lua["e"] = &emitter;

    emitter.RateOverTime = 10.0f;
    lua.script("e.rateOverTime = -5.0"); // negative rejected
    EXPECT_FLOAT_EQ(emitter.RateOverTime, 10.0f);

    emitter.InitialSpeed = 5.0f;
    lua.script("e.initialSpeed = 1.0/0.0"); // inf rejected
    EXPECT_FLOAT_EQ(emitter.InitialSpeed, 5.0f);

    // lifetimeMin/Max min<=max enforcement
    emitter.LifetimeMin = 1.0f;
    emitter.LifetimeMax = 2.0f;
    lua.script("e.lifetimeMin = 5.0"); // sets min=5, bumps max to 5
    EXPECT_FLOAT_EQ(emitter.LifetimeMin, 5.0f);
    EXPECT_FLOAT_EQ(emitter.LifetimeMax, 5.0f);

    lua.script("e.lifetimeMax = 3.0"); // sets max=3, pulls min down to 3
    EXPECT_FLOAT_EQ(emitter.LifetimeMin, 3.0f);
    EXPECT_FLOAT_EQ(emitter.LifetimeMax, 3.0f);
}

TEST_F(LuaBindingTest, ParticleSystemComponent_SystemAccess)
{
    ParticleSystemComponent psc;
    lua["psc"] = &psc;

    lua.script("psc.system.duration = 7.0; psc.system.looping = false");
    EXPECT_FLOAT_EQ(psc.System.Duration, 7.0f);
    EXPECT_FALSE(psc.System.Looping);
}

// =============================================================================
// LightProbeComponent + LightProbeVolumeComponent
// =============================================================================

TEST_F(LuaBindingTest, LightProbeComponent_PropertyRoundTrip)
{
    LightProbeComponent lp;
    lua["lp"] = &lp;

    lua.script("lp.influenceRadius = 25.0; lp.intensity = 0.8; lp.active = false");
    EXPECT_FLOAT_EQ(lp.m_InfluenceRadius, 25.0f);
    EXPECT_FLOAT_EQ(lp.m_Intensity, 0.8f);
    EXPECT_FALSE(lp.m_Active);
}

TEST_F(LuaBindingTest, LightProbeVolumeComponent_PropertyRoundTrip)
{
    LightProbeVolumeComponent lpv;
    lua["lpv"] = &lpv;

    lua.script("lpv.boundsMin = vec3.new(-10.0, -10.0, -10.0)");
    EXPECT_FLOAT_EQ(lpv.m_BoundsMin.x, -10.0f);
    EXPECT_FLOAT_EQ(lpv.m_BoundsMin.y, -10.0f);
    EXPECT_FLOAT_EQ(lpv.m_BoundsMin.z, -10.0f);

    lua.script("lpv.boundsMax = vec3.new(10.0, 10.0, 10.0)");
    EXPECT_FLOAT_EQ(lpv.m_BoundsMax.x, 10.0f);
    EXPECT_FLOAT_EQ(lpv.m_BoundsMax.y, 10.0f);
    EXPECT_FLOAT_EQ(lpv.m_BoundsMax.z, 10.0f);

    lua.script("lpv.spacing = 5.0");
    EXPECT_FLOAT_EQ(lpv.m_Spacing, 5.0f);

    lua.script("lpv.intensity = 1.5; lpv.active = false; lpv.dirty = true");
    EXPECT_FLOAT_EQ(lpv.m_Intensity, 1.5f);
    EXPECT_FALSE(lpv.m_Active);
    EXPECT_TRUE(lpv.m_Dirty);

    // Realtime DDGI fields (issue #632)
    lua.script("lpv.mode = 1; lpv.raysPerProbe = 1024; lpv.hysteresis = 0.75");
    EXPECT_EQ(lpv.m_Mode, LightProbeVolumeComponent::Mode::Realtime);
    EXPECT_EQ(lpv.m_RaysPerProbe, 1024);
    EXPECT_FLOAT_EQ(lpv.m_Hysteresis, 0.75f);

    lua.script("lpv.probeCaptureBudget = 8; lpv.relightBudget = 64; lpv.selfShadowBias = 0.5");
    EXPECT_EQ(lpv.m_ProbeCaptureBudget, 8);
    EXPECT_EQ(lpv.m_RelightBudget, 64);
    EXPECT_FLOAT_EQ(lpv.m_SelfShadowBias, 0.5f);

    // Out-of-range writes are rejected, keeping the last valid value
    // (the local setter convention: validate, never clamp).
    lua.script("lpv.mode = 7; lpv.hysteresis = 2.0; lpv.probeCaptureBudget = 0");
    EXPECT_EQ(lpv.m_Mode, LightProbeVolumeComponent::Mode::Realtime);
    EXPECT_FLOAT_EQ(lpv.m_Hysteresis, 0.75f);
    EXPECT_EQ(lpv.m_ProbeCaptureBudget, 8);

    auto result = lua.script("return lpv:getTotalProbeCount()");
    EXPECT_GE(result.get<i32>(), 0);
}

// =============================================================================
// UIWorldAnchorComponent
// =============================================================================

TEST_F(LuaBindingTest, UIWorldAnchorComponent_PropertyRoundTrip)
{
    UIWorldAnchorComponent anchor;
    lua["a"] = &anchor;

    lua.script("a.targetEntity = 42");
    EXPECT_EQ(static_cast<u64>(anchor.m_TargetEntity), 42u);

    lua.script("a.worldOffset = vec3.new(0.0, 5.0, 0.0)");
    EXPECT_FLOAT_EQ(anchor.m_WorldOffset.x, 0.0f);
    EXPECT_FLOAT_EQ(anchor.m_WorldOffset.y, 5.0f);
    EXPECT_FLOAT_EQ(anchor.m_WorldOffset.z, 0.0f);

    auto result = lua.script("return a.targetEntity");
    EXPECT_EQ(result.get<u64>(), 42u);
}

// =============================================================================
// NameplateComponent
// =============================================================================

TEST_F(LuaBindingTest, NameplateComponent_PropertyRoundTrip)
{
    NameplateComponent np;
    lua["np"] = &np;

    lua.script("np.enabled = false; np.showHealthBar = false; np.showManaBar = true");
    EXPECT_FALSE(np.m_Enabled);
    EXPECT_FALSE(np.m_ShowHealthBar);
    EXPECT_TRUE(np.m_ShowManaBar);

    lua.script("np.worldOffset = vec3.new(0.0, 3.0, 0.0)");
    EXPECT_FLOAT_EQ(np.m_WorldOffset.x, 0.0f);
    EXPECT_FLOAT_EQ(np.m_WorldOffset.y, 3.0f);
    EXPECT_FLOAT_EQ(np.m_WorldOffset.z, 0.0f);

    lua.script("np.barSize = vec2.new(200.0, 16.0)");
    EXPECT_FLOAT_EQ(np.m_BarSize.x, 200.0f);
    EXPECT_FLOAT_EQ(np.m_BarSize.y, 16.0f);

    lua.script("np.manaBarGap = 4.0");
    EXPECT_FLOAT_EQ(np.m_ManaBarGap, 4.0f);

    lua.script("np.healthBarColor = vec4.new(1.0, 0.0, 0.0, 1.0)");
    EXPECT_FLOAT_EQ(np.m_HealthBarColor.r, 1.0f);
    EXPECT_FLOAT_EQ(np.m_HealthBarColor.g, 0.0f);
    EXPECT_FLOAT_EQ(np.m_HealthBarColor.b, 0.0f);
    EXPECT_FLOAT_EQ(np.m_HealthBarColor.a, 1.0f);
}

// =============================================================================
// IKTargetComponent
// =============================================================================

// =============================================================================
// AnimationStateComponent (issue #1533)
// =============================================================================

TEST_F(LuaBindingTest, AnimationStateComponent_PlayClipFilesARequestByName)
{
    auto idle = Ref<AnimationClip>::Create();
    idle->Name = "Idle";
    idle->Duration = 2.0f;
    auto sit = Ref<AnimationClip>::Create();
    sit->Name = "Sit";
    sit->Duration = 1.0f;

    AnimationStateComponent anim;
    anim.m_AvailableClips = { idle, sit };
    anim.m_CurrentClip = idle;
    lua["anim"] = &anim;

    lua.script("anim:PlayClip('Sit', false)");
    EXPECT_EQ(anim.m_RequestedClip, "Sit");
    EXPECT_FALSE(anim.m_RequestedLoop);
    // Only a request: the clip changes on the animation system's next update.
    EXPECT_EQ(anim.m_CurrentClip, idle);

    lua.script("anim:PlayClip('Idle')");
    EXPECT_EQ(anim.m_RequestedClip, "Idle");
    EXPECT_TRUE(anim.m_RequestedLoop) << "a clip loops unless the script says otherwise";

    EXPECT_TRUE(lua.script("return anim:HasClip('Sit')").get<bool>());
    EXPECT_FALSE(lua.script("return anim:HasClip('Fetch')").get<bool>());
    EXPECT_EQ(lua.script("return anim.currentClip").get<std::string>(), "Idle");
    EXPECT_EQ(lua.script("local n = anim:GetClipNames(); return n[1] .. ',' .. n[2]").get<std::string>(), "Idle,Sit");
}

TEST_F(LuaBindingTest, AnimationStateComponent_IsFinishedOnlyForAHeldOneShot)
{
    auto sit = Ref<AnimationClip>::Create();
    sit->Name = "Sit";
    sit->Duration = 1.0f;

    AnimationStateComponent anim;
    anim.m_CurrentClip = sit;
    anim.m_CurrentTime = 1.0f;
    anim.m_Loop = false;
    lua["anim"] = &anim;
    EXPECT_TRUE(lua.script("return anim.isFinished").get<bool>());

    anim.m_Loop = true; // a looping clip never finishes
    EXPECT_FALSE(lua.script("return anim.isFinished").get<bool>());

    lua.script("anim.loop = false; anim.blendDuration = 0.5; anim.blendDuration = -1.0");
    EXPECT_FALSE(anim.m_Loop);
    EXPECT_FLOAT_EQ(anim.m_BlendDuration, 0.5f) << "a non-positive blend duration divides the blend clock by zero";
}

TEST_F(LuaBindingTest, IKTargetComponent_AimProperties)
{
    IKTargetComponent ik;
    lua["ik"] = &ik;

    lua.script("ik.aimIKEnabled = true; ik.aimBoneIndex = 5");
    EXPECT_TRUE(ik.AimIKEnabled);
    EXPECT_EQ(ik.AimBoneIndex, 5);

    lua.script("ik.aimTarget = vec3.new(10.0, 5.0, 0.0)");
    EXPECT_FLOAT_EQ(ik.AimTarget.x, 10.0f);
    EXPECT_FLOAT_EQ(ik.AimTarget.y, 5.0f);
    EXPECT_FLOAT_EQ(ik.AimTarget.z, 0.0f);

    lua.script("ik.aimWeight = 0.8; ik.aimChainLength = 3; ik.aimChainFactor = 0.7");
    EXPECT_FLOAT_EQ(ik.AimWeight, 0.8f);
    EXPECT_EQ(ik.AimChainLength, 3);
    EXPECT_FLOAT_EQ(ik.AimChainFactor, 0.7f);

    lua.script("ik.aimTargetEntity = 99");
    EXPECT_EQ(static_cast<u64>(ik.AimTargetEntity), 99u);
}

TEST_F(LuaBindingTest, IKTargetComponent_LimbProperties)
{
    IKTargetComponent ik;
    lua["ik"] = &ik;

    lua.script("ik.limbIKEnabled = true; ik.limbBoneIndex = 12");
    EXPECT_TRUE(ik.LimbIKEnabled);
    EXPECT_EQ(ik.LimbBoneIndex, 12);

    lua.script("ik.limbTarget = vec3.new(1.0, 0.0, 0.0)");
    EXPECT_FLOAT_EQ(ik.LimbTarget.x, 1.0f);
    EXPECT_FLOAT_EQ(ik.LimbTarget.y, 0.0f);
    EXPECT_FLOAT_EQ(ik.LimbTarget.z, 0.0f);

    lua.script("ik.limbChainLength = 4; ik.limbWeight = 0.9");
    EXPECT_EQ(ik.LimbChainLength, 4);
    EXPECT_FLOAT_EQ(ik.LimbWeight, 0.9f);

    lua.script("ik.limbTargetEntity = 200");
    EXPECT_EQ(static_cast<u64>(ik.LimbTargetEntity), 200u);
}

TEST_F(LuaBindingTest, IKTargetComponent_ChainProperties)
{
    IKTargetComponent ik;
    lua["ik"] = &ik;

    lua.script("ik.chainIKEnabled = true; ik.chainBoneIndex = 8");
    EXPECT_TRUE(ik.ChainIKEnabled);
    EXPECT_EQ(ik.ChainBoneIndex, 8u);

    lua.script("ik.chainTarget = vec3.new(2.0, 1.0, -1.0)");
    EXPECT_FLOAT_EQ(ik.ChainTarget.x, 2.0f);
    EXPECT_FLOAT_EQ(ik.ChainTarget.y, 1.0f);
    EXPECT_FLOAT_EQ(ik.ChainTarget.z, -1.0f);

    lua.script("ik.chainPoleVector = vec3.new(0.0, 0.0, 5.0)");
    EXPECT_FLOAT_EQ(ik.ChainPoleVector.z, 5.0f);

    lua.script("ik.chainLength = 6; ik.chainIterations = 25");
    EXPECT_EQ(ik.ChainLength, 6u);
    EXPECT_EQ(ik.ChainIterations, 25u);

    lua.script("ik.chainTolerance = 0.01; ik.chainWeight = 0.8");
    EXPECT_FLOAT_EQ(ik.ChainTolerance, 0.01f);
    EXPECT_FLOAT_EQ(ik.ChainWeight, 0.8f);

    lua.script("ik.chainTargetEntity = 300");
    EXPECT_EQ(static_cast<u64>(ik.ChainTargetEntity), 300u);
}

TEST_F(LuaBindingTest, IKTargetComponent_ChainPropertiesClamped)
{
    IKTargetComponent ik;
    lua["ik"] = &ik;

    // Setters clamp to the same valid ranges the deserializers enforce
    lua.script("ik.chainLength = 1");
    EXPECT_EQ(ik.ChainLength, 2u);

    lua.script("ik.chainIterations = 0");
    EXPECT_EQ(ik.ChainIterations, 1u);
    lua.script("ik.chainIterations = 9999");
    EXPECT_EQ(ik.ChainIterations, 128u);

    lua.script("ik.chainWeight = 7.5");
    EXPECT_FLOAT_EQ(ik.ChainWeight, 1.0f);

    lua.script("ik.chainTolerance = -3.0");
    EXPECT_FLOAT_EQ(ik.ChainTolerance, 0.0f);
}

// =============================================================================
// SpringBoneComponent
// =============================================================================

TEST_F(LuaBindingTest, SpringBoneComponent_PropertyRoundTrip)
{
    SpringBoneComponent spring;
    lua["spring"] = &spring;

    lua.script("spring.enabled = false; spring.endBoneIndex = 7; spring.chainLength = 4");
    EXPECT_FALSE(spring.Enabled);
    EXPECT_EQ(spring.EndBoneIndex, 7u);
    EXPECT_EQ(spring.ChainLength, 4u);

    lua.script("spring.stiffness = 50.0; spring.damping = 6.5; spring.weight = 0.75");
    EXPECT_FLOAT_EQ(spring.Stiffness, 50.0f);
    EXPECT_FLOAT_EQ(spring.Damping, 6.5f);
    EXPECT_FLOAT_EQ(spring.Weight, 0.75f);

    lua.script("spring.gravity = vec3.new(1.0, -5.0, 0.5)");
    EXPECT_FLOAT_EQ(spring.Gravity.x, 1.0f);
    EXPECT_FLOAT_EQ(spring.Gravity.y, -5.0f);
    EXPECT_FLOAT_EQ(spring.Gravity.z, 0.5f);

    // Setters reject negative stiffness/damping and clamp weight to [0, 1]
    lua.script("spring.stiffness = -10.0; spring.damping = -1.0; spring.weight = 5.0");
    EXPECT_FLOAT_EQ(spring.Stiffness, 50.0f);
    EXPECT_FLOAT_EQ(spring.Damping, 6.5f);
    EXPECT_FLOAT_EQ(spring.Weight, 1.0f);

    // Setters reject non-finite values (NaN, +/-Inf) — state must be unchanged
    lua.script("spring.stiffness = 0/0; spring.damping = math.huge; spring.weight = -math.huge");
    lua.script("spring.gravity = vec3.new(0/0, math.huge, -math.huge)");
    EXPECT_FLOAT_EQ(spring.Stiffness, 50.0f);
    EXPECT_FLOAT_EQ(spring.Damping, 6.5f);
    EXPECT_FLOAT_EQ(spring.Weight, 1.0f);
    EXPECT_FLOAT_EQ(spring.Gravity.x, 1.0f);
    EXPECT_FLOAT_EQ(spring.Gravity.y, -5.0f);
    EXPECT_FLOAT_EQ(spring.Gravity.z, 0.5f);
}

// =============================================================================
// WindSettings
// =============================================================================

TEST_F(LuaBindingTest, WindSettings_PropertyRoundTrip)
{
    WindSettings ws;
    lua["ws"] = &ws;

    lua.script("ws.enabled = true; ws.speed = 5.0; ws.gustStrength = 2.0");
    EXPECT_TRUE(ws.Enabled);
    EXPECT_FLOAT_EQ(ws.Speed, 5.0f);
    EXPECT_FLOAT_EQ(ws.GustStrength, 2.0f);

    lua.script("ws.gustFrequency = 0.5; ws.turbulenceIntensity = 0.3; ws.turbulenceScale = 10.0");
    EXPECT_FLOAT_EQ(ws.GustFrequency, 0.5f);
    EXPECT_FLOAT_EQ(ws.TurbulenceIntensity, 0.3f);
    EXPECT_FLOAT_EQ(ws.TurbulenceScale, 10.0f);

    lua.script("ws.direction = vec3.new(1.0, 0.0, 0.0)");
    EXPECT_FLOAT_EQ(ws.Direction.x, 1.0f);
    EXPECT_FLOAT_EQ(ws.Direction.y, 0.0f);
    EXPECT_FLOAT_EQ(ws.Direction.z, 0.0f);

    lua.script("ws.gridWorldSize = 500.0; ws.gridResolution = 64");
    EXPECT_FLOAT_EQ(ws.GridWorldSize, 500.0f);
    EXPECT_EQ(ws.GridResolution, 64);
}

// =============================================================================
// StreamingVolumeComponent + StreamingSettings
// =============================================================================

TEST_F(LuaBindingTest, StreamingVolumeComponent_PropertyRoundTrip)
{
    StreamingVolumeComponent sv;
    lua["sv"] = &sv;

    lua.script("sv.loadRadius = 300.0; sv.unloadRadius = 400.0");
    EXPECT_FLOAT_EQ(sv.LoadRadius, 300.0f);
    EXPECT_FLOAT_EQ(sv.UnloadRadius, 400.0f);

    // isLoaded is readonly
    auto result = lua.script("return sv.isLoaded");
    EXPECT_FALSE(result.get<bool>());
}

TEST_F(LuaBindingTest, StreamingSettings_PropertyRoundTrip)
{
    StreamingSettings ss;
    lua["ss"] = &ss;

    lua.script("ss.enabled = true; ss.defaultLoadRadius = 150.0; ss.defaultUnloadRadius = 200.0");
    EXPECT_TRUE(ss.Enabled);
    EXPECT_FLOAT_EQ(ss.DefaultLoadRadius, 150.0f);
    EXPECT_FLOAT_EQ(ss.DefaultUnloadRadius, 200.0f);

    lua.script("ss.maxLoadedRegions = 8");
    EXPECT_EQ(ss.MaxLoadedRegions, 8u);

    lua.script("ss.regionDirectory = 'Regions/World1'");
    EXPECT_EQ(ss.RegionDirectory, "Regions/World1");

    lua.script("ss.maxResidentMegabytes = 256.0; ss.maxAdmittedMegabytesPerFrame = 8.0");
    EXPECT_FLOAT_EQ(ss.MaxResidentMegabytes, 256.0f);
    EXPECT_FLOAT_EQ(ss.MaxAdmittedMegabytesPerFrame, 8.0f);

    lua.script("ss.representationResidentMegabytes = 128; ss.representationUploadMegabytesPerFrame = 4.5; ss.representationStagingMegabytes = 64");
    EXPECT_FLOAT_EQ(ss.RepresentationResidentMegabytes, 128.0f);
    EXPECT_FLOAT_EQ(ss.RepresentationUploadMegabytesPerFrame, 4.5f);
    EXPECT_FLOAT_EQ(ss.RepresentationStagingMegabytes, 64.0f);
    lua.script("ss.representationResidentMegabytes = math.huge; ss.representationUploadMegabytesPerFrame = -1; ss.representationStagingMegabytes = 0/0");
    EXPECT_FLOAT_EQ(ss.RepresentationResidentMegabytes, 0.0f);
    EXPECT_FLOAT_EQ(ss.RepresentationUploadMegabytesPerFrame, 0.0f);
    EXPECT_FLOAT_EQ(ss.RepresentationStagingMegabytes, 0.0f);

    // A script cannot plant a non-finite or negative budget: both mean "no budget".
    lua.script("ss.maxResidentMegabytes = 0/0; ss.maxAdmittedMegabytesPerFrame = -4.0");
    EXPECT_FLOAT_EQ(ss.MaxResidentMegabytes, 0.0f);
    EXPECT_FLOAT_EQ(ss.MaxAdmittedMegabytesPerFrame, 0.0f);
}

// =============================================================================
// NetworkIdentityComponent
// =============================================================================

TEST_F(LuaBindingTest, NetworkIdentityComponent_PropertyRoundTrip)
{
    NetworkIdentityComponent net;
    lua["n"] = &net;

    lua.script("n.ownerClientID = 42; n.isReplicated = false");
    EXPECT_EQ(net.OwnerClientID, 42u);
    EXPECT_FALSE(net.IsReplicated);
}

// =============================================================================
// AudioSourceComponent (including spatial properties)
// =============================================================================

TEST_F(LuaBindingTest, AudioSourceComponent_BasicProperties)
{
    AudioSourceComponent audio;
    lua["a"] = &audio;

    lua.script("a.volume = 0.5");
    EXPECT_FLOAT_EQ(audio.GetConfig().VolumeMultiplier, 0.5f);

    lua.script("a.pitch = 1.5");
    EXPECT_FLOAT_EQ(audio.GetConfig().PitchMultiplier, 1.5f);

    lua.script("a.playOnAwake = false; a.looping = true; a.spatialization = true");
    EXPECT_FALSE(audio.GetConfig().PlayOnAwake);
    EXPECT_TRUE(audio.GetConfig().Looping);
    EXPECT_TRUE(audio.GetConfig().Spatialization);

    lua.script("a.useEventSystem = true");
    EXPECT_TRUE(audio.GetUseEventSystem());

    lua.script("a.startEvent = 'PlayFootsteps'");
    EXPECT_EQ(audio.GetStartEvent(), "PlayFootsteps");
}

TEST_F(LuaBindingTest, AudioSourceComponent_VolumeClamping)
{
    AudioSourceComponent audio;
    lua["a"] = &audio;

    lua.script("a.volume = 5.0");
    EXPECT_FLOAT_EQ(audio.GetConfig().VolumeMultiplier, 2.0f); // clamped to max

    lua.script("a.volume = -1.0");
    EXPECT_FLOAT_EQ(audio.GetConfig().VolumeMultiplier, 0.0f); // clamped to min
}

TEST_F(LuaBindingTest, AudioSourceComponent_PitchClamping)
{
    AudioSourceComponent audio;
    lua["a"] = &audio;

    lua.script("a.pitch = 10.0");
    EXPECT_FLOAT_EQ(audio.GetConfig().PitchMultiplier, 3.0f); // clamped to max

    lua.script("a.pitch = 0.01");
    EXPECT_FLOAT_EQ(audio.GetConfig().PitchMultiplier, 0.1f); // clamped to min
}

TEST_F(LuaBindingTest, AudioSourceComponent_SpatialProperties)
{
    AudioSourceComponent audio;
    lua["a"] = &audio;

    // AttenuationModel (enum as int)
    lua.script("a.attenuationModel = 2"); // Linear
    EXPECT_EQ(audio.GetConfig().AttenuationModel, AttenuationModelType::Linear);

    auto result = lua.script("return a.attenuationModel");
    EXPECT_EQ(result.get<int>(), 2);

    // RollOff
    lua.script("a.rollOff = 2.5");
    EXPECT_FLOAT_EQ(audio.GetConfig().RollOff, 2.5f);

    // Gain range
    lua.script("a.minGain = 0.1; a.maxGain = 0.9");
    EXPECT_FLOAT_EQ(audio.GetConfig().MinGain, 0.1f);
    EXPECT_FLOAT_EQ(audio.GetConfig().MaxGain, 0.9f);

    // Distance range
    lua.script("a.minDistance = 1.0; a.maxDistance = 500.0");
    EXPECT_FLOAT_EQ(audio.GetConfig().MinDistance, 1.0f);
    EXPECT_FLOAT_EQ(audio.GetConfig().MaxDistance, 500.0f);

    // Cone angles
    lua.script("a.coneInnerAngle = 1.57; a.coneOuterAngle = 3.14; a.coneOuterGain = 0.2");
    EXPECT_NEAR(audio.GetConfig().ConeInnerAngle, 1.57f, 1e-5f);
    EXPECT_NEAR(audio.GetConfig().ConeOuterAngle, 3.14f, 1e-5f);
    EXPECT_FLOAT_EQ(audio.GetConfig().ConeOuterGain, 0.2f);

    // Doppler
    lua.script("a.dopplerFactor = 2.0");
    EXPECT_FLOAT_EQ(audio.GetConfig().DopplerFactor, 2.0f);
}

TEST_F(LuaBindingTest, AudioSourceComponent_NaNSafety)
{
    AudioSourceComponent audio;
    lua["a"] = &audio;

    // NaN should reset to defaults
    lua.script("a.volume = 0/0"); // NaN
    EXPECT_FLOAT_EQ(audio.GetConfig().VolumeMultiplier, 1.0f);

    lua.script("a.pitch = 0/0");
    EXPECT_FLOAT_EQ(audio.GetConfig().PitchMultiplier, 1.0f);

    lua.script("a.rollOff = 0/0");
    EXPECT_FLOAT_EQ(audio.GetConfig().RollOff, 1.0f);

    lua.script("a.dopplerFactor = 0/0");
    EXPECT_FLOAT_EQ(audio.GetConfig().DopplerFactor, 1.0f);

    lua.script("a.minDistance = 0/0");
    EXPECT_FLOAT_EQ(audio.GetConfig().MinDistance, 0.3f);

    lua.script("a.maxDistance = 0/0");
    EXPECT_FLOAT_EQ(audio.GetConfig().MaxDistance, 1000.0f);
}

// --- AudioListenerComponent ---

TEST_F(LuaBindingTest, AudioListenerComponent_PropertyRoundTrip)
{
    AudioListenerComponent al;
    lua["al"] = &al;

    lua.script("al.active = false");
    EXPECT_FALSE(al.Active);

    lua.script("al.active = true");
    EXPECT_TRUE(al.Active);
}

// =============================================================================
// DialogueComponent
// =============================================================================

TEST_F(LuaBindingTest, DialogueComponent_PropertyRoundTrip)
{
    DialogueComponent dc;
    lua["dc"] = &dc;

    lua.script("dc.autoTrigger = true; dc.triggerRadius = 5.0; dc.triggerOnce = false");
    EXPECT_TRUE(dc.m_AutoTrigger);
    EXPECT_FLOAT_EQ(dc.m_TriggerRadius, 5.0f);
    EXPECT_FALSE(dc.m_TriggerOnce);

    lua.script("dc.hasTriggered = true");
    EXPECT_TRUE(dc.m_HasTriggered);
}

// =============================================================================
// NavAgentComponent
// =============================================================================

TEST_F(LuaBindingTest, NavAgentComponent_PropertyRoundTrip)
{
    NavAgentComponent nav;
    lua["n"] = &nav;

    lua.script("n.radius = 1.0; n.height = 3.0; n.maxSpeed = 7.0; n.acceleration = 12.0");
    EXPECT_FLOAT_EQ(nav.m_Radius, 1.0f);
    EXPECT_FLOAT_EQ(nav.m_Height, 3.0f);
    EXPECT_FLOAT_EQ(nav.m_MaxSpeed, 7.0f);
    EXPECT_FLOAT_EQ(nav.m_Acceleration, 12.0f);

    lua.script("n.stoppingDistance = 0.5; n.avoidancePriority = 10; n.lockYAxis = true");
    EXPECT_FLOAT_EQ(nav.m_StoppingDistance, 0.5f);
    EXPECT_EQ(nav.m_AvoidancePriority, 10);
    EXPECT_TRUE(nav.m_LockYAxis);

    // hasTarget and hasPath are readonly
    auto r1 = lua.script("return n.hasTarget");
    EXPECT_FALSE(r1.get<bool>());
    auto r2 = lua.script("return n.hasPath");
    EXPECT_FALSE(r2.get<bool>());
}

TEST_F(LuaBindingTest, NavAgentComponent_RejectsInvalidInputs)
{
    NavAgentComponent nav;
    lua["n"] = &nav;

    nav.m_Radius = 0.5f;
    lua.script("n.radius = -1.0"); // negative rejected
    EXPECT_FLOAT_EQ(nav.m_Radius, 0.5f);

    lua.script("n.radius = 0.0"); // zero rejected (must be > 0)
    EXPECT_FLOAT_EQ(nav.m_Radius, 0.5f);

    nav.m_Height = 2.0f;
    lua.script("n.height = 0.0/0.0"); // NaN rejected
    EXPECT_FLOAT_EQ(nav.m_Height, 2.0f);

    nav.m_MaxSpeed = 5.0f;
    lua.script("n.maxSpeed = -1.0"); // negative rejected
    EXPECT_FLOAT_EQ(nav.m_MaxSpeed, 5.0f);
}

// =============================================================================
// ItemPickupComponent + ItemContainerComponent
// =============================================================================

TEST_F(LuaBindingTest, ItemPickupComponent_PropertyRoundTrip)
{
    ItemPickupComponent ip;
    lua["ip"] = &ip;

    lua.script("ip.pickupRadius = 3.0; ip.autoPickup = true; ip.despawnTimer = 30.0");
    EXPECT_FLOAT_EQ(ip.PickupRadius, 3.0f);
    EXPECT_TRUE(ip.AutoPickup);
    EXPECT_FLOAT_EQ(ip.DespawnTimer, 30.0f);
}

TEST_F(LuaBindingTest, ItemContainerComponent_PropertyRoundTrip)
{
    ItemContainerComponent ic;
    lua["ic"] = &ic;

    lua.script("ic.isShop = true; ic.lootTableID = 'dungeon_chest'; ic.hasBeenLooted = true");
    EXPECT_TRUE(ic.IsShop);
    EXPECT_EQ(ic.LootTableID, "dungeon_chest");
    EXPECT_TRUE(ic.HasBeenLooted);
}

// =============================================================================
// QuestGiverComponent
// =============================================================================

TEST_F(LuaBindingTest, QuestGiverComponent_PropertyRoundTrip)
{
    QuestGiverComponent qg;
    lua["qg"] = &qg;

    lua.script("qg.questMarkerIcon = '!'");
    EXPECT_EQ(qg.QuestMarkerIcon, "!");
}

// =============================================================================
// MaterialComponent
// =============================================================================

TEST_F(LuaBindingTest, MaterialKindRemainsIndependentOfTheRemovedClosureSelector)
{
    MaterialComponent material;
    lua["mc"] = &material;
    lua.script("mc.materialKind = 3");
    EXPECT_EQ(material.m_Material.GetMaterialKind(), MaterialKind::Foliage);
    EXPECT_TRUE(lua.script("return mc.pbrModel == nil").get<bool>());
}

TEST_F(LuaBindingTest, MaterialComponent_AlbedoColorRoundTrip)
{
    MaterialComponent mc;
    lua["mc"] = &mc;

    lua.script("mc.albedoColor = vec4.new(0.2, 0.4, 0.6, 1.0)");
    auto color = mc.m_Material.GetBaseColorFactor();
    EXPECT_FLOAT_EQ(color.r, 0.2f);
    EXPECT_FLOAT_EQ(color.g, 0.4f);
    EXPECT_FLOAT_EQ(color.b, 0.6f);
    EXPECT_FLOAT_EQ(color.a, 1.0f);

    auto result = lua.script("local c = mc.albedoColor; return c.x, c.y, c.z, c.w");
    EXPECT_FLOAT_EQ(result.get<f32>(0), 0.2f);
    EXPECT_FLOAT_EQ(result.get<f32>(1), 0.4f);
    EXPECT_FLOAT_EQ(result.get<f32>(2), 0.6f);
    EXPECT_FLOAT_EQ(result.get<f32>(3), 1.0f);
}

// =============================================================================
// New component usertypes: 3D physics, lights, Tag, Script, Model
// =============================================================================

TEST_F(LuaBindingTest, Rigidbody3DComponent_PropertyRoundTrip)
{
    Rigidbody3DComponent rb;
    lua["rb"] = &rb;

    lua.script("rb.mass = 5.0; rb.linearDrag = 0.1; rb.angularDrag = 0.2; rb.disableGravity = true; rb.isTrigger = true");
    EXPECT_FLOAT_EQ(rb.m_Mass, 5.0f);
    EXPECT_FLOAT_EQ(rb.m_LinearDrag, 0.1f);
    EXPECT_FLOAT_EQ(rb.m_AngularDrag, 0.2f);
    EXPECT_TRUE(rb.m_DisableGravity);
    EXPECT_TRUE(rb.m_IsTrigger);

    lua.script("rb.maxLinearVelocity = 200.0; rb.maxAngularVelocity = 25.0");
    EXPECT_FLOAT_EQ(rb.m_MaxLinearVelocity, 200.0f);
    EXPECT_FLOAT_EQ(rb.m_MaxAngularVelocity, 25.0f);

    lua.script("rb.initialLinearVelocity = vec3.new(1, 2, 3)");
    EXPECT_FLOAT_EQ(rb.m_InitialLinearVelocity.x, 1.0f);
    EXPECT_FLOAT_EQ(rb.m_InitialLinearVelocity.y, 2.0f);
    EXPECT_FLOAT_EQ(rb.m_InitialLinearVelocity.z, 3.0f);
}

TEST_F(LuaBindingTest, BoxCollider3DComponent_PropertyRoundTrip)
{
    BoxCollider3DComponent bc;
    lua["bc"] = &bc;

    lua.script("bc.halfExtents = vec3.new(2, 3, 4); bc.offset = vec3.new(0.5, 0.5, 0.5)");
    EXPECT_FLOAT_EQ(bc.m_HalfExtents.x, 2.0f);
    EXPECT_FLOAT_EQ(bc.m_HalfExtents.y, 3.0f);
    EXPECT_FLOAT_EQ(bc.m_HalfExtents.z, 4.0f);
    EXPECT_FLOAT_EQ(bc.m_Offset.x, 0.5f);
    EXPECT_FLOAT_EQ(bc.m_Offset.y, 0.5f);
    EXPECT_FLOAT_EQ(bc.m_Offset.z, 0.5f);

    lua.script("bc.material.staticFriction = 0.8");
    EXPECT_FLOAT_EQ(bc.m_Material.GetStaticFriction(), 0.8f);
}

TEST_F(LuaBindingTest, SphereCollider3DComponent_PropertyRoundTrip)
{
    SphereCollider3DComponent sc;
    lua["sc"] = &sc;

    lua.script("sc.radius = 2.5; sc.offset = vec3.new(1, 0, 0)");
    EXPECT_FLOAT_EQ(sc.m_Radius, 2.5f);
    EXPECT_FLOAT_EQ(sc.m_Offset.x, 1.0f);
    EXPECT_FLOAT_EQ(sc.m_Offset.y, 0.0f);
    EXPECT_FLOAT_EQ(sc.m_Offset.z, 0.0f);
}

TEST_F(LuaBindingTest, CapsuleCollider3DComponent_PropertyRoundTrip)
{
    CapsuleCollider3DComponent cc;
    lua["cc"] = &cc;

    lua.script("cc.radius = 0.3; cc.halfHeight = 1.5");
    EXPECT_FLOAT_EQ(cc.m_Radius, 0.3f);
    EXPECT_FLOAT_EQ(cc.m_HalfHeight, 1.5f);
}

TEST_F(LuaBindingTest, DirectionalLightComponent_PropertyRoundTrip)
{
    DirectionalLightComponent dl;
    lua["dl"] = &dl;

    lua.script("dl.intensity = 2.5; dl.castShadows = false; dl.maxShadowDistance = 500.0");
    EXPECT_FLOAT_EQ(dl.m_Intensity, 2.5f);
    EXPECT_FALSE(dl.m_CastShadows);
    EXPECT_FLOAT_EQ(dl.m_MaxShadowDistance, 500.0f);

    lua.script("dl.direction = vec3.new(0.5, -0.8, 0.2); dl.color = vec3.new(1, 0.9, 0.8)");
    EXPECT_FLOAT_EQ(dl.m_Direction.x, 0.5f);
    EXPECT_FLOAT_EQ(dl.m_Direction.y, -0.8f);
    EXPECT_FLOAT_EQ(dl.m_Direction.z, 0.2f);
    EXPECT_FLOAT_EQ(dl.m_Color.r, 1.0f);
    EXPECT_FLOAT_EQ(dl.m_Color.g, 0.9f);
    EXPECT_FLOAT_EQ(dl.m_Color.b, 0.8f);
}

TEST_F(LuaBindingTest, DirectionalLightComponent_RejectsInvalidInputs)
{
    DirectionalLightComponent dl;
    lua["dl"] = &dl;

    dl.m_Intensity = 1.0f;
    lua.script("dl.intensity = -1.0"); // negative intensity rejected
    EXPECT_FLOAT_EQ(dl.m_Intensity, 1.0f);

    lua.script("dl.intensity = 1.0/0.0"); // inf rejected
    EXPECT_FLOAT_EQ(dl.m_Intensity, 1.0f);

    dl.m_MaxShadowDistance = 200.0f;
    lua.script("dl.maxShadowDistance = 0.0"); // zero rejected (must be > 0)
    EXPECT_FLOAT_EQ(dl.m_MaxShadowDistance, 200.0f);

    lua.script("dl.cascadeSplitLambda = 1.5"); // clamped to [0,1]
    EXPECT_FLOAT_EQ(dl.m_CascadeSplitLambda, 1.0f);

    lua.script("dl.cascadeSplitLambda = -0.2"); // clamped to [0,1]
    EXPECT_FLOAT_EQ(dl.m_CascadeSplitLambda, 0.0f);
}

TEST_F(LuaBindingTest, PointLightComponent_PropertyRoundTrip)
{
    PointLightComponent pl;
    lua["pl"] = &pl;

    lua.script("pl.intensity = 3.0; pl.range = 20.0; pl.attenuation = 1.5");
    EXPECT_FLOAT_EQ(pl.m_Intensity, 3.0f);
    EXPECT_FLOAT_EQ(pl.m_Range, 20.0f);
    EXPECT_FLOAT_EQ(pl.m_Attenuation, 1.5f);
}

TEST_F(LuaBindingTest, PointLightComponent_RejectsInvalidInputs)
{
    PointLightComponent pl;
    lua["pl"] = &pl;

    pl.m_Range = 10.0f;
    lua.script("pl.range = -5.0"); // negative range rejected
    EXPECT_FLOAT_EQ(pl.m_Range, 10.0f);

    pl.m_ShadowBias = 0.005f;
    lua.script("pl.shadowBias = 0.0/0.0"); // NaN rejected
    EXPECT_FLOAT_EQ(pl.m_ShadowBias, 0.005f);
}

TEST_F(LuaBindingTest, SpotLightComponent_PropertyRoundTrip)
{
    SpotLightComponent sl;
    lua["sl"] = &sl;

    lua.script("sl.innerCutoff = 15.0; sl.outerCutoff = 25.0; sl.range = 30.0");
    EXPECT_FLOAT_EQ(sl.m_InnerCutoff, 15.0f);
    EXPECT_FLOAT_EQ(sl.m_OuterCutoff, 25.0f);
    EXPECT_FLOAT_EQ(sl.m_Range, 30.0f);
}

TEST_F(LuaBindingTest, SpotLightComponent_RejectsInvalidInputs)
{
    SpotLightComponent sl;
    lua["sl"] = &sl;

    sl.m_InnerCutoff = 12.5f;
    lua.script("sl.innerCutoff = 200.0"); // clamped to [0,180]
    EXPECT_FLOAT_EQ(sl.m_InnerCutoff, 180.0f);

    lua.script("sl.innerCutoff = -10.0"); // clamped to [0,180]
    EXPECT_FLOAT_EQ(sl.m_InnerCutoff, 0.0f);

    sl.m_Intensity = 1.0f;
    lua.script("sl.intensity = -1.0"); // negative rejected
    EXPECT_FLOAT_EQ(sl.m_Intensity, 1.0f);
}

TEST_F(LuaBindingTest, SphereAreaLightComponent_PropertyRoundTrip)
{
    SphereAreaLightComponent al;
    lua["al"] = &al;

    lua.script("al.radius = 0.75; al.range = 25.0; al.intensity = 4.5; al.castShadows = true");
    EXPECT_FLOAT_EQ(al.m_Radius, 0.75f);
    EXPECT_FLOAT_EQ(al.m_Range, 25.0f);
    EXPECT_FLOAT_EQ(al.m_Intensity, 4.5f);
    EXPECT_TRUE(al.m_CastShadows);
}

TEST_F(LuaBindingTest, SphereAreaLightComponent_RejectsInvalidInputs)
{
    SphereAreaLightComponent al;
    lua["al"] = &al;

    al.m_Radius = 0.5f;
    lua.script("al.radius = -1.0"); // negative radius rejected
    EXPECT_FLOAT_EQ(al.m_Radius, 0.5f);

    al.m_Range = 10.0f;
    lua.script("al.range = 0.0/0.0"); // NaN rejected
    EXPECT_FLOAT_EQ(al.m_Range, 10.0f);

    al.m_Intensity = 2.0f;
    lua.script("al.intensity = -3.0"); // negative rejected
    EXPECT_FLOAT_EQ(al.m_Intensity, 2.0f);
}

// =============================================================================
// TimeOfDayComponent (issue #633)
// =============================================================================

TEST_F(LuaBindingTest, TimeOfDayComponent_PropertyRoundTrip)
{
    TimeOfDayComponent tod;
    lua["tod"] = &tod;

    lua.script("tod.enabled = false; tod.paused = true");
    EXPECT_FALSE(tod.m_Enabled);
    EXPECT_TRUE(tod.m_Paused);

    lua.script("tod.timeOfDayHours = 18.5; tod.dayOfYear = 300; tod.latitudeDegrees = -33.9");
    EXPECT_FLOAT_EQ(tod.m_TimeOfDayHours, 18.5f);
    EXPECT_EQ(tod.m_DayOfYear, 300);
    EXPECT_FLOAT_EQ(tod.m_LatitudeDegrees, -33.9f);

    lua.script("tod.dayLengthMinutes = 30.0; tod.timeScale = 2.0; tod.moonPhase = 0.25; tod.northOffsetDegrees = 90.0");
    EXPECT_FLOAT_EQ(tod.m_DayLengthMinutes, 30.0f);
    EXPECT_FLOAT_EQ(tod.m_TimeScale, 2.0f);
    EXPECT_FLOAT_EQ(tod.m_MoonPhase, 0.25f);
    EXPECT_FLOAT_EQ(tod.m_NorthOffsetDegrees, 90.0f);
}

TEST_F(LuaBindingTest, TimeOfDayComponent_TimeOfDayHoursWrapsAndRejectsNonFinite)
{
    TimeOfDayComponent tod;
    lua["tod"] = &tod;

    lua.script("tod.timeOfDayHours = 25.0"); // wraps into [0,24)
    EXPECT_FLOAT_EQ(tod.m_TimeOfDayHours, 1.0f);

    lua.script("tod.timeOfDayHours = -1.0"); // negative wraps to 23
    EXPECT_FLOAT_EQ(tod.m_TimeOfDayHours, 23.0f);

    lua.script("tod.timeOfDayHours = 24.0"); // 24 wraps to 0
    EXPECT_FLOAT_EQ(tod.m_TimeOfDayHours, 0.0f);

    tod.m_TimeOfDayHours = 10.0f;
    lua.script("tod.timeOfDayHours = 0.0/0.0"); // NaN rejected
    EXPECT_FLOAT_EQ(tod.m_TimeOfDayHours, 10.0f);

    lua.script("tod.timeOfDayHours = math.huge"); // inf rejected
    EXPECT_FLOAT_EQ(tod.m_TimeOfDayHours, 10.0f);
}

TEST_F(LuaBindingTest, TimeOfDayComponent_ClampsOutOfRangeInputs)
{
    TimeOfDayComponent tod;
    lua["tod"] = &tod;

    lua.script("tod.dayOfYear = 0"); // clamped to [1,365]
    EXPECT_EQ(tod.m_DayOfYear, 1);
    lua.script("tod.dayOfYear = 400");
    EXPECT_EQ(tod.m_DayOfYear, 365);

    lua.script("tod.latitudeDegrees = 120.0"); // clamped to [-90,90]
    EXPECT_FLOAT_EQ(tod.m_LatitudeDegrees, 90.0f);
    lua.script("tod.latitudeDegrees = -120.0");
    EXPECT_FLOAT_EQ(tod.m_LatitudeDegrees, -90.0f);

    lua.script("tod.dayLengthMinutes = 0.0"); // clamped to [0.1,10080]
    EXPECT_FLOAT_EQ(tod.m_DayLengthMinutes, 0.1f);

    lua.script("tod.timeScale = -5.0"); // clamped to [0,1000]
    EXPECT_FLOAT_EQ(tod.m_TimeScale, 0.0f);

    lua.script("tod.moonPhase = 2.0"); // clamped to [0,1]
    EXPECT_FLOAT_EQ(tod.m_MoonPhase, 1.0f);

    lua.script("tod.northOffsetDegrees = 720.0"); // clamped to [-360,360]
    EXPECT_FLOAT_EQ(tod.m_NorthOffsetDegrees, 360.0f);
}

TEST_F(LuaBindingTest, TimeOfDayComponent_DerivedOutputsAreReadOnly)
{
    TimeOfDayComponent tod;
    tod.m_SunDirection = glm::vec3(0.0f, 0.5f, 0.5f);
    tod.m_MoonDirection = glm::vec3(0.0f, -0.5f, -0.5f);
    tod.m_SunElevationDegrees = 30.0f;
    tod.m_IsNight = true;
    lua["tod"] = &tod;

    auto result = lua.script("return tod.sunDirection.y, tod.moonDirection.y, tod.sunElevationDegrees, tod.isNight");
    EXPECT_FLOAT_EQ(result.get<f32>(0), 0.5f);
    EXPECT_FLOAT_EQ(result.get<f32>(1), -0.5f);
    EXPECT_FLOAT_EQ(result.get<f32>(2), 30.0f);
    EXPECT_TRUE(result.get<bool>(3));

    // Writing ANY derived output raises a Lua error and leaves state
    // untouched — each property is registered individually in Sol2, so one
    // accidentally-writable sibling would slip past a single-property probe.
    auto writeResult = lua.safe_script("tod.sunElevationDegrees = 75.0", sol::script_pass_on_error);
    EXPECT_FALSE(writeResult.valid());
    EXPECT_FLOAT_EQ(tod.m_SunElevationDegrees, 30.0f);

    writeResult = lua.safe_script("tod.sunDirection = vec3.new(1.0, 0.0, 0.0)", sol::script_pass_on_error);
    EXPECT_FALSE(writeResult.valid());
    EXPECT_FLOAT_EQ(tod.m_SunDirection.y, 0.5f);

    writeResult = lua.safe_script("tod.moonDirection = vec3.new(1.0, 0.0, 0.0)", sol::script_pass_on_error);
    EXPECT_FALSE(writeResult.valid());
    EXPECT_FLOAT_EQ(tod.m_MoonDirection.y, -0.5f);

    writeResult = lua.safe_script("tod.isNight = false", sol::script_pass_on_error);
    EXPECT_FALSE(writeResult.valid());
    EXPECT_TRUE(tod.m_IsNight);
}

// =============================================================================
// WeatherStateComponent (issue #633)
// =============================================================================

TEST_F(LuaBindingTest, WeatherStateComponent_TargetStateStringRoundTrip)
{
    WeatherStateComponent ws;
    lua["ws"] = &ws;

    auto initial = lua.script("return ws.targetState");
    EXPECT_EQ(initial.get<std::string>(), "Clear");

    lua.script("ws.targetState = 'Storm'");
    EXPECT_EQ(ws.m_TargetState, WeatherStateId::Storm);

    lua.script("ws.targetState = 'FogBank'");
    EXPECT_EQ(ws.m_TargetState, WeatherStateId::FogBank);

    auto result = lua.script("return ws.targetState");
    EXPECT_EQ(result.get<std::string>(), "FogBank");
}

TEST_F(LuaBindingTest, WeatherStateComponent_IgnoresUnknownTargetStateNames)
{
    WeatherStateComponent ws;
    ws.m_TargetState = WeatherStateId::Rain;
    lua["ws"] = &ws;

    lua.script("ws.targetState = 'Drizzle'"); // unknown name ignored (warns)
    EXPECT_EQ(ws.m_TargetState, WeatherStateId::Rain);

    lua.script("ws.targetState = 'storm'"); // case-sensitive: lowercase ignored
    EXPECT_EQ(ws.m_TargetState, WeatherStateId::Rain);
}

TEST_F(LuaBindingTest, WeatherStateComponent_PropertyRoundTrip)
{
    WeatherStateComponent ws;
    ws.m_CurrentState = WeatherStateId::Snow;
    ws.m_TransitionProgress = 0.5f;
    ws.m_Wetness = 0.75f;
    lua["ws"] = &ws;

    lua.script("ws.enabled = false");
    EXPECT_FALSE(ws.m_Enabled);

    lua.script("ws.transitionDuration = 42.0");
    EXPECT_FLOAT_EQ(ws.m_TransitionDuration, 42.0f);

    lua.script("ws.transitionDuration = 1000.0"); // clamped to [0,600]
    EXPECT_FLOAT_EQ(ws.m_TransitionDuration, 600.0f);

    ws.m_TransitionDuration = 10.0f;
    lua.script("ws.transitionDuration = 0.0/0.0"); // NaN rejected
    EXPECT_FLOAT_EQ(ws.m_TransitionDuration, 10.0f);

    // currentState / transitionProgress / wetness are readonly
    auto result = lua.script("return ws.currentState, ws.transitionProgress, ws.wetness");
    EXPECT_EQ(result.get<std::string>(0), "Snow");
    EXPECT_FLOAT_EQ(result.get<f32>(1), 0.5f);
    EXPECT_FLOAT_EQ(result.get<f32>(2), 0.75f);

    auto writeResult = lua.safe_script("ws.currentState = 'Storm'", sol::script_pass_on_error);
    EXPECT_FALSE(writeResult.valid());
    EXPECT_EQ(ws.m_CurrentState, WeatherStateId::Snow);

    writeResult = lua.safe_script("ws.transitionProgress = 1.0", sol::script_pass_on_error);
    EXPECT_FALSE(writeResult.valid());
    EXPECT_FLOAT_EQ(ws.m_TransitionProgress, 0.5f);

    writeResult = lua.safe_script("ws.wetness = 0.0", sol::script_pass_on_error);
    EXPECT_FALSE(writeResult.valid());
    EXPECT_FLOAT_EQ(ws.m_Wetness, 0.75f);
}

// =============================================================================
// CloudscapeComponent (issue #633)
// =============================================================================

TEST_F(LuaBindingTest, CloudscapeComponent_PropertyRoundTrip)
{
    CloudscapeComponent cs;
    lua["cs"] = &cs;

    lua.script("cs.enabled = false; cs.castCloudShadows = false");
    EXPECT_FALSE(cs.m_Enabled);
    EXPECT_FALSE(cs.m_CastCloudShadows);

    lua.script("cs.coverage = 0.8; cs.density = 2.0; cs.typeBlend = 0.9; cs.erosionStrength = 0.3");
    EXPECT_FLOAT_EQ(cs.m_Coverage, 0.8f);
    EXPECT_FLOAT_EQ(cs.m_Density, 2.0f);
    EXPECT_FLOAT_EQ(cs.m_TypeBlend, 0.9f);
    EXPECT_FLOAT_EQ(cs.m_ErosionStrength, 0.3f);

    lua.script("cs.windAnimationScale = 4.0; cs.shadowStrength = 0.5; cs.layerBottom = 1000.0; cs.layerTop = 5000.0");
    EXPECT_FLOAT_EQ(cs.m_WindAnimationScale, 4.0f);
    EXPECT_FLOAT_EQ(cs.m_ShadowStrength, 0.5f);
    EXPECT_FLOAT_EQ(cs.m_LayerBottom, 1000.0f);
    EXPECT_FLOAT_EQ(cs.m_LayerTop, 5000.0f);
}

TEST_F(LuaBindingTest, CloudscapeComponent_ClampsAndRejectsInvalidInputs)
{
    CloudscapeComponent cs;
    lua["cs"] = &cs;

    lua.script("cs.coverage = 1.5"); // clamped to [0,1]
    EXPECT_FLOAT_EQ(cs.m_Coverage, 1.0f);
    lua.script("cs.coverage = -0.5");
    EXPECT_FLOAT_EQ(cs.m_Coverage, 0.0f);

    lua.script("cs.density = 10.0"); // clamped to [0,4]
    EXPECT_FLOAT_EQ(cs.m_Density, 4.0f);

    lua.script("cs.windAnimationScale = 100.0"); // clamped to [0,8]
    EXPECT_FLOAT_EQ(cs.m_WindAnimationScale, 8.0f);

    lua.script("cs.layerBottom = -100.0"); // clamped to [0,20000]
    EXPECT_FLOAT_EQ(cs.m_LayerBottom, 0.0f);

    lua.script("cs.layerTop = 50.0"); // clamped to [100,30000]
    EXPECT_FLOAT_EQ(cs.m_LayerTop, 100.0f);

    cs.m_TypeBlend = 0.5f;
    lua.script("cs.typeBlend = 0.0/0.0"); // NaN rejected
    EXPECT_FLOAT_EQ(cs.m_TypeBlend, 0.5f);

    cs.m_ShadowStrength = 0.8f;
    lua.script("cs.shadowStrength = math.huge"); // inf rejected
    EXPECT_FLOAT_EQ(cs.m_ShadowStrength, 0.8f);
}

TEST_F(LuaBindingTest, TagComponent_PropertyRoundTrip)
{
    TagComponent tc("Hello");
    lua["tc"] = &tc;

    auto result = lua.script("return tc.tag");
    EXPECT_EQ(result.get<std::string>(), "Hello");

    lua.script("tc.tag = 'World'");
    EXPECT_EQ(tc.Tag, "World");
}

TEST_F(LuaBindingTest, ScriptComponent_PropertyRoundTrip)
{
    ScriptComponent sc;
    lua["sc"] = &sc;

    lua.script("sc.className = 'MyNamespace.MyClass'");
    EXPECT_EQ(sc.ClassName, "MyNamespace.MyClass");
}

TEST_F(LuaBindingTest, LuaScriptComponent_PropertyRoundTrip)
{
    LuaScriptComponent lsc;
    lua["lsc"] = &lsc;

    lua.script("lsc.scriptFile = 'scripts/player.lua'");
    EXPECT_EQ(lsc.ScriptFile, "scripts/player.lua");
}

TEST_F(LuaBindingTest, ModelComponent_PropertyRoundTrip)
{
    ModelComponent mc;
    lua["mc2"] = &mc;

    lua.script("mc2.visible = false");
    EXPECT_FALSE(mc.m_Visible);

    auto result = lua.script("return mc2.isLoaded");
    EXPECT_FALSE(result.get<bool>());
}

// =============================================================================
// ComponentRegistry completeness — verify new components are discoverable
// =============================================================================

TEST_F(LuaBindingTest, ComponentRegistry_UsertypesExist)
{
    // Verify sol2 usertype tables are globally registered for sub-types
    // that are not entity components (e.g. ColliderMaterial).
    auto r = lua.script("return type(ColliderMaterial)");
    EXPECT_EQ(r.get<std::string>(), "table") << "ColliderMaterial usertype not registered";
}

// =============================================================================
// Scene-backed integration tests (entity_utils with real Scene + Entity)
// =============================================================================

class ScopedTestSceneContext
{
  public:
    explicit ScopedTestSceneContext(Scene* scene)
    {
        ScriptEngine::SetSceneContextForTesting(scene);
    }
    ~ScopedTestSceneContext() noexcept
    {
        ScriptEngine::SetSceneContextForTesting(nullptr);
    }
    ScopedTestSceneContext(const ScopedTestSceneContext&) = delete;
    ScopedTestSceneContext& operator=(const ScopedTestSceneContext&) = delete;
    ScopedTestSceneContext(ScopedTestSceneContext&&) = delete;
    ScopedTestSceneContext& operator=(ScopedTestSceneContext&&) = delete;
};

class LuaSceneTest : public ::testing::Test
{
  protected:
    sol::state lua;
    Ref<Scene> scene;
    std::optional<ScopedTestSceneContext> m_ContextGuard;

    void SetUp() override
    {
        lua.open_libraries(sol::lib::base, sol::lib::math);
        LuaScriptGlue::RegisterAllTypes(lua);

        scene = Ref<Scene>::Create();
        m_ContextGuard.emplace(scene.get());
    }

    void TearDown() override
    {
        m_ContextGuard.reset();
        scene = nullptr;
    }
};

TEST_F(LuaSceneTest, DialogueIsActiveIgnoresAnInactiveConversation)
{
    // Another NPC's StartDialogue leaves this one's DialogueStateComponent in
    // place, Inactive: is_active must not report it running. Small UUID keeps
    // the u64 -> Lua-number coercion exact.
    Entity npc = scene->CreateEntityWithUUID(UUID{ 4244 }, "Npc");
    const auto isActive = [this]
    { return lua.script("return dialogue.is_active(4244)").get<bool>(); };
    EXPECT_FALSE(isActive()) << "no conversation at all";

    auto& state = npc.AddComponent<DialogueStateComponent>();
    state.m_State = DialogueState::Displaying;
    EXPECT_TRUE(isActive());

    state.m_State = DialogueState::Inactive;
    EXPECT_FALSE(isActive()) << "an Inactive component is not a running conversation";
}

TEST_F(LuaSceneTest, RepresentationStreamingBudgetsUpdateTheActiveSceneAndReturnAnOwningSnapshot)
{
    auto& settings = scene->GetStreamingSettings();
    settings.Enabled = true;
    settings.MaxResidentMegabytes = 19.0f;
    auto result = lua.script("Scene.SetRepresentationStreamingBudgets(16, 2, 32); "
                             "snapshot = Scene.GetRepresentationStreamingBudgets(); "
                             "return snapshot.residentMegabytes, snapshot.uploadMegabytesPerFrame, snapshot.stagingMegabytes");
    ASSERT_TRUE(result.valid());
    EXPECT_FLOAT_EQ(result.get<f32>(0), 16.0f);
    EXPECT_FLOAT_EQ(result.get<f32>(1), 2.0f);
    EXPECT_FLOAT_EQ(result.get<f32>(2), 32.0f);
    EXPECT_FLOAT_EQ(settings.RepresentationResidentMegabytes, 16.0f);
    EXPECT_FLOAT_EQ(settings.RepresentationUploadMegabytesPerFrame, 2.0f);
    EXPECT_FLOAT_EQ(settings.RepresentationStagingMegabytes, 32.0f);
    EXPECT_TRUE(settings.Enabled);
    EXPECT_FLOAT_EQ(settings.MaxResidentMegabytes, 19.0f);
    result = lua.script("snapshot.residentMegabytes = 999; "
                        "Scene.SetRepresentationStreamingBudgets(8, 1, 12); "
                        "return snapshot.residentMegabytes, Scene.GetRepresentationStreamingBudgets().residentMegabytes");
    ASSERT_TRUE(result.valid());
    EXPECT_FLOAT_EQ(result.get<f32>(0), 999.0f);
    EXPECT_FLOAT_EQ(result.get<f32>(1), 8.0f);
    EXPECT_FLOAT_EQ(settings.RepresentationResidentMegabytes, 8.0f);
    m_ContextGuard.reset();
    scene.Reset();
    result = lua.script("Scene.SetRepresentationStreamingBudgets(1, 2, 3); "
                        "return Scene.GetRepresentationStreamingBudgets() == nil, snapshot.stagingMegabytes");
    ASSERT_TRUE(result.valid());
    EXPECT_TRUE(result.get<bool>(0));
    EXPECT_FLOAT_EQ(result.get<f32>(1), 32.0f); // snapshot outlives its scene
}

TEST_F(LuaSceneTest, RepresentationStreamingBudgetsSanitizeCorruptNumbersAtTheSceneBoundary)
{
    auto result = lua.script("Scene.SetRepresentationStreamingBudgets(0/0, math.huge, -1); "
                             "local b = Scene.GetRepresentationStreamingBudgets(); "
                             "return b.residentMegabytes, b.uploadMegabytesPerFrame, b.stagingMegabytes");
    ASSERT_TRUE(result.valid());
    EXPECT_FLOAT_EQ(result.get<f32>(0), 0.0f);
    EXPECT_FLOAT_EQ(result.get<f32>(1), 0.0f);
    EXPECT_FLOAT_EQ(result.get<f32>(2), 0.0f);
    result = lua.script("Scene.SetRepresentationStreamingBudgets(2000000, 0, 0.125); "
                        "local b = Scene.GetRepresentationStreamingBudgets(); "
                        "return b.residentMegabytes, b.uploadMegabytesPerFrame, b.stagingMegabytes");
    ASSERT_TRUE(result.valid());
    EXPECT_FLOAT_EQ(result.get<f32>(0), kMaxStreamingBudgetMegabytes);
    EXPECT_FLOAT_EQ(result.get<f32>(1), 0.0f);
    EXPECT_FLOAT_EQ(result.get<f32>(2), 0.125f);
}

TEST_F(LuaSceneTest, ComponentRegistry_SceneBacked)
{
    Entity e = scene->CreateEntityWithUUID(UUID(800), "RegistryTest");
    lua["eid"] = static_cast<u64>(800);

    // Add all discoverable component types (TagComponent already on entity)
    e.AddComponent<Rigidbody3DComponent>();
    e.AddComponent<BoxCollider3DComponent>();
    e.AddComponent<SphereCollider3DComponent>();
    e.AddComponent<CapsuleCollider3DComponent>();
    e.AddComponent<MeshCollider3DComponent>();
    e.AddComponent<ConvexMeshCollider3DComponent>();
    e.AddComponent<TriangleMeshCollider3DComponent>();
    e.AddComponent<DirectionalLightComponent>();
    e.AddComponent<PointLightComponent>();
    e.AddComponent<SpotLightComponent>();
    e.AddComponent<ScriptComponent>();
    e.AddComponent<LuaScriptComponent>();
    e.AddComponent<ModelComponent>();

    auto checkHas = [&](const char* name)
    {
        auto r = lua.script(std::string("return entity_utils.has_component(eid, '") + name + "')");
        ASSERT_TRUE(r.valid()) << name;
        EXPECT_TRUE(r.get<bool>()) << name << " not found via has_component";
    };

    auto checkGet = [&](const char* name)
    {
        auto r = lua.script(std::string("return entity_utils.get_component(eid, '") + name + "') ~= nil");
        ASSERT_TRUE(r.valid()) << name;
        EXPECT_TRUE(r.get<bool>()) << name << " get_component returned nil";
    };

    const std::array componentNames{
        "TagComponent",
        "Rigidbody3DComponent",
        "BoxCollider3DComponent",
        "SphereCollider3DComponent",
        "CapsuleCollider3DComponent",
        "MeshCollider3DComponent",
        "ConvexMeshCollider3DComponent",
        "TriangleMeshCollider3DComponent",
        "DirectionalLightComponent",
        "PointLightComponent",
        "SpotLightComponent",
        "ScriptComponent",
        "LuaScriptComponent",
        "ModelComponent",
    };

    for (auto const* name : componentNames)
    {
        checkHas(name);
        checkGet(name);
    }
}

TEST_F(LuaSceneTest, FindByName_ReturnsEntityID)
{
    Entity e = scene->CreateEntityWithUUID(UUID(42), "TestPlayer");

    auto result = lua.script("return entity_utils.find_by_name('TestPlayer')");
    ASSERT_TRUE(result.valid());
    EXPECT_EQ(result.get<u64>(), 42u);
}

TEST_F(LuaSceneTest, FindByName_ReturnsNilForMissing)
{
    auto result = lua.script("return entity_utils.find_by_name('NonExistent')");
    ASSERT_TRUE(result.valid());
    EXPECT_TRUE(result.get<sol::object>().is<sol::nil_t>());
}

TEST_F(LuaSceneTest, GetSetTranslation_RoundTrip)
{
    Entity e = scene->CreateEntityWithUUID(UUID(100), "Mover");
    lua["eid"] = static_cast<u64>(100);

    lua.script("entity_utils.set_translation(eid, vec3.new(10, 20, 30))");

    auto const& tc = e.GetComponent<TransformComponent>();
    EXPECT_FLOAT_EQ(tc.Translation.x, 10.0f);
    EXPECT_FLOAT_EQ(tc.Translation.y, 20.0f);
    EXPECT_FLOAT_EQ(tc.Translation.z, 30.0f);

    auto result = lua.script("local t = entity_utils.get_translation(eid); return t.x, t.y, t.z");
    EXPECT_FLOAT_EQ(result.get<f32>(0), 10.0f);
    EXPECT_FLOAT_EQ(result.get<f32>(1), 20.0f);
    EXPECT_FLOAT_EQ(result.get<f32>(2), 30.0f);
}

TEST_F(LuaSceneTest, CrowdMemberCanChangeClipAndPhaseIndependently)
{
    Entity e = scene->CreateEntityWithUUID(UUID(1749), "Crowd");
    e.AddComponent<CrowdAnimationComponent>();
    auto& batch = e.AddComponent<InstancedMeshComponent>();
    batch.Instances.SetNum(2);
    batch.Instances[0].StableID = 17u;
    lua["eid"] = static_cast<u64>(1749);
    auto result = lua.script(R"(
        local c = entity_utils.get_component(eid, "CrowdAnimationComponent")
        c.nearPixels = 40
        c.shadowCascadeMask = 3
        local batch = entity_utils.get_component(eid, "InstancedMeshComponent")
        return batch:set_instance_animation(0, 2, 0.25)
    )");
    ASSERT_TRUE(result.valid());
    EXPECT_TRUE(result.get<bool>());
    EXPECT_FLOAT_EQ(e.GetComponent<CrowdAnimationComponent>().m_NearPixels, 40.0f);
    EXPECT_EQ(e.GetComponent<CrowdAnimationComponent>().m_ShadowCascadeMask, 3u);
    auto clamped = lua.script(R"(
        local c = entity_utils.get_component(eid, "CrowdAnimationComponent")
        c.shadowCascadeMask = 99
        return c.shadowCascadeMask
    )");
    ASSERT_TRUE(clamped.valid());
    EXPECT_EQ(clamped.get<u32>(), 15u);
    EXPECT_EQ(e.GetComponent<CrowdAnimationComponent>().m_ShadowCascadeMask, 15u);
    EXPECT_FLOAT_EQ(batch.Instances[0].Custom, 0.25f);
    EXPECT_EQ(batch.Instances[0].GetCrowdClipIndex(), 2);
    EXPECT_EQ(batch.Instances[0].StableID, 17u);
    EXPECT_EQ(batch.Instances[1].GetCrowdClipIndex(), -1);
}

TEST_F(LuaSceneTest, GetName_ReturnsTagName)
{
    Entity e = scene->CreateEntityWithUUID(UUID(200), "Hero");
    lua["eid"] = static_cast<u64>(200);

    auto result = lua.script("return entity_utils.get_name(eid)");
    ASSERT_TRUE(result.valid());
    EXPECT_EQ(result.get<std::string>(), "Hero");
}

TEST_F(LuaSceneTest, GetComponent_ReturnsProxy)
{
    Entity e = scene->CreateEntityWithUUID(UUID(300), "ProxyTest");
    e.GetComponent<TransformComponent>().Translation = { 5.0f, 6.0f, 7.0f };
    lua["eid"] = static_cast<u64>(300);

    // get_component returns a LuaComponentProxy; reading 'translation'
    // through it should give us the correct position.
    auto result = lua.script(R"(
        local tc = entity_utils.get_component(eid, "TransformComponent")
        local t = tc.translation
        return t.x, t.y, t.z
    )");
    EXPECT_FLOAT_EQ(result.get<f32>(0), 5.0f);
    EXPECT_FLOAT_EQ(result.get<f32>(1), 6.0f);
    EXPECT_FLOAT_EQ(result.get<f32>(2), 7.0f);
}

TEST_F(LuaSceneTest, ProxyWrite_UpdatesComponent)
{
    Entity e = scene->CreateEntityWithUUID(UUID(400), "WriteTest");
    lua["eid"] = static_cast<u64>(400);

    lua.script(R"(
        local tc = entity_utils.get_component(eid, "TransformComponent")
        tc.translation = vec3.new(100, 200, 300)
    )");

    auto const& tc = e.GetComponent<TransformComponent>();
    EXPECT_FLOAT_EQ(tc.Translation.x, 100.0f);
    EXPECT_FLOAT_EQ(tc.Translation.y, 200.0f);
    EXPECT_FLOAT_EQ(tc.Translation.z, 300.0f);
}

TEST_F(LuaSceneTest, ProxyRead_ReturnsCopy_NotReference)
{
    Entity e = scene->CreateEntityWithUUID(UUID(500), "CopyTest");
    e.GetComponent<TransformComponent>().Translation = { 1.0f, 2.0f, 3.0f };
    lua["eid"] = static_cast<u64>(500);

    // Modifying the returned vec3 should NOT change the component
    lua.script(R"(
        local tc = entity_utils.get_component(eid, "TransformComponent")
        local t = tc.translation
        t.x = 999.0
    )");

    auto const& tc = e.GetComponent<TransformComponent>();
    EXPECT_FLOAT_EQ(tc.Translation.x, 1.0f) << "Proxy __index must return copies, not references";
}

TEST_F(LuaSceneTest, ProxyRead_NestedUsertype_ReturnsReference)
{
    Entity e = scene->CreateEntityWithUUID(UUID(550), "CameraRefTest");
    e.AddComponent<CameraComponent>();
    e.GetComponent<CameraComponent>().Camera.SetPerspectiveVerticalFOV(1.0f);
    lua["eid"] = static_cast<u64>(550);

    // Modifying the returned SceneCamera SHOULD change the component (reference semantics)
    lua.script(R"(
        local cc = entity_utils.get_component(eid, "CameraComponent")
        local cam = cc.camera
        cam.perspectiveFOV = 1.2
    )");

    auto const& cc = e.GetComponent<CameraComponent>();
    EXPECT_FLOAT_EQ(cc.Camera.GetPerspectiveVerticalFOV(), 1.2f)
        << "Proxy __index must return references to nested usertypes so mutations propagate";
}

TEST_F(LuaSceneTest, ProxyRead_ColliderMaterial_ReturnsReference)
{
    Entity e = scene->CreateEntityWithUUID(UUID(555), "MaterialRefTest");
    e.AddComponent<BoxCollider3DComponent>();
    e.GetComponent<BoxCollider3DComponent>().m_Material.SetStaticFriction(0.5f);
    lua["eid"] = static_cast<u64>(555);

    // Modifying the returned ColliderMaterial SHOULD change the component (reference semantics)
    lua.script(R"(
        local bc = entity_utils.get_component(eid, "BoxCollider3DComponent")
        local m = bc.material
        m.staticFriction = 0.9
    )");

    auto const& bc = e.GetComponent<BoxCollider3DComponent>();
    EXPECT_FLOAT_EQ(bc.m_Material.GetStaticFriction(), 0.9f)
        << "Proxy __index must return references to ColliderMaterial so mutations propagate";
}

TEST_F(LuaSceneTest, HasComponent_ReturnsTrueForExisting)
{
    Entity e = scene->CreateEntityWithUUID(UUID(600), "HasTest");
    lua["eid"] = static_cast<u64>(600);

    auto result = lua.script("return entity_utils.has_component(eid, 'TransformComponent')");
    EXPECT_TRUE(result.get<bool>());

    auto result2 = lua.script("return entity_utils.has_component(eid, 'Rigidbody3DComponent')");
    EXPECT_FALSE(result2.get<bool>());
}

TEST_F(LuaSceneTest, ProxyRead_ParticleSystem_ReturnsReference)
{
    Entity e = scene->CreateEntityWithUUID(UUID(560), "ParticleRefTest");
    e.AddComponent<ParticleSystemComponent>();
    e.GetComponent<ParticleSystemComponent>().System.Duration = 5.0f;
    lua["eid"] = static_cast<u64>(560);

    // Modifying the returned ParticleSystem SHOULD change the component (reference semantics)
    lua.script(R"(
        local ps = entity_utils.get_component(eid, "ParticleSystemComponent")
        local sys = ps.system
        sys.duration = 99.0
    )");

    auto const& ps = e.GetComponent<ParticleSystemComponent>();
    EXPECT_FLOAT_EQ(ps.System.Duration, 99.0f)
        << "Proxy __index must return references to ParticleSystem so mutations propagate";
}

TEST_F(LuaSceneTest, SetTranslation_RejectsNonFinite)
{
    Entity e = scene->CreateEntityWithUUID(UUID(700), "FiniteTest");
    e.GetComponent<TransformComponent>().Translation = { 1.0f, 2.0f, 3.0f };
    lua["eid"] = static_cast<u64>(700);

    lua.script("entity_utils.set_translation(eid, vec3.new(1.0/0.0, 0, 0))");

    auto const& tc = e.GetComponent<TransformComponent>();
    EXPECT_FLOAT_EQ(tc.Translation.x, 1.0f) << "Non-finite translation should be rejected";
}

TEST_F(LuaSceneTest, Proxy_MethodCallReResolvesComponent)
{
    Entity e = scene->CreateEntityWithUUID(UUID(710), "MethodProxyTest");
    e.AddComponent<LightProbeVolumeComponent>();
    lua["eid"] = static_cast<u64>(710);

    // Invoke a method through the proxy; the wrapper must re-resolve
    // the component on each call rather than using a stale pointer.
    auto result = lua.script(R"(
        local lpv = entity_utils.get_component(eid, "LightProbeVolumeComponent")
        return lpv:getTotalProbeCount()
    )");
    ASSERT_TRUE(result.valid());
    EXPECT_GE(result.get<i32>(), 0);
}

TEST_F(LuaSceneTest, Proxy_SafelyDegradeAfterEntityDestruction)
{
    Entity e = scene->CreateEntityWithUUID(UUID(720), "DestroyProxyTest");
    e.AddComponent<PointLightComponent>();
    lua["eid"] = static_cast<u64>(720);

    // Obtain proxy while entity is alive
    lua.script(R"(
        proxy = entity_utils.get_component(eid, "PointLightComponent")
    )");

    // Destroy the entity
    scene->DestroyEntity(e);

    // Reading through the stale proxy must return nil, not crash
    auto result = lua.script(R"(
        local v = proxy.intensity
        return v
    )");
    ASSERT_TRUE(result.valid());
    EXPECT_TRUE(result.get<sol::object>().is<sol::nil_t>())
        << "Proxy must return nil after entity destruction";
}

TEST_F(LuaBindingTest, MaterialComponent_ShaderGraphHandleRoundTrip)
{
    MaterialComponent mc;
    lua["mc"] = &mc;

    // Without an active project/AssetManager, non-zero handles are rejected by
    // the production setter (asset validation). Verify the clear path (handle=0)
    // and read-back work correctly.
    mc.m_ShaderGraphHandle = 99;
    lua.script("mc.shaderGraphHandle = 0");
    EXPECT_EQ(static_cast<u64>(mc.m_ShaderGraphHandle), 0u);

    auto result = lua.script("return mc.shaderGraphHandle");
    EXPECT_EQ(result.get<u64>(), 0u);
}

// =============================================================================
// QuestJournalComponent
// =============================================================================

TEST_F(LuaBindingTest, QuestJournalComponent_ItemCountRoundTrip)
{
    QuestJournalComponent qj;
    lua["qj"] = &qj;

    lua.script("qj:SetItemCount('sword', 5)");
    EXPECT_EQ(qj.Journal.GetItemCount("sword"), 5);

    auto result = lua.script("return qj:GetItemCount('sword')");
    EXPECT_EQ(result.get<i32>(), 5);
}

TEST_F(LuaBindingTest, QuestJournalComponent_StatRoundTrip)
{
    QuestJournalComponent qj;
    lua["qj"] = &qj;

    lua.script("qj:SetStat('kills', 10)");
    EXPECT_EQ(qj.Journal.GetStat("kills"), 10);

    auto result = lua.script("return qj:GetStat('kills')");
    EXPECT_EQ(result.get<i32>(), 10);
}

TEST_F(LuaBindingTest, QuestJournalComponent_PlayerClassRoundTrip)
{
    QuestJournalComponent qj;
    lua["qj"] = &qj;

    lua.script("qj:SetPlayerClass('Warrior')");
    EXPECT_EQ(qj.Journal.GetPlayerClass(), "Warrior");

    auto result = lua.script("return qj:GetPlayerClass()");
    EXPECT_EQ(result.get<std::string>(), "Warrior");
}

TEST_F(LuaBindingTest, QuestJournalComponent_PlayerFactionRoundTrip)
{
    QuestJournalComponent qj;
    lua["qj"] = &qj;

    lua.script("qj:SetPlayerFaction('Alliance')");
    EXPECT_EQ(qj.Journal.GetPlayerFaction(), "Alliance");

    auto result = lua.script("return qj:GetPlayerFaction()");
    EXPECT_EQ(result.get<std::string>(), "Alliance");
}

TEST_F(LuaBindingTest, QuestJournalComponent_TagRoundTrip)
{
    QuestJournalComponent qj;
    lua["qj"] = &qj;

    auto r1 = lua.script("return qj:HasTag('visited_town')");
    EXPECT_FALSE(r1.get<bool>());

    lua.script("qj:AddTag('visited_town')");
    auto r2 = lua.script("return qj:HasTag('visited_town')");
    EXPECT_TRUE(r2.get<bool>());
}

TEST_F(LuaBindingTest, QuestJournalComponent_PlayerLevelRoundTrip)
{
    QuestJournalComponent qj;
    lua["qj"] = &qj;

    lua.script("qj:SetPlayerLevel(15)");
    EXPECT_EQ(qj.Journal.GetPlayerLevel(), 15);

    auto result = lua.script("return qj:GetPlayerLevel()");
    EXPECT_EQ(result.get<i32>(), 15);
}

TEST_F(LuaBindingTest, QuestJournalComponent_ReputationRoundTrip)
{
    QuestJournalComponent qj;
    lua["qj"] = &qj;

    lua.script("qj:SetReputation('Stormwind', 500)");
    EXPECT_EQ(qj.Journal.GetReputation("Stormwind"), 500);

    auto result = lua.script("return qj:GetReputation('Stormwind')");
    EXPECT_EQ(result.get<i32>(), 500);
}

// =============================================================================
// ProgressionComponent (issue #635)
// =============================================================================
// Sceneless round-trips against the production usertype: with no scene
// context, mutations fall back to the raw component (GrantExperience ->
// AddPendingXP) or a safe default (SpendAttributePoint -> false, Respec ->
// 0, GetMaxLevel -> kDefaultMaxLevel), so every binding stays exercisable
// without engine services.

TEST_F(LuaBindingTest, ProgressionComponent_GrantExperienceFeedsPendingXP)
{
    ProgressionComponent pc;
    lua["pc"] = &pc;

    lua.script("pc:GrantExperience(250)");
    EXPECT_EQ(pc.PendingXP, 250) << "sceneless GrantExperience must fall back to AddPendingXP";

    auto result = lua.script("return pc:GetPendingXP()");
    EXPECT_EQ(result.get<i32>(), 250);

    // AddPendingXP ignores non-positive amounts.
    lua.script("pc:GrantExperience(0)");
    lua.script("pc:GrantExperience(-50)");
    EXPECT_EQ(pc.PendingXP, 250) << "zero/negative grants must be no-ops";
}

TEST_F(LuaBindingTest, ProgressionComponent_LevelAndXPReads)
{
    ProgressionComponent pc;
    pc.Level = 3;
    pc.CurrentXP = 42;
    pc.AttributePoints = 7;
    pc.SkillPoints = 2;
    lua["pc"] = &pc;

    EXPECT_EQ(lua.script("return pc:GetLevel()").get<i32>(), 3);
    EXPECT_EQ(lua.script("return pc:GetXP()").get<i32>(), 42);
    EXPECT_EQ(lua.script("return pc:GetAttributePoints()").get<i32>(), 7);
    EXPECT_EQ(lua.script("return pc:GetSkillPoints()").get<i32>(), 2);
}

TEST_F(LuaBindingTest, ProgressionComponent_XPToNextLevelUsesDefaultCurveSceneless)
{
    ProgressionComponent pc;
    pc.CurrentXP = 30;
    lua["pc"] = &pc;

    // Sceneless fallback: DefaultXPForLevelUp(1) - CurrentXP = 100 - 30 = 70.
    EXPECT_EQ(lua.script("return pc:GetXPToNextLevel()").get<i32>(), 70)
        << "sceneless GetXPToNextLevel must use the engine-default 100*L curve";
    EXPECT_EQ(lua.script("return pc:GetMaxLevel()").get<i32>(), ExperienceCurve::kDefaultMaxLevel)
        << "sceneless GetMaxLevel must report the engine-default cap (99)";
}

TEST_F(LuaBindingTest, ProgressionComponent_MutatorsFailSafeWithoutScene)
{
    ProgressionComponent pc;
    pc.AttributePoints = 10;
    pc.SkillPoints = 5;
    lua["pc"] = &pc;

    EXPECT_FALSE(lua.script("return pc:SpendAttributePoint('Strength', 2)").get<bool>())
        << "sceneless SpendAttributePoint must return false";
    EXPECT_FALSE(lua.script("return pc:RefundAttributePoint('Strength', 1)").get<bool>())
        << "sceneless RefundAttributePoint must return false";
    EXPECT_EQ(lua.script("return pc:Respec()").get<i32>(), 0) << "sceneless Respec must return 0";
    EXPECT_FALSE(lua.script("return pc:UnlockSkillNode('toughness')").get<bool>())
        << "sceneless UnlockSkillNode must return false";
    EXPECT_FALSE(lua.script("return pc:RefundSkillNode('toughness')").get<bool>())
        << "sceneless RefundSkillNode must return false";
    EXPECT_EQ(lua.script("return pc:RespecSkills()").get<i32>(), 0)
        << "sceneless RespecSkills must return 0";
    EXPECT_FALSE(lua.script("return pc:CanUnlockSkillNode('toughness')").get<bool>())
        << "sceneless CanUnlockSkillNode must return false";
    EXPECT_FALSE(lua.script("return pc:InitializeFromClass('warrior')").get<bool>())
        << "sceneless InitializeFromClass must return false";

    // Failed mutators must leave the component untouched.
    EXPECT_EQ(pc.AttributePoints, 10);
    EXPECT_EQ(pc.SkillPoints, 5);
    EXPECT_TRUE(pc.UnlockedNodes.empty());
    EXPECT_TRUE(pc.AllocatedPoints.empty());
}

TEST_F(LuaBindingTest, ProgressionComponent_IsNodeUnlockedReadsTheSet)
{
    ProgressionComponent pc;
    lua["pc"] = &pc;

    EXPECT_FALSE(lua.script("return pc:IsNodeUnlocked('toughness')").get<bool>());
    pc.UnlockedNodes.insert("toughness");
    EXPECT_TRUE(lua.script("return pc:IsNodeUnlocked('toughness')").get<bool>())
        << "IsNodeUnlocked must read the component's UnlockedNodes set";
}

TEST_F(LuaBindingTest, ProgressionComponent_FieldRoundTrips)
{
    ProgressionComponent pc;
    lua["pc"] = &pc;

    lua.script("pc.xpBounty = 250");
    EXPECT_EQ(pc.XPBounty, 250) << "xpBounty field write must land on the component";
    EXPECT_EQ(lua.script("return pc.xpBounty").get<i32>(), 250);

    lua.script("pc.healOnLevelUp = false");
    EXPECT_FALSE(pc.HealOnLevelUp) << "healOnLevelUp field write must land on the component";
    EXPECT_FALSE(lua.script("return pc.healOnLevelUp").get<bool>());
}

TEST_F(LuaBindingTest, ProgressionComponent_GetClassIDReadsTheField)
{
    ProgressionComponent pc;
    lua["pc"] = &pc;

    EXPECT_EQ(lua.script("return pc:GetClassID()").get<std::string>(), "")
        << "GetClassID must be empty on a class-less component";
    pc.ClassID = "mage";
    EXPECT_EQ(lua.script("return pc:GetClassID()").get<std::string>(), "mage");
}

// =============================================================================
// Log table
// =============================================================================

TEST_F(LuaBindingTest, LogTable_FunctionsExist)
{
    // Verify the Log table exists and all four entries are callable
    auto r1 = lua.script("return type(Log)");
    EXPECT_EQ(r1.get<std::string>(), "table");

    // sol2 wraps C++ lambdas as userdata, so check they're non-nil and callable
    EXPECT_NO_THROW(lua.script("assert(Log.Trace ~= nil)"));
    EXPECT_NO_THROW(lua.script("assert(Log.Info ~= nil)"));
    EXPECT_NO_THROW(lua.script("assert(Log.Warn ~= nil)"));
    EXPECT_NO_THROW(lua.script("assert(Log.Error ~= nil)"));
}

TEST_F(LuaBindingTest, LogTable_CallsDoNotThrow)
{
    // Verify calling each log function doesn't throw
    EXPECT_NO_THROW(lua.script("Log.Trace('test trace')"));
    EXPECT_NO_THROW(lua.script("Log.Info('test info')"));
    EXPECT_NO_THROW(lua.script("Log.Warn('test warn')"));
    EXPECT_NO_THROW(lua.script("Log.Error('test error')"));
}

// =============================================================================
// KeyCode constants
// =============================================================================

TEST_F(LuaBindingTest, KeyCode_TableExists)
{
    auto r = lua.script("return type(KeyCode)");
    EXPECT_EQ(r.get<std::string>(), "table");
}

TEST_F(LuaBindingTest, KeyCode_LetterValues)
{
    auto rA = lua.script("return KeyCode.A");
    EXPECT_EQ(rA.get<u16>(), 65);
    auto rW = lua.script("return KeyCode.W");
    EXPECT_EQ(rW.get<u16>(), 87);
    auto rS = lua.script("return KeyCode.S");
    EXPECT_EQ(rS.get<u16>(), 83);
    auto rD = lua.script("return KeyCode.D");
    EXPECT_EQ(rD.get<u16>(), 68);
}

TEST_F(LuaBindingTest, KeyCode_FunctionKeyValues)
{
    auto rEsc = lua.script("return KeyCode.Escape");
    EXPECT_EQ(rEsc.get<u16>(), 256);
    auto rEnter = lua.script("return KeyCode.Enter");
    EXPECT_EQ(rEnter.get<u16>(), 257);
    auto rTab = lua.script("return KeyCode.Tab");
    EXPECT_EQ(rTab.get<u16>(), 258);
    auto rF1 = lua.script("return KeyCode.F1");
    EXPECT_EQ(rF1.get<u16>(), 290);
}

TEST_F(LuaBindingTest, KeyCode_ArrowKeys)
{
    auto rUp = lua.script("return KeyCode.Up");
    EXPECT_EQ(rUp.get<u16>(), 265);
    auto rDown = lua.script("return KeyCode.Down");
    EXPECT_EQ(rDown.get<u16>(), 264);
    auto rLeft = lua.script("return KeyCode.Left");
    EXPECT_EQ(rLeft.get<u16>(), 263);
    auto rRight = lua.script("return KeyCode.Right");
    EXPECT_EQ(rRight.get<u16>(), 262);
}

TEST_F(LuaBindingTest, KeyCode_ModifierKeys)
{
    auto rShift = lua.script("return KeyCode.LeftShift");
    EXPECT_EQ(rShift.get<u16>(), 340);
    auto rCtrl = lua.script("return KeyCode.LeftControl");
    EXPECT_EQ(rCtrl.get<u16>(), 341);
}

// =============================================================================
// MouseButton constants
// =============================================================================

TEST_F(LuaBindingTest, MouseButton_TableExists)
{
    auto r = lua.script("return type(MouseButton)");
    EXPECT_EQ(r.get<std::string>(), "table");
}

TEST_F(LuaBindingTest, MouseButton_Values)
{
    // New canonical names (from X-MACRO)
    auto rBtnLeft = lua.script("return MouseButton.ButtonLeft");
    EXPECT_EQ(rBtnLeft.get<u16>(), 0);
    auto rBtnRight = lua.script("return MouseButton.ButtonRight");
    EXPECT_EQ(rBtnRight.get<u16>(), 1);
    auto rBtnMiddle = lua.script("return MouseButton.ButtonMiddle");
    EXPECT_EQ(rBtnMiddle.get<u16>(), 2);
}

// =============================================================================
// Global table smoke tests (entity_utils, Application, Scene, Damage)
// =============================================================================

TEST_F(LuaBindingTest, EntityUtils_TableExists)
{
    auto r = lua.script("return type(entity_utils)");
    EXPECT_EQ(r.get<std::string>(), "table");
}

TEST_F(LuaBindingTest, EntityUtils_HasExpectedFunctions)
{
    auto r = lua.script(R"(
        return type(entity_utils.get_component),
               type(entity_utils.has_component),
               type(entity_utils.find_by_name),
               type(entity_utils.get_translation),
               type(entity_utils.set_translation),
               type(entity_utils.get_name)
    )");
    EXPECT_EQ(r.get<std::string>(0), "function");
    EXPECT_EQ(r.get<std::string>(1), "function");
    EXPECT_EQ(r.get<std::string>(2), "function");
    EXPECT_EQ(r.get<std::string>(3), "function");
    EXPECT_EQ(r.get<std::string>(4), "function");
    EXPECT_EQ(r.get<std::string>(5), "function");
}

TEST_F(LuaBindingTest, Application_TableExists)
{
    auto r = lua.script("return type(Application)");
    EXPECT_EQ(r.get<std::string>(), "table");
}

TEST_F(LuaBindingTest, Application_HasExpectedFunctions)
{
    auto r = lua.script(R"(
        return type(Application.GetTimeScale),
               type(Application.SetTimeScale),
               type(Application.QuitGame)
    )");
    EXPECT_EQ(r.get<std::string>(0), "function");
    EXPECT_EQ(r.get<std::string>(1), "function");
    EXPECT_EQ(r.get<std::string>(2), "function");
}

TEST_F(LuaBindingTest, Scene_TableExists)
{
    auto r = lua.script("return type(Scene)");
    EXPECT_EQ(r.get<std::string>(), "table");
}

TEST_F(LuaBindingTest, Damage_TableExists)
{
    auto r = lua.script("return type(Damage)");
    EXPECT_EQ(r.get<std::string>(), "table");
}

TEST_F(LuaBindingTest, Damage_HasExpectedFunctions)
{
    auto r = lua.script(R"(
        return type(Damage.TryActivateAbilityOnTarget),
               type(Damage.TryActivateAbility)
    )");
    EXPECT_EQ(r.get<std::string>(0), "function");
    EXPECT_EQ(r.get<std::string>(1), "function");
}

// =============================================================================
// Runtime spawning bindings (issue #643)
// =============================================================================
// The Lua half of the C#/Lua parity surface. These exercise the bindings
// against a real Scene, but stop at the command QUEUE — the drain runs inside
// Scene::UpdateScripts, which needs a full tick. The end-to-end behaviour
// (deferred-then-applied, OnCreate firing, hierarchy destroy, executor parity)
// is pinned by Functional/Scripting/LuaSpawnsAndDestroysEntitiesTest.cpp.

TEST_F(LuaBindingTest, Scene_HasSpawningFunctions)
{
    auto r = lua.script(R"(
        return type(Scene.CreateEntity),
               type(Scene.Instantiate),
               type(Scene.DestroyEntity),
               type(Scene.FindPrefabByPath)
    )");
    EXPECT_EQ(r.get<std::string>(0), "function");
    EXPECT_EQ(r.get<std::string>(1), "function");
    EXPECT_EQ(r.get<std::string>(2), "function");
    EXPECT_EQ(r.get<std::string>(3), "function");
}

TEST_F(LuaBindingTest, EntityUtils_HasDestroy)
{
    auto r = lua.script("return type(entity_utils.destroy)");
    EXPECT_EQ(r.get<std::string>(), "function");
}

TEST_F(LuaSceneTest, CreateEntity_QueuesAndReturnsAStableUUID)
{
    auto r = lua.script("return Scene.CreateEntity('Spawned', vec3.new(1, 2, 3))");
    ASSERT_TRUE(r.valid());

    const u64 id = r.get<u64>();
    EXPECT_NE(id, 0ULL) << "Scene.CreateEntity returned a null handle.";
    EXPECT_EQ(scene->GetPendingEntityCommandCount(), 1u)
        << "the spawn was not queued — an inline create would corrupt a live script iteration.";

    // Deferred: nothing in the registry yet, but the handle already reads live
    // so a script can hold on to it.
    EXPECT_FALSE(scene->TryGetEntityWithUUID(UUID(id)).has_value());
    EXPECT_TRUE(scene->IsEntitySpawnPending(UUID(id)));
    EXPECT_TRUE(scene->IsEntityLiveForScripts(UUID(id)));

    // Applying the queue materialises exactly that UUID, with the transform
    // that was part of the request.
    scene->FlushPendingEntityCommands();
    EXPECT_EQ(scene->GetPendingEntityCommandCount(), 0u);

    auto spawned = scene->TryGetEntityWithUUID(UUID(id));
    ASSERT_TRUE(spawned.has_value())
        << "the queued spawn did not produce the UUID that was handed to the script.";
    EXPECT_EQ(spawned->GetComponent<TagComponent>().Tag, "Spawned");
    const auto& t = spawned->GetComponent<TransformComponent>().Translation;
    EXPECT_FLOAT_EQ(t.x, 1.0f);
    EXPECT_FLOAT_EQ(t.y, 2.0f);
    EXPECT_FLOAT_EQ(t.z, 3.0f);
}

TEST_F(LuaSceneTest, CreateEntity_PositionArgumentIsOptional)
{
    auto r = lua.script("return Scene.CreateEntity('AtOrigin')");
    ASSERT_TRUE(r.valid());
    scene->FlushPendingEntityCommands();

    auto spawned = scene->TryGetEntityWithUUID(UUID(r.get<u64>()));
    ASSERT_TRUE(spawned.has_value());
    const auto& t = spawned->GetComponent<TransformComponent>().Translation;
    EXPECT_FLOAT_EQ(t.x, 0.0f);
    EXPECT_FLOAT_EQ(t.y, 0.0f);
    EXPECT_FLOAT_EQ(t.z, 0.0f);
}

TEST_F(LuaSceneTest, CreateEntity_RejectsNonFiniteSpawnPosition)
{
    // A NaN/Inf spawn position would poison physics and culling several systems
    // later, where the offending script is no longer attributable. It must be
    // rejected at the request site, not carried into the scene.
    auto r = lua.script("return Scene.CreateEntity('Broken', vec3.new(0.0/0.0, 1.0/0.0, 0))");
    ASSERT_TRUE(r.valid());
    scene->FlushPendingEntityCommands();

    auto spawned = scene->TryGetEntityWithUUID(UUID(r.get<u64>()));
    ASSERT_TRUE(spawned.has_value()) << "the entity should still spawn, just at a sane position.";
    const auto& t = spawned->GetComponent<TransformComponent>().Translation;
    EXPECT_TRUE(std::isfinite(t.x) && std::isfinite(t.y) && std::isfinite(t.z))
        << "a non-finite spawn position reached the scene.";
}

TEST_F(LuaSceneTest, DestroyEntity_IsDeferredAndIdempotent)
{
    Entity target = scene->CreateEntityWithUUID(UUID(4242), "Target");
    (void)target;
    lua["eid"] = static_cast<u64>(4242);

    lua.script("Scene.DestroyEntity(eid)");
    EXPECT_TRUE(scene->TryGetEntityWithUUID(UUID(4242)).has_value())
        << "the destroy was applied inline — a script destroying an entity mid-iteration is exactly "
           "the use-after-free the queue exists to prevent.";
    EXPECT_TRUE(scene->IsEntityDestroyPending(UUID(4242)));
    EXPECT_FALSE(scene->IsEntityLiveForScripts(UUID(4242)))
        << "the script should see its own destroy request reflected immediately.";

    // A second request must not queue a second command.
    lua.script("Scene.DestroyEntity(eid)");
    EXPECT_EQ(scene->GetPendingEntityCommandCount(), 1u)
        << "a repeated destroy queued a duplicate command.";

    scene->FlushPendingEntityCommands();
    EXPECT_FALSE(scene->TryGetEntityWithUUID(UUID(4242)).has_value());
    EXPECT_FALSE(scene->IsEntityDestroyPending(UUID(4242)));

    // And once more after the fact — a destroy of an already-gone entity is a
    // no-op, not a crash.
    lua.script("Scene.DestroyEntity(eid)");
    scene->FlushPendingEntityCommands();
    EXPECT_EQ(scene->GetPendingEntityCommandCount(), 0u);
}

TEST_F(LuaSceneTest, EntityUtils_DestroyMirrorsSceneDestroyEntity)
{
    Entity target = scene->CreateEntityWithUUID(UUID(4343), "Mirror");
    (void)target;
    lua["eid"] = static_cast<u64>(4343);

    lua.script("entity_utils.destroy(eid)");
    EXPECT_TRUE(scene->IsEntityDestroyPending(UUID(4343)))
        << "entity_utils.destroy did not route through the same deferred queue as "
           "Scene.DestroyEntity — the two script-facing spellings must not diverge.";

    scene->FlushPendingEntityCommands();
    EXPECT_FALSE(scene->TryGetEntityWithUUID(UUID(4343)).has_value());
}

TEST_F(LuaSceneTest, EntityUtils_IsValidAcceptsARawEntityID)
{
    Entity target = scene->CreateEntityWithUUID(UUID(4444), "Live");
    (void)target;
    lua["eid"] = static_cast<u64>(4444);

    auto alive = lua.script("return entity_utils.is_valid(eid)");
    ASSERT_TRUE(alive.valid());
    EXPECT_TRUE(alive.get<bool>());

    auto missing = lua.script("return entity_utils.is_valid(999999)");
    ASSERT_TRUE(missing.valid());
    EXPECT_FALSE(missing.get<bool>());
}

TEST_F(LuaSceneTest, Instantiate_WithAnInvalidPrefabHandleQueuesNothing)
{
    // A null handle can't produce an entity, so there is nothing to hand back
    // and nothing to queue — the script gets 0 rather than a handle that will
    // never resolve.
    auto r = lua.script("return Scene.Instantiate(0, vec3.new(0, 0, 0))");
    ASSERT_TRUE(r.valid());
    EXPECT_EQ(r.get<u64>(), 0ULL);
    EXPECT_EQ(scene->GetPendingEntityCommandCount(), 0u);
}

// Network.startServer(port) keeps its one-argument form and listens on 127.0.0.1
// (issue #2007); a second argument of true opts into every interface. The true
// form is not run: binding every interface raises the Windows Firewall prompt on
// a new test binary, which is what the default exists to avoid.
TEST_F(LuaBindingTest, NetworkStartServerBindsLoopbackByDefault)
{
    ASSERT_TRUE(NetworkManager::Init());
    struct ShutdownGuard
    {
        ~ShutdownGuard()
        {
            NetworkManager::Shutdown();
        }
    } shutdown;

    // Above the networking suites' ranges (27100+, 27200+) and the lobby's 27099.
    bool started = false;
    u16 port = 27300;
    for (; port < 27364 && !started; ++port)
    {
        auto r = lua.script("return Network.startServer(" + std::to_string(port) + ")");
        ASSERT_TRUE(r.valid());
        started = r.get<bool>();
    }
    ASSERT_TRUE(started);

    auto const* server = NetworkManager::GetServer();
    ASSERT_NE(server, nullptr);
    EXPECT_EQ(server->GetBindScope(), ENetworkBindScope::Loopback);
    const auto bound = server->GetListenAddress();
    ASSERT_TRUE(bound.has_value());
    EXPECT_EQ(bound->GetIPv4(), 0x7F000001u);
    NetworkManager::StopServer();

    // A non-boolean second argument is refused, not read as loopback.
    auto refused = lua.script("return Network.startServer(" + std::to_string(bound->m_port) + ", 1)");
    ASSERT_TRUE(refused.valid());
    EXPECT_FALSE(refused.get<bool>());
    EXPECT_FALSE(NetworkManager::IsServer());

    // An explicit false is the same loopback server. Not on the port just stopped:
    // the stopped listen socket may not be released yet (EADDRINUSE on a CI runner),
    // so it scans for a free port like the first start.
    bool again = false;
    for (u16 next = 27300; next < 27364 && !again; ++next)
    {
        if (next == bound->m_port)
            continue;
        auto r = lua.script("return Network.startServer(" + std::to_string(next) + ", false)");
        ASSERT_TRUE(r.valid());
        again = r.get<bool>();
    }
    ASSERT_TRUE(again);
    EXPECT_EQ(NetworkManager::GetServer()->GetBindScope(), ENetworkBindScope::Loopback);
}
