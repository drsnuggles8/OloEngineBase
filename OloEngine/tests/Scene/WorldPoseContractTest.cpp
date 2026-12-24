// OLO_TEST_LAYER: unit
// =============================================================================
// WorldPoseContractTest.cpp — a parent-local pose cannot reach a world-space
// placement consumer, and the composed world pose follows a written policy
// (issue #1797).
//
// THE BUG CLASS. #1714 and #1707: a world-space consumer was handed the
// authored TransformComponent value, which is parent-local, so a parented
// body, emitter or light was placed relative to the world origin instead of
// its parent. Both poses were a glm::vec3/glm::quat, so nothing stopped it.
// JoltBody::CreateBodySettings took TransformComponent::Translation until
// #1771, and after #1771 it still accepted any vec3.
//
// WHAT THIS PINS.
//   1. The type contract (compile time). WorldPose is not an aggregate, does
//      not convert from LocalPose or a matrix, and Scene::SetPhysicsWorldPose
//      no longer accepts a raw vec3/quat. JoltBody::CreateBodySettings takes
//      the same type; it is private, so its guard is these traits plus (3).
//   2. Twins. A parented entity and a root twin authored at the equivalent
//      world pose answer the same ComputeWorldTRS for identity, translated,
//      rotated and nonuniform-scaled parents.
//   3. The one public way to make a WorldPose, FromSimulation, is called only
//      from the two solver readback sites. A new caller fails this test and
//      has to justify itself here.
//   4. The written policy for what TRS cannot express: a sheared composed
//      basis, a parent that collapses one or all axes, and an entity read
//      before the first propagation pass.
//   5. One mirror convention (issue #1831): a mirrored root takes the split,
//      so it and its mirrored parented twin report one decomposition, the
//      drawn axes come from Direction(), and saved scenes keep their signs.
//
// Headless, no GL, no physics world.
// =============================================================================

#include "OloEnginePCH.h"

#include <gtest/gtest.h>

#include "OloEngine/Math/Math.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Pose.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "TestPaths.h"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>

namespace OloEngine::Tests
{
    namespace
    {
        namespace fs = std::filesystem;

        // -------------------------------------------------------------------
        // 1. The type contract.
        // -------------------------------------------------------------------
        template<typename Pose>
        concept WritesBackAsWorldPose = requires(Scene& scene, entt::entity entity, const Pose& pose, const JoltScene& physics) {
            scene.SetPhysicsWorldPose(entity, pose, physics);
        };

        template<typename Position, typename Rotation>
        concept WritesBackRawVectors = requires(Scene& scene, entt::entity entity, const Position& position, const Rotation& rotation,
                                                const JoltScene& physics) {
            scene.SetPhysicsWorldPose(entity, position, rotation, physics);
        };

        // The authored values a consumer might reach for by mistake.
        static_assert(!std::is_aggregate_v<WorldPose>,
                      "An aggregate WorldPose accepts WorldPose{ tc.Translation, ... } and "
                      "{ tc.Translation, ... } at any call site.");
        static_assert(!std::is_constructible_v<WorldPose, glm::vec3, glm::quat, glm::vec3>);
        static_assert(!std::is_constructible_v<WorldPose, glm::vec3, glm::quat>);
        static_assert(!std::is_constructible_v<WorldPose, glm::vec3>);
        static_assert(!std::is_constructible_v<WorldPose, glm::mat4>);
        static_assert(!std::is_constructible_v<WorldPose, LocalPose>);
        static_assert(!std::is_convertible_v<LocalPose, WorldPose>);
        static_assert(!std::is_default_constructible_v<WorldPose>);

        // The writeback boundary.
        static_assert(!WritesBackRawVectors<glm::vec3, glm::quat>, "SetPhysicsWorldPose must not accept a raw vec3/quat.");
        static_assert(!WritesBackAsWorldPose<LocalPose>, "SetPhysicsWorldPose must not accept a LocalPose.");
        static_assert(WritesBackAsWorldPose<WorldPose>, "Anchor: the concept itself must be satisfiable.");

        // A WorldPose stays an ordinary value once it exists.
        static_assert(std::is_trivially_copyable_v<WorldPose>);
        static_assert(sizeof(WorldPose) == sizeof(LocalPose), "No hidden state: same bytes as the old WorldTRS.");

        // -------------------------------------------------------------------
        // Helpers.
        // -------------------------------------------------------------------
        void ExpectVec3Near(const glm::vec3& actual, const glm::vec3& expected, f32 tolerance, const char* what)
        {
            EXPECT_NEAR(actual.x, expected.x, tolerance) << what;
            EXPECT_NEAR(actual.y, expected.y, tolerance) << what;
            EXPECT_NEAR(actual.z, expected.z, tolerance) << what;
        }

        void ExpectSameRotation(const glm::quat& actual, const glm::quat& expected, const char* what)
        {
            // q and -q are the same rotation.
            EXPECT_NEAR(std::abs(glm::dot(actual, expected)), 1.0f, 1.0e-5f) << what;
        }

        void Author(Entity entity, const glm::vec3& translation, const glm::quat& rotation, const glm::vec3& scale)
        {
            auto& tc = entity.GetComponent<TransformComponent>();
            tc.Translation = translation;
            tc.SetRotation(rotation);
            tc.Scale = scale;
        }

        // A parent and a child authored in its frame, plus a root twin
        // authored directly at the world pose the child should have.
        struct TwinCase
        {
            const char* Name;
            glm::vec3 ParentTranslation;
            glm::quat ParentRotation;
            glm::vec3 ParentScale;
            glm::vec3 ChildTranslation;
            glm::quat ChildRotation;
            glm::vec3 ChildScale;
        };

        // The world pose the child should have, derived by hand rather than by
        // the code under test. Valid when the composed basis is still TRS: the
        // parent scale is uniform, or the child has no rotation of its own.
        struct ExpectedPose
        {
            glm::vec3 Position;
            glm::quat Rotation;
            glm::vec3 Scale;
        };

        [[nodiscard]] ExpectedPose ExpectedWorld(const TwinCase& c)
        {
            return { c.ParentTranslation + c.ParentRotation * (c.ParentScale * c.ChildTranslation),
                     c.ParentRotation * c.ChildRotation, c.ParentScale * c.ChildScale };
        }

        [[nodiscard]] std::string ReadFile(const fs::path& path)
        {
            std::ifstream f(path, std::ios::binary);
            std::ostringstream buffer;
            buffer << f.rdbuf();
            return buffer.str();
        }
    } // namespace

    // -----------------------------------------------------------------------
    // 2. Twins.
    // -----------------------------------------------------------------------
    TEST(WorldPoseContract, ParentedEntityMatchesItsRootTwinInEverySupportedCase)
    {
        const glm::quat yawPitch = glm::quat(glm::vec3(glm::radians(30.0f), glm::radians(90.0f), 0.0f));
        const glm::quat childTilt = glm::quat(glm::vec3(0.0f, 0.0f, glm::radians(20.0f)));
        const glm::quat identity(1.0f, 0.0f, 0.0f, 0.0f);

        const TwinCase cases[] = {
            { "identity parent", glm::vec3(0.0f), identity, glm::vec3(1.0f), { 1.5f, 2.0f, -0.5f }, childTilt, { 1.0f, 2.0f, 0.5f } },
            { "translated parent", { -12.0f, 6.0f, 9.0f }, identity, glm::vec3(1.0f), { 1.5f, 2.0f, -0.5f }, childTilt, glm::vec3(1.0f) },
            { "rotated parent", { -12.0f, 6.0f, 9.0f }, yawPitch, glm::vec3(1.0f), { 1.5f, 2.0f, -0.5f }, childTilt, { 1.0f, 2.0f, 0.5f } },
            { "nonuniform-scaled parent", { 4.0f, -1.0f, 2.0f }, yawPitch, { 2.0f, 0.5f, 3.0f }, { 1.5f, 2.0f, -0.5f }, identity, { 1.5f, 1.0f, 2.0f } },
        };

        for (const TwinCase& c : cases)
        {
            SCOPED_TRACE(c.Name);
            auto scene = Ref<Scene>::Create();
            Entity parent = scene->CreateEntity("Parent");
            Author(parent, c.ParentTranslation, c.ParentRotation, c.ParentScale);
            Entity child = scene->CreateEntity("Child");
            child.SetParent(parent);
            Author(child, c.ChildTranslation, c.ChildRotation, c.ChildScale);

            const ExpectedPose expected = ExpectedWorld(c);
            Entity twin = scene->CreateEntity("RootTwin");
            Author(twin, expected.Position, expected.Rotation, expected.Scale);
            scene->PropagateWorldTransforms();

            const WorldPose parented = scene->ComputeWorldTRS(child);
            const WorldPose root = scene->ComputeWorldTRS(twin);

            ExpectVec3Near(parented.Position, root.Position, 1.0e-4f, "position");
            ExpectSameRotation(parented.Rotation, root.Rotation, "rotation");
            ExpectVec3Near(parented.Scale, root.Scale, 1.0e-4f, "scale");

            // The propagated matrix agrees with the root twin's too.
            const glm::mat4 parentedMatrix = scene->GetWorldTransform(child);
            const glm::mat4 rootMatrix = scene->GetWorldTransform(twin);
            for (int column = 0; column < 4; ++column)
            {
                ExpectVec3Near(glm::vec3(parentedMatrix[column]), glm::vec3(rootMatrix[column]), 1.0e-4f, "world matrix column");
            }
        }
    }

    TEST(WorldPoseContract, UnmirroredRootPoseIsTheAuthoredValueBitForBit)
    {
        auto scene = Ref<Scene>::Create();
        Entity root = scene->CreateEntity("Root");
        Author(root, { 0.1f, -7.3f, 1.0e5f }, glm::normalize(glm::quat(0.3f, 0.1f, -0.7f, 0.2f)), { 1.5f, 2.0f, 0.25f });
        const auto& tc = root.GetComponent<TransformComponent>();

        const WorldPose pose = scene->ComputeWorldTRS(root);
        EXPECT_EQ(0, std::memcmp(&pose.Position, &tc.Translation, sizeof(glm::vec3)));
        const glm::quat authored = tc.GetRotation();
        EXPECT_EQ(0, std::memcmp(&pose.Rotation, &authored, sizeof(glm::quat)));
        EXPECT_EQ(0, std::memcmp(&pose.Scale, &tc.Scale, sizeof(glm::vec3)));
    }

    // -----------------------------------------------------------------------
    // 3. The escape hatch has exactly the callers it was made for.
    // -----------------------------------------------------------------------
    TEST(WorldPoseContract, OnlySolverReadbackVouchesForAWorldPose)
    {
        const fs::path repo = fs::path{ OLO_TEST_EDITOR_ROOT }.parent_path();
        // Counted per call, not per file: both allowed files are large and
        // read TransformComponent elsewhere, so a second call in either must
        // fail here too.
        const std::map<std::string, u32, std::less<>> allowed = {
            { "OloEngine/src/OloEngine/Physics3D/JoltScene.cpp", 1u }, // rigid body readback
            { "OloEngine/src/OloEngine/Scene/Scene.cpp", 1u },         // character controller readback
        };

        std::map<std::string, u32, std::less<>> callers;
        u32 scanned = 0;
        const fs::path roots[] = { repo / "OloEngine" / "src", repo / "OloEditor" / "src", repo / "OloRuntime" / "src",
                                   repo / "OloServer" / "src", repo / "OloEditor" / "KestrelProject" };
        for (const fs::path& root : roots)
        {
            std::error_code ec;
            for (fs::recursive_directory_iterator it(root, ec), end; it != end; it.increment(ec))
            {
                std::error_code entryEc;
                if (ec || !it->is_regular_file(entryEc) || entryEc)
                    continue;
                const std::string extension = it->path().extension().string();
                if (extension != ".cpp" && extension != ".h" && extension != ".hpp" && extension != ".inl")
                    continue;
                ++scanned;
                const std::string text = ReadFile(it->path());
                constexpr std::string_view kCall = "WorldPose::FromSimulation(";
                u32 count = 0;
                for (sizet at = text.find(kCall); at != std::string::npos; at = text.find(kCall, at + kCall.size()))
                    ++count;
                if (count > 0)
                    callers[fs::relative(it->path(), repo).generic_string()] = count;
            }
        }

        // Floor guard: a wrong root would scan nothing and pass vacuously.
        ASSERT_GT(scanned, 1000u) << "the source scan found almost nothing; is OLO_TEST_EDITOR_ROOT right?";
        EXPECT_EQ(callers, allowed)
            << "WorldPose::FromSimulation vouches that a pose is already in world space. A new caller must "
               "read from a world-space source (a solver body), never from a TransformComponent; add it to "
               "the allowed map here with the reason.";
    }

    // -----------------------------------------------------------------------
    // 4. The written policy for what TRS cannot express.
    // -----------------------------------------------------------------------
    TEST(WorldPoseContract, ShearedBasisKeepsExactPositionAndAnXPreservingRotation)
    {
        // A nonuniform parent with a rotated child shears the grandchild's frame.
        auto scene = Ref<Scene>::Create();
        Entity parent = scene->CreateEntity("Stretched");
        Author(parent, { 2.0f, 0.0f, -1.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), { 3.0f, 1.0f, 1.0f });
        Entity middle = scene->CreateEntity("Rotated");
        middle.SetParent(parent);
        Author(middle, glm::vec3(0.0f), glm::angleAxis(glm::radians(45.0f), glm::vec3(0.0f, 0.0f, 1.0f)), glm::vec3(1.0f));
        Entity leaf = scene->CreateEntity("Leaf");
        leaf.SetParent(middle);
        Author(leaf, { 1.0f, 0.5f, 0.25f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));

        const glm::mat4 world = scene->ComputeWorldTransform(leaf);
        const glm::vec3 x(world[0]);
        const glm::vec3 y(world[1]);
        ASSERT_GT(std::abs(glm::dot(glm::normalize(x), glm::normalize(y))), 0.1f) << "the fixture must actually shear";

        const WorldPose pose = scene->ComputeWorldTRS(leaf);
        ExpectVec3Near(pose.Position, glm::vec3(world[3]), 1.0e-5f, "position is exact under shear");
        ExpectVec3Near(pose.Rotation * glm::vec3(1.0f, 0.0f, 0.0f), glm::normalize(x), 1.0e-5f, "rotation keeps world X");
        ExpectVec3Near(pose.Rotation * glm::vec3(0.0f, 0.0f, 1.0f), glm::normalize(glm::cross(x, y)), 1.0e-5f,
                       "rotation Z is the basis normal");
        ExpectVec3Near(pose.Scale, { glm::length(x), glm::length(y), glm::length(glm::vec3(world[2])) }, 1.0e-5f,
                       "scale is the column lengths");

        // TRS cannot hold the shear, so rebuilding a matrix from the pose
        // loses it. A consumer that needs the exact frame uses the matrix.
        const glm::mat4 rebuilt = glm::translate(glm::mat4(1.0f), pose.Position) * glm::mat4_cast(pose.Rotation) *
                                  glm::scale(glm::mat4(1.0f), pose.Scale);
        EXPECT_GT(glm::length(glm::vec3(rebuilt[1]) - y), 0.1f) << "the lossy part of the policy";
    }

    TEST(WorldPoseContract, SingularParentsFollowTheCollapsedAxisPolicy)
    {
        const glm::quat yaw = glm::angleAxis(glm::radians(30.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        const glm::quat childRotation = glm::angleAxis(glm::radians(15.0f), glm::vec3(1.0f, 0.0f, 0.0f));

        {
            SCOPED_TRACE("one collapsed axis: the two surviving axes define the rotation");
            auto scene = Ref<Scene>::Create();
            Entity parent = scene->CreateEntity("Flattened");
            Author(parent, { 5.0f, 1.0f, -2.0f }, yaw, { 1.0f, 0.0f, 1.0f });
            Entity child = scene->CreateEntity("Child");
            child.SetParent(parent);
            Author(child, { 1.0f, 2.0f, 3.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));

            const WorldPose pose = scene->ComputeWorldTRS(child);
            ExpectVec3Near(pose.Position, glm::vec3(5.0f, 1.0f, -2.0f) + yaw * glm::vec3(1.0f, 0.0f, 3.0f), 1.0e-5f,
                           "the collapsed axis drops out of the position");
            ExpectSameRotation(pose.Rotation, yaw, "rotation from the surviving X and Z");
            EXPECT_FLOAT_EQ(pose.Scale.y, 0.0f);
            EXPECT_TRUE(scene->HasSingularParentFrame(child, /*planar=*/false));
        }
        {
            SCOPED_TRACE("every axis collapsed: the basis holds no rotation, so the chain's rotations compose");
            auto scene = Ref<Scene>::Create();
            Entity parent = scene->CreateEntity("Collapsed");
            Author(parent, { 5.0f, 1.0f, -2.0f }, yaw, glm::vec3(0.0f));
            Entity child = scene->CreateEntity("Child");
            child.SetParent(parent);
            Author(child, { 1.0f, 2.0f, 3.0f }, childRotation, glm::vec3(1.0f));

            const WorldPose pose = scene->ComputeWorldTRS(child);
            ExpectVec3Near(pose.Position, { 5.0f, 1.0f, -2.0f }, 1.0e-6f, "everything collapses onto the parent origin");
            // Not the authored local rotation alone: that is parent-relative,
            // the #1714 bug class this type exists to stop.
            ExpectSameRotation(pose.Rotation, yaw * childRotation, "parent rotation, then the local one");
            ExpectVec3Near(pose.Scale, glm::vec3(0.0f), 0.0f, "scale");

            // A world-space write cannot be expressed in a singular frame,
            // so it is refused and the authored local pose stays.
            const glm::vec3 before = child.GetComponent<TransformComponent>().Translation;
            EXPECT_FALSE(scene->TrySetWorldPosition(child, { 9.0f, 9.0f, 9.0f }));
            ExpectVec3Near(child.GetComponent<TransformComponent>().Translation, before, 0.0f, "local pose untouched");
        }
    }

    TEST(WorldPoseContract, NonFiniteParentGivesANonFinitePositionNotALocalOne)
    {
        // Placement consumers check Math::IsFinite and refuse such a pose
        // (JoltRefusesABodyUnderANonFiniteParent). Before #1797 the split
        // wrote the NaN position and then returned the local rotation.
        const glm::quat yaw = glm::angleAxis(glm::radians(30.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        auto scene = Ref<Scene>::Create();
        Entity parent = scene->CreateEntity("Broken");
        Author(parent, { 5.0f, 1.0f, -2.0f }, yaw, { std::numeric_limits<f32>::quiet_NaN(), 1.0f, 1.0f });
        Entity child = scene->CreateEntity("Child");
        child.SetParent(parent);
        Author(child, { 1.0f, 0.0f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));

        const WorldPose pose = scene->ComputeWorldTRS(child);
        EXPECT_FALSE(Math::IsFinite(pose.Position));
        ExpectSameRotation(pose.Rotation, yaw, "the chain's rotation is still finite and in world space");
    }

    TEST(WorldPoseContract, MirroredTwinsShareTheFrameAndTheDecomposition)
    {
        // Issue #1831: a composed matrix cannot say which axis was authored
        // negative, so the split puts the sign on Z. A mirrored root goes
        // through the same split, so it and its mirrored parented twin report
        // one decomposition, and a consumer that reads Rotation gets one answer.
        const glm::quat tilt = glm::normalize(glm::quat(glm::vec3(0.4f, -1.1f, 0.3f)));
        const glm::vec3 mirrors[] = {
            { -1.0f, 1.0f, 1.0f },
            { 1.0f, -2.0f, 1.0f },
            { 1.0f, 1.0f, -0.5f },
            { -1.0f, -1.0f, -1.0f },
            { -1.0f, -1.0f, 1.0f }, // two signs: a rotation, not a mirror
            { -1.0f, 0.0f, 1.0f },  // collapsed: with Y gone a mirror is a rotation
        };
        for (const glm::vec3& scale : mirrors)
        {
            SCOPED_TRACE(::testing::Message() << "scale (" << scale.x << ", " << scale.y << ", " << scale.z << ")");
            auto scene = Ref<Scene>::Create();
            Entity mirror = scene->CreateEntity("Mirror");
            Author(mirror, { 3.0f, 1.0f, -2.0f }, tilt, scale);
            Entity child = scene->CreateEntity("Child");
            child.SetParent(mirror);
            Entity twin = scene->CreateEntity("RootTwin");
            Author(twin, { 3.0f, 1.0f, -2.0f }, tilt, scale);
            scene->PropagateWorldTransforms();

            const WorldPose parented = scene->ComputeWorldTRS(child);
            const WorldPose root = scene->ComputeWorldTRS(twin);
            ExpectVec3Near(parented.Position, root.Position, 1.0e-5f, "position");
            ExpectSameRotation(parented.Rotation, root.Rotation, "rotation");
            ExpectVec3Near(parented.Scale, root.Scale, 1.0e-5f, "scale");
            EXPECT_GE(root.Scale.x, 0.0f) << "the split leaves only Z negative";
            EXPECT_GE(root.Scale.y, 0.0f) << "the split leaves only Z negative";
            const bool mirrored = scale.x * scale.y * scale.z < 0.0f; // a negative determinant
            EXPECT_EQ(std::signbit(root.Scale.z), mirrored) << "the sign sits on Z exactly when the frame mirrors";

            // The authored values did not change: only the derived split did.
            const auto& authored = twin.GetComponent<TransformComponent>();
            EXPECT_TRUE(Math::BitwiseEqual(authored.Scale, scale));

            // Both rebuild the drawn frame, and the drawn axes are what
            // Direction() answers. Oracle: the world matrix's own columns.
            const glm::mat4 world = scene->ComputeWorldTransform(twin);
            for (const WorldPose* pose : { &parented, &root })
            {
                const glm::mat3 rebuilt = glm::mat3_cast(pose->Rotation) * glm::mat3(glm::scale(glm::mat4(1.0f), pose->Scale));
                for (int column = 0; column < 3; ++column)
                    ExpectVec3Near(rebuilt[column], glm::vec3(world[column]), 1.0e-5f, "rebuilt frame");
                for (int axis = 0; axis < 3; ++axis)
                {
                    const glm::vec3 drawn(world[axis]);
                    if (glm::length(drawn) < 1.0e-6f)
                        continue; // a collapsed axis has no direction
                    glm::vec3 local(0.0f);
                    local[axis] = 1.0f;
                    ExpectVec3Near(pose->Direction(local), glm::normalize(drawn), 1.0e-5f, "Direction is the drawn axis");
                }
            }
            // A mirror is not a rotation: Rotation alone reverses the drawn Z.
            if (mirrored)
                ExpectVec3Near(root.Rotation * glm::vec3(0.0f, 0.0f, 1.0f), -glm::normalize(glm::vec3(world[2])), 1.0e-5f,
                               "Rotation * +Z is the drawn -Z");

            // The propagated read splits the same way.
            const WorldPose propagated = scene->GetWorldTRS(twin);
            ExpectSameRotation(propagated.Rotation, root.Rotation, "GetWorldTRS rotation");
            ExpectVec3Near(propagated.Scale, root.Scale, 1.0e-5f, "GetWorldTRS scale");
        }
    }

    TEST(WorldPoseContract, AMirroredRootSavesItsAuthoredSignsAndReloadsTheSameSplit)
    {
        // The split is derived, never stored: a scene file keeps the authored
        // signs, and the reloaded root reports the same WorldPose.
        auto scene = Ref<Scene>::Create();
        Entity root = scene->CreateEntity("Mirrored root");
        const glm::quat rotation = glm::normalize(glm::quat(glm::vec3(0.1f, 0.7f, -0.2f)));
        Author(root, { 4.0f, -1.0f, 2.5f }, rotation, { -1.0f, 1.0f, 2.0f });
        const UUID id = root.GetUUID();
        const WorldPose before = scene->ComputeWorldTRS(root);
        const TransformComponent authored = root.GetComponent<TransformComponent>();

        const std::string yaml = SceneSerializer(scene).SerializeToYAML();
        auto reloaded = Ref<Scene>::Create();
        ASSERT_TRUE(SceneSerializer(reloaded).DeserializeFromYAML(yaml));
        const auto entity = reloaded->TryGetEntityWithUUID(id);
        ASSERT_TRUE(entity);
        const auto& loaded = entity->GetComponent<TransformComponent>();
        EXPECT_TRUE(Math::BitwiseEqual(loaded.Translation, authored.Translation));
        EXPECT_TRUE(Math::BitwiseEqual(loaded.Scale, authored.Scale)) << "the authored signs, not the split's";
        ExpectSameRotation(loaded.GetRotation(), authored.GetRotation(), "authored rotation");

        const WorldPose after = reloaded->ComputeWorldTRS(*entity);
        ExpectVec3Near(after.Position, before.Position, 0.0f, "position");
        ExpectSameRotation(after.Rotation, before.Rotation, "split rotation");
        ExpectVec3Near(after.Scale, before.Scale, 1.0e-6f, "split scale");
        EXPECT_LT(after.Scale.z, 0.0f);
    }

    TEST(WorldPoseContract, WorldRotationWritesOnAMirroredRootRoundTripThroughTheSplit)
    {
        // TrySetWorldRotation takes a rotation in the split's convention, so a
        // mirrored root reads back exactly what was written, and the authored
        // scale keeps its signs.
        auto scene = Ref<Scene>::Create();
        Entity root = scene->CreateEntity("Mirrored root");
        Author(root, { 1.0f, 2.0f, 3.0f }, glm::quat(glm::vec3(0.2f, 0.3f, 0.0f)), { -1.0f, 2.0f, 1.0f });
        const glm::quat wanted = glm::normalize(glm::quat(glm::vec3(-0.5f, 1.2f, 0.25f)));
        ASSERT_TRUE(scene->TrySetWorldRotation(root, wanted));
        ExpectSameRotation(scene->ComputeWorldTRS(root).Rotation, wanted, "read back");
        EXPECT_TRUE(Math::BitwiseEqual(root.GetComponent<TransformComponent>().Scale, glm::vec3(-1.0f, 2.0f, 1.0f)));

        // Writing the rotation it reports changes nothing it draws.
        const glm::mat4 before = scene->ComputeWorldTransform(root);
        ASSERT_TRUE(scene->TrySetWorldRotation(root, scene->ComputeWorldTRS(root).Rotation));
        const glm::mat4 after = scene->ComputeWorldTransform(root);
        for (int column = 0; column < 4; ++column)
            ExpectVec3Near(glm::vec3(after[column]), glm::vec3(before[column]), 1.0e-5f, "unchanged frame");
    }

    TEST(WorldPoseContract, ACollapsedMirroredRootWritesTheRotationItReadsBack)
    {
        // Scale (-1, 0, 0) leaves one axis, so the split cannot decompose the
        // root and ComputeWorldTRS reports the authored rotation. A write has
        // to store that same rotation: converting through the split stored a
        // half turn about Y that the reader never reports.
        auto scene = Ref<Scene>::Create();
        Entity root = scene->CreateEntity("Collapsed mirrored root");
        Author(root, { 1.0f, 2.0f, 3.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), { -1.0f, 0.0f, 0.0f });
        for (const glm::quat wanted : { glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::normalize(glm::quat(glm::vec3(0.1f, 0.7f, -0.2f))) })
        {
            ASSERT_TRUE(scene->TrySetWorldRotation(root, wanted));
            ExpectSameRotation(scene->ComputeWorldTRS(root).Rotation, wanted, "read back");
        }
    }

    TEST(WorldPoseContract, ComputeIsValidBeforeTheFirstPropagationAndGetIsNot)
    {
        auto scene = Ref<Scene>::Create();
        Entity parent = scene->CreateEntity("Parent");
        Author(parent, { 10.0f, 0.0f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
        Entity child = scene->CreateEntity("NewChild");
        child.SetParent(parent);
        Author(child, { 0.0f, 3.0f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));

        // Compute* composes on demand, so a placement consumer (body creation)
        // sees the right pose for an entity created this tick.
        ExpectVec3Near(scene->ComputeWorldTRS(child).Position, { 10.0f, 3.0f, 0.0f }, 1.0e-6f, "ComputeWorldTRS");
        ExpectVec3Near(scene->ComputeWorldPosition(child), { 10.0f, 3.0f, 0.0f }, 1.0e-6f, "ComputeWorldPosition");

        // Get* reads the propagation cache and falls back to the LOCAL matrix
        // until the first pass. This is the documented contract, pinned so a
        // change to it is deliberate.
        ExpectVec3Near(glm::vec3(scene->GetWorldTransform(child)[3]), { 0.0f, 3.0f, 0.0f }, 0.0f, "GetWorldTransform before propagation");
        ExpectVec3Near(scene->GetWorldPosition(child), { 0.0f, 3.0f, 0.0f }, 0.0f, "GetWorldPosition before propagation");

        scene->PropagateWorldTransforms();
        ExpectVec3Near(glm::vec3(scene->GetWorldTransform(child)[3]), { 10.0f, 3.0f, 0.0f }, 1.0e-6f, "GetWorldTransform after propagation");
        ExpectVec3Near(scene->GetWorldPosition(child), { 10.0f, 3.0f, 0.0f }, 1.0e-6f, "GetWorldPosition after propagation");
    }
} // namespace OloEngine::Tests
