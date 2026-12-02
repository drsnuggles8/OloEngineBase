#include "OloEnginePCH.h"
#include "OloEngine/Asset/Interchange/Alembic/AlembicGroomImporter.h"
#include "OloEngine/Asset/Interchange/Alembic/AlembicTraversal.h"

#if defined(OLO_WITH_ALEMBIC)

#include "OloEngine/Core/FileSystem.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Groom/GroomBuilder.h"
#include "OloEngine/Groom/GroomCoat.h"
#include "OloEngine/Groom/GroomCooker.h"

#include <Alembic/Abc/All.h>
#include <Alembic/AbcCoreFactory/All.h>
#include <Alembic/AbcGeom/All.h>

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <format>
#include <fstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace OloEngine
{
    namespace
    {
        namespace Abc = Alembic::Abc;
        namespace AbcG = Alembic::AbcGeom;
        namespace AbcF = Alembic::AbcCoreFactory;

        // Object-hierarchy nesting is a property of the INPUT archive, and both
        // traversals below recurse once per level. A deeply nested archive would
        // exhaust the stack, and a stack overflow is not something the try/catch
        // in Import can turn into a rejection — the process just dies. So depth
        // is bounded and reported like every other malformed-input case. 256 is
        // far past any DCC's export nesting (a groom is typically xform/curves,
        // two levels).
        constexpr u32 kMaxTraversalDepth = 256;

        constexpr const char* kGuideParamName = "groom_guide";
        constexpr const char* kGroupParamName = "groom_group";
        // Issue #1251. A GroomCoatRole per curve, constant within a group — see
        // the header's convention note for why a mixed group is a rejection.
        constexpr const char* kRoleParamName = "groom_role";
        constexpr const char* kGroomParamPrefix = "groom_";
        // Issue #1533: the same data as USER PROPERTIES, the one channel
        // Blender's exporter gives hair curves (see the header's convention).
        constexpr const char* kRootUVPropertyName = "groom_root_uv";
        // Issue #1558: the card tier the archive's author chose (see the header).
        constexpr const char* kCardCellPropertyName = "groom_card_cell_size";
        constexpr const char* kCardPointsPropertyName = "groom_card_points";

        // Accumulated across the whole archive. `Failed` short-circuits the
        // traversal: the first rejection is the one reported, and no later prim
        // can overwrite it with a less specific message.
        struct GroomTraversalState
        {
            GroomBuilder Builder;
            u32 PrimsRead = 0;
            u32 CurvesRead = 0;
            bool AnyBasisSeen = false;
            GroomCurveBasis Basis = GroomCurveBasis::Linear;
            bool WarnedMissingWidths = false;
            bool WarnedMissingUVs = false;
            bool NotedWidthScopeByCount = false;
            bool Failed = false;
            std::string Diagnostic;
            std::vector<std::string> Warnings;
            // The card tier the archive authors, and the first prim that did.
            std::optional<f32> CardCellSize;
            std::optional<u32> CardPoints;
            std::string CardPrim;

            void Warn(std::string warning)
            {
                Warnings.push_back(std::move(warning));
            }

            void Fail(std::string diagnostic)
            {
                if (!Failed)
                {
                    Failed = true;
                    Diagnostic = std::move(diagnostic);
                }
            }
        };

        // Alembic uses the row-vector convention (point * matrix), matching
        // AlembicMeshImporter. Keeping the math in Imath avoids the glm
        // column-vector mismatch entirely.
        glm::vec3 TransformPoint(const Imath::M44d& xf, const Imath::V3f& p)
        {
            Imath::V3d out;
            xf.multVecMatrix(Imath::V3d(p.x, p.y, p.z), out);
            return { static_cast<f32>(out.x), static_cast<f32>(out.y), static_cast<f32>(out.z) };
        }

        // The scalar a width is multiplied by under `xf`. The mean of the three
        // basis-vector lengths: exact for a uniform scale, and the least
        // surprising single number for a non-uniform one (which the caller logs
        // rather than silently accepting as exact).
        f32 WidthScaleOf(const Imath::M44d& xf, bool& outNonUniform)
        {
            const Imath::V3d x(xf[0][0], xf[0][1], xf[0][2]);
            const Imath::V3d y(xf[1][0], xf[1][1], xf[1][2]);
            const Imath::V3d z(xf[2][0], xf[2][1], xf[2][2]);
            const f64 lx = x.length();
            const f64 ly = y.length();
            const f64 lz = z.length();
            const f64 maxLen = std::max({ lx, ly, lz });
            const f64 minLen = std::min({ lx, ly, lz });
            outNonUniform = (maxLen - minLen) > (1e-6 * std::max(1.0, maxLen));
            return static_cast<f32>((lx + ly + lz) / 3.0);
        }

        [[nodiscard]] const char* ScopeName(AbcG::GeometryScope scope)
        {
            switch (scope)
            {
                case AbcG::kConstantScope:
                    return "constant";
                case AbcG::kUniformScope:
                    return "uniform";
                case AbcG::kVaryingScope:
                    return "varying";
                case AbcG::kVertexScope:
                    return "vertex";
                case AbcG::kFacevaryingScope:
                    return "facevarying";
                case AbcG::kUnknownScope:
                default:
                    return "unknown";
            }
        }

        // Rejects any arbGeomParam this build does not implement, so authored
        // groom intent can never be silently dropped (AC 3). Non-`groom_`
        // params belong to the DCC, not to us, and are only listed.
        void CheckArbGeomParams(GroomTraversalState& state, const Abc::ICompoundProperty& arbGeomParams,
                                const std::string& primPath)
        {
            if (!arbGeomParams.valid())
            {
                return;
            }
            for (sizet i = 0; i < arbGeomParams.getNumProperties(); ++i)
            {
                const Abc::PropertyHeader& header = arbGeomParams.getPropertyHeader(i);
                const std::string& name = header.getName();
                if (!name.starts_with(kGroomParamPrefix))
                {
                    OLO_CORE_TRACE("AlembicGroomImporter: '{}' carries arbGeomParam '{}', which is not groom data — ignored.",
                                   primPath, name);
                    continue;
                }
                if (name == kGuideParamName || name == kGroupParamName || name == kRoleParamName)
                {
                    continue;
                }
                state.Fail(std::format("'{}' carries the groom attribute '{}', which this build does not implement. "
                                       "Importing without it would silently drop authored groom intent; remove the "
                                       "attribute or use a build that supports it.",
                                       primPath, name));
                return;
            }
        }

        // Reads an optional uniform int32 arbGeomParam into `out` (one value
        // per curve). Returns false (and fails the traversal) when the param
        // exists but is not the uniform int32 this convention requires.
        [[nodiscard]] bool ReadUniformIntParam(GroomTraversalState& state, const Abc::ICompoundProperty& arbGeomParams,
                                               const char* name, sizet expectedCount, const std::string& primPath,
                                               std::vector<i32>& out)
        {
            out.clear();
            if (!arbGeomParams.valid() || !arbGeomParams.getPropertyHeader(name))
            {
                return true; // absent is legal
            }

            AbcG::IInt32GeomParam param(arbGeomParams, name);
            if (!param.valid())
            {
                state.Fail(std::format("'{}' attribute '{}' is not an int32 geometry parameter", primPath, name));
                return false;
            }
            if (param.getScope() != AbcG::kUniformScope)
            {
                state.Fail(std::format("'{}' attribute '{}' has {} scope; this convention requires uniform scope "
                                       "(one value per curve)",
                                       primPath, name, ScopeName(param.getScope())));
                return false;
            }

            AbcG::IInt32GeomParam::Sample sample;
            param.getExpanded(sample, Abc::ISampleSelector(Abc::index_t(0)));
            const Abc::Int32ArraySamplePtr values = sample.getVals();
            if (!values || values->size() != expectedCount)
            {
                state.Fail(std::format("'{}' attribute '{}' holds {} values but the prim has {} curves",
                                       primPath, name, values ? values->size() : 0, expectedCount));
                return false;
            }

            out.assign(values->get(), values->get() + values->size());
            return true;
        }

        // Reads a `.userProperties` entry as numbers, whatever integer or float
        // POD and whichever shape the DCC wrote it in: Blender writes every
        // custom property as an ARRAY (an int as int32[1], a float as
        // float64[1]); another DCC may write a scalar.
        [[nodiscard]] bool ReadUserNumbers(const Abc::ICompoundProperty& props, const Abc::PropertyHeader& header,
                                           std::vector<f64>& out, std::string& outWhy)
        {
            namespace Util = Alembic::Util;
            out.clear();
            const Util::PlainOldDataType pod = header.getDataType().getPod();
            const sizet extent = header.getDataType().getExtent();
            const auto append = [&](const void* data, sizet count) -> bool
            {
                out.reserve(out.size() + count);
                for (sizet i = 0; i < count; ++i)
                {
                    switch (pod)
                    {
                        case Util::kInt8POD:
                            out.push_back(static_cast<const i8*>(data)[i]);
                            break;
                        case Util::kUint8POD:
                            out.push_back(static_cast<const u8*>(data)[i]);
                            break;
                        case Util::kInt16POD:
                            out.push_back(static_cast<const i16*>(data)[i]);
                            break;
                        case Util::kUint16POD:
                            out.push_back(static_cast<const u16*>(data)[i]);
                            break;
                        case Util::kInt32POD:
                            out.push_back(static_cast<const i32*>(data)[i]);
                            break;
                        case Util::kUint32POD:
                            out.push_back(static_cast<const u32*>(data)[i]);
                            break;
                        case Util::kFloat32POD:
                            out.push_back(static_cast<const f32*>(data)[i]);
                            break;
                        case Util::kFloat64POD:
                            out.push_back(static_cast<const f64*>(data)[i]);
                            break;
                        default:
                            outWhy = std::format("holds {} values, not integers or floats", Util::PODName(pod));
                            return false;
                    }
                }
                return true;
            };
            if (header.isArray())
            {
                Abc::IArrayProperty prop(props, header.getName());
                Abc::ArraySamplePtr sample;
                prop.get(sample, Abc::ISampleSelector(Abc::index_t(0)));
                if (!sample)
                {
                    outWhy = "has no sample";
                    return false;
                }
                return append(sample->getData(), sample->size() * extent);
            }
            if (header.isScalar())
            {
                Abc::IScalarProperty prop(props, header.getName());
                std::vector<std::byte> buffer(Util::PODNumBytes(pod) * extent);
                prop.get(buffer.data(), Abc::ISampleSelector(Abc::index_t(0)));
                return append(buffer.data(), extent);
            }
            outWhy = "is a compound property, not a value";
            return false;
        }

        // What a prim's USER PROPERTIES author (see the header's convention).
        struct PrimUserGroomData
        {
            std::vector<i32> Guides;        // per curve, empty when not authored
            std::vector<glm::vec2> RootUVs; // per curve, empty when not authored
            bool AnyCoat = false;           // any group-coat field authored
            bool HasRole = false;
            GroomCoatGroupDesc Coat;
            std::optional<f32> CardCellSize; // the archive's card tier, when this prim authors it
            std::optional<u32> CardPoints;
        };

        // Reads every `groom_` user property of one ICurves prim, and REJECTS any
        // it does not implement -- the arbGeomParam rule, for the same reason.
        [[nodiscard]] bool ReadGroomUserProperties(GroomTraversalState& state, const Abc::ICompoundProperty& props,
                                                   sizet curveCount, const std::string& primPath, PrimUserGroomData& out)
        {
            if (!props.valid())
            {
                return true;
            }
            struct CoatField
            {
                const char* Name;
                sizet Arity;
                f32* Target;
            };
            GroomCoatGroupDesc& c = out.Coat;
            const CoatField coatFields[] = {
                { "groom_tint", 3u, &c.Tint.x },
                { "groom_tip_tint", 3u, &c.TipTint.x },
                { "groom_density", 1u, &c.Density },
                { "groom_length", 1u, &c.Length },
                { "groom_width", 1u, &c.Width },
                { "groom_clump", 1u, &c.Clump },
                { "groom_curl_radius", 1u, &c.CurlRadius },
                { "groom_curl_frequency", 1u, &c.CurlFrequency },
                { "groom_wave_amplitude", 1u, &c.WaveAmplitude },
                { "groom_wave_frequency", 1u, &c.WaveFrequency },
                { "groom_stiffness", 1u, &c.StiffnessScale },
            };
            std::vector<f64> values;
            std::string why;
            for (sizet i = 0; i < props.getNumProperties(); ++i)
            {
                const Abc::PropertyHeader& header = props.getPropertyHeader(i);
                const std::string& name = header.getName();
                if (!name.starts_with(kGroomParamPrefix))
                {
                    continue; // the DCC's own bookkeeping (Blender's "blender:resolution")
                }
                if (!ReadUserNumbers(props, header, values, why))
                {
                    state.Fail(std::format("'{}' user property '{}' {}", primPath, name, why));
                    return false;
                }
                if (name == kGuideParamName)
                {
                    if (values.size() != curveCount)
                    {
                        state.Fail(std::format("'{}' user property '{}' holds {} values but the prim has {} curves",
                                               primPath, name, values.size(), curveCount));
                        return false;
                    }
                    out.Guides.assign(values.size(), 0);
                    for (sizet v = 0; v < values.size(); ++v)
                    {
                        out.Guides[v] = values[v] != 0.0 ? 1 : 0;
                    }
                    continue;
                }
                if (name == kRootUVPropertyName)
                {
                    if (values.size() != curveCount * 2u)
                    {
                        state.Fail(std::format("'{}' user property '{}' holds {} values but the prim's {} curves need "
                                               "two each",
                                               primPath, name, values.size(), curveCount));
                        return false;
                    }
                    out.RootUVs.resize(curveCount);
                    for (sizet v = 0; v < curveCount; ++v)
                    {
                        out.RootUVs[v] = glm::vec2(static_cast<f32>(values[2u * v]), static_cast<f32>(values[2u * v + 1u]));
                        if (!std::isfinite(out.RootUVs[v].x) || !std::isfinite(out.RootUVs[v].y))
                        {
                            state.Fail(std::format("'{}' user property '{}' has a non-finite root UV at curve {}",
                                                   primPath, name, v));
                            return false;
                        }
                    }
                    continue;
                }
                if (name == kCardCellPropertyName || name == kCardPointsPropertyName)
                {
                    const bool cell = name == kCardCellPropertyName;
                    if (values.size() != 1u || !std::isfinite(values[0]) ||
                        (!cell && (values[0] < 0.0 || values[0] != std::floor(values[0]) ||
                                   values[0] > static_cast<f64>(std::numeric_limits<u32>::max()))))
                    {
                        state.Fail(std::format("'{}' user property '{}' must be one {}", primPath, name,
                                               cell ? "finite number" : "non-negative integer"));
                        return false;
                    }
                    if (cell)
                    {
                        out.CardCellSize = static_cast<f32>(values[0]);
                    }
                    else
                    {
                        out.CardPoints = static_cast<u32>(values[0]);
                    }
                    continue;
                }
                if (name == kRoleParamName)
                {
                    if (values.size() != 1u || values[0] != std::floor(values[0]) ||
                        !IsValidGroomCoatRole(static_cast<i32>(values[0])))
                    {
                        state.Fail(std::format("'{}' user property '{}' must be one GroomCoatRole value (0-{})",
                                               primPath, name, GroomCoatRoleCount - 1));
                        return false;
                    }
                    out.Coat.Role = static_cast<u8>(values[0]);
                    out.HasRole = true;
                    out.AnyCoat = true;
                    continue;
                }
                bool known = false;
                for (const CoatField& field : coatFields)
                {
                    if (name != field.Name)
                    {
                        continue;
                    }
                    known = true;
                    if (values.size() != field.Arity)
                    {
                        state.Fail(std::format("'{}' user property '{}' holds {} values; it takes {}", primPath, name,
                                               values.size(), field.Arity));
                        return false;
                    }
                    for (sizet v = 0; v < field.Arity; ++v)
                    {
                        field.Target[v] = static_cast<f32>(values[v]);
                    }
                    out.AnyCoat = true;
                }
                if (!known)
                {
                    state.Fail(std::format("'{}' carries the groom user property '{}', which this build does not "
                                           "implement. Importing without it would silently drop authored groom intent; "
                                           "remove the property or use a build that supports it.",
                                           primPath, name));
                    return false;
                }
            }
            return true;
        }

        void ReadCurves(GroomTraversalState& state, const Abc::IObject& obj, const Imath::M44d& worldXf)
        {
            const std::string primPath = obj.getFullName();

            AbcG::ICurves curves(obj, Abc::kWrapExisting);
            AbcG::ICurvesSchema& schema = curves.getSchema();
            if (schema.getNumSamples() == 0)
            {
                state.Fail(std::format("'{}' is an ICurves prim with no samples", primPath));
                return;
            }
            if (schema.getNumSamples() > 1)
            {
                OLO_CORE_INFO("AlembicGroomImporter: '{}' has {} samples; importing the REST POSE (sample 0) only "
                              "(animated grooms are a follow-up).",
                              primPath, schema.getNumSamples());
            }

            AbcG::ICurvesSchema::Sample sample;
            schema.get(sample, Abc::ISampleSelector(Abc::index_t(0)));

            // ── Basis and periodicity ──
            const AbcG::CurveType type = sample.getType();
            GroomCurveBasis basis = GroomCurveBasis::Linear;
            switch (type)
            {
                case AbcG::kLinear:
                    basis = GroomCurveBasis::Linear;
                    break;
                case AbcG::kCubic:
                    basis = GroomCurveBasis::BSpline;
                    break;
                case AbcG::kVariableOrder:
                default:
                    state.Fail(std::format("'{}' uses variable-order curves. The cooked groom format carries ONE "
                                           "basis for the whole asset, and collapsing per-curve orders would change "
                                           "the strand shapes; re-export as uniform linear or cubic curves.",
                                           primPath));
                    return;
            }
            if (sample.getWrap() != AbcG::kNonPeriodic)
            {
                state.Fail(std::format("'{}' contains periodic (closed) curves. A hair strand is an open curve with "
                                       "a root and a tip; re-export as non-periodic.",
                                       primPath));
                return;
            }
            if (state.AnyBasisSeen && state.Basis != basis)
            {
                state.Fail(std::format("'{}' is {} but an earlier prim in the same archive is {}. One cooked groom "
                                       "carries one basis; split the archive or re-export consistently.",
                                       primPath, ToString(basis), ToString(state.Basis)));
                return;
            }
            state.Basis = basis;
            state.AnyBasisSeen = true;

            // ── Topology ──
            const Abc::P3fArraySamplePtr positions = sample.getPositions();
            const Abc::Int32ArraySamplePtr vertexCounts = sample.getCurvesNumVertices();
            if (!positions || !vertexCounts)
            {
                state.Fail(std::format("'{}' is missing its positions or per-curve vertex counts", primPath));
                return;
            }
            const sizet curveCount = vertexCounts->size();
            if (curveCount == 0)
            {
                state.Fail(std::format("'{}' declares zero curves", primPath));
                return;
            }

            u64 totalVertices = 0;
            for (sizet c = 0; c < curveCount; ++c)
            {
                const i32 count = (*vertexCounts)[c];
                if (count < 0)
                {
                    state.Fail(std::format("'{}' curve {} declares a negative vertex count ({})", primPath, c, count));
                    return;
                }
                totalVertices += static_cast<u64>(count);
            }
            if (totalVertices != positions->size())
            {
                state.Fail(std::format("'{}' per-curve vertex counts sum to {} but the prim holds {} control points — "
                                       "the curve topology is malformed",
                                       primPath, totalVertices, positions->size()));
                return;
            }

            // ── User properties (issue #1533) ──
            PrimUserGroomData user;
            if (!ReadGroomUserProperties(state, schema.getUserProperties(), curveCount, primPath, user))
            {
                return;
            }
            // The card tier is the archive's: a prim that authors it must say
            // what every other prim that does says, or one of them is dropped.
            if (user.CardCellSize || user.CardPoints)
            {
                const bool cellDisagrees = user.CardCellSize && state.CardCellSize &&
                                           std::abs(*user.CardCellSize - *state.CardCellSize) >
                                               1.0e-6f * std::max(1.0f, std::abs(*state.CardCellSize));
                const bool pointsDisagree = user.CardPoints && state.CardPoints && *user.CardPoints != *state.CardPoints;
                if (cellDisagrees || pointsDisagree)
                {
                    state.Fail(std::format("'{}' authors a different card tier from '{}': an archive cooks one card "
                                           "tier, and keeping either would drop the other's",
                                           primPath, state.CardPrim));
                    return;
                }
                if (state.CardPrim.empty())
                {
                    state.CardPrim = primPath;
                }
                state.CardCellSize = user.CardCellSize ? user.CardCellSize : state.CardCellSize;
                state.CardPoints = user.CardPoints ? user.CardPoints : state.CardPoints;
            }

            // ── Widths ──
            std::vector<f32> widthValues;
            AbcG::GeometryScope widthScope = AbcG::kUnknownScope;
            if (AbcG::IFloatGeomParam widthsParam = schema.getWidthsParam(); widthsParam.valid())
            {
                widthScope = widthsParam.getScope();
                if (widthScope != AbcG::kVertexScope && widthScope != AbcG::kUniformScope &&
                    widthScope != AbcG::kConstantScope && widthScope != AbcG::kVaryingScope)
                {
                    state.Fail(std::format("'{}' widths have {} scope; this convention supports constant, uniform, "
                                           "varying or vertex scope",
                                           primPath, ScopeName(widthScope)));
                    return;
                }
                AbcG::IFloatGeomParam::Sample widthSample;
                widthsParam.getExpanded(widthSample, Abc::ISampleSelector(Abc::index_t(0)));
                const Abc::FloatArraySamplePtr values = widthSample.getVals();
                if (!values)
                {
                    state.Fail(std::format("'{}' declares a widths parameter with no values", primPath));
                    return;
                }
                widthValues.assign(values->get(), values->get() + values->size());

                // Blender (5.x) writes a hair object's per-point widths under
                // CONSTANT scope (issue #1533). A constant param holds ONE value,
                // so a count that matches the control points or the curves says
                // what the data is without ambiguity: read it by its count, and
                // say so once. Any other count is still rejected below.
                if (widthScope == AbcG::kConstantScope && widthValues.size() != 1u)
                {
                    const AbcG::GeometryScope byCount = widthValues.size() == static_cast<sizet>(totalVertices)
                                                            ? AbcG::kVertexScope
                                                        : widthValues.size() == curveCount ? AbcG::kUniformScope
                                                                                           : AbcG::kConstantScope;
                    if (byCount != AbcG::kConstantScope)
                    {
                        if (!state.NotedWidthScopeByCount)
                        {
                            state.NotedWidthScopeByCount = true;
                            OLO_CORE_INFO("AlembicGroomImporter: '{}' declares constant-scope widths but holds one per "
                                          "{} (as Blender's exporter writes them); read as {} scope.",
                                          primPath, byCount == AbcG::kVertexScope ? "control point" : "curve",
                                          ScopeName(byCount));
                        }
                        widthScope = byCount;
                    }
                }

                // kVaryingScope on curves means one value per curve, like
                // uniform — normalise here so the emit loop has two cases.
                const sizet expected = (widthScope == AbcG::kVertexScope)     ? static_cast<sizet>(totalVertices)
                                       : (widthScope == AbcG::kConstantScope) ? 1u
                                                                              : curveCount;
                if (widthValues.size() != expected)
                {
                    state.Fail(std::format("'{}' widths have {} scope and {} values, but {} were expected",
                                           primPath, ScopeName(widthScope), widthValues.size(), expected));
                    return;
                }
            }
            else if (!state.WarnedMissingWidths)
            {
                state.WarnedMissingWidths = true;
                state.Warn(std::format("'{}' carries no `widths`; substituted {} source units for every control "
                                       "point. The groom imports, but its strand thickness is NOT authored data.",
                                       primPath, AlembicGroomImporter::kDefaultWidth));
                OLO_CORE_WARN("AlembicGroomImporter: {}", state.Warnings.back());
            }

            // ── Root UVs ──
            std::vector<glm::vec2> uvValues;
            AbcG::GeometryScope uvScope = AbcG::kUnknownScope;
            if (AbcG::IV2fGeomParam uvParam = schema.getUVsParam(); uvParam.valid())
            {
                uvScope = uvParam.getScope();
                if (uvScope != AbcG::kUniformScope && uvScope != AbcG::kVertexScope && uvScope != AbcG::kVaryingScope &&
                    uvScope != AbcG::kConstantScope)
                {
                    state.Fail(std::format("'{}' uvs have {} scope; this convention supports constant, uniform, "
                                           "varying or vertex scope",
                                           primPath, ScopeName(uvScope)));
                    return;
                }
                AbcG::IV2fGeomParam::Sample uvSample;
                uvParam.getExpanded(uvSample, Abc::ISampleSelector(Abc::index_t(0)));
                const AbcG::V2fArraySamplePtr values = uvSample.getVals();
                if (!values)
                {
                    state.Fail(std::format("'{}' declares a uvs parameter with no values", primPath));
                    return;
                }
                uvValues.reserve(values->size());
                for (sizet i = 0; i < values->size(); ++i)
                {
                    uvValues.emplace_back((*values)[i].x, (*values)[i].y);
                }

                const sizet expected = (uvScope == AbcG::kVertexScope)     ? static_cast<sizet>(totalVertices)
                                       : (uvScope == AbcG::kConstantScope) ? 1u
                                                                           : curveCount;
                if (uvValues.size() != expected)
                {
                    state.Fail(std::format("'{}' uvs have {} scope and {} values, but {} were expected",
                                           primPath, ScopeName(uvScope), uvValues.size(), expected));
                    return;
                }
                if (uvScope == AbcG::kVertexScope)
                {
                    OLO_CORE_INFO("AlembicGroomImporter: '{}' authors per-VERTEX uvs; a groom's root UV is per-curve, "
                                  "so the value at each curve's ROOT is kept and the rest are discarded.",
                                  primPath);
                }
            }
            if (!user.RootUVs.empty())
            {
                if (!uvValues.empty())
                {
                    state.Fail(std::format("'{}' authors its root UVs twice, as `uvs` and as the '{}' user property; "
                                           "remove one",
                                           primPath, kRootUVPropertyName));
                    return;
                }
                uvValues = std::move(user.RootUVs);
                uvScope = AbcG::kUniformScope;
            }
            else if (uvValues.empty() && !state.WarnedMissingUVs)
            {
                state.WarnedMissingUVs = true;
                state.Warn(std::format("'{}' carries no `uvs`; every root UV is (0,0). Root UVs are what bind a "
                                       "groom to its surface parameterisation — this groom has none.",
                                       primPath));
                OLO_CORE_WARN("AlembicGroomImporter: {}", state.Warnings.back());
            }

            // ── Arbitrary geometry parameters ──
            const Abc::ICompoundProperty arbGeomParams = schema.getArbGeomParams();
            CheckArbGeomParams(state, arbGeomParams, primPath);
            if (state.Failed)
            {
                return;
            }

            std::vector<i32> guideFlags;
            std::vector<i32> subGroups;
            std::vector<i32> roles;
            if (!ReadUniformIntParam(state, arbGeomParams, kGuideParamName, curveCount, primPath, guideFlags) ||
                !ReadUniformIntParam(state, arbGeomParams, kGroupParamName, curveCount, primPath, subGroups) ||
                !ReadUniformIntParam(state, arbGeomParams, kRoleParamName, curveCount, primPath, roles))
            {
                return;
            }
            if (!user.Guides.empty())
            {
                if (!guideFlags.empty())
                {
                    state.Fail(std::format("'{}' marks its guides twice, as the '{}' attribute and as the user "
                                           "property of that name; remove one",
                                           primPath, kGuideParamName));
                    return;
                }
                guideFlags = std::move(user.Guides);
            }
            if (user.HasRole && !roles.empty())
            {
                state.Fail(std::format("'{}' authors its coat role twice, as the per-curve '{}' attribute and as the "
                                       "prim's user property; remove one",
                                       primPath, kRoleParamName));
                return;
            }

            // ── Groups ──
            // Registered up front, in ascending sub-group order, so ids are a
            // deterministic function of the file rather than of the order the
            // curves happen to appear in.
            std::string reason;
            std::vector<u16> groupIdBySubGroup;
            u16 primGroupId = 0;
            if (subGroups.empty())
            {
                if (!state.Builder.AddGroup(primPath, primGroupId, reason))
                {
                    state.Fail(std::format("'{}': {}", primPath, reason));
                    return;
                }
            }
            else
            {
                std::vector<i32> distinct = subGroups;
                std::sort(distinct.begin(), distinct.end());
                distinct.erase(std::unique(distinct.begin(), distinct.end()), distinct.end());
                for (const i32 subGroup : distinct)
                {
                    u16 id = 0;
                    if (!state.Builder.AddGroup(std::format("{}#{}", primPath, subGroup), id, reason))
                    {
                        state.Fail(std::format("'{}': {}", primPath, reason));
                        return;
                    }
                }
                // Map sub-group value -> builder id by looking each one up
                // again; AddGroup is idempotent on an existing name.
                groupIdBySubGroup.resize(subGroups.size());
                for (sizet c = 0; c < subGroups.size(); ++c)
                {
                    u16 id = 0;
                    if (!state.Builder.AddGroup(std::format("{}#{}", primPath, subGroups[c]), id, reason))
                    {
                        state.Fail(std::format("'{}': {}", primPath, reason));
                        return;
                    }
                    groupIdBySubGroup[c] = id;
                }
            }

            // ── Coat roles (issue #1251) ──
            //
            // A ROLE IS A PROPERTY OF THE GROUP, not of the curve, so the
            // per-curve param is collapsed here and a group whose curves
            // disagree is REJECTED by name rather than resolved by a majority
            // vote. The rejection is the point: "half of my undercoat is tagged
            // as guard hair" is an authoring mistake the artist can fix in
            // seconds and cannot see at all once it has been averaged away.
            //
            // With no `groom_role` param at all, every group keeps the role
            // GroomBuilder::AddGroup inferred from its NAME — which is the path
            // every groom exported by a DCC that has never heard of this engine
            // takes, and is why the name heuristic exists.
            std::unordered_map<u16, i32> roleByGroup;
            if (!roles.empty())
            {
                for (sizet c = 0; c < curveCount; ++c)
                {
                    const u16 groupId = groupIdBySubGroup.empty() ? primGroupId : groupIdBySubGroup[c];
                    if (!IsValidGroomCoatRole(roles[c]))
                    {
                        state.Fail(std::format("'{}': curve {} has groom_role {}, which is not one of the {} "
                                               "GroomCoatRole values",
                                               primPath, c, roles[c], GroomCoatRoleCount));
                        return;
                    }
                    const auto [it, inserted] = roleByGroup.emplace(groupId, roles[c]);
                    if (!inserted && it->second != roles[c])
                    {
                        state.Fail(std::format("'{}': group {} carries both groom_role {} and {}; a coat role is a "
                                               "property of the group and must be constant within it",
                                               primPath, groupId, it->second, roles[c]));
                        return;
                    }
                }
            }

            // THE COAT (issues #1251, #1533): the role, per group, from the
            // attribute; every other field, per prim, from the user properties
            // -- and the role from them too when the attribute is absent. A
            // group given fields but no role keeps the one its NAME implies.
            // Iterated in ascending group id, never in the map's own order:
            // GroomCooker.h's determinism rule.
            if (!roleByGroup.empty() || user.AnyCoat)
            {
                std::vector<std::pair<u16, std::string>> groups; // this prim's (id, name)
                if (groupIdBySubGroup.empty())
                {
                    groups.emplace_back(primGroupId, primPath);
                }
                else
                {
                    for (sizet c = 0; c < groupIdBySubGroup.size(); ++c)
                    {
                        groups.emplace_back(groupIdBySubGroup[c], std::format("{}#{}", primPath, subGroups[c]));
                    }
                    std::sort(groups.begin(), groups.end());
                    groups.erase(std::unique(groups.begin(), groups.end()), groups.end());
                }
                std::vector<std::string> repairs;
                for (const auto& [groupId, groupName] : groups)
                {
                    const auto role = roleByGroup.find(groupId);
                    if (role == roleByGroup.end() && !user.AnyCoat)
                    {
                        continue;
                    }
                    GroomCoatGroupDesc desc = user.AnyCoat ? user.Coat : GroomCoatGroupDesc{};
                    if (role != roleByGroup.end())
                    {
                        desc.Role = static_cast<u8>(role->second);
                    }
                    else if (!user.HasRole)
                    {
                        desc.Role = static_cast<u8>(InferGroomCoatRole(groupName));
                    }
                    if (!state.Builder.SetGroupCoat(groupId, desc, repairs))
                    {
                        state.Fail(std::format("'{}': {}", primPath,
                                               repairs.empty() ? std::string("coat assignment failed") : repairs.back()));
                        return;
                    }
                }
                for (const std::string& repair : repairs)
                {
                    OLO_CORE_WARN("AlembicGroomImporter: '{}': {}", primPath, repair);
                }
            }

            // ── Emit ──
            bool nonUniformScale = false;
            const f32 widthScale = WidthScaleOf(worldXf, nonUniformScale);
            if (nonUniformScale)
            {
                OLO_CORE_WARN("AlembicGroomImporter: '{}' sits under a NON-UNIFORM transform. Strand widths are a "
                              "single scalar, so they are scaled by the mean axis length ({:.6f}) — thickness will "
                              "not match an anisotropically scaled render.",
                              primPath, widthScale);
            }

            std::vector<glm::vec3> curvePoints;
            std::vector<f32> curveWidths;
            sizet vertexCursor = 0;
            for (sizet c = 0; c < curveCount; ++c)
            {
                const auto pointsInCurve = static_cast<sizet>((*vertexCounts)[c]);

                curvePoints.clear();
                curveWidths.clear();
                curvePoints.reserve(pointsInCurve);
                curveWidths.reserve(pointsInCurve);

                for (sizet i = 0; i < pointsInCurve; ++i)
                {
                    curvePoints.push_back(TransformPoint(worldXf, (*positions)[vertexCursor + i]));

                    f32 width = AlembicGroomImporter::kDefaultWidth;
                    if (!widthValues.empty())
                    {
                        width = (widthScope == AbcG::kVertexScope)     ? widthValues[vertexCursor + i]
                                : (widthScope == AbcG::kConstantScope) ? widthValues[0]
                                                                       : widthValues[c];
                    }
                    curveWidths.push_back(width * widthScale);
                }

                glm::vec2 rootUV(0.0f);
                if (!uvValues.empty())
                {
                    rootUV = (uvScope == AbcG::kVertexScope)     ? uvValues[vertexCursor]
                             : (uvScope == AbcG::kConstantScope) ? uvValues[0]
                                                                 : uvValues[c];
                }

                GroomCurveInput input;
                input.Points = curvePoints;
                input.Widths = curveWidths;
                input.RootUV = rootUV;
                input.GroupId = groupIdBySubGroup.empty() ? primGroupId : groupIdBySubGroup[c];
                input.IsGuide = !guideFlags.empty() && guideFlags[c] != 0;

                if (!state.Builder.AddCurve(input, reason))
                {
                    state.Fail(std::format("'{}': {}", primPath, reason));
                    return;
                }

                vertexCursor += pointsInCurve;
                ++state.CurvesRead;
            }

            ++state.PrimsRead;
        }

        void Visit(const Abc::IObject& obj, const Imath::M44d& parentXf, GroomTraversalState& state, u32 depth)
        {
            if (state.Failed)
            {
                return;
            }
            if (depth > kMaxTraversalDepth)
            {
                state.Fail(std::format("object hierarchy is nested deeper than {} levels at '{}'; refusing to "
                                       "recurse further (a deeper archive would exhaust the stack, which cannot be "
                                       "reported as a rejection)",
                                       kMaxTraversalDepth, obj.getFullName()));
                return;
            }

            Imath::M44d worldXf = parentXf;
            if (AbcG::IXform::matches(obj.getHeader()))
            {
                AbcG::IXform xform(obj, Abc::kWrapExisting);
                const AbcG::XformSample xformSample = xform.getSchema().getValue(Abc::ISampleSelector(Abc::index_t(0)));
                // Same rule as AlembicMeshImporter: child-times-parent in the
                // row-vector convention, but a non-inheriting xform is already
                // world-space and must not fold in the parent.
                worldXf = xformSample.getInheritsXforms() ? (xformSample.getMatrix() * parentXf) : xformSample.getMatrix();
            }

            if (AbcG::ICurves::matches(obj.getHeader()))
            {
                ReadCurves(state, obj, worldXf);
                if (state.Failed)
                {
                    return;
                }
            }

            // Children in NAME order, never archive order (#1560). Group ids are
            // assigned by first appearance and the cook sorts curves by group
            // id, so the visit order IS the cooked curve order. Blender writes
            // objects in pointer order, which changes on every export: in
            // archive order a re-export of the same strands cooked to a
            // different curve order, moving every stride-based LOD subset and
            // every curve-keyed jitter.
            for (const sizet i : AlembicTraversal::SortedChildIndices(obj))
            {
                Visit(obj.getChild(i), worldXf, state, depth + 1u);
                if (state.Failed)
                {
                    return;
                }
            }
        }

        // Same depth bound as Visit, for the same reason. This one answers a
        // routing question, so hitting the bound stops looking rather than
        // failing — an archive that deep is not one this build will import
        // anyway, and Import's own Visit reports the depth by name. Reads object
        // headers only, never a sample, and stops once both schemas are seen.
        void ScanSchemas(const Abc::IObject& obj, AlembicGroomImporter::ArchiveContent& content, u32 depth = 0)
        {
            if (depth > kMaxTraversalDepth || (content.Curves && content.Polygons))
            {
                return;
            }
            const Abc::ObjectHeader& header = obj.getHeader();
            if (AbcG::ICurves::matches(header))
            {
                content.Curves = true;
            }
            else if (AbcG::IPolyMesh::matches(header) || AbcG::ISubD::matches(header))
            {
                content.Polygons = true;
            }
            // Name order too, so the two traversals in this file never disagree
            // about which object comes first.
            for (const sizet i : AlembicTraversal::SortedChildIndices(obj))
            {
                ScanSchemas(obj.getChild(i), content, depth + 1u);
            }
        }

        [[nodiscard]] bool OpenArchive(const std::filesystem::path& path, Abc::IArchive& outArchive, std::string& outReason)
        {
            if (!std::filesystem::exists(path))
            {
                outReason = std::format("file does not exist: {}", path.string());
                return false;
            }

            AbcF::IFactory factory;
            factory.setPolicy(Abc::ErrorHandler::kQuietNoopPolicy);
            AbcF::IFactory::CoreType coreType = AbcF::IFactory::kUnknown;
            try
            {
                outArchive = factory.getArchive(path.string(), coreType);
            }
            catch (const std::exception& e)
            {
                outReason = std::format("failed to open archive '{}': {}", path.string(), e.what());
                return false;
            }
            if (!outArchive.valid())
            {
                outReason = std::format("'{}' is not a readable Alembic (Ogawa) archive", path.string());
                return false;
            }
            return true;
        }
    } // anonymous namespace

    AlembicGroomImporter::ArchiveContent AlembicGroomImporter::InspectArchive(const std::filesystem::path& path)
    {
        ArchiveContent content;
        Abc::IArchive archive;
        std::string reason;
        if (!OpenArchive(path, archive, reason))
        {
            OLO_CORE_TRACE("AlembicGroomImporter::InspectArchive: {}", reason);
            return content;
        }
        try
        {
            ScanSchemas(archive.getTop(), content);
            content.Readable = true;
        }
        catch (const std::exception& e)
        {
            OLO_CORE_WARN("AlembicGroomImporter::InspectArchive: traversal of '{}' threw: {}", path.string(), e.what());
            content = {};
        }
        return content;
    }

    bool AlembicGroomImporter::ArchiveContainsCurves(const std::filesystem::path& path)
    {
        return InspectArchive(path).Curves;
    }

    AlembicGroomImporter::SidecarCookResult AlembicGroomImporter::ImportAndCookToSidecar(
        const std::filesystem::path& abcPath, const Options& options, const std::filesystem::path& outputPath)
    {
        SidecarCookResult cooked;
        cooked.OutputPath = outputPath.empty() ? std::filesystem::path(abcPath).replace_extension(".ologroom")
                                               : outputPath;

        // The distinction the whole feature rests on, said plainly: a polygon
        // archive is not a groom, and importing it as one would produce nothing.
        if (!ArchiveContainsCurves(abcPath))
        {
            cooked.Diagnostic = std::format("'{}' holds no ICurves prims, so it is not a groom. Polygon Alembic "
                                            "import is a separate path (AlembicMeshImporter, via MeshSource).",
                                            abcPath.string());
            return cooked;
        }

        const Result imported = Import(abcPath, options);
        cooked.Warnings = imported.Warnings;
        if (!imported.Succeeded())
        {
            cooked.Diagnostic = imported.Diagnostic;
            return cooked;
        }

        std::vector<u8> bytes;
        std::string reason;
        if (!GroomCooker::CookToBytes(*imported.Groom, bytes, reason))
        {
            cooked.Diagnostic = std::format("failed to cook '{}': {}", abcPath.string(), reason);
            return cooked;
        }

        // Atomic, so a failed cook leaves the previous .ologroom intact rather
        // than a truncated one the asset manager would then fail to load.
        if (std::string writeError;
            !FileSystem::WriteFileAtomically(cooked.OutputPath, std::span<const u8>(bytes), { .CreateParentDirectories = true },
                                             &writeError))
        {
            cooked.Diagnostic = std::format("could not write '{}': {}", cooked.OutputPath.string(), writeError);
            return cooked;
        }

        cooked.Ok = true;
        cooked.CurveCount = imported.Groom->GetCurveCount();
        cooked.GroupCount = imported.Groom->GetGroupCount();
        cooked.GuideCount = imported.Groom->GetGuideCount();
        cooked.CookedBytes = bytes.size();
        return cooked;
    }

    AlembicGroomImporter::Result AlembicGroomImporter::Import(const std::filesystem::path& path, const Options& options)
    {
        Abc::IArchive archive;
        std::string reason;
        if (!OpenArchive(path, archive, reason))
        {
            return Result::Failure(std::format("AlembicGroomImporter: {}", reason));
        }

        // Hash the SOURCE BYTES for provenance before parsing: the hash must
        // identify the file the groom came from, not this importer's
        // interpretation of it.
        u64 sourceHash = 0;
        {
            std::ifstream in(path, std::ios::binary);
            if (!in.is_open())
            {
                return Result::Failure(std::format("AlembicGroomImporter: cannot re-open '{}' to hash its contents",
                                                   path.string()));
            }
            // Streamed FNV-1a 64, chunk state carried across reads so the
            // result equals GroomCooker::HashSourceBytes over the whole file —
            // the determinism test relies on those two agreeing.
            constexpr u64 kOffsetBasis = 14695981039346656037ull;
            constexpr u64 kPrime = 1099511628211ull;
            std::vector<char> buffer(64 * 1024);
            u64 hash = kOffsetBasis;
            while (in.read(buffer.data(), static_cast<std::streamsize>(buffer.size())) || in.gcount() > 0)
            {
                const auto read = static_cast<sizet>(in.gcount());
                const auto* bytes = reinterpret_cast<const u8*>(buffer.data());
                for (sizet i = 0; i < read; ++i)
                {
                    hash ^= static_cast<u64>(bytes[i]);
                    hash *= kPrime;
                }
            }
            sourceHash = hash;
        }

        GroomTraversalState state;
        try
        {
            Visit(archive.getTop(), Imath::M44d(), state, 0u);
        }
        catch (const std::exception& e)
        {
            return Result::Failure(std::format("AlembicGroomImporter: traversal of '{}' threw: {}", path.string(), e.what()));
        }

        if (state.Failed)
        {
            return Result::Failure(std::format("AlembicGroomImporter: rejected '{}': {}", path.string(), state.Diagnostic));
        }
        if (state.PrimsRead == 0)
        {
            return Result::Failure(std::format(
                "AlembicGroomImporter: '{}' contains no ICurves prims. Polygon Alembic import is NOT curve support — "
                "if this archive holds a groom exported as ribbons or tubes, re-export it as curves.",
                path.string()));
        }

        GroomProvenance provenance;
        provenance.SourcePath = options.ProvenancePath.empty() ? path.filename().string() : options.ProvenancePath;
        provenance.SourceFormat = "AlembicCurves";
        provenance.SourceContentHash = sourceHash;
        provenance.ImporterVersion = kImporterVersion;

        state.Builder.SetBasis(state.Basis);
        state.Builder.SetProvenance(std::move(provenance));
        state.Builder.SetName(path.stem().string());

        // The card tier: the caller's, else the archive's, else the defaults.
        std::optional<GroomCardSettings> authoredCards;
        if (state.CardCellSize || state.CardPoints)
        {
            GroomCardSettings authored;
            authored.CellSize = state.CardCellSize.value_or(authored.CellSize);
            authored.PointsPerCard = state.CardPoints.value_or(authored.PointsPerCard);
            if (std::string why; !GroomLodBuilder::ValidateCardSettings(authored, why))
            {
                return Result::Failure(std::format("AlembicGroomImporter: '{}' authors a card tier ('{}') no cook can "
                                                   "build: {}",
                                                   path.string(), state.CardPrim, why));
            }
            authoredCards = authored;
        }
        const GroomCardSettings cards = options.Cards.value_or(authoredCards.value_or(GroomCardSettings{}));
        if (options.Cards && authoredCards)
        {
            OLO_CORE_INFO("AlembicGroomImporter: '{}' authors a card tier (cell {:.4f}, {} points); the caller's "
                          "(cell {:.4f}, {} points) replaces it",
                          path.filename().string(), authoredCards->CellSize, authoredCards->PointsPerCard,
                          options.Cards->CellSize, options.Cards->PointsPerCard);
        }

        Ref<GroomAsset> groom = state.Builder.Build(reason);
        if (!groom)
        {
            return Result::Failure(std::format("AlembicGroomImporter: '{}' produced an invalid groom: {}",
                                               path.string(), reason));
        }

        // Canonicalise here rather than at save time so that the groom a
        // caller holds and the groom that gets cooked are the SAME ordering —
        // otherwise a preview drawn before the first save would disagree with
        // one drawn after it.
        if (!GroomCooker::Canonicalize(*groom, reason))
        {
            return Result::Failure(std::format("AlembicGroomImporter: '{}' failed canonicalisation: {}",
                                               path.string(), reason));
        }

        // ── The cooked ambient depth (issue #1815) ──────────────────────────
        //
        // BEFORE the card level, whose points take their members' depth. A
        // failed bake is logged by name and is not a failed import: the groom
        // then keeps the coat volume's march at every coat-shadow LOD.
        {
            GroomAmbientDepth::BakeStats ambientStats;
            std::string ambientReason;
            if (GroomLodBuilder::BakeAmbientDepth(*groom, GroomAmbientDepth::BakeSettings{}, ambientReason,
                                                  &ambientStats))
            {
                OLO_CORE_INFO("AlembicGroomImporter: '{}' cooked an ambient depth for {} points ({}x{}x{} grid, "
                              "stride {}; body under {} of {} root patches; mean tau {:.3f}, mean resolve length "
                              "{:.4f} m)",
                              path.filename().string(), ambientStats.Points, ambientStats.Dimensions.x,
                              ambientStats.Dimensions.y, ambientStats.Dimensions.z, ambientStats.Stride,
                              ambientStats.SkinPatches, ambientStats.RootPatches, ambientStats.MeanTau,
                              ambientStats.MeanResolveLength);
            }
            else
            {
                OLO_CORE_WARN("AlembicGroomImporter: '{}' cooked no ambient depth ({}); its coat shadows the sky by "
                              "the volume march alone",
                              path.filename().string(), ambientReason);
            }
        }

        // ── The cooked card level (issue #1252) ─────────────────────────────
        //
        // AFTER canonicalisation, because the level's source map indexes the
        // base groom's curves and the reorder renumbers them. (GroomCooker's
        // Canonicalize remaps the map when it does reorder, so building either
        // side of it is correct — but building it here means the level is a
        // function of the FINAL ordering and the cook has nothing to fix up,
        // which is one fewer thing to be right about.)
        //
        // A FAILED BUILD IS NOT A FAILED IMPORT, and the reason is logged by
        // name rather than swallowed: the commonest cause is a groom whose
        // strands are too few or too evenly spread for the cell to cluster
        // anything, which is a fact about the groom. The asset then simply
        // never leaves the strand tier, and both the inspector and
        // GroomLodFallbackReason::LevelNotCooked say so out loud.
        if (options.BuildCardLod)
        {
            GroomLodLevel cardLevel;
            GroomCardBuildStats cardStats;
            std::string cardReason;
            if (GroomLodBuilder::BuildCardLevel(*groom, cards, cardLevel, cardReason, &cardStats))
            {
                if (GroomLodBuilder::AttachLodLevels(*groom, { std::move(cardLevel) }, cardReason))
                {
                    OLO_CORE_INFO("AlembicGroomImporter: '{}' cooked {} cards from {} strands (cell {:.4f}, {} points, "
                                  "{}; cluster min {} mean {:.1f} max {})",
                                  path.filename().string(), cardStats.CardsBuilt, cardStats.CurvesConsidered,
                                  cards.CellSize, cards.PointsPerCard,
                                  options.Cards ? "the caller's" : (authoredCards ? "the archive's" : "the defaults"),
                                  cardStats.SmallestCluster, cardStats.MeanCluster, cardStats.LargestCluster);
                }
                else
                {
                    OLO_CORE_WARN("AlembicGroomImporter: '{}' built a card level that did not validate ({}); the "
                                  "groom will never leave the strand tier",
                                  path.filename().string(), cardReason);
                }
            }
            else
            {
                OLO_CORE_INFO("AlembicGroomImporter: '{}' cooked no card level: {}", path.filename().string(),
                              cardReason);
            }
        }

        OLO_CORE_INFO("AlembicGroomImporter: imported '{}' — {} curves, {} control points, {} groups, {} guides, "
                      "basis {}, bounds ({:.4f},{:.4f},{:.4f})-({:.4f},{:.4f},{:.4f}), source hash 0x{:016X}",
                      path.filename().string(), groom->GetCurveCount(), groom->GetPointCount(),
                      groom->GetGroupCount(), groom->GetGuideCount(), ToString(groom->GetBasis()),
                      groom->GetBoundsMin().x, groom->GetBoundsMin().y, groom->GetBoundsMin().z,
                      groom->GetBoundsMax().x, groom->GetBoundsMax().y, groom->GetBoundsMax().z,
                      groom->GetProvenance().SourceContentHash);

        Result result;
        result.Groom = groom;
        result.Warnings = std::move(state.Warnings);
        result.CurvesRead = state.CurvesRead;
        result.PrimsRead = state.PrimsRead;
        result.Cards = cards;
        result.AuthoredCards = authoredCards;
        return result;
    }
} // namespace OloEngine

#endif // OLO_WITH_ALEMBIC
