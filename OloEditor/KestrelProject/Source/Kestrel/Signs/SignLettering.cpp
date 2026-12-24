#include "OloEnginePCH.h"

#include "Kestrel/Signs/SignLettering.h"

#include "OloEngine/Core/UTF8.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <unordered_map>

namespace Kestrel::Signs
{
    using namespace OloEngine;

    namespace
    {
        // Glyph units: capitals are 6 high and about 4 wide, the baseline is y = 0.
        struct P
        {
            f32 X = 0.0f;
            f32 Y = 0.0f;
        };
        constexpr f32 kCapUnits = 6.0f;
        constexpr P kLift{ -99.0f, -99.0f }; // the brush leaves the board

        constexpr P kA[] = { { 0, 0 }, { 2, 6 }, { 4, 0 }, kLift, { 0.75f, 2 }, { 3.25f, 2 } };
        constexpr P kB[] = { { 0, 0 }, { 0, 6 }, { 2.6f, 6 }, { 3.6f, 5.3f }, { 3.6f, 3.9f }, { 2.6f, 3.2f }, { 0, 3.2f }, kLift, { 2.6f, 3.2f }, { 4, 2.4f }, { 4, 0.8f }, { 2.8f, 0 }, { 0, 0 } };
        constexpr P kC[] = { { 4, 4.8f }, { 3.1f, 6 }, { 1, 6 }, { 0, 4.8f }, { 0, 1.2f }, { 1, 0 }, { 3.1f, 0 }, { 4, 1.2f } };
        constexpr P kD[] = { { 0, 0 }, { 0, 6 }, { 2.4f, 6 }, { 4, 4.6f }, { 4, 1.4f }, { 2.4f, 0 }, { 0, 0 } };
        constexpr P kE[] = { { 3.8f, 6 }, { 0, 6 }, { 0, 0 }, { 3.8f, 0 }, kLift, { 0, 3.1f }, { 3.1f, 3.1f } };
        constexpr P kF[] = { { 3.8f, 6 }, { 0, 6 }, { 0, 0 }, kLift, { 0, 3.1f }, { 3.1f, 3.1f } };
        constexpr P kG[] = { { 4, 4.8f }, { 3.1f, 6 }, { 1, 6 }, { 0, 4.8f }, { 0, 1.2f }, { 1, 0 }, { 3.1f, 0 }, { 4, 1.2f }, { 4, 2.8f }, { 2.4f, 2.8f } };
        constexpr P kH[] = { { 0, 0 }, { 0, 6 }, kLift, { 4, 0 }, { 4, 6 }, kLift, { 0, 3 }, { 4, 3 } };
        constexpr P kI[] = { { 0, 0 }, { 0, 6 } };
        constexpr P kJ[] = { { 3.6f, 6 }, { 3.6f, 1.2f }, { 2.7f, 0 }, { 1, 0 }, { 0, 1.1f } };
        constexpr P kK[] = { { 0, 0 }, { 0, 6 }, kLift, { 4, 6 }, { 0, 2.2f }, kLift, { 1.4f, 3.5f }, { 4, 0 } };
        constexpr P kL[] = { { 0, 6 }, { 0, 0 }, { 3.6f, 0 } };
        constexpr P kM[] = { { 0, 0 }, { 0, 6 }, { 2, 2.2f }, { 4, 6 }, { 4, 0 } };
        constexpr P kN[] = { { 0, 0 }, { 0, 6 }, { 4, 0 }, { 4, 6 } };
        constexpr P kO[] = { { 1, 0 }, { 0, 1.2f }, { 0, 4.8f }, { 1, 6 }, { 3, 6 }, { 4, 4.8f }, { 4, 1.2f }, { 3, 0 }, { 1, 0 } };
        constexpr P kP[] = { { 0, 0 }, { 0, 6 }, { 2.8f, 6 }, { 4, 5 }, { 4, 3.6f }, { 2.8f, 2.7f }, { 0, 2.7f } };
        constexpr P kQ[] = { { 1, 0 }, { 0, 1.2f }, { 0, 4.8f }, { 1, 6 }, { 3, 6 }, { 4, 4.8f }, { 4, 1.2f }, { 3, 0 }, { 1, 0 }, kLift, { 2.5f, 1.6f }, { 4.2f, -0.4f } };
        constexpr P kR[] = { { 0, 0 }, { 0, 6 }, { 2.8f, 6 }, { 4, 5 }, { 4, 3.8f }, { 2.8f, 2.9f }, { 0, 2.9f }, kLift, { 2.2f, 2.9f }, { 4, 0 } };
        constexpr P kS[] = { { 3.9f, 4.9f }, { 3, 6 }, { 1, 6 }, { 0, 5 }, { 0, 4 }, { 1, 3.2f }, { 3, 2.8f }, { 4, 2 }, { 4, 1 }, { 3, 0 }, { 1, 0 }, { 0.1f, 1.1f } };
        constexpr P kT[] = { { 0, 6 }, { 4, 6 }, kLift, { 2, 6 }, { 2, 0 } };
        constexpr P kU[] = { { 0, 6 }, { 0, 1.2f }, { 1, 0 }, { 3, 0 }, { 4, 1.2f }, { 4, 6 } };
        constexpr P kV[] = { { 0, 6 }, { 2, 0 }, { 4, 6 } };
        constexpr P kW[] = { { -0.3f, 6 }, { 0.9f, 0 }, { 2, 4.2f }, { 3.1f, 0 }, { 4.3f, 6 } };
        constexpr P kX[] = { { 0, 0 }, { 4, 6 }, kLift, { 0, 6 }, { 4, 0 } };
        constexpr P kY[] = { { 0, 6 }, { 2, 3 }, { 4, 6 }, kLift, { 2, 3 }, { 2, 0 } };
        constexpr P kZ[] = { { 0, 6 }, { 4, 6 }, { 0, 0 }, { 4, 0 } };
        constexpr P k1[] = { { 0.6f, 4.6f }, { 2.2f, 6 }, { 2.2f, 0 } };
        constexpr P k2[] = { { 0, 4.8f }, { 1, 6 }, { 3, 6 }, { 4, 5 }, { 4, 3.9f }, { 0, 0 }, { 4, 0 } };
        constexpr P k3[] = { { 0, 5 }, { 1, 6 }, { 3, 6 }, { 4, 5 }, { 4, 4 }, { 3, 3.2f }, { 1.6f, 3.2f }, kLift, { 3, 3.2f }, { 4, 2.2f }, { 4, 1 }, { 3, 0 }, { 1, 0 }, { 0, 1 } };
        constexpr P k4[] = { { 3, 0 }, { 3, 6 }, { 0, 1.8f }, { 4.2f, 1.8f } };
        constexpr P k5[] = { { 3.8f, 6 }, { 0.4f, 6 }, { 0.2f, 3.4f }, { 2.8f, 3.6f }, { 4, 2.6f }, { 4, 1.1f }, { 3, 0 }, { 1, 0 }, { 0, 0.9f } };
        constexpr P k6[] = { { 3.6f, 5.2f }, { 2.8f, 6 }, { 1.2f, 6 }, { 0, 4.6f }, { 0, 1.2f }, { 1, 0 }, { 3, 0 }, { 4, 1.1f }, { 4, 2.5f }, { 3, 3.5f }, { 1, 3.5f }, { 0, 2.4f } };
        constexpr P k7[] = { { 0, 6 }, { 4, 6 }, { 1.4f, 0 } };
        constexpr P k8[] = { { 1.2f, 3.2f }, { 0.3f, 4 }, { 0.3f, 5.2f }, { 1.2f, 6 }, { 2.8f, 6 }, { 3.7f, 5.2f }, { 3.7f, 4 }, { 2.8f, 3.2f }, { 1.2f, 3.2f }, { 0, 2.2f }, { 0, 1 }, { 1, 0 }, { 3, 0 }, { 4, 1 }, { 4, 2.2f }, { 2.8f, 3.2f } };
        constexpr P k9[] = { { 0.4f, 0.8f }, { 1.2f, 0 }, { 2.8f, 0 }, { 4, 1.4f }, { 4, 4.8f }, { 3, 6 }, { 1, 6 }, { 0, 4.9f }, { 0, 3.5f }, { 1, 2.5f }, { 3, 2.5f }, { 4, 3.6f } };
        constexpr P kDash[] = { { 0.8f, 2.8f }, { 3.2f, 2.8f } };
        constexpr P kDot[] = { { 0, 0 }, { 0.05f, 0 } };
        constexpr P kComma[] = { { 0.4f, 0.1f }, { 0, -1.1f } };
        constexpr P kColon[] = { { 0, 0.4f }, { 0.05f, 0.4f }, kLift, { 0, 3.6f }, { 0.05f, 3.6f } };
        constexpr P kSemicolon[] = { { 0.4f, 0.4f }, { 0, -0.9f }, kLift, { 0.4f, 3.6f }, { 0.45f, 3.6f } };
        constexpr P kBang[] = { { 0, 6 }, { 0, 1.9f }, kLift, { 0, 0.05f }, { 0, 0 } };
        constexpr P kQuestion[] = { { 0, 4.9f }, { 1, 6 }, { 2.8f, 6 }, { 3.8f, 5 }, { 3.8f, 4 }, { 1.9f, 2.6f }, { 1.9f, 1.8f }, kLift, { 1.9f, 0.05f }, { 1.9f, 0 } };
        constexpr P kApostrophe[] = { { 0.3f, 6 }, { 0, 4.6f } };
        constexpr P kQuote[] = { { 0, 6 }, { 0, 4.6f }, kLift, { 1.4f, 6 }, { 1.4f, 4.6f } };
        constexpr P kOpen[] = { { 1.4f, 6.6f }, { 0.2f, 4.6f }, { 0.2f, 1.4f }, { 1.4f, -0.6f } };
        constexpr P kClose[] = { { 0, 6.6f }, { 1.2f, 4.6f }, { 1.2f, 1.4f }, { 0, -0.6f } };
        constexpr P kSlash[] = { { 0, -0.4f }, { 3, 6.4f } };
        constexpr P kPlus[] = { { 0, 2.8f }, { 3.6f, 2.8f }, kLift, { 1.8f, 1 }, { 1.8f, 4.6f } };
        constexpr P kAnd[] = { { 4.2f, 0 }, { 0.8f, 4.4f }, { 0.8f, 5.2f }, { 1.4f, 6 }, { 2.4f, 6 }, { 3, 5.2f }, { 3, 4.4f }, { 0, 1.8f }, { 0, 1 }, { 1, 0 }, { 2.4f, 0 }, { 4, 2.2f } };
        constexpr P kHash[] = { { 1.1f, 0.2f }, { 1.7f, 5.8f }, kLift, { 2.9f, 0.2f }, { 3.5f, 5.8f }, kLift, { 0, 2 }, { 4, 2 }, kLift, { 0.4f, 4 }, { 4.4f, 4 } };
        constexpr P kEllipsis[] = { { 0, 0 }, { 0.05f, 0 }, kLift, { 1.7f, 0 }, { 1.75f, 0 }, kLift, { 3.4f, 0 }, { 3.45f, 0 } };
        constexpr P kEszett[] = { { 0, 0 }, { 0, 4.8f }, { 1, 6 }, { 3.6f, 6 }, { 2, 3.7f }, { 3.2f, 3.4f }, { 4, 2.4f }, { 4, 1 }, { 3, 0 }, { 1.6f, 0 } };
        constexpr P kAsh[] = { { 0, 0 }, { 2.4f, 6 }, { 6, 6 }, kLift, { 0.8f, 2 }, { 3, 2 }, kLift, { 3, 6 }, { 3, 0 }, { 6, 0 }, kLift, { 3, 3.1f }, { 5.4f, 3.1f } };
        constexpr P kEthel[] = { { 3, 6 }, { 1, 6 }, { 0, 4.8f }, { 0, 1.2f }, { 1, 0 }, { 3, 0 }, kLift, { 6.4f, 6 }, { 3, 6 }, { 3, 0 }, { 6.4f, 0 }, kLift, { 3, 3.1f }, { 5.8f, 3.1f } };
        constexpr P kThorn[] = { { 0, 0 }, { 0, 6 }, kLift, { 0, 4.8f }, { 2.8f, 4.8f }, { 4, 3.8f }, { 4, 2.4f }, { 2.8f, 1.5f }, { 0, 1.5f } };
        constexpr P kEng[] = { { 0, 0 }, { 0, 6 }, { 4, 0 }, kLift, { 4, 6 }, { 4, -0.4f }, { 3.2f, -1.3f }, { 2.4f, -1.3f } };

        constexpr P kUnderscore[] = { { 0, -0.7f }, { 4, -0.7f } };
        constexpr P kStar[] = { { 0.3f, 3.6f }, { 2.9f, 5.6f }, kLift, { 2.9f, 3.6f }, { 0.3f, 5.6f }, kLift, { 1.6f, 3.1f }, { 1.6f, 6.1f } };
        constexpr P kEquals[] = { { 0, 2 }, { 3.6f, 2 }, kLift, { 0, 3.9f }, { 3.6f, 3.9f } };
        constexpr P kLess[] = { { 3.6f, 5 }, { 0, 2.8f }, { 3.6f, 0.6f } };
        constexpr P kGreater[] = { { 0, 5 }, { 3.6f, 2.8f }, { 0, 0.6f } };
        constexpr P kBar[] = { { 0, -0.6f }, { 0, 6.6f } };
        constexpr P kBackslash[] = { { 0, 6.4f }, { 3, -0.4f } };
        constexpr P kTilde[] = { { 0, 2.5f }, { 1, 3.4f }, { 2.6f, 2.4f }, { 3.6f, 3.3f } };
        constexpr P kHat[] = { { 0.2f, 4.4f }, { 1.6f, 6.1f }, { 3, 4.4f } };
        constexpr P kPercent[] = { { 0.6f, 4 }, { 0, 4.6f }, { 0, 5.4f }, { 0.6f, 6 }, { 1.2f, 6 }, { 1.8f, 5.4f }, { 1.8f, 4.6f }, { 1.2f, 4 }, { 0.6f, 4 }, kLift, { 0.6f, 0 }, { 4.4f, 6 }, kLift, { 3.8f, 0 }, { 3.2f, 0.6f }, { 3.2f, 1.4f }, { 3.8f, 2 }, { 4.4f, 2 }, { 5, 1.4f }, { 5, 0.6f }, { 4.4f, 0 }, { 3.8f, 0 } };
        constexpr P kDollar[] = { { 3.9f, 4.7f }, { 3, 5.6f }, { 1, 5.6f }, { 0, 4.7f }, { 0, 3.9f }, { 1, 3.2f }, { 3, 2.8f }, { 4, 2.1f }, { 4, 1.3f }, { 3, 0.4f }, { 1, 0.4f }, { 0.1f, 1.3f }, kLift, { 2, 6.4f }, { 2, -0.4f } };
        constexpr P kAt[] = { { 4.2f, 1.6f }, { 2.8f, 1.6f }, { 2, 2.4f }, { 2, 3.6f }, { 2.8f, 4.4f }, { 4.2f, 4.4f }, { 4.2f, 1.6f }, { 5.6f, 1.6f }, { 5.8f, 4.6f }, { 4.4f, 6 }, { 1.4f, 6 }, { 0, 4.6f }, { 0, 1.4f }, { 1.4f, 0 }, { 4.6f, 0 } };
        constexpr P kEuro[] = { { 4.4f, 4.8f }, { 3.5f, 6 }, { 1.8f, 6 }, { 0.8f, 4.8f }, { 0.8f, 1.2f }, { 1.8f, 0 }, { 3.5f, 0 }, { 4.4f, 1.2f }, kLift, { 0, 3.6f }, { 3.2f, 3.6f }, kLift, { 0, 2.4f }, { 3, 2.4f } };
        constexpr P kDegree[] = { { 0.6f, 4.2f }, { 0, 4.8f }, { 0, 5.6f }, { 0.6f, 6.2f }, { 1.4f, 6.2f }, { 2, 5.6f }, { 2, 4.8f }, { 1.4f, 4.2f }, { 0.6f, 4.2f } };
        constexpr P kMiddleDot[] = { { 0, 2.9f }, { 0.05f, 2.9f } };
        constexpr P kBangDown[] = { { 0, 0 }, { 0, 4.1f }, kLift, { 0, 5.95f }, { 0, 6 } };
        constexpr P kQuestionDown[] = { { 3.8f, 1.1f }, { 2.8f, 0 }, { 1, 0 }, { 0, 1 }, { 0, 2 }, { 1.9f, 3.4f }, { 1.9f, 4.2f }, kLift, { 1.9f, 5.95f }, { 1.9f, 6 } };

        // Cyrillic and Greek capitals that no Latin one looks like.
        constexpr P kBe[] = { { 3.6f, 6 }, { 0, 6 }, { 0, 0 }, { 2.8f, 0 }, { 4, 0.9f }, { 4, 2.4f }, { 2.8f, 3.3f }, { 0, 3.3f } };
        constexpr P kGhe[] = { { 3.6f, 6 }, { 0, 6 }, { 0, 0 } };
        constexpr P kGheUp[] = { { 3.6f, 7.1f }, { 3.6f, 6 }, { 0, 6 }, { 0, 0 } };
        constexpr P kDe[] = { { 0.9f, 0 }, { 1.4f, 6 }, { 3.7f, 6 }, { 3.7f, 0 }, kLift, { 0, -1 }, { 0, 0 }, { 4.5f, 0 }, { 4.5f, -1 } };
        constexpr P kZhe[] = { { 3, 0 }, { 3, 6 }, kLift, { 0, 6 }, { 3, 3 }, { 6, 6 }, kLift, { 0, 0 }, { 3, 3 }, { 6, 0 } };
        constexpr P kInverseN[] = { { 0, 6 }, { 0, 0 }, { 4, 6 }, { 4, 0 } };
        constexpr P kEl[] = { { 0, 0 }, { 0.7f, 0.4f }, { 1.2f, 6 }, { 4, 6 }, { 4, 0 } };
        constexpr P kPe[] = { { 0, 0 }, { 0, 6 }, { 4, 6 }, { 4, 0 } };
        constexpr P kCyrillicU[] = { { 0, 6 }, { 2.2f, 2.3f }, kLift, { 4, 6 }, { 1.7f, 0.8f }, { 0.9f, 0 }, { 0.2f, 0 } };
        constexpr P kPhi[] = { { 2.4f, -0.2f }, { 2.4f, 6.2f }, kLift, { 1, 1.2f }, { 0, 2.2f }, { 0, 4 }, { 1, 5 }, { 3.8f, 5 }, { 4.8f, 4 }, { 4.8f, 2.2f }, { 3.8f, 1.2f }, { 1, 1.2f } };
        constexpr P kTse[] = { { 0, 6 }, { 0, 0 }, { 4.4f, 0 }, { 4.4f, -1.1f }, kLift, { 3.6f, 0 }, { 3.6f, 6 } };
        constexpr P kChe[] = { { 0, 6 }, { 0, 3.7f }, { 0.9f, 2.7f }, { 4, 2.7f }, kLift, { 4, 0 }, { 4, 6 } };
        constexpr P kSha[] = { { 0, 6 }, { 0, 0 }, { 5.2f, 0 }, { 5.2f, 6 }, kLift, { 2.6f, 0 }, { 2.6f, 6 } };
        constexpr P kShcha[] = { { 0, 6 }, { 0, 0 }, { 6, 0 }, { 6, -1.1f }, kLift, { 2.6f, 0 }, { 2.6f, 6 }, kLift, { 5.2f, 0 }, { 5.2f, 6 } };
        constexpr P kHard[] = { { 0, 6 }, { 1.2f, 6 }, { 1.2f, 0 }, { 3.8f, 0 }, { 4.9f, 0.9f }, { 4.9f, 2.4f }, { 3.8f, 3.3f }, { 1.2f, 3.3f } };
        constexpr P kSoft[] = { { 0, 6 }, { 0, 0 }, { 2.8f, 0 }, { 4, 0.9f }, { 4, 2.4f }, { 2.8f, 3.3f }, { 0, 3.3f } };
        constexpr P kYery[] = { { 0, 6 }, { 0, 0 }, { 2.2f, 0 }, { 3.2f, 0.9f }, { 3.2f, 2.4f }, { 2.2f, 3.3f }, { 0, 3.3f }, kLift, { 5.1f, 0 }, { 5.1f, 6 } };
        constexpr P kInverseE[] = { { 0, 4.8f }, { 0.9f, 6 }, { 3, 6 }, { 4, 4.8f }, { 4, 1.2f }, { 3, 0 }, { 0.9f, 0 }, { 0, 1.2f }, kLift, { 1.4f, 3.1f }, { 4, 3.1f } };
        constexpr P kRoundE[] = { { 4, 4.8f }, { 3.1f, 6 }, { 1, 6 }, { 0, 4.8f }, { 0, 1.2f }, { 1, 0 }, { 3.1f, 0 }, { 4, 1.2f }, kLift, { 0, 3.1f }, { 2.6f, 3.1f } };
        constexpr P kYu[] = { { 0, 0 }, { 0, 6 }, kLift, { 0, 3.1f }, { 1.9f, 3.1f }, kLift, { 2.9f, 0 }, { 1.9f, 1.2f }, { 1.9f, 4.8f }, { 2.9f, 6 }, { 4.9f, 6 }, { 5.9f, 4.8f }, { 5.9f, 1.2f }, { 4.9f, 0 }, { 2.9f, 0 } };
        constexpr P kYa[] = { { 4, 0 }, { 4, 6 }, { 1.2f, 6 }, { 0, 5 }, { 0, 3.8f }, { 1.2f, 2.9f }, { 4, 2.9f }, kLift, { 1.8f, 2.9f }, { 0, 0 } };
        constexpr P kLje[] = { { 0, 0 }, { 0.7f, 0.4f }, { 1.2f, 6 }, { 3.6f, 6 }, { 3.6f, 0 }, { 5.6f, 0 }, { 6.6f, 0.9f }, { 6.6f, 2.4f }, { 5.6f, 3.3f }, { 3.6f, 3.3f } };
        constexpr P kNje[] = { { 0, 0 }, { 0, 6 }, kLift, { 0, 3.3f }, { 5.4f, 3.3f }, { 6.4f, 2.4f }, { 6.4f, 0.9f }, { 5.4f, 0 }, { 3.4f, 0 }, { 3.4f, 6 } };
        constexpr P kTshe[] = { { 0, 6 }, { 4, 6 }, kLift, { 1.4f, 6 }, { 1.4f, 0 }, kLift, { 1.4f, 3.4f }, { 3.4f, 3.4f }, { 4.4f, 2.5f }, { 4.4f, 0 } };
        constexpr P kDje[] = { { 0, 6 }, { 4, 6 }, kLift, { 1.4f, 6 }, { 1.4f, 0 }, kLift, { 1.4f, 3.4f }, { 3.4f, 3.4f }, { 4.4f, 2.5f }, { 4.4f, 0.6f }, { 3.6f, -0.5f }, { 2.7f, -0.5f } };
        constexpr P kDzhe[] = { { 0, 6 }, { 0, 0 }, { 4, 0 }, { 4, 6 }, kLift, { 2, 0 }, { 2, -1.1f } };
        constexpr P kDelta[] = { { 0, 0 }, { 2, 6 }, { 4, 0 }, { 0, 0 } };
        constexpr P kTheta[] = { { 1, 0 }, { 0, 1.2f }, { 0, 4.8f }, { 1, 6 }, { 3, 6 }, { 4, 4.8f }, { 4, 1.2f }, { 3, 0 }, { 1, 0 }, kLift, { 1.3f, 3 }, { 2.7f, 3 } };
        constexpr P kLambda[] = { { 0, 0 }, { 2, 6 }, { 4, 0 } };
        constexpr P kXi[] = { { 0, 6 }, { 4, 6 }, kLift, { 0.7f, 3.1f }, { 3.3f, 3.1f }, kLift, { 0, 0 }, { 4, 0 } };
        constexpr P kSigma[] = { { 4, 6 }, { 0, 6 }, { 2.2f, 3 }, { 0, 0 }, { 4, 0 } };
        constexpr P kPsi[] = { { 2.2f, 0 }, { 2.2f, 6 }, kLift, { 0, 6 }, { 0, 3.6f }, { 1, 2.4f }, { 3.4f, 2.4f }, { 4.4f, 3.6f }, { 4.4f, 6 } };
        constexpr P kOmega[] = { { 0, 0 }, { 1.3f, 0 }, { 0, 2.2f }, { 0, 4.8f }, { 1, 6 }, { 3.2f, 6 }, { 4.2f, 4.8f }, { 4.2f, 2.2f }, { 2.9f, 0 }, { 4.2f, 0 } };

        struct GlyphSource
        {
            u32 Code;
            std::span<const P> Points;
        };
        constexpr std::array kGlyphSources = std::to_array<GlyphSource>({
            { 'A', kA },
            { 'B', kB },
            { 'C', kC },
            { 'D', kD },
            { 'E', kE },
            { 'F', kF },
            { 'G', kG },
            { 'H', kH },
            { 'I', kI },
            { 'J', kJ },
            { 'K', kK },
            { 'L', kL },
            { 'M', kM },
            { 'N', kN },
            { 'O', kO },
            { 'P', kP },
            { 'Q', kQ },
            { 'R', kR },
            { 'S', kS },
            { 'T', kT },
            { 'U', kU },
            { 'V', kV },
            { 'W', kW },
            { 'X', kX },
            { 'Y', kY },
            { 'Z', kZ },
            { '0', kO },
            { '1', k1 },
            { '2', k2 },
            { '3', k3 },
            { '4', k4 },
            { '5', k5 },
            { '6', k6 },
            { '7', k7 },
            { '8', k8 },
            { '9', k9 },
            { '-', kDash },
            { '.', kDot },
            { ',', kComma },
            { ':', kColon },
            { ';', kSemicolon },
            { '!', kBang },
            { '?', kQuestion },
            { '\'', kApostrophe },
            { '"', kQuote },
            { '(', kOpen },
            { ')', kClose },
            { '/', kSlash },
            { '+', kPlus },
            { '&', kAnd },
            { '#', kHash },
            { 0x2026, kEllipsis },
            { 0x1E9E, kEszett },
            { 0x00C6, kAsh },
            { 0x0152, kEthel },
            { 0x00DE, kThorn },
            { 0x014A, kEng },
            { '_', kUnderscore },
            { '*', kStar },
            { '=', kEquals },
            { '<', kLess },
            { '>', kGreater },
            { '|', kBar },
            { '\\', kBackslash },
            { '~', kTilde },
            { '^', kHat },
            { '%', kPercent },
            { '$', kDollar },
            { '@', kAt },
            { 0x20AC, kEuro },
            { 0x00B0, kDegree },
            { 0x00B7, kMiddleDot },
            { 0x00A1, kBangDown },
            { 0x00BF, kQuestionDown },
            { 0x0411, kBe },
            { 0x0413, kGhe },
            { 0x0490, kGheUp },
            { 0x0414, kDe },
            { 0x0416, kZhe },
            { 0x0418, kInverseN },
            { 0x041B, kEl },
            { 0x041F, kPe },
            { 0x0423, kCyrillicU },
            { 0x0424, kPhi },
            { 0x0426, kTse },
            { 0x0427, kChe },
            { 0x0428, kSha },
            { 0x0429, kShcha },
            { 0x042A, kHard },
            { 0x042B, kYery },
            { 0x042C, kSoft },
            { 0x042D, kInverseE },
            { 0x042E, kYu },
            { 0x042F, kYa },
            { 0x0402, kDje },
            { 0x0404, kRoundE },
            { 0x0409, kLje },
            { 0x040A, kNje },
            { 0x040B, kTshe },
            { 0x040F, kDzhe },
            { 0x0394, kDelta },
            { 0x0398, kTheta },
            { 0x039B, kLambda },
            { 0x039E, kXi },
            { 0x03A3, kSigma },
            { 0x03A8, kPsi },
            { 0x03A9, kOmega },
        });

        // Cyrillic and Greek capitals that look like one above.
        struct SameShape
        {
            u32 Code;
            u32 As;
        };
        constexpr std::array kSameShapes = std::to_array<SameShape>({
            { 0x0405, 'S' },
            { 0x0406, 'I' },
            { 0x0408, 'J' },
            { 0x0410, 'A' },
            { 0x0412, 'B' },
            { 0x0415, 'E' },
            { 0x0417, '3' },
            { 0x041A, 'K' },
            { 0x041C, 'M' },
            { 0x041D, 'H' },
            { 0x041E, 'O' },
            { 0x0420, 'P' },
            { 0x0421, 'C' },
            { 0x0422, 'T' },
            { 0x0425, 'X' },
            { 0x0391, 'A' },
            { 0x0392, 'B' },
            { 0x0393, 0x0413 },
            { 0x0395, 'E' },
            { 0x0396, 'Z' },
            { 0x0397, 'H' },
            { 0x0399, 'I' },
            { 0x039A, 'K' },
            { 0x039C, 'M' },
            { 0x039D, 'N' },
            { 0x039F, 'O' },
            { 0x03A0, 0x041F },
            { 0x03A1, 'P' },
            { 0x03A4, 'T' },
            { 0x03A5, 'Y' },
            { 0x03A6, 0x0424 },
            { 0x03A7, 'X' },
        });
        constexpr u32 kEllipsisCode = 0x2026;

        enum class Accent : u8
        {
            None,
            Grave,
            Acute,
            Circumflex,
            Tilde,
            Diaeresis,
            Ring,
            Cedilla,
            Ogonek,
            Caron,
            Breve,
            Macron,
            DotAbove,
            DoubleAcute,
            Slash,     // through the whole letter: Ø
            LeftBar,   // through the stem's middle: Đ
            HighBar,   // across the upper half: Ħ
            LeftSlash, // through the stem: Ł
        };

        struct Composed
        {
            u32 Code;
            u32 Base;
            Accent Mark;
        };
        // The accented capitals of Latin-1 and Latin Extended-A, of Romanian, Cyrillic and Greek.
        constexpr std::array kComposed = std::to_array<Composed>({
            { 0x00C0, 'A', Accent::Grave },
            { 0x00C1, 'A', Accent::Acute },
            { 0x00C2, 'A', Accent::Circumflex },
            { 0x00C3, 'A', Accent::Tilde },
            { 0x00C4, 'A', Accent::Diaeresis },
            { 0x00C5, 'A', Accent::Ring },
            { 0x00C7, 'C', Accent::Cedilla },
            { 0x00C8, 'E', Accent::Grave },
            { 0x00C9, 'E', Accent::Acute },
            { 0x00CA, 'E', Accent::Circumflex },
            { 0x00CB, 'E', Accent::Diaeresis },
            { 0x00CC, 'I', Accent::Grave },
            { 0x00CD, 'I', Accent::Acute },
            { 0x00CE, 'I', Accent::Circumflex },
            { 0x00CF, 'I', Accent::Diaeresis },
            { 0x00D0, 'D', Accent::LeftBar },
            { 0x00D1, 'N', Accent::Tilde },
            { 0x00D2, 'O', Accent::Grave },
            { 0x00D3, 'O', Accent::Acute },
            { 0x00D4, 'O', Accent::Circumflex },
            { 0x00D5, 'O', Accent::Tilde },
            { 0x00D6, 'O', Accent::Diaeresis },
            { 0x00D8, 'O', Accent::Slash },
            { 0x00D9, 'U', Accent::Grave },
            { 0x00DA, 'U', Accent::Acute },
            { 0x00DB, 'U', Accent::Circumflex },
            { 0x00DC, 'U', Accent::Diaeresis },
            { 0x00DD, 'Y', Accent::Acute },
            { 0x0100, 'A', Accent::Macron },
            { 0x0102, 'A', Accent::Breve },
            { 0x0104, 'A', Accent::Ogonek },
            { 0x0106, 'C', Accent::Acute },
            { 0x0108, 'C', Accent::Circumflex },
            { 0x010A, 'C', Accent::DotAbove },
            { 0x010C, 'C', Accent::Caron },
            { 0x010E, 'D', Accent::Caron },
            { 0x0110, 'D', Accent::LeftBar },
            { 0x0112, 'E', Accent::Macron },
            { 0x0114, 'E', Accent::Breve },
            { 0x0116, 'E', Accent::DotAbove },
            { 0x0118, 'E', Accent::Ogonek },
            { 0x011A, 'E', Accent::Caron },
            { 0x011C, 'G', Accent::Circumflex },
            { 0x011E, 'G', Accent::Breve },
            { 0x0120, 'G', Accent::DotAbove },
            { 0x0122, 'G', Accent::Cedilla },
            { 0x0124, 'H', Accent::Circumflex },
            { 0x0126, 'H', Accent::HighBar },
            { 0x0128, 'I', Accent::Tilde },
            { 0x012A, 'I', Accent::Macron },
            { 0x012C, 'I', Accent::Breve },
            { 0x012E, 'I', Accent::Ogonek },
            { 0x0130, 'I', Accent::DotAbove },
            { 0x0134, 'J', Accent::Circumflex },
            { 0x0136, 'K', Accent::Cedilla },
            { 0x0139, 'L', Accent::Acute },
            { 0x013B, 'L', Accent::Cedilla },
            { 0x013D, 'L', Accent::Caron },
            { 0x013F, 'L', Accent::DotAbove },
            { 0x0141, 'L', Accent::LeftSlash },
            { 0x0143, 'N', Accent::Acute },
            { 0x0145, 'N', Accent::Cedilla },
            { 0x0147, 'N', Accent::Caron },
            { 0x014C, 'O', Accent::Macron },
            { 0x014E, 'O', Accent::Breve },
            { 0x0150, 'O', Accent::DoubleAcute },
            { 0x0154, 'R', Accent::Acute },
            { 0x0156, 'R', Accent::Cedilla },
            { 0x0158, 'R', Accent::Caron },
            { 0x015A, 'S', Accent::Acute },
            { 0x015C, 'S', Accent::Circumflex },
            { 0x015E, 'S', Accent::Cedilla },
            { 0x0160, 'S', Accent::Caron },
            { 0x0162, 'T', Accent::Cedilla },
            { 0x0164, 'T', Accent::Caron },
            { 0x0166, 'T', Accent::HighBar },
            { 0x0168, 'U', Accent::Tilde },
            { 0x016A, 'U', Accent::Macron },
            { 0x016C, 'U', Accent::Breve },
            { 0x016E, 'U', Accent::Ring },
            { 0x0170, 'U', Accent::DoubleAcute },
            { 0x0172, 'U', Accent::Ogonek },
            { 0x0174, 'W', Accent::Circumflex },
            { 0x0176, 'Y', Accent::Circumflex },
            { 0x0178, 'Y', Accent::Diaeresis },
            { 0x0179, 'Z', Accent::Acute },
            { 0x017B, 'Z', Accent::DotAbove },
            { 0x017D, 'Z', Accent::Caron },
            { 0x0218, 'S', Accent::Cedilla },
            { 0x021A, 'T', Accent::Cedilla },
            { 0x0400, 'E', Accent::Grave },
            { 0x0401, 'E', Accent::Diaeresis },
            { 0x0403, 0x0413, Accent::Acute },
            { 0x0407, 'I', Accent::Diaeresis },
            { 0x040C, 'K', Accent::Acute },
            { 0x040D, 0x0418, Accent::Grave },
            { 0x040E, 0x0423, Accent::Breve },
            { 0x0419, 0x0418, Accent::Breve },
            { 0x03AA, 'I', Accent::Diaeresis },
            { 0x03AB, 'Y', Accent::Diaeresis },
        });

        // A combining mark that follows its letter (a decomposed name).
        Accent CombiningAccent(u32 code)
        {
            switch (code)
            {
                case 0x0300:
                    return Accent::Grave;
                case 0x0301:
                    return Accent::Acute;
                case 0x0302:
                    return Accent::Circumflex;
                case 0x0303:
                    return Accent::Tilde;
                case 0x0304:
                    return Accent::Macron;
                case 0x0306:
                    return Accent::Breve;
                case 0x0307:
                    return Accent::DotAbove;
                case 0x0308:
                    return Accent::Diaeresis;
                case 0x030A:
                    return Accent::Ring;
                case 0x030B:
                    return Accent::DoubleAcute;
                case 0x030C:
                    return Accent::Caron;
                case 0x0326: // comma below
                case 0x0327:
                    return Accent::Cedilla;
                case 0x0328:
                    return Accent::Ogonek;
                default:
                    return Accent::None;
            }
        }

        // Greek capitals carry no tonos.
        u32 GreekCapital(u32 code)
        {
            switch (code)
            {
                case 0x0386:
                case 0x03AC:
                    return 0x0391;
                case 0x0388:
                case 0x03AD:
                    return 0x0395;
                case 0x0389:
                case 0x03AE:
                    return 0x0397;
                case 0x038A:
                case 0x03AF:
                    return 0x0399;
                case 0x038C:
                case 0x03CC:
                    return 0x039F;
                case 0x038E:
                case 0x03CD:
                    return 0x03A5;
                case 0x038F:
                case 0x03CE:
                    return 0x03A9;
                case 0x0390:
                    return 0x03AA;
                case 0x03B0:
                    return 0x03AB;
                case 0x03C2: // final sigma
                    return 0x03A3;
                default:
                    return code >= 0x03B1 && code <= 0x03CB ? code - 0x20 : code;
            }
        }

        u32 Capital(u32 code)
        {
            if (code >= 'a' && code <= 'z')
                return code - 0x20;
            if (code >= 0x0386 && code <= 0x03CE)
                return GreekCapital(code);
            if (code >= 0x0430 && code <= 0x044F)
                return code - 0x20;
            if (code >= 0x0450 && code <= 0x045F)
                return code - 0x50;
            if (code >= 0x00E0 && code <= 0x00FE && code != 0x00F7)
                return code - 0x20;
            switch (code)
            {
                case 0x00DF: // sharp s
                    return 0x1E9E;
                case 0x00FF:
                    return 0x0178;
                case 0x0131: // dotless i
                    return 'I';
                case 0x0138: // kra
                    return 'K';
                case 0x0149: // 'n
                    return 'N';
                case 0x017F: // long s
                    return 'S';
                default:
                    break;
            }
            const bool evenCapital = (code >= 0x0100 && code <= 0x0137) || (code >= 0x014A && code <= 0x0177) || (code >= 0x0218 && code <= 0x021B) ||
                                     code == 0x0491;
            const bool oddCapital = (code >= 0x0139 && code <= 0x0148) || (code >= 0x0179 && code <= 0x017E);
            if (evenCapital)
                return code & ~1u;
            if (oddCapital)
                return (code & 1u) != 0 ? code : code - 1;
            return code;
        }

        u32 Punctuation(u32 code)
        {
            switch (code)
            {
                case 0x2010:
                case 0x2011:
                case 0x2012:
                case 0x2013:
                case 0x2014:
                case 0x2212:
                    return '-';
                case 0x2018:
                case 0x2019:
                case 0x00B4:
                case '`':
                    return '\'';
                case 0x201C:
                case 0x201D:
                case 0x201E:
                case 0x00AB:
                case 0x00BB:
                    return '"';
                case 0x00D7:
                    return 'X';
                case '[':
                case '{':
                    return '(';
                case ']':
                case '}':
                    return ')';
                case 0x201A:
                    return ',';
                case 0x2022:
                    return 0x00B7;
                default:
                    return code;
            }
        }

        struct Letter
        {
            u32 Base = ' ';
            Accent Mark = Accent::None;

            [[nodiscard]] bool IsSpace() const
            {
                return Base == ' ';
            }
        };

        bool HasGlyph(u32 code)
        {
            return std::ranges::any_of(kGlyphSources, [code](const GlyphSource& source)
                                       { return source.Code == code; });
        }

        // The capitals to paint: spaces single and only between words.
        TArray<Letter> Read(std::string_view text)
        {
            TArray<Letter> letters;
            const auto space = [&]()
            {
                if (!letters.IsEmpty() && !letters.Last().IsSpace())
                    letters.Add({});
            };
            for (sizet at = 0; at < text.size();)
            {
                u32 code = 0;
                sizet advance = 1;
                UTF8::DecodeCodepoint(text, at, code, advance);
                at += advance;
                if (code <= ' ' || code == 0x00A0 || code == 0x202F)
                {
                    space();
                    continue;
                }
                if (const auto mark = CombiningAccent(code); mark != Accent::None)
                {
                    if (!letters.IsEmpty() && !letters.Last().IsSpace())
                        letters.Last().Mark = mark;
                    continue;
                }
                if (code == 0x00AD || code == 0x200B || code == 0x200C || code == 0x200D || code == 0xFEFF)
                    continue; // invisible
                code = Punctuation(Capital(code));
                if (code == 0x0132) // IJ
                {
                    letters.Add({ 'I' });
                    letters.Add({ 'J' });
                    continue;
                }
                const auto composed = std::ranges::find(kComposed, code, &Composed::Code);
                if (composed != kComposed.end())
                {
                    letters.Add({ composed->Base, composed->Mark });
                    continue;
                }
                if (const auto shape = std::ranges::find(kSameShapes, code, &SameShape::Code); shape != kSameShapes.end())
                    code = shape->As;
                letters.Add({ HasGlyph(code) ? code : static_cast<u32>('?') });
            }
            if (!letters.IsEmpty() && letters.Last().IsSpace())
                letters.Pop();
            return letters;
        }

        // One letter's brush strokes in glyph units, its corners rounded as the painter's are.
        struct Glyph
        {
            TArray<Segment> Strokes;
            f32 Left = 0.0f;
            f32 Width = 0.0f;
            f32 Bottom = 0.0f;
            f32 Top = kCapUnits;
        };

        // A stroke with its gentle corners turned into curves; right and sharp angles stay
        // corners (_rounded in kestrel_scans.py).
        void AddStroke(Glyph& glyph, std::span<const P> points)
        {
            const sizet count = points.size();
            if (count < 2)
                return;
            const auto at = [&](sizet i)
            { return glm::vec2(points[i].X, points[i].Y); };
            const bool closed = glm::length(at(0) - at(count - 1)) < 1e-4f;
            TArray<glm::vec2> line;
            if (!closed)
                line.Add(at(0));
            for (sizet i = closed ? 0 : 1; i + 1 < count; ++i)
            {
                const glm::vec2 a = i > 0 ? at(i - 1) : at(count - 2);
                const glm::vec2 b = at(i);
                const glm::vec2 c = at(i + 1);
                const glm::vec2 u = b - a;
                const glm::vec2 v = c - b;
                if (glm::dot(u, v) < 0.25f * glm::length(u) * glm::length(v))
                {
                    line.Add(b);
                    continue;
                }
                constexpr i32 steps = 6;
                for (i32 step = 0; step <= steps; ++step)
                {
                    const f32 s = static_cast<f32>(step) / static_cast<f32>(steps);
                    line.Add((1 - s) * (1 - s) * (a + b) * 0.5f + 2 * s * (1 - s) * b + s * s * (b + c) * 0.5f);
                }
            }
            line.Add(closed ? line[0] : at(count - 1));
            for (i32 i = 1; i < line.Num(); ++i)
                glyph.Strokes.Add({ line[i - 1], line[i] });
        }

        void AddStrokes(Glyph& glyph, std::span<const P> points)
        {
            sizet begin = 0;
            for (sizet i = 0; i <= points.size(); ++i)
            {
                if (i < points.size() && points[i].X > kLift.X + 1.0f)
                    continue;
                AddStroke(glyph, points.subspan(begin, i - begin));
                begin = i + 1;
            }
        }

        // `c` is the letter's middle, `r` its right edge.
        void AddAccent(Glyph& glyph, Accent mark, f32 c, f32 r)
        {
            const auto draw = [&](std::initializer_list<P> points)
            { AddStrokes(glyph, { points.begin(), points.size() }); };
            switch (mark)
            {
                case Accent::None:
                    break;
                case Accent::Grave:
                    draw({ { c - 0.9f, 8.1f }, { c + 0.4f, 7.2f } });
                    break;
                case Accent::Acute:
                    draw({ { c - 0.4f, 7.2f }, { c + 0.9f, 8.1f } });
                    break;
                case Accent::Circumflex:
                    draw({ { c - 1.1f, 7.1f }, { c, 8.0f }, { c + 1.1f, 7.1f } });
                    break;
                case Accent::Caron:
                    draw({ { c - 1.1f, 8.0f }, { c, 7.1f }, { c + 1.1f, 8.0f } });
                    break;
                case Accent::Tilde:
                    draw({ { c - 1.3f, 7.2f }, { c - 0.6f, 7.8f }, { c + 0.6f, 7.2f }, { c + 1.3f, 7.8f } });
                    break;
                case Accent::Diaeresis:
                    draw({ { c - 1.0f, 7.4f }, { c - 0.95f, 7.4f }, kLift, { c + 1.0f, 7.4f }, { c + 0.95f, 7.4f } });
                    break;
                case Accent::Ring: // wide enough to stay open under the brush
                    draw({ { c - 0.4f, 7.0f }, { c - 1.0f, 7.55f }, { c - 1.0f, 8.25f }, { c - 0.4f, 8.8f }, { c + 0.4f, 8.8f }, { c + 1.0f, 8.25f }, { c + 1.0f, 7.55f }, { c + 0.4f, 7.0f }, { c - 0.4f, 7.0f } });
                    break;
                case Accent::Breve:
                    draw({ { c - 1.1f, 8.0f }, { c - 0.6f, 7.2f }, { c + 0.6f, 7.2f }, { c + 1.1f, 8.0f } });
                    break;
                case Accent::Macron:
                    draw({ { c - 1.1f, 7.5f }, { c + 1.1f, 7.5f } });
                    break;
                case Accent::DotAbove:
                    draw({ { c, 7.5f }, { c + 0.05f, 7.5f } });
                    break;
                case Accent::DoubleAcute:
                    draw({ { c - 1.1f, 7.2f }, { c - 0.2f, 8.1f }, kLift, { c + 0.4f, 7.2f }, { c + 1.3f, 8.1f } });
                    break;
                case Accent::Cedilla:
                    draw({ { c, 0.0f }, { c, -0.7f }, { c + 0.6f, -1.1f }, { c + 0.2f, -1.7f }, { c - 0.6f, -1.6f } });
                    break;
                case Accent::Ogonek:
                    draw({ { r - 0.2f, 0.0f }, { r - 0.9f, -0.9f }, { r - 0.5f, -1.5f }, { r + 0.2f, -1.4f } });
                    break;
                case Accent::Slash:
                    draw({ { -0.2f, -0.4f }, { r + 0.2f, 6.4f } });
                    break;
                case Accent::LeftBar:
                    draw({ { -0.8f, 3.1f }, { 1.6f, 3.1f } });
                    break;
                case Accent::HighBar:
                    draw({ { c - 1.8f, 4.4f }, { c + 1.8f, 4.4f } });
                    break;
                case Accent::LeftSlash:
                    draw({ { -0.8f, 2.2f }, { 1.6f, 3.8f } });
                    break;
            }
        }

        Glyph BuildGlyph(Letter letter)
        {
            Glyph glyph;
            const auto source = std::ranges::find(kGlyphSources, letter.Base, &GlyphSource::Code);
            if (source == kGlyphSources.end())
                return glyph;
            AddStrokes(glyph, source->Points);
            // The width comes from the letter as drawn, with the corners it was given.
            f32 left = std::numeric_limits<f32>::max();
            f32 right = std::numeric_limits<f32>::lowest();
            const auto widen = [&](std::span<const P> points)
            {
                for (const P& p : points)
                {
                    if (p.X <= kLift.X + 1.0f)
                        continue;
                    left = std::min(left, p.X);
                    right = std::max(right, p.X);
                }
            };
            widen(source->Points);
            const f32 centre = 0.5f * (left + right);
            const f32 edge = right;
            AddAccent(glyph, letter.Mark, centre, edge);
            for (const Segment& stroke : glyph.Strokes)
            {
                left = std::min({ left, stroke.A.x, stroke.B.x });
                right = std::max({ right, stroke.A.x, stroke.B.x });
                glyph.Bottom = std::min({ glyph.Bottom, stroke.A.y, stroke.B.y });
                glyph.Top = std::max({ glyph.Top, stroke.A.y, stroke.B.y });
            }
            glyph.Left = left;
            glyph.Width = right - left;
            return glyph;
        }

        // Between two letters, and a word space, in glyph units (letters() in kestrel_slope_sheets.py).
        constexpr f32 kSpacing = 1.75f;
        constexpr f32 kWordSpace = 2.2f;
        // The brush's width by the capitals' height.
        constexpr f32 kBrush = 0.1875f;
        // How far a painter narrows letters, and how far the capitals shrink before the next resort.
        constexpr f32 kNarrowest = 0.70f;
        constexpr f32 kSmallestLine = 0.70f;
        constexpr f32 kSmallestOnly = 0.50f; // where there is no second line: a number
        constexpr f32 kSmallestOfTwo = 0.38f;
        constexpr f32 kShrinkStep = 0.95f;
        // Between two lines, by the capitals' height: less where accents fill the gap.
        constexpr f32 kLineGap = 0.30f;
        constexpr f32 kAccentGap = 0.12f;
        // The share of the field's width a text may take.
        constexpr f32 kFieldShare = 0.96f;

        using Glyphs = std::unordered_map<u64, Glyph>;

        const Glyph& GlyphOf(Glyphs& glyphs, Letter letter)
        {
            const u64 key = (static_cast<u64>(letter.Base) << 8) | static_cast<u64>(letter.Mark);
            auto it = glyphs.find(key);
            if (it == glyphs.end())
                it = glyphs.emplace(key, BuildGlyph(letter)).first;
            return it->second;
        }

        struct LineBox
        {
            f32 Width = 0.0f;
            f32 Bottom = 0.0f;
            f32 Top = kCapUnits;
        };

        LineBox Measure(Glyphs& glyphs, std::span<const Letter> line)
        {
            LineBox box;
            for (const Letter letter : line)
            {
                if (letter.IsSpace())
                {
                    box.Width += kWordSpace;
                    continue;
                }
                const Glyph& glyph = GlyphOf(glyphs, letter);
                box.Width += glyph.Width + kSpacing;
                box.Bottom = std::min(box.Bottom, glyph.Bottom);
                box.Top = std::max(box.Top, glyph.Top);
            }
            box.Width = std::max(0.0f, box.Width - kSpacing);
            return box;
        }

        // The lines as painted with capitals of `cap`: empty when they do not fit.
        std::optional<Lettering> Set(Glyphs& glyphs, std::span<const std::span<const Letter>> lines, glm::vec2 size, f32 cap)
        {
            const f32 unit = cap / kCapUnits;
            const f32 brush = cap * kBrush;
            const f32 room = size.x * kFieldShare - brush;
            std::array<LineBox, 2> boxes;
            f32 total = brush;
            f32 squeeze = 1.0f;
            for (sizet i = 0; i < lines.size(); ++i)
            {
                boxes[i] = Measure(glyphs, lines[i]);
                if (boxes[i].Width > 0.0f)
                    squeeze = std::min(squeeze, room / (boxes[i].Width * unit));
                total += (boxes[i].Top - boxes[i].Bottom) * unit;
            }
            const f32 gap = lines.size() < 2 ? 0.0f
                                             : cap * std::max(kAccentGap, kLineGap - (boxes[1].Top - kCapUnits - boxes[0].Bottom) / kCapUnits);
            total += static_cast<f32>(lines.size() - 1) * (gap + brush);
            if (squeeze < kNarrowest || total > size.y)
                return {};

            Lettering out;
            out.Radius = 0.5f * brush;
            out.CapHeight = cap;
            out.Lines = static_cast<u32>(lines.size());
            // The capitals sit in the field's middle; an accent moves them only as far as it must.
            const f32 inner = 0.5f * (size.y - brush);
            const f32 block = total - brush;
            const LineBox& first = boxes[0];
            const LineBox& last = boxes[lines.size() - 1];
            const f32 capsMiddle = 0.5f * (first.Top - kCapUnits + last.Bottom) * unit;
            const f32 top = std::clamp(0.5f * block + capsMiddle, std::min(block - inner, inner), inner);
            f32 y = top;
            for (sizet i = 0; i < lines.size(); ++i)
            {
                const f32 baseline = y - boxes[i].Top * unit;
                f32 x = -0.5f * boxes[i].Width * unit * squeeze;
                for (const Letter letter : lines[i])
                {
                    if (letter.IsSpace())
                    {
                        x += kWordSpace * unit * squeeze;
                        continue;
                    }
                    const Glyph& glyph = GlyphOf(glyphs, letter);
                    const auto place = [&](glm::vec2 p)
                    { return glm::vec2(x + (p.x - glyph.Left) * unit * squeeze, baseline + p.y * unit); };
                    for (const Segment& stroke : glyph.Strokes)
                        out.Strokes.Add({ place(stroke.A), place(stroke.B) });
                    x += (glyph.Width + kSpacing) * unit * squeeze;
                }
                y = baseline + boxes[i].Bottom * unit - gap - brush;
            }
            return out;
        }

        std::optional<Lettering> ShrinkToFit(Glyphs& glyphs, std::span<const std::span<const Letter>> lines, glm::vec2 size, f32 cap,
                                             f32 smallest)
        {
            for (f32 height = cap; height >= smallest; height *= kShrinkStep)
            {
                if (auto set = Set(glyphs, lines, size, height))
                    return set;
            }
            return {};
        }

        // Where the second line may begin, best first: between words or after a hyphen, the
        // more even the better. `keep` and `next` leave a space out of both lines.
        struct Break
        {
            i32 Keep = 0;
            i32 Next = 0;
            f32 Wider = 0.0f;
        };
        TArray<Break> Breaks(Glyphs& glyphs, const TArray<Letter>& letters)
        {
            TArray<Break> breaks;
            const std::span all(letters.GetData(), static_cast<sizet>(letters.Num()));
            for (i32 i = 1; i + 1 < letters.Num(); ++i)
            {
                const bool space = letters[i].IsSpace();
                if (!space && letters[i].Base != '-')
                    continue;
                Break at{ space ? i : i + 1, i + 1 };
                if (letters[at.Next].IsSpace())
                    continue; // the space itself is the break
                at.Wider = std::max(Measure(glyphs, all.first(static_cast<sizet>(at.Keep))).Width,
                                    Measure(glyphs, all.subspan(static_cast<sizet>(at.Next))).Width);
                breaks.Add(at);
            }
            std::ranges::stable_sort(breaks, {}, &Break::Wider);
            return breaks;
        }

        std::optional<Lettering> SetTwoLines(Glyphs& glyphs, const TArray<Letter>& letters, glm::vec2 size, f32 cap, f32 smallest)
        {
            const std::span all(letters.GetData(), static_cast<sizet>(letters.Num()));
            const auto set = [&](std::span<const Letter> first, std::span<const Letter> second)
            {
                const std::array<std::span<const Letter>, 2> lines{ first, second };
                return ShrinkToFit(glyphs, lines, size, cap, smallest);
            };
            if (const auto breaks = Breaks(glyphs, letters); !breaks.IsEmpty())
            {
                if (auto lines = set(all.first(static_cast<sizet>(breaks[0].Keep)), all.subspan(static_cast<sizet>(breaks[0].Next))))
                    return lines;
            }
            // One word is too long for a line: divide it, nearest the middle, never leaving
            // fewer than three letters on either side.
            constexpr i32 fewest = 3;
            const i32 count = letters.Num();
            const auto inWord = [&](i32 at)
            {
                for (i32 i = at - fewest; i < at + fewest; ++i)
                {
                    if (i < 0 || i >= count || letters[i].IsSpace() || letters[i].Base == '-')
                        return false;
                }
                return true;
            };
            const i32 middle = count / 2;
            for (i32 away = 0; away <= count / 4; ++away)
            {
                for (const i32 at : { middle + away, middle - away })
                {
                    if (!inWord(at))
                        continue;
                    TArray<Letter> first;
                    first.Append(letters.GetData(), at);
                    first.Add({ static_cast<u32>('-') });
                    return set({ first.GetData(), static_cast<sizet>(first.Num()) }, all.subspan(static_cast<sizet>(at)));
                }
            }
            return {};
        }
    } // namespace

    glm::vec4 Lettering::Bounds() const
    {
        if (Strokes.IsEmpty())
            return glm::vec4(0.0f);
        glm::vec2 low(std::numeric_limits<f32>::max());
        glm::vec2 high(std::numeric_limits<f32>::lowest());
        for (const Segment& stroke : Strokes)
        {
            low = glm::min(low, glm::min(stroke.A, stroke.B));
            high = glm::max(high, glm::max(stroke.A, stroke.B));
        }
        return { low - Radius, high + Radius };
    }

    Lettering LayOutText(std::string_view text, glm::vec2 size, f32 capHeight, u32 maxLines)
    {
        if (!std::isfinite(size.x) || !std::isfinite(size.y) || !std::isfinite(capHeight) || size.x <= 0.0f || size.y <= 0.0f || capHeight <= 0.0f)
            return {};
        auto letters = Read(text);
        if (letters.IsEmpty())
            return {};
        Glyphs glyphs;
        const auto oneLine = [&](const TArray<Letter>& all)
        {
            const std::array<std::span<const Letter>, 1> lines{ std::span(all.GetData(), static_cast<sizet>(all.Num())) };
            return ShrinkToFit(glyphs, lines, size, capHeight, (maxLines < 2 ? kSmallestOnly : kSmallestLine) * capHeight);
        };
        const auto attempt = [&](const TArray<Letter>& all) -> std::optional<Lettering>
        {
            if (auto set = oneLine(all))
                return set;
            if (maxLines < 2)
                return {};
            return SetTwoLines(glyphs, all, size, kSmallestLine * capHeight, kSmallestOfTwo * capHeight);
        };
        if (auto set = attempt(letters))
            return *set;
        while (letters.Num() > 1)
        {
            letters.Pop();
            while (letters.Num() > 1 && (letters.Last().IsSpace() || letters.Last().Base == '-'))
                letters.Pop();
            auto shortened = letters;
            shortened.Add({ kEllipsisCode });
            if (auto set = attempt(shortened))
            {
                set->Shortened = true;
                return *set;
            }
        }
        return {};
    }

    void PaintMask(const Lettering& lettering, const MaskPlacement& placement, u32 width, u32 height, std::span<u8> mask)
    {
        const f32 determinant = placement.StepX.x * placement.StepY.y - placement.StepX.y * placement.StepY.x;
        if (mask.size() < static_cast<sizet>(width) * height || !(std::abs(determinant) > 1e-12f))
            return;
        const auto toTexel = [&](glm::vec2 p)
        {
            const glm::vec2 d = p - placement.Origin;
            return glm::vec2(d.x * placement.StepY.y - d.y * placement.StepY.x, d.y * placement.StepX.x - d.x * placement.StepX.y) / determinant;
        };
        const f32 texel = std::sqrt(std::abs(determinant));
        const f32 reach = lettering.Radius / std::min(glm::length(placement.StepX), glm::length(placement.StepY)) + 1.5f;
        for (const Segment& stroke : lettering.Strokes)
        {
            const glm::vec2 a = toTexel(stroke.A);
            const glm::vec2 b = toTexel(stroke.B);
            const glm::vec2 low = glm::floor(glm::min(a, b) - reach);
            const glm::vec2 high = glm::ceil(glm::max(a, b) + reach);
            const auto x0 = static_cast<u32>(std::clamp(low.x, 0.0f, static_cast<f32>(width)));
            const auto x1 = static_cast<u32>(std::clamp(high.x, 0.0f, static_cast<f32>(width)));
            const auto y0 = static_cast<u32>(std::clamp(low.y, 0.0f, static_cast<f32>(height)));
            const auto y1 = static_cast<u32>(std::clamp(high.y, 0.0f, static_cast<f32>(height)));
            const glm::vec2 along = stroke.B - stroke.A;
            const f32 lengthSquared = glm::dot(along, along);
            for (u32 y = y0; y < y1; ++y)
            {
                for (u32 x = x0; x < x1; ++x)
                {
                    const glm::vec2 p = placement.Origin + (static_cast<f32>(x) + 0.5f) * placement.StepX + (static_cast<f32>(y) + 0.5f) * placement.StepY;
                    const f32 t = lengthSquared > 1e-14f ? std::clamp(glm::dot(p - stroke.A, along) / lengthSquared, 0.0f, 1.0f) : 0.0f;
                    const f32 distance = glm::length(p - stroke.A - t * along);
                    const f32 cover = std::clamp(0.5f + (lettering.Radius - distance) / texel, 0.0f, 1.0f);
                    auto& out = mask[static_cast<sizet>(y) * width + x];
                    out = std::max(out, static_cast<u8>(std::lround(cover * 255.0f)));
                }
            }
        }
    }
} // namespace Kestrel::Signs
