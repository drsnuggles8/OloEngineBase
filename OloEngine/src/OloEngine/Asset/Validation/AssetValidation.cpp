#include "OloEnginePCH.h"
#include "OloEngine/Asset/Validation/AssetValidation.h"

#include "OloEngine/Asset/Interchange/MeshImporterRegistry.h"
#include "OloEngine/Renderer/MeshImportSettings.h"
#include "OloEngine/Renderer/MeshOptimization.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/TextureImportSettings.h"
#include "OloEngine/Renderer/Vertex.h"
#include "OloEngine/Scene/ModelImporter.h"

#include <nlohmann/json.hpp>
#include <stb_image/stb_image.h>
#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace OloEngine::AssetValidation
{
    namespace
    {
        namespace fs = std::filesystem;

        [[noreturn]] void Malformed(const fs::path& file, std::string_view what)
        {
            throw std::runtime_error(file.generic_string() + ": " + std::string(what));
        }

        FString Generic(const fs::path& path)
        {
            return FString(path.lexically_normal().generic_string());
        }

        fs::path AsPath(const FString& path)
        {
            return fs::path(path.ToStdString());
        }

        template<typename T>
        T Required(const YAML::Node& node, const char* key, const fs::path& file, std::string_view context)
        {
            const YAML::Node value = node[key];
            if (!value)
                Malformed(file, std::string(context) + " lacks " + key);
            try
            {
                return value.as<T>();
            }
            catch (const YAML::Exception&)
            {
                Malformed(file, std::string(context) + ": " + key + " has the wrong type");
            }
        }

        f32 FiniteNonNegative(const YAML::Node& node, const char* key, const fs::path& file, std::string_view context)
        {
            const f64 value = Required<f64>(node, key, file, context);
            if (!std::isfinite(value) || value < 0.0)
                Malformed(file, std::string(context) + ": " + key + " must be a finite, non-negative number");
            return static_cast<f32>(value);
        }

        // One element of a numeric list: a non-number names the file and the field, not a bare
        // YAML::BadConversion.
        f64 Number(const YAML::Node& value, const fs::path& file, std::string_view context, std::string_view key)
        {
            try
            {
                return value.as<f64>();
            }
            catch (const YAML::Exception&)
            {
                Malformed(file, std::string(context) + ": " + std::string(key) + " must hold numbers");
            }
        }

        glm::vec3 Vec3(const YAML::Node& node, const char* key, const fs::path& file, std::string_view context)
        {
            const YAML::Node value = node[key];
            if (!value || !value.IsSequence() || value.size() != 3)
                Malformed(file, std::string(context) + ": " + key + " must be [x, y, z] in metres");
            glm::vec3 out{};
            for (int i = 0; i < 3; ++i)
            {
                const f64 component = Number(value[i], file, context, key);
                if (!std::isfinite(component) || component <= 0.0)
                    Malformed(file, std::string(context) + ": " + key + " components must be finite and positive");
                out[i] = static_cast<f32>(component);
            }
            return out;
        }

        // A licence Id naming a non-commercial licence (CC-BY-NC-*, "NonCommercial"): never on the
        // allowlist, whatever its Commercial field claims (the pre-commit hook refuses it too).
        bool NamesNonCommercial(std::string id)
        {
            // The hook's rule exactly: "-NC" anywhere, or "NONCOMMERCIAL" once dashes are gone.
            std::ranges::transform(id, id.begin(), [](unsigned char c)
                                   { return static_cast<char>(std::toupper(c)); });
            if (id.find("-NC") != std::string::npos)
                return true;
            std::erase(id, '-');
            return id.find("NONCOMMERCIAL") != std::string::npos;
        }

        // The asset-root-relative generic path of `file`, or empty when it is outside the root.
        std::string RelativeToRoot(const fs::path& file, const fs::path& root)
        {
            std::error_code ec;
            const fs::path relative = fs::relative(file, root, ec);
            if (ec || relative.empty())
                return {};
            const std::string text = relative.generic_string();
            if (text.starts_with(".."))
                return {};
            return text;
        }

        struct Geometry
        {
            TArray<glm::vec3> Positions;
            TArray<u32> Indices;
            u32 Submeshes = 0;
        };

        // Import through the engine's own importer: the validator checks what the engine sees.
        bool ImportGeometry(const fs::path& path, Geometry& out, FString& error, Ref<MeshSource>* keep = nullptr)
        {
            MeshImportResult result = MeshImporterRegistry::Get().Import(path);
            if (!result.Succeeded())
            {
                error = FString(result.Error.empty() ? std::string("the importer returned nothing") : result.Error);
                return false;
            }
            const auto& vertices = result.Source->GetVertices();
            const auto& indices = result.Source->GetIndices();
            out.Positions.Reserve(vertices.Num());
            for (const Vertex& vertex : vertices)
                out.Positions.Add(vertex.Position);
            out.Indices = indices;
            out.Submeshes = static_cast<u32>(result.Source->GetSubmeshes().Num());
            for (const u32 index : out.Indices)
            {
                if (index >= static_cast<u32>(out.Positions.Num()))
                {
                    error = "an index points past the vertex array";
                    return false;
                }
            }
            if (keep)
                *keep = result.Source;
            return true;
        }

        void Bounds(const Geometry& geometry, glm::vec3& lo, glm::vec3& hi)
        {
            lo = glm::vec3(std::numeric_limits<f32>::max());
            hi = glm::vec3(-std::numeric_limits<f32>::max());
            for (const u32 index : geometry.Indices)
            {
                lo = glm::min(lo, geometry.Positions[static_cast<i32>(index)]);
                hi = glm::max(hi, geometry.Positions[static_cast<i32>(index)]);
            }
        }

        // Point-to-triangle distance (Ericson, Real-Time Collision Detection 5.1.5).
        f32 PointTriangleDistance(const glm::vec3& p, const glm::vec3& a, const glm::vec3& b, const glm::vec3& c)
        {
            const glm::vec3 ab = b - a, ac = c - a, ap = p - a;
            const f32 d1 = glm::dot(ab, ap), d2 = glm::dot(ac, ap);
            if (d1 <= 0.0f && d2 <= 0.0f)
                return glm::length(p - a);
            const glm::vec3 bp = p - b;
            const f32 d3 = glm::dot(ab, bp), d4 = glm::dot(ac, bp);
            if (d3 >= 0.0f && d4 <= d3)
                return glm::length(p - b);
            const f32 vc = d1 * d4 - d3 * d2;
            if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f)
                return glm::length(p - (a + ab * (d1 / (d1 - d3))));
            const glm::vec3 cp = p - c;
            const f32 d5 = glm::dot(ab, cp), d6 = glm::dot(ac, cp);
            if (d6 >= 0.0f && d5 <= d6)
                return glm::length(p - c);
            const f32 vb = d5 * d2 - d1 * d6;
            if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f)
                return glm::length(p - (a + ac * (d2 / (d2 - d6))));
            const f32 va = d3 * d6 - d5 * d4;
            if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f)
                return glm::length(p - (b + (c - b) * ((d4 - d3) / ((d4 - d3) + (d5 - d6)))));
            const f32 denom = 1.0f / (va + vb + vc);
            return glm::length(p - (a + ab * (vb * denom) + ac * (vc * denom)));
        }

        // Triangles binned in a uniform grid, for nearest-surface queries.
        class TriangleGrid
        {
          public:
            TriangleGrid(const TArray<glm::vec3>& positions, const TArray<u32>& indices)
                : m_Positions(positions), m_Indices(indices)
            {
                m_Lo = glm::vec3(std::numeric_limits<f32>::max());
                glm::vec3 hi(-std::numeric_limits<f32>::max());
                for (const u32 index : indices)
                {
                    m_Lo = glm::min(m_Lo, positions[static_cast<i32>(index)]);
                    hi = glm::max(hi, positions[static_cast<i32>(index)]);
                }
                const glm::vec3 extent = glm::max(hi - m_Lo, glm::vec3(1e-4f));
                const f32 triangles = static_cast<f32>(indices.Num() / 3);
                const f32 volume = extent.x * extent.y * extent.z;
                m_Cell = std::max(std::cbrt(volume / std::max(1.0f, triangles)) * 1.5f, 1e-3f);
                for (int axis = 0; axis < 3; ++axis)
                    m_Dims[axis] = std::clamp(static_cast<i32>(std::ceil(extent[axis] / m_Cell)), 1, 256);
                m_Cells.SetNum(static_cast<i32>(static_cast<sizet>(m_Dims.x) * m_Dims.y * m_Dims.z));
                for (i32 t = 0; t + 2 < indices.Num(); t += 3)
                {
                    glm::vec3 tlo = positions[static_cast<i32>(indices[t])], thi = tlo;
                    for (int k = 1; k < 3; ++k)
                    {
                        tlo = glm::min(tlo, positions[static_cast<i32>(indices[t + k])]);
                        thi = glm::max(thi, positions[static_cast<i32>(indices[t + k])]);
                    }
                    const glm::ivec3 a = CellOf(tlo), b = CellOf(thi);
                    for (i32 z = a.z; z <= b.z; ++z)
                        for (i32 y = a.y; y <= b.y; ++y)
                            for (i32 x = a.x; x <= b.x; ++x)
                                m_Cells[Flat(x, y, z)].Add(t);
                }
            }

            // The distance from `p` to the nearest triangle. The search stops as soon as it finds
            // one no farther than `enough`: a caller taking the maximum over many points passes
            // its running maximum, which such a point cannot raise, so the maximum is exact.
            [[nodiscard]] f32 Distance(const glm::vec3& p, f32 enough = -1.0f) const
            {
                const glm::ivec3 centre = CellOf(p);
                f32 best = std::numeric_limits<f32>::max();
                const i32 maxRing = std::max({ m_Dims.x, m_Dims.y, m_Dims.z });
                for (i32 ring = 0; ring <= maxRing; ++ring)
                {
                    // A triangle found in this ring may still lose to one a ring further out,
                    // whose nearest point is at least (ring) cells away; stop once that bound
                    // exceeds the best distance so far.
                    if (best < static_cast<f32>(ring - 1) * m_Cell)
                        break;
                    for (i32 z = centre.z - ring; z <= centre.z + ring; ++z)
                        for (i32 y = centre.y - ring; y <= centre.y + ring; ++y)
                            for (i32 x = centre.x - ring; x <= centre.x + ring; ++x)
                            {
                                if (std::max({ std::abs(x - centre.x), std::abs(y - centre.y), std::abs(z - centre.z) }) != ring)
                                    continue;
                                if (x < 0 || y < 0 || z < 0 || x >= m_Dims.x || y >= m_Dims.y || z >= m_Dims.z)
                                    continue;
                                for (const i32 t : m_Cells[Flat(x, y, z)])
                                {
                                    best = std::min(best, PointTriangleDistance(p, m_Positions[static_cast<i32>(m_Indices[t])],
                                                                                m_Positions[static_cast<i32>(m_Indices[t + 1])],
                                                                                m_Positions[static_cast<i32>(m_Indices[t + 2])]));
                                    if (best <= enough)
                                        return best;
                                }
                            }
                }
                return best;
            }

          private:
            [[nodiscard]] glm::ivec3 CellOf(const glm::vec3& p) const
            {
                glm::ivec3 cell;
                for (int axis = 0; axis < 3; ++axis)
                    cell[axis] = std::clamp(static_cast<i32>(std::floor((p[axis] - m_Lo[axis]) / m_Cell)), 0, m_Dims[axis] - 1);
                return cell;
            }

            [[nodiscard]] i32 Flat(i32 x, i32 y, i32 z) const
            {
                return (z * m_Dims.y + y) * m_Dims.x + x;
            }

            const TArray<glm::vec3>& m_Positions;
            const TArray<u32>& m_Indices;
            glm::vec3 m_Lo{ 0.0f };
            f32 m_Cell = 1.0f;
            glm::ivec3 m_Dims{ 1 };
            TArray<TArray<i32>> m_Cells;
        };

        // Bytes per texel of the cooked format the sidecar asks for (Auto cooks BC7).
        f64 BytesPerTexel(const TextureImportSettings& settings)
        {
            using Format = TextureImportSettings::FormatChoice;
            return settings.Format == Format::BC4 ? 0.5 : 1.0;
        }

        struct GltfFiles
        {
            TArray<FString> Buffers; // absolute
            TArray<FString> Images;  // absolute
            // Maps stored inside the model file (a data: URI or a buffer view): the validator can
            // neither budget nor license them, so each is a failure.
            TArray<FString> EmbeddedImages;
            // Nodes that scale: a skinned mesh is measured in its bind pose, which ignores the
            // node, but its joints carry the scale on screen. Every scale must be applied, whether
            // a node stores it as TRS or as a matrix.
            TArray<FString> ScaledNodes;
            // In a skinned file, nodes above the skeleton that rotate (a non-joint node: a wrapper,
            // an armature, the mesh node; or a joint whose parent is not a joint): the bind-pose
            // bounds are already upright, so only this sees a Z-up rig turned upright above its
            // skeleton. Joints below the skeleton root keep their bind-pose rotations.
            TArray<FString> RotatedSkinRoots;
            // Nodes whose matrix mirrors (negative determinant): a flipped export.
            TArray<FString> MirroredNodes;
        };

        // The JSON of a .gltf, or of a .glb's first (JSON) chunk.
        bool ReadGltfJson(const fs::path& descriptor, nlohmann::json& doc, FString& error)
        {
            std::ifstream stream(descriptor, std::ios::binary);
            if (!stream)
            {
                error = "cannot be opened";
                return false;
            }
            std::string bytes((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
            if (descriptor.extension() == ".glb")
            {
                const auto word = [&](sizet at)
                {
                    u32 value = 0;
                    std::memcpy(&value, bytes.data() + at, sizeof(value));
                    return value;
                };
                static constexpr u32 kMagic = 0x46546C67;     // "glTF"
                static constexpr u32 kJsonChunk = 0x4E4F534A; // "JSON"
                if (bytes.size() < 20 || word(0) != kMagic || word(16) != kJsonChunk || 20 + static_cast<sizet>(word(12)) > bytes.size())
                {
                    error = "is not a binary glTF with a JSON chunk";
                    return false;
                }
                bytes = bytes.substr(20, word(12));
            }
            doc = nlohmann::json::parse(bytes, nullptr, false);
            if (doc.is_discarded() || !doc.is_object())
            {
                error = "is not glTF JSON";
                return false;
            }
            return true;
        }

        // Determinant of a node matrix's upper 3x3, or 1 for a TRS node (whose negative scale the
        // scale check already reports).
        f64 MatrixDeterminant(const nlohmann::json& node)
        {
            if (!node.contains("matrix") || !node["matrix"].is_array() || node["matrix"].size() != 16)
                return 1.0;
            glm::dmat3 basis{ 1.0 };
            for (int column = 0; column < 3; ++column)
            {
                for (int row = 0; row < 3; ++row)
                {
                    const auto& v = node["matrix"][column * 4 + row];
                    basis[column][row] = v.is_number() ? v.get<f64>() : 0.0;
                }
            }
            return glm::determinant(basis);
        }

        // Scale of a node, from its TRS `scale` or the column lengths of its `matrix`.
        std::optional<glm::dvec3> NodeScale(const nlohmann::json& node)
        {
            if (node.contains("scale") && node["scale"].is_array() && node["scale"].size() == 3)
            {
                glm::dvec3 scale{ 0.0 };
                for (int i = 0; i < 3; ++i)
                    scale[i] = node["scale"][i].is_number() ? node["scale"][i].get<f64>() : 0.0;
                return scale;
            }
            if (node.contains("matrix") && node["matrix"].is_array() && node["matrix"].size() == 16)
            {
                glm::dvec3 scale{ 0.0 };
                for (int column = 0; column < 3; ++column)
                {
                    glm::dvec3 axis{ 0.0 };
                    for (int row = 0; row < 3; ++row)
                    {
                        const auto& v = node["matrix"][column * 4 + row];
                        axis[row] = v.is_number() ? v.get<f64>() : 0.0;
                    }
                    scale[column] = glm::length(axis);
                }
                return scale;
            }
            return std::nullopt;
        }

        // Whether a node rotates: a non-identity TRS `rotation`, or a matrix whose normalised
        // columns are not the identity basis.
        bool NodeRotates(const nlohmann::json& node)
        {
            if (node.contains("rotation") && node["rotation"].is_array() && node["rotation"].size() == 4)
            {
                const auto& q = node["rotation"];
                return !q[3].is_number() || std::abs(std::abs(q[3].get<f64>()) - 1.0) > 1e-4;
            }
            if (node.contains("matrix") && node["matrix"].is_array() && node["matrix"].size() == 16)
            {
                for (int column = 0; column < 3; ++column)
                {
                    glm::dvec3 axis{ 0.0 };
                    for (int row = 0; row < 3; ++row)
                    {
                        const auto& v = node["matrix"][column * 4 + row];
                        axis[row] = v.is_number() ? v.get<f64>() : 0.0;
                    }
                    const f64 length = glm::length(axis);
                    if (length <= 0.0 || std::abs(axis[column] / length - 1.0) > 1e-4)
                        return true;
                }
            }
            return false;
        }

        bool ReadGltfFiles(const fs::path& descriptor, GltfFiles& out, FString& error)
        {
            nlohmann::json doc;
            if (!ReadGltfJson(descriptor, doc, error))
                return false;
            const auto collect = [&](const char* key, TArray<FString>& into, TArray<FString>* embedded)
            {
                if (!doc.contains(key) || !doc[key].is_array())
                    return;
                i32 index = 0;
                for (const auto& entry : doc[key])
                {
                    const bool hasUri = entry.is_object() && entry.contains("uri") && entry["uri"].is_string();
                    const std::string uri = hasUri ? entry["uri"].get<std::string>() : std::string();
                    if (hasUri && !uri.starts_with("data:"))
                        into.Add(Generic(descriptor.parent_path() / fs::path(uri)));
                    else if (embedded)
                        embedded->Add(FString(fmt::format("image {} ('{}')", index, entry.is_object() ? entry.value("name", std::string("?")) : "?")));
                    ++index;
                }
            };
            collect("buffers", out.Buffers, nullptr); // an embedded buffer is inside the model file
            collect("images", out.Images, &out.EmbeddedImages);
            if (doc.contains("nodes") && doc["nodes"].is_array())
            {
                for (const auto& node : doc["nodes"])
                {
                    if (!node.is_object())
                        continue;
                    const std::optional<glm::dvec3> scale = NodeScale(node);
                    if (!scale)
                        continue;
                    const f64 worst = std::max({ std::abs(scale->x - 1.0), std::abs(scale->y - 1.0), std::abs(scale->z - 1.0) });
                    if (worst > 1e-3)
                        out.ScaledNodes.Add(FString(fmt::format("'{}' scales by [{:.4g}, {:.4g}, {:.4g}]", node.value("name", std::string("?")), scale->x,
                                                                scale->y, scale->z)));
                    if (MatrixDeterminant(node) < 0.0)
                        out.MirroredNodes.Add(FString(node.value("name", std::string("?"))));
                }
                const bool skinned = doc.contains("skins") && doc["skins"].is_array() && !doc["skins"].empty();
                if (skinned)
                {
                    const sizet count = doc["nodes"].size();
                    std::vector<i64> parent(count, -1);
                    for (sizet i = 0; i < count; ++i)
                    {
                        if (!doc["nodes"][i].is_object())
                            continue;
                        for (const auto& child : doc["nodes"][i].value("children", nlohmann::json::array()))
                        {
                            if (child.is_number_unsigned() && child.get<sizet>() < count)
                                parent[child.get<sizet>()] = static_cast<i64>(i);
                        }
                    }
                    std::vector<bool> joint(count, false);
                    for (const auto& skin : doc["skins"])
                    {
                        for (const auto& index : skin.is_object() ? skin.value("joints", nlohmann::json::array()) : nlohmann::json::array())
                        {
                            if (index.is_number_unsigned() && index.get<sizet>() < count)
                                joint[index.get<sizet>()] = true;
                        }
                    }
                    for (sizet i = 0; i < count; ++i)
                    {
                        const bool aboveSkeleton = !joint[i] || parent[i] < 0 || !joint[static_cast<sizet>(parent[i])];
                        if (aboveSkeleton && doc["nodes"][i].is_object() && NodeRotates(doc["nodes"][i]))
                            out.RotatedSkinRoots.Add(FString(doc["nodes"][i].value("name", std::string("?"))));
                    }
                }
            }
            return true;
        }

        void SortPaths(TArray<FString>& paths)
        {
            std::sort(paths.GetData(), paths.GetData() + paths.Num(), [](const FString& a, const FString& b)
                      { return a.ToView() < b.ToView(); });
        }

        std::string Metres(f32 value)
        {
            return fmt::format("{:.2f} m", value);
        }

        void CheckLicence(const fs::path& file, const PipelineConfig& config, TArray<FString>& failures)
        {
            const std::string relative = RelativeToRoot(file, AsPath(config.AssetRoot));
            if (relative.empty())
            {
                failures.Add(FString(fmt::format("{} is outside the asset root {}, so no register entry can cover it", file.generic_string(),
                                                 config.AssetRoot.ToView())));
                return;
            }
            const LicenceEntry* entry = config.Register.Resolve(relative);
            if (!entry)
            {
                failures.Add(FString(fmt::format("Assets/{} has no licence register entry", relative)));
                return;
            }
            const bool allowed = std::ranges::any_of(config.Register.Allowlist, [&](const FString& id)
                                                     { return id.ToView() == entry->Licence.ToView(); });
            if (!allowed)
                failures.Add(FString(fmt::format("Assets/{} is under licence {}, which is not on the allowlist", relative, entry->Licence.ToView())));
            // Under a per-asset root a catch-all cannot vouch for the file: the entry must name
            // the file or the folder that holds it.
            const std::string folder = fs::path(relative).parent_path().generic_string() + "/";
            for (const FString& perFile : config.Register.PerFileRoots)
            {
                if (relative.starts_with(perFile.ToView()) && entry->Path.ToView() != relative)
                {
                    failures.Add(FString(fmt::format("Assets/{} is covered only by the register entry {}; a file under {} needs an entry naming it",
                                                     relative, entry->Path.ToView(), perFile.ToView())));
                    return;
                }
            }
            for (const FString& perAsset : config.Register.PerAssetRoots)
            {
                if (relative.starts_with(perAsset.ToView()) && entry->Path.ToView() != relative && entry->Path.ToView() != folder)
                {
                    failures.Add(FString(fmt::format("Assets/{} is covered only by the register entry {}; a file under {} needs an entry for "
                                                     "itself or its asset folder {}",
                                                     relative, entry->Path.ToView(), perAsset.ToView(), folder)));
                    break;
                }
            }
        }

        // Checks one map: it exists, is licensed, is a power of two no larger than `maxSize`, and has
        // saved import settings. Returns its GPU memory in MiB, or nothing when it cannot be measured.
        // `fail` takes a sentence, `licenceFailures` the register's; `owner` names whose limit maxSize is.
        template<typename Fail>
        std::optional<f64> CheckMap(const fs::path& path, std::string_view owner, u32 maxSize, const PipelineConfig& config, u32& largest, Fail&& fail,
                                    TArray<FString>& licenceFailures)
        {
            const std::string name = path.filename().string();
            if (!fs::is_regular_file(path))
            {
                fail(fmt::format("map {} is missing", name));
                return std::nullopt;
            }
            CheckLicence(path, config, licenceFailures);
            int width = 0, height = 0, channels = 0;
            if (!stbi_info(path.string().c_str(), &width, &height, &channels))
            {
                fail(fmt::format("map {} is not a readable image", name));
                return std::nullopt;
            }
            const u32 side = static_cast<u32>(std::max(width, height));
            largest = std::max(largest, side);
            const auto isPowerOfTwo = [](int v)
            { return v > 0 && (v & (v - 1)) == 0; };
            if (!isPowerOfTwo(width) || !isPowerOfTwo(height))
                fail(fmt::format("map {} is {}x{}, not a power of two", name, width, height));
            if (side > maxSize)
                fail(fmt::format("map {} is {}x{}, over the {} budget of {}", name, width, height, owner, maxSize));
            TextureImportSettings settings;
            const fs::path sidecar(TextureImport::SidecarPathFor(path.generic_string()));
            if (!fs::is_regular_file(sidecar))
                fail(fmt::format("map {} has no saved import settings ({})", name, sidecar.filename().string()));
            else if (!TextureImport::LoadForImage(path.generic_string(), settings))
                fail(fmt::format("map {}'s import settings do not parse", name));
            else
                CheckLicence(sidecar, config, licenceFailures);
            const f64 mips = settings.GenerateMips.value_or(true) ? 4.0 / 3.0 : 1.0;
            return static_cast<f64>(width) * height * BytesPerTexel(settings) * mips / (1024.0 * 1024.0);
        }

        // An image file by its extension, so a map the reader cannot open fails instead of going uncounted.
        bool IsImage(const fs::path& path)
        {
            std::string extension = path.extension().string();
            std::ranges::transform(extension, extension.begin(), [](unsigned char c)
                                   { return static_cast<char>(std::tolower(c)); });
            static constexpr std::string_view kImages[] = { ".png", ".jpg", ".jpeg", ".tga", ".bmp", ".hdr", ".dds" };
            return std::ranges::find(kImages, std::string_view(extension)) != std::end(kImages);
        }
    } // namespace

    const LicenceEntry* LicenceRegister::Resolve(std::string_view relative) const
    {
        const LicenceEntry* best = nullptr;
        for (const LicenceEntry& entry : Entries)
        {
            const std::string_view key = entry.Path.ToView();
            const bool covers = key.ends_with('/') ? relative.starts_with(key) : relative == key;
            if (covers && (!best || key.size() > best->Path.ToView().size()))
                best = &entry;
        }
        return best;
    }

    const KindRules* PipelineConfig::FindKind(std::string_view kind) const
    {
        for (const KindRules& rules : Kinds)
        {
            if (rules.Kind.ToView() == kind)
                return &rules;
        }
        return nullptr;
    }

    bool Report::Passed() const
    {
        if (!Failures.IsEmpty() || Parts.IsEmpty())
            return false;
        return std::ranges::all_of(Parts, [](const PartReport& part)
                                   { return part.Failures.IsEmpty(); });
    }

    FString Report::Describe() const
    {
        std::string text = fmt::format("{}: {}\n", Spec.ToView(), Passed() ? "PASSED" : "FAILED");
        for (const FString& failure : Failures)
            text += fmt::format("  FAIL {}\n", failure.ToView());
        for (const PartReport& part : Parts)
        {
            text += fmt::format("  {} [{}]: {} submeshes, size {:.2f} x {:.2f} x {:.2f} m, LODs", fs::path(part.Mesh.ToStdString()).filename().string(),
                                part.Kind.ToView(), part.Submeshes, part.Size.x, part.Size.y, part.Size.z);
            for (const LodMeasure& lod : part.Lods)
                text += fmt::format(" {}/{:.4f}", lod.Triangles, lod.Error);
            text += fmt::format(", {} maps (largest {}), {:.1f} MiB of its own, {:.1f} MiB from the library", part.TextureCount, part.LargestTexture,
                                part.TextureMiB, part.LibraryTextureMiB);
            if (part.HasBase)
                text += fmt::format(", stands on x {:.2f}..{:.2f} z {:.2f}..{:.2f}", part.Base.x, part.Base.z, part.Base.y, part.Base.w);
            text += "\n";
            for (const FString& failure : part.Failures)
                text += fmt::format("    FAIL {}\n", failure.ToView());
        }
        return FString(text);
    }

    bool LibraryReport::Passed() const
    {
        return Failures.IsEmpty();
    }

    FString LibraryReport::Describe() const
    {
        std::string text = fmt::format("{}: {}, {} maps (largest {}), {:.1f} MiB\n", Directory.ToView(), Passed() ? "PASSED" : "FAILED", TextureCount,
                                       LargestTexture, TextureMiB);
        for (const FString& failure : Failures)
            text += fmt::format("  FAIL {}\n", failure.ToView());
        return FString(text);
    }

    PipelineConfig LoadPipelineConfig(const fs::path& configFile, const fs::path& projectDir)
    {
        YAML::Node root;
        try
        {
            root = YAML::LoadFile(configFile.string())["ArtPipeline"];
        }
        catch (const YAML::Exception& error)
        {
            Malformed(configFile, error.what());
        }
        if (!root)
            Malformed(configFile, "has no ArtPipeline: root");
        if (Required<int>(root, "Version", configFile, "ArtPipeline") != 1)
            Malformed(configFile, "ArtPipeline Version must be 1");

        PipelineConfig config;
        config.AssetRoot = Generic(projectDir / Required<std::string>(root, "AssetRoot", configFile, "ArtPipeline"));
        if (root["RequireMeshImportSettings"])
            config.RequireMeshImportSettings = Required<bool>(root, "RequireMeshImportSettings", configFile, "ArtPipeline");
        if (root["SizeTolerance"])
            config.SizeTolerance = FiniteNonNegative(root, "SizeTolerance", configFile, "ArtPipeline");

        if (const YAML::Node library = root["Library"])
        {
            const std::string directory = Required<std::string>(library, "Root", configFile, "Library");
            if (!directory.ends_with('/') || directory.size() < 2)
                Malformed(configFile, "Library: Root must be a directory below AssetRoot, ending in '/'");
            config.Library.Root = FString(directory);
            config.Library.MaxTextureSize = Required<u32>(library, "MaxTextureSize", configFile, "Library");
            config.Library.MaxTextureMiB = FiniteNonNegative(library, "MaxTextureMiB", configFile, "Library");
        }

        const YAML::Node kinds = root["Kinds"];
        if (!kinds || !kinds.IsSequence() || kinds.size() == 0)
            Malformed(configFile, "ArtPipeline needs a nonempty Kinds list");
        for (const YAML::Node& node : kinds)
        {
            KindRules rules;
            rules.Kind = FString(Required<std::string>(node, "Kind", configFile, "a Kinds entry"));
            const std::string context = "kind " + rules.Kind.ToStdString();
            rules.MaxTriangles = Required<u32>(node, "MaxTriangles", configFile, context);
            rules.MaxTextureSize = Required<u32>(node, "MaxTextureSize", configFile, context);
            rules.MaxTextureMiB = FiniteNonNegative(node, "MaxTextureMiB", configFile, context);
            rules.MinLodLevels = Required<u32>(node, "MinLodLevels", configFile, context);
            const YAML::Node height = node["Height"];
            if (!height || !height.IsSequence() || height.size() != 2)
                Malformed(configFile, context + ": Height must be [min, max] in metres");
            rules.MinHeight = static_cast<f32>(Number(height[0], configFile, context, "Height"));
            rules.MaxHeight = static_cast<f32>(Number(height[1], configFile, context, "Height"));
            if (!std::isfinite(rules.MinHeight) || !std::isfinite(rules.MaxHeight) || rules.MinHeight <= 0.0f || rules.MaxHeight < rules.MinHeight)
                Malformed(configFile, context + ": Height must be finite with 0 < min <= max");
            rules.MaxBelowGround = node["MaxBelowGround"] ? FiniteNonNegative(node, "MaxBelowGround", configFile, context) : 0.0f;
            rules.RequireFootprint = node["RequireFootprint"] ? Required<bool>(node, "RequireFootprint", configFile, context) : false;
            const std::string pivot = Required<std::string>(node, "Pivot", configFile, context);
            if (pivot == "BaseCentre")
                rules.PivotConvention = Pivot::BaseCentre;
            else if (pivot == "BaseAnchor")
                rules.PivotConvention = Pivot::BaseAnchor;
            else if (pivot == "TopAnchor")
                rules.PivotConvention = Pivot::TopAnchor;
            else
                Malformed(configFile, context + ": Pivot must be BaseCentre, BaseAnchor or TopAnchor, not " + pivot);
            if (config.FindKind(rules.Kind.ToView()))
                Malformed(configFile, context + " is listed twice");
            config.Kinds.Add(std::move(rules));
        }

        const fs::path registerFile = projectDir / Required<std::string>(root, "Register", configFile, "ArtPipeline");
        YAML::Node registry;
        try
        {
            registry = YAML::LoadFile(registerFile.string());
        }
        catch (const YAML::Exception& error)
        {
            Malformed(registerFile, error.what());
        }
        for (const YAML::Node& licence : registry["Licences"])
        {
            // Only a licence that says it permits commercial distribution, and whose Id names no
            // non-commercial licence, is on the allowlist (the hook's rule).
            const std::string id = Required<std::string>(licence, "Id", registerFile, "a Licences entry");
            const bool commercial = licence["Commercial"] ? Required<bool>(licence, "Commercial", registerFile, "licence " + id) : false;
            if (commercial && !NamesNonCommercial(id))
                config.Register.Allowlist.Add(FString(id));
        }
        const auto readRoots = [&](const char* key, TArray<FString>& into)
        {
            const YAML::Node roots = registry[key];
            if (!roots)
                return;
            const std::string message = std::string(key) + " must be a list of directories ending in '/'";
            if (!roots.IsSequence())
                Malformed(registerFile, message);
            for (const YAML::Node& rootNode : roots)
            {
                if (!rootNode.IsScalar() || !rootNode.Scalar().ends_with('/'))
                    Malformed(registerFile, message);
                into.Add(FString(rootNode.Scalar()));
            }
        };
        readRoots("PerAssetRoots", config.Register.PerAssetRoots);
        readRoots("PerFileRoots", config.Register.PerFileRoots);
        for (const YAML::Node& entry : registry["Assets"])
        {
            LicenceEntry parsed;
            parsed.Path = FString(Required<std::string>(entry, "Path", registerFile, "an Assets entry"));
            parsed.Licence = FString(Required<std::string>(entry, "Licence", registerFile, "an Assets entry"));
            parsed.Notice = FString(entry["Notice"] ? Required<std::string>(entry, "Notice", registerFile, "an Assets entry") : std::string());
            config.Register.Entries.Add(std::move(parsed));
        }
        return config;
    }

    AssetSpec LoadAssetSpec(const fs::path& specFile)
    {
        YAML::Node root;
        try
        {
            root = YAML::LoadFile(specFile.string())["AssetSpec"];
        }
        catch (const YAML::Exception& error)
        {
            Malformed(specFile, error.what());
        }
        if (!root)
            Malformed(specFile, "has no AssetSpec: root");
        if (Required<int>(root, "Version", specFile, "AssetSpec") != 1)
            Malformed(specFile, "AssetSpec Version must be 1");
        const YAML::Node parts = root["Parts"];
        if (!parts || !parts.IsSequence() || parts.size() == 0)
            Malformed(specFile, "AssetSpec needs a nonempty Parts list");

        AssetSpec spec;
        spec.File = Generic(fs::absolute(specFile));
        const fs::path directory = fs::absolute(specFile).parent_path();
        for (const YAML::Node& node : parts)
        {
            PartSpec part;
            part.Kind = FString(Required<std::string>(node, "Kind", specFile, "a part"));
            if (node["Lods"])
            {
                if (!node["Lods"].IsSequence() || node["Lods"].size() < 2)
                    Malformed(specFile, "a part's Lods must list at least two authored levels, LOD 0 first");
                for (const YAML::Node& lod : node["Lods"])
                {
                    if (!lod.IsScalar())
                        Malformed(specFile, "a part's Lods must be file names");
                    part.Lods.Add(Generic(directory / lod.Scalar()));
                }
                part.Mesh = part.Lods[0];
                if (node["Mesh"])
                    Malformed(specFile, "a part has either Mesh (auto-LOD) or Lods (authored), not both");
            }
            else
            {
                part.Mesh = Generic(directory / Required<std::string>(node, "Mesh", specFile, "a part"));
            }
            const std::string context = "part " + part.Mesh.ToStdString();
            part.Size = Vec3(node, "Size", specFile, context);
            if (const YAML::Node footprint = node["Footprint"])
            {
                if (!footprint.IsSequence() || footprint.size() != 4)
                    Malformed(specFile, context + ": Footprint must be [x0, z0, x1, z1] in metres");
                for (int i = 0; i < 4; ++i)
                {
                    const f64 value = Number(footprint[i], specFile, context, "Footprint");
                    if (!std::isfinite(value))
                        Malformed(specFile, context + ": Footprint must be finite");
                    part.Footprint[i] = static_cast<f32>(value);
                }
                if (!(part.Footprint.x < part.Footprint.z) || !(part.Footprint.y < part.Footprint.w))
                    Malformed(specFile, context + ": Footprint must have x0 < x1 and z0 < z1");
                part.HasFootprint = true;
            }
            spec.Parts.Add(std::move(part));
        }
        return spec;
    }

    TArray<FString> FindAssetSpecs(const fs::path& root)
    {
        TArray<FString> found;
        std::error_code ec;
        for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
        {
            if (it->is_regular_file(ec) && it->path().extension() == ".oloassetspec")
                found.Add(Generic(it->path()));
        }
        SortPaths(found);
        return found;
    }

    f32 SurfaceDeviation(const TArray<glm::vec3>& aPositions, const TArray<u32>& aIndices, const TArray<glm::vec3>& bPositions,
                         const TArray<u32>& bIndices)
    {
        if (aIndices.Num() < 3 || bIndices.Num() < 3)
            return std::numeric_limits<f32>::infinity();
        const TriangleGrid aGrid(aPositions, aIndices);
        const TriangleGrid bGrid(bPositions, bIndices);
        f32 worst = 0.0f;
        std::unordered_set<u32> seen;
        for (const u32 index : bIndices)
        {
            if (seen.insert(index).second)
                worst = std::max(worst, aGrid.Distance(bPositions[static_cast<i32>(index)], worst));
        }
        for (i32 t = 0; t + 2 < aIndices.Num(); t += 3)
        {
            const glm::vec3 centroid = (aPositions[static_cast<i32>(aIndices[t])] + aPositions[static_cast<i32>(aIndices[t + 1])] +
                                        aPositions[static_cast<i32>(aIndices[t + 2])]) /
                                       3.0f;
            worst = std::max(worst, bGrid.Distance(centroid, worst));
        }
        return worst;
    }

    Report Validate(const AssetSpec& spec, const PipelineConfig& config)
    {
        Report report;
        report.Spec = spec.File;
        const fs::path root = AsPath(config.AssetRoot);

        const auto checkLicence = [&](const fs::path& file, TArray<FString>& failures)
        { CheckLicence(file, config, failures); };

        checkLicence(AsPath(spec.File), report.Failures);

        for (const PartSpec& part : spec.Parts)
        {
            PartReport out;
            out.Mesh = part.Mesh;
            out.Kind = part.Kind;
            const fs::path mesh = AsPath(part.Mesh);
            const std::string name = mesh.filename().string();
            const auto fail = [&](const std::string& message)
            { out.Failures.Add(FString(name + ": " + message)); };

            const KindRules* rules = config.FindKind(part.Kind.ToView());
            if (!rules)
            {
                fail(fmt::format("kind {} has no rules in the pipeline config", part.Kind.ToView()));
                report.Parts.Add(std::move(out));
                continue;
            }

            // Every file the part consists of needs a licence entry.
            TArray<FString> levels = part.Lods.IsEmpty() ? TArray<FString>{ part.Mesh } : part.Lods;
            TArray<FString> images;
            for (const FString& level : levels)
            {
                const fs::path file = AsPath(level);
                if (!fs::is_regular_file(file))
                {
                    fail(fmt::format("{} does not exist", file.filename().string()));
                    continue;
                }
                TArray<FString> licenceFailures;
                checkLicence(file, licenceFailures);
                GltfFiles files;
                FString error;
                if ((file.extension() == ".gltf" || file.extension() == ".glb") && !ReadGltfFiles(file, files, error))
                    fail(fmt::format("{} {}", file.filename().string(), error.ToView()));
                for (const FString& embedded : files.EmbeddedImages)
                    fail(fmt::format("{} embeds {}: store maps as files beside the model so they can be budgeted and licensed",
                                     file.filename().string(), embedded.ToView()));
                for (const FString& rotated : files.RotatedSkinRoots)
                    fail(fmt::format("node '{}' above the skeleton rotates a skinned mesh: apply the rotation before export (a Z-up rig?)",
                                     rotated.ToView()));
                for (const FString& mirrored : files.MirroredNodes)
                    fail(fmt::format("node '{}' mirrors the model (negative determinant): apply the transform before export", mirrored.ToView()));
                for (const FString& buffer : files.Buffers)
                {
                    if (!fs::is_regular_file(AsPath(buffer)))
                        fail(fmt::format("buffer {} is missing", buffer.ToView()));
                    else
                        checkLicence(AsPath(buffer), licenceFailures);
                }
                for (const FString& scaled : files.ScaledNodes)
                    fail(fmt::format("node {}: apply the scale before export (a centimetre export?)", scaled.ToView()));
                for (const FString& image : files.Images)
                {
                    if (!std::ranges::any_of(images, [&](const FString& known)
                                             { return known.ToView() == image.ToView(); }))
                        images.Add(image);
                }
                for (const FString& failure : licenceFailures)
                    out.Failures.Add(failure);
            }

            // Textures: existence, power-of-two size within budget, saved import settings, memory.
            SortPaths(images);
            const std::string_view library = config.Library.Root.ToView();
            for (const FString& image : images)
            {
                const fs::path path = AsPath(image);
                const bool shared = !library.empty() && RelativeToRoot(path, root).starts_with(library);
                const std::string_view owner = shared ? std::string_view("library") : rules->Kind.ToView();
                const u32 maxSize = shared ? config.Library.MaxTextureSize : rules->MaxTextureSize;
                const std::optional<f64> memory = CheckMap(path, owner, maxSize, config, out.LargestTexture, fail, out.Failures);
                if (!memory)
                    continue;
                ++out.TextureCount;
                (shared ? out.LibraryTextureMiB : out.TextureMiB) += *memory;
            }
            if (out.TextureMiB > rules->MaxTextureMiB)
                fail(fmt::format("its own maps take {:.1f} MiB, over the {} budget of {:.1f} MiB", out.TextureMiB, rules->Kind.ToView(), rules->MaxTextureMiB));

            // Geometry: scale, up axis, pivot, triangle budget.
            Geometry geometry;
            FString error;
            Ref<MeshSource> source;
            if (!ImportGeometry(mesh, geometry, error, &source))
            {
                fail(fmt::format("the engine's importer refused it: {}", error.ToView()));
                report.Parts.Add(std::move(out));
                continue;
            }
            out.Submeshes = geometry.Submeshes;
            Bounds(geometry, out.BoundsMin, out.BoundsMax);
            glm::vec3 size = out.BoundsMax - out.BoundsMin;
            // What stands on the ground is as tall as it rises above it; its foundation has its own
            // limit, MaxBelowGround.
            if (rules->PivotConvention != Pivot::TopAnchor && out.BoundsMin.y < 0.0f)
                size.y = out.BoundsMax.y;
            out.Size = size;
            const u32 triangles = static_cast<u32>(geometry.Indices.Num() / 3);
            if (triangles > rules->MaxTriangles)
                fail(fmt::format("{} triangles at LOD 0, over the {} budget of {}", triangles, rules->Kind.ToView(), rules->MaxTriangles));

            if (size.y < rules->MinHeight || size.y > rules->MaxHeight)
                fail(fmt::format("is {} tall, outside the {} range {}..{}: not modelled in metres with +Y up?", Metres(size.y), rules->Kind.ToView(),
                                 Metres(rules->MinHeight), Metres(rules->MaxHeight)));
            static constexpr const char* kAxis[] = { "x", "y", "z" };
            for (int axis = 0; axis < 3; ++axis)
            {
                const f32 allowed = part.Size[axis] * config.SizeTolerance + 0.05f;
                if (std::abs(size[axis] - part.Size[axis]) > allowed)
                    fail(fmt::format("measures {} along {}, the spec declares {} (+/- {})", Metres(size[axis]), kAxis[axis], Metres(part.Size[axis]),
                                     Metres(allowed)));
            }

            const f32 lateral = std::max(0.05f, 0.05f * std::max(size.x, size.z));
            const glm::vec3 centre = (out.BoundsMin + out.BoundsMax) * 0.5f;
            if (rules->PivotConvention == Pivot::BaseAnchor || rules->PivotConvention == Pivot::TopAnchor)
            {
                if (out.BoundsMin.x > 0.0f || out.BoundsMax.x < 0.0f || out.BoundsMin.z > 0.0f || out.BoundsMax.z < 0.0f)
                    fail("its pivot lies outside its own footprint");
            }
            else if (std::abs(centre.x) > lateral || std::abs(centre.z) > lateral)
            {
                fail(fmt::format("its pivot is {:.2f}, {:.2f} m off the middle of its footprint", centre.x, centre.z));
            }
            if (rules->PivotConvention != Pivot::TopAnchor)
            {
                if (out.BoundsMin.y < -rules->MaxBelowGround - 0.02f || out.BoundsMin.y > 0.05f)
                    fail(fmt::format("its base is at y = {}, the pivot must be at ground level (at most {} below)", Metres(out.BoundsMin.y),
                                     Metres(rules->MaxBelowGround)));
            }
            else if (std::abs(out.BoundsMax.y) > 0.1f)
            {
                fail(fmt::format("its top is at y = {}, the pivot must be at the grip on top", Metres(out.BoundsMax.y)));
            }

            // Footprint: what the part stands on lies inside the rectangle a placement reserves.
            // A TopAnchor part hangs, so nothing of it stands on the ground.
            for (const u32 index : rules->PivotConvention == Pivot::TopAnchor ? TArray<u32>{} : geometry.Indices)
            {
                const glm::vec3& p = geometry.Positions[static_cast<i32>(index)];
                if (p.y > 0.1f)
                    continue;
                const glm::vec4 point{ p.x, p.z, p.x, p.z };
                out.Base = out.HasBase ? glm::vec4(std::min(out.Base.x, p.x), std::min(out.Base.y, p.z), std::max(out.Base.z, p.x), std::max(out.Base.w, p.z))
                                       : point;
                out.HasBase = true;
            }
            if (rules->RequireFootprint && !part.HasFootprint)
                fail(fmt::format("declares no Footprint, which every {} needs", rules->Kind.ToView()));
            if (part.HasFootprint)
            {
                static constexpr f32 kFootprintSlack = 0.05f;
                if (!out.HasBase)
                    fail("declares a Footprint but nothing of it reaches the ground (y <= 0.1 m)");
                else if (out.Base.x < part.Footprint.x - kFootprintSlack || out.Base.y < part.Footprint.y - kFootprintSlack ||
                         out.Base.z > part.Footprint.z + kFootprintSlack || out.Base.w > part.Footprint.w + kFootprintSlack)
                    fail(fmt::format("stands on x {:.2f}..{:.2f}, z {:.2f}..{:.2f} m, outside its declared Footprint x {:.2f}..{:.2f}, z {:.2f}..{:.2f}",
                                     out.Base.x, out.Base.z, out.Base.y, out.Base.w, part.Footprint.x, part.Footprint.z, part.Footprint.y,
                                     part.Footprint.w));
            }

            // LOD chain: falling triangles, rising error, at least MinLodLevels levels.
            const f32 extent = std::max({ size.x, size.y, size.z, 1e-6f });
            out.Lods.Add(LodMeasure{ triangles, 0.0f });
            if (part.Lods.IsEmpty())
            {
                // The chain the editor builds: the process-wide settings with the model's
                // saved import settings applied (ModelImporter::EnsureAutoLODGroup).
                MeshOptimization::AutoLODSettings settings = ModelImporter::GetAutoLODConfig().Settings;
                MeshImportSettings saved;
                const fs::path sidecar(MeshImport::SidecarPathFor(mesh.generic_string()));
                if (fs::is_regular_file(sidecar))
                {
                    if (!MeshImport::LoadForModel(mesh.generic_string(), saved))
                        fail(fmt::format("its import settings {} do not parse", sidecar.filename().string()));
                    else
                        checkLicence(sidecar, out.Failures);
                }
                else if (config.RequireMeshImportSettings)
                {
                    fail(fmt::format("has no saved import settings ({})", sidecar.filename().string()));
                }
                saved.ApplyTo(settings);
                const auto chain = (saved.AutoLODEnabled.has_value() && !*saved.AutoLODEnabled)
                                       ? TArray<MeshOptimization::AutoLODChainEntry>{}
                                       : MeshOptimization::BuildAutoLODChain(*source, settings);
                for (i32 level = 1; level < chain.Num(); ++level)
                    out.Lods.Add(LodMeasure{ chain[level].TriangleCount, chain[level].Error });
            }
            else
            {
                for (i32 level = 1; level < part.Lods.Num(); ++level)
                {
                    Geometry coarse;
                    FString lodError;
                    if (!ImportGeometry(AsPath(part.Lods[level]), coarse, lodError))
                    {
                        fail(fmt::format("LOD {} does not import: {}", level, lodError.ToView()));
                        continue;
                    }
                    const f32 deviation = SurfaceDeviation(geometry.Positions, geometry.Indices, coarse.Positions, coarse.Indices);
                    out.Lods.Add(LodMeasure{ static_cast<u32>(coarse.Indices.Num() / 3), deviation / extent });
                }
            }
            if (static_cast<u32>(out.Lods.Num()) < rules->MinLodLevels)
                fail(fmt::format("has {} LOD level(s), the {} rules need {}", out.Lods.Num(), rules->Kind.ToView(), rules->MinLodLevels));
            for (i32 level = 1; level < out.Lods.Num(); ++level)
            {
                const LodMeasure& finer = out.Lods[level - 1];
                const LodMeasure& coarser = out.Lods[level];
                if (coarser.Triangles >= finer.Triangles)
                    fail(fmt::format("LOD {} has {} triangles, not fewer than LOD {}'s {}", level, coarser.Triangles, level - 1, finer.Triangles));
                if (!(coarser.Error > finer.Error))
                    fail(fmt::format("LOD {}'s error {:.4f} does not exceed LOD {}'s {:.4f}: the chain is not monotone", level, coarser.Error, level - 1,
                                     finer.Error));
            }
            report.Parts.Add(std::move(out));
        }
        return report;
    }

    LibraryReport ValidateLibrary(const PipelineConfig& config)
    {
        LibraryReport report;
        const auto fail = [&](const std::string& message)
        { report.Failures.Add(FString(message)); };
        if (config.Library.Root.IsEmpty())
        {
            fail("the pipeline config names no Library");
            return report;
        }
        const fs::path directory = AsPath(config.AssetRoot) / config.Library.Root.ToStdString();
        report.Directory = Generic(directory);
        TArray<FString> maps;
        std::error_code ec;
        for (fs::recursive_directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec))
        {
            if (it->is_regular_file(ec) && IsImage(it->path()))
                maps.Add(Generic(it->path()));
        }
        if (ec || maps.IsEmpty())
            fail(fmt::format("the library {} {}", report.Directory.ToView(), ec ? "cannot be read: " + ec.message() : std::string("holds no maps")));
        SortPaths(maps);
        for (const FString& map : maps)
        {
            const std::optional<f64> memory = CheckMap(AsPath(map), "library", config.Library.MaxTextureSize, config, report.LargestTexture, fail, report.Failures);
            if (!memory)
                continue;
            ++report.TextureCount;
            report.TextureMiB += *memory;
        }
        if (report.TextureMiB > config.Library.MaxTextureMiB)
            fail(fmt::format("the library's maps take {:.1f} MiB, over its budget of {:.1f} MiB", report.TextureMiB, config.Library.MaxTextureMiB));
        return report;
    }

    Report ValidateFile(const fs::path& specFile, const PipelineConfig& config)
    {
        try
        {
            return Validate(LoadAssetSpec(specFile), config);
        }
        catch (const std::exception& error)
        {
            Report report;
            report.Spec = Generic(specFile);
            report.Failures.Add(FString(error.what()));
            return report;
        }
    }
} // namespace OloEngine::AssetValidation
