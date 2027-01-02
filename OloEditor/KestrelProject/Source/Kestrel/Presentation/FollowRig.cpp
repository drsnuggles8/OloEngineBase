#include "OloEnginePCH.h"

#include "Kestrel/Presentation/FollowRig.h"

#include <algorithm>
#include <cmath>

#include <glm/gtc/constants.hpp>

namespace Kestrel::Follow
{
    namespace
    {
        // Time constants, seconds.
        constexpr f32 kCatchUp = 0.25f;  // what is left of a movement faster than the calm one
        constexpr f32 kFaster = 0.2f;    // the speed rises
        constexpr f32 kSlower = 0.8f;    // and falls
        constexpr f32 kWay = 1.5f;       // the way they go: linked turns are not to swing the view
        constexpr f32 kFace = 0.45f;     // where they face
        constexpr f32 kPosture = 0.35f;  // sitting down, standing up
        constexpr f32 kStepAside = 1.5f; // out from under a tow's rope
        constexpr f32 kDrawBack = 0.35f; // the distance grows
        constexpr f32 kDrawNear = 0.9f;  // and shrinks
        constexpr f32 kRise = 0.25f;     // over the ground between
        constexpr f32 kSink = 1.2f;
        constexpr f32 kRoomAgain = 0.8f;     // a tree behind them is passed
        constexpr f32 kChangeSeconds = 0.6f; // from one view to the other

        // Slower than this they stand, shuffle or turn on the spot, and the view stays.
        constexpr f32 kUnderWay = 0.7f;
        // Nobody can tell a direction any more.
        constexpr f32 kNoDirection = 150.0f;
        constexpr f32 kTurnMost = 1.6f; // radians a second
        constexpr f32 kEyesUntil = 45.0f, kEyesAgain = 30.0f;
        // Seconds of their way that fit between them and the camera, once they are faster than people ski.
        constexpr f32 kWayInView = 0.8f;
        constexpr f32 kPeopleSki = 14.0f;
        // Of the distance: no further from the middle of the picture, whose edge is at 0.41.
        constexpr f32 kInPicture = 0.27f;

        constexpr f32 kFarAbove = 0.75f; // radians above the line behind them, from far away
        constexpr f32 kNear = 50.0f, kFar = 300.0f;
        constexpr f32 kSlopeMost = 0.7f;
        constexpr f32 kPitchLeast = -0.6f, kPitchMost = 1.45f;
        constexpr f32 kHeadTop = 2.0f; // with a hat, and room over it
        constexpr f32 kHeadReach = 0.75f;
        constexpr f32 kWallRoom = 0.6f;
        // Of the way back from them, up to kWallRoom: a post they pass within reach does not shut the camera in.
        constexpr f32 kRoomGrows = 0.25f;
        constexpr f32 kTightest = 0.1f;      // a wall right behind them: straight up, not back into it
        constexpr f32 kOverGround = 0.5f;    // whatever is shown
        constexpr f32 kBeforeTheFace = 0.9f; // somebody walks so far while the view changes
        constexpr f32 kShutSeconds = 0.8f;
        constexpr f32 kOverHead = 2.6f;
        constexpr f32 kInDoorway = -0.3f;
        // Further than this a tree or a house does not fill the view, and the camera rises over it.
        constexpr f32 kBeside = 50.0f;

        // The share of a difference that is gone after `dt`.
        [[nodiscard]] f32 Gone(const f32 dt, const f32 seconds)
        {
            return 1.0f - std::exp(-dt / seconds);
        }

        [[nodiscard]] f32 Turned(const f32 from, const f32 to)
        {
            return std::remainder(to - from, glm::two_pi<f32>());
        }

        [[nodiscard]] f32 YawOf(const glm::vec3& direction)
        {
            return std::atan2(-direction.x, -direction.z);
        }

        [[nodiscard]] glm::vec3 DirectionOf(const f32 yaw, const f32 pitch)
        {
            const f32 flat = std::cos(pitch);
            return { -std::sin(yaw) * flat, -std::sin(pitch), -std::cos(yaw) * flat };
        }

        [[nodiscard]] bool Inside(const Box& box, const glm::vec3& at, const f32 room)
        {
            const glm::vec3 from = at - box.Centre;
            const f32 c = std::cos(box.Heading), s = std::sin(box.Heading);
            return std::abs(c * from.x - s * from.z) < box.Half.x + room && std::abs(from.y) < box.Half.y + room &&
                   std::abs(s * from.x + c * from.z) < box.Half.z + room;
        }

        [[nodiscard]] bool Inside(const Cone& tree, const glm::vec3& at, const f32 room)
        {
            const f32 up = at.y - tree.Foot.y;
            if (!(tree.Height > 0.0f) || up < -room || up > tree.Height + room)
                return false;
            const f32 wide = tree.Radius * std::clamp(1.0f - up / tree.Height, 0.0f, 1.0f) + room;
            const f32 x = at.x - tree.Foot.x, z = at.z - tree.Foot.z;
            return x * x + z * z < wide * wide;
        }
    } // namespace

    glm::quat Pose::Orientation() const
    {
        return glm::angleAxis(Yaw, glm::vec3(0.0f, 1.0f, 0.0f)) * glm::angleAxis(-Pitch, glm::vec3(1.0f, 0.0f, 0.0f));
    }

    glm::vec3 Pose::Forward() const
    {
        return DirectionOf(Yaw, Pitch);
    }

    Pose Between(const Pose& from, const Pose& to, const f32 share)
    {
        return { glm::mix(from.Position, to.Position, share), from.Yaw + Turned(from.Yaw, to.Yaw) * share, glm::mix(from.Pitch, to.Pitch, share) };
    }

    glm::vec3 ClearOf(glm::vec3 at, const Around& around)
    {
        constexpr i32 kTimes = 8; // what is raised out of one thing may be in the next
        for (i32 i = 0; i < kTimes; ++i)
        {
            f32 lowest = at.y;
            if (const auto ground = around.Ground ? around.Ground({ at.x, at.z }) : std::nullopt; ground && std::isfinite(*ground))
                lowest = std::max(lowest, *ground + kOverGround);
            for (const Box& box : around.Boxes)
            {
                if (Inside(box, at, 0.0f))
                    lowest = std::max(lowest, box.Centre.y + box.Half.y + kWallRoom);
            }
            for (const Cone& tree : around.Trees)
            {
                if (Inside(tree, at, 0.0f))
                    lowest = std::max(lowest, tree.Foot.y + tree.Height + kWallRoom);
            }
            if (!(lowest > at.y))
                break;
            at.y = lowest;
        }
        return at;
    }

    void Rig::Begin(const Subject& subject)
    {
        *this = Rig{};
        m_Subject = subject;
        m_Yaw = m_FaceYaw = YawOf(subject.Looks);
        m_Eyes = subject.Eyes;
        m_Middle = subject.Middle;
        m_Above = subject.Above;
        m_Aside = subject.Aside;
        m_Chosen = m_Distance = subject.Usual;
    }

    void Rig::Show(const View view)
    {
        if (view == m_View)
            return;
        m_View = view;
        // Each view begins straight ahead.
        (view == View::Eyes ? m_EyesTurn : m_BehindTurn) = glm::vec2(0.0f);
    }

    void Rig::Move(const f32 dt, const Subject* subject)
    {
        const glm::vec3 moved = subject ? subject->At - m_Subject.At : glm::vec3(0.0f);
        if (subject)
            m_Subject = *subject;
        const f32 metres = glm::length(moved), now = metres / dt;
        m_Speed += (now - m_Speed) * Gone(dt, now > m_Speed ? kFaster : kSlower);

        // What is faster than the calm pace the camera makes up for afterwards.
        const f32 rest = std::exp(-dt / kCatchUp);
        m_Behind *= rest;
        if (now > kCalmMetresPerSecond)
            m_Behind -= moved * ((now - kCalmMetresPerSecond) / now) * (kCatchUp * (1.0f - rest) / dt);

        if (subject && now > kUnderWay && m_Speed < kNoDirection)
        {
            // Slower the faster they are: at sixty times the pace of life a run has a bend every moment.
            const f32 share = Gone(dt, kWay + m_Speed / 40.0f);
            const glm::vec2 flat(moved.x, moved.z);
            if (glm::length(flat) > 0.3f * metres)
                m_Yaw += std::clamp(Turned(m_Yaw, YawOf(moved)) * share, -kTurnMost * dt, kTurnMost * dt);
            m_Slope += (std::clamp(std::asin(std::clamp(moved.y / metres, -1.0f, 1.0f)), -kSlopeMost, kSlopeMost) - m_Slope) * share;
        }
        m_FaceYaw += std::clamp(Turned(m_FaceYaw, YawOf(m_Subject.Looks)) * Gone(dt, kFace), -2.0f * kTurnMost * dt, 2.0f * kTurnMost * dt);
        m_Eyes += (m_Subject.Eyes - m_Eyes) * Gone(dt, kPosture);
        m_Middle += (m_Subject.Middle - m_Middle) * Gone(dt, kPosture);
        m_Above += (m_Subject.Above - m_Above) * Gone(dt, kPosture);
        m_Aside += (m_Subject.Aside - m_Aside) * Gone(dt, kStepAside);
    }

    void Rig::KeepInPicture()
    {
        if (const f32 behind = glm::length(m_Behind), most = kInPicture * m_Distance * m_Free; behind > most)
            m_Behind *= most / behind;
    }

    void Rig::Turn(const f32 dt, const Hands& hands)
    {
        glm::vec2& turn = m_View == View::Eyes ? m_EyesTurn : m_BehindTurn;
        turn.x = std::remainder(turn.x - hands.Turn.x, glm::two_pi<f32>());
        turn.y = std::clamp(turn.y + hands.Turn.y, -1.4f, 1.4f);
        if (m_View == View::Behind)
            m_Chosen = std::clamp(m_Chosen * std::exp(std::clamp(hands.Zoom, -3.0f, 3.0f)), m_Subject.Nearest, kFarthestChosen);

        // The player's choice scales what the speed asks for.
        const f32 wide = kWayInView * std::max(m_Speed - kPeopleSki, 0.0f) * std::clamp(m_Chosen / m_Subject.Usual, 0.4f, 3.0f);
        const f32 wanted = std::min(std::max(m_Chosen, wide), kFarthestMetres);
        m_Distance *= std::exp(std::log(wanted / m_Distance) * Gone(dt, std::abs(hands.Zoom) > 0.0f || wanted > m_Distance ? kDrawBack : kDrawNear));
        KeepInPicture();
    }

    std::optional<f32> Rig::Floor(const glm::vec3& at, const Around& around, const bool overAll)
    {
        constexpr f32 kBankReach = 0.8f;
        std::optional<f32> floor;
        if (around.Ground)
        {
            // A bank right beside the camera counts.
            for (const glm::vec2 off : { glm::vec2(0.0f), glm::vec2(kBankReach, 0.0f), glm::vec2(-kBankReach, 0.0f), glm::vec2(0.0f, kBankReach), glm::vec2(0.0f, -kBankReach) })
            {
                if (const auto ground = around.Ground(glm::vec2(at.x, at.z) + off); ground && std::isfinite(*ground))
                    floor = std::max(floor.value_or(-1.0e9f), *ground + kClearMetres);
            }
        }
        const auto over = [&floor](const f32 top)
        { floor = std::max(floor.value_or(-1.0e9f), top); };
        for (const glm::vec3& feet : around.Heads)
        {
            const f32 x = at.x - feet.x, z = at.z - feet.z;
            if (x * x + z * z < kHeadReach * kHeadReach && at.y > feet.y - 0.5f && at.y < feet.y + kHeadTop + kClearMetres)
                over(feet.y + kHeadTop + 0.3f);
        }
        // Nearby the distance keeps clear of these (FreeBehind), and the camera rises only out of what it would be in.
        const f32 room = overAll ? kWallRoom : 0.0f;
        for (const Box& box : around.Boxes)
        {
            if (Inside(box, at, room))
                over(box.Centre.y + box.Half.y + kWallRoom);
        }
        for (const Cone& tree : around.Trees)
        {
            if (Inside(tree, at, room))
                over(tree.Foot.y + tree.Height + kWallRoom);
        }
        return floor;
    }

    f32 Rig::PitchOverGround(const glm::vec3& place, const f32 yaw, const f32 pitch, const f32 distance, const Around& around) const
    {
        constexpr i32 kSamples = 10;
        constexpr f32 kStep = 0.07f;
        if (!around.Ground)
            return pitch;
        f32 steep = pitch;
        for (; steep < kPitchMost; steep += kStep)
        {
            const glm::vec3 back = -DirectionOf(yaw, steep);
            bool free = true;
            for (i32 i = 2; i <= kSamples && free; ++i)
            {
                const glm::vec3 at = place + back * (distance * static_cast<f32>(i) / static_cast<f32>(kSamples));
                const auto ground = around.Ground({ at.x, at.z });
                free = !ground || at.y > *ground + 0.25f;
            }
            if (free)
                break;
        }
        return std::min(steep, kPitchMost);
    }

    f32 Rig::FreeBehind(const glm::vec3& place, const glm::vec3& back, const f32 distance, const Around& around) const
    {
        constexpr f32 kStep = 0.25f;
        f32 free = distance;
        const auto until = [&](const auto& solid)
        {
            // Whoever stands in a doorway or under a branch is not shut in by it; in front of it they are.
            if (Inside(solid, place, kInDoorway))
                return;
            for (f32 at = kStep; at < free; at += kStep)
            {
                if (Inside(solid, place + back * at, std::min(kRoomGrows * at, kWallRoom)))
                {
                    free = at - kStep;
                    return;
                }
            }
        };
        for (const Box& box : around.Boxes)
        {
            if (glm::distance(box.Centre, place) < glm::length(box.Half) + distance + kWallRoom)
                until(box);
        }
        for (const Cone& tree : around.Trees)
        {
            if (glm::distance(glm::vec2(tree.Foot.x, tree.Foot.z), glm::vec2(place.x, place.z)) < tree.Radius + distance + kWallRoom)
                until(tree);
        }
        return free;
    }

    Pose Rig::FromBehind(const f32 dt, const Around& around)
    {
        glm::vec3 place = m_Subject.At + m_Behind + glm::vec3(0.0f, m_Middle, 0.0f);
        const f32 farAway = glm::smoothstep(kNear, kFar, m_Distance);
        const f32 yaw = m_Yaw - m_Aside + m_BehindTurn.x;
        // Turned to the side or round to the front, the line behind them is no longer the slope's.
        const f32 asked = std::clamp(glm::mix(m_Above - m_Slope * std::cos(m_BehindTurn.x), kFarAbove, farAway) + m_BehindTurn.y, kPitchLeast, kPitchMost);
        const f32 steeper = PitchOverGround(place, yaw, asked, m_Distance, around) - asked;
        m_Steeper += (steeper - m_Steeper) * Gone(dt, steeper > m_Steeper ? kRise : kSink);
        const f32 pitch = std::clamp(asked + m_Steeper, kPitchLeast, kPitchMost);
        const glm::vec3 back = -DirectionOf(yaw, pitch);

        // In front of a tree at once; away again slowly, or a wood would shake the view.
        const f32 free = m_Distance > kBeside ? 1.0f : std::max(FreeBehind(place, back, m_Distance, around), kTightest) / m_Distance;
        m_Free = free < m_Free ? free : m_Free + (free - m_Free) * Gone(dt, kRoomAgain);
        const f32 distance = m_Distance * m_Free;
        // Suddenly nearer, the camera has to be closer to where they are too.
        KeepInPicture();
        place = m_Subject.At + m_Behind + glm::vec3(0.0f, m_Middle, 0.0f);

        Pose pose;
        pose.Position = place + back * distance;
        // With no room behind them the camera looks down over their head.
        pose.Position.y += std::max(kOverHead - distance, 0.0f);
        // They are a little below the middle, and where they go is in the picture.
        const glm::vec3 aim = place + glm::vec3(0.0f, 0.08f * distance, 0.0f);

        // At the clock's speeds the camera's own way cuts through what they go round.
        const bool overAll = m_Distance > kBeside || m_Speed > kCalmMetresPerSecond;
        const auto floor = Floor(pose.Position, around, overAll);
        const f32 lift = floor ? std::max(*floor - pose.Position.y, 0.0f) : 0.0f;
        m_Lift += (lift - m_Lift) * Gone(dt, lift > m_Lift ? 0.08f : 0.7f);
        pose.Position.y += m_Lift;
        // Softly, but never in it. What was raised may meet something else.
        if (const auto hard = Floor(pose.Position, around, overAll); hard && pose.Position.y < *hard - 0.15f)
        {
            m_Lift += *hard - 0.15f - pose.Position.y;
            pose.Position.y = *hard - 0.15f;
        }

        const f32 clear = ClearOf(pose.Position, around).y;
        m_Lift += clear - pose.Position.y;
        pose.Position.y = clear;

        const glm::vec3 sight = aim - pose.Position;
        const f32 flat = glm::length(glm::vec2(sight.x, sight.z));
        pose.Yaw = yaw;
        pose.Pitch = std::atan2(-sight.y, std::max(flat, 1.0e-3f));
        return pose;
    }

    Pose Rig::FromTheEyes() const
    {
        Pose pose;
        // The eyes are ahead of them wherever the player looks: turned round one does not look out of a neck.
        const glm::vec3 ahead = DirectionOf(m_FaceYaw + m_EyesTurn.x, 0.0f);
        // Not m_Behind: a little behind the face is in the head.
        pose.Position = m_Subject.At + glm::vec3(0.0f, m_Eyes.y, 0.0f) + ahead * m_Eyes.x + glm::vec3(ahead.z, 0.0f, -ahead.x) * m_Aside;
        pose.Yaw = m_FaceYaw + m_EyesTurn.x;
        pose.Pitch = std::clamp(0.1f - 0.8f * m_Slope * std::cos(m_EyesTurn.x) + m_EyesTurn.y, -1.4f, 1.4f);
        return pose;
    }

    bool Rig::EyesAreFree(const Around& around) const
    {
        const Pose eyes = FromTheEyes();
        const glm::vec3 next = eyes.Position + DirectionOf(m_FaceYaw, 0.0f) * kBeforeTheFace;
        return std::ranges::none_of(around.Boxes, [&](const Box& box)
                                    { return Inside(box, eyes.Position, 0.0f) || Inside(box, next, 0.0f); }) &&
               std::ranges::none_of(around.Trees, [&](const Cone& tree)
                                    { return Inside(tree, eyes.Position, 0.0f); });
    }

    const Pose& Rig::Step(const f32 dt, const Subject* subject, const Hands& hands, const Around& around)
    {
        if (!std::isfinite(dt) || dt <= 0.0f)
            return m_Pose;
        Move(dt, subject);
        Turn(dt, hands);
        m_TooFast = m_Speed > (m_TooFast ? kEyesAgain : kEyesUntil);
        const f32 change = dt / kChangeSeconds;
        m_Shut = m_View == View::Eyes && !EyesAreFree(around) ? kShutSeconds : std::max(m_Shut - dt, 0.0f);
        m_AtEyes = std::clamp(m_AtEyes + (m_View == View::Eyes && !m_TooFast && subject && m_Shut <= 0.0f ? change : -change), 0.0f, 1.0f);

        const Pose behind = FromBehind(dt, around);
        if (m_AtEyes <= 0.0f)
            return m_Pose = behind;
        const f32 share = m_AtEyes * m_AtEyes * (3.0f - 2.0f * m_AtEyes);
        m_Pose = Between(behind, FromTheEyes(), share);
        // Over the head, not through it, which is a hand's breadth from where the eyes are.
        m_Pose.Position.y += 2.2f * std::sqrt(share * (1.0f - share));
        // A bar may hang lower than somebody stands. A wall before the face all of a sudden: from behind at once.
        const glm::vec3 clear = ClearOf(m_Pose.Position, around);
        if (clear.y > m_Pose.Position.y + 3.0f)
        {
            m_AtEyes = 0.0f;
            return m_Pose = behind;
        }
        m_Pose.Position = clear;
        return m_Pose;
    }
} // namespace Kestrel::Follow
