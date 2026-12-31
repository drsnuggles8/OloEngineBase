#include "OloEnginePCH.h"
#include "ForestCanopy.h"
#include "ForestLoading.h"
#include "OloEngine/Core/LaunchProgress.h"
#include "OloEngine/Core/LaunchTimeline.h"
#include "OloEngine/Task/ParallelFor.h"

#include "OloEngine/Project/ContentPath.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/ModelTexturePath.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/TextureCompression.h"
#include "OloEngine/Terrain/Foliage/FoliageKinds.h"
#include "OloEngine/Terrain/Foliage/FoliageLodTransition.h"
#include "OloEngine/Terrain/Foliage/FoliagePlacement.h"
#include "OloEngine/Terrain/TerrainTile.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/packing.hpp>
#include <nlohmann/json.hpp>
#include <stb_image/stb_image.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <functional>
#include <iterator>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace OloEngine
{
    namespace
    {
        // Whether a layer's plants are part of the forest and so of its far colour. Rock is not, and
        // the grass around the camera has no place on a map.
        [[nodiscard]] bool MakesForest(const FoliageLayer& layer)
        {
            return layer.Enabled && layer.FollowsForest && !(layer.CoverRadius > 0.0f) && layer.Density > 0.0f;
        }
    } // namespace

    namespace
    {
        constexpr f32 kCrownRadiusRatio = 0.31f;
        constexpr f32 kCrownSmoothStart = 0.42f;
        constexpr f32 kCrownLobe5Amp = 0.18f;
        constexpr f32 kCrownLobe9Amp = 0.08f;
        constexpr f32 kCrownMaxStarFactor = 1.0f + kCrownLobe5Amp + kCrownLobe9Amp;
        // The radius of the disk with a crown's area: the root of 1 + (kCrownLobe5Amp^2 + kCrownLobe9Amp^2) / 2.
        constexpr f32 kCrownMeanStarFactor = 1.00966f;

        // Closed-form polar integral of (1 - smoothstep(kCrownSmoothStart, 1, r / (R * star(theta))))
        // over an isolated scalloped crown footprint, in units of R^2 (~1.6683).
        // Shared between FromTrees and FromHabitat so horizon coverage matches the tree rasterizer.
        constexpr f32 kCrownAreaFactor = []() constexpr
        {
            constexpr f32 a = kCrownSmoothStart;
            constexpr f32 w = 1.0f - a;
            constexpr f32 angularMeanSq =
                1.0f + 0.5f * (kCrownLobe5Amp * kCrownLobe5Amp + kCrownLobe9Amp * kCrownLobe9Amp);
            constexpr f32 radialIntegral = 0.5f * a * a + w * (0.5f * a + 0.15f * w);
            return 2.0f * glm::pi<f32>() * angularMeanSq * radialIntegral;
        }();

        struct ResolvedCrownColor
        {
            glm::vec3 Color{ 1.0f };
            bool HasVisibleTexels = true;
        };

        f32 SrgbByteToLinear(u8 byte)
        {
            const f32 c = static_cast<f32>(byte) / 255.0f;
            return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
        }

        std::string LowerAscii(std::string_view text)
        {
            std::string out(text);
            for (char& ch : out)
                ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            return out;
        }

        std::string TrimAscii(std::string_view text)
        {
            sizet begin = 0;
            sizet end = text.size();
            while (begin < end && std::isspace(static_cast<unsigned char>(text[begin])))
                ++begin;
            while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])))
                --end;
            return std::string(text.substr(begin, end - begin));
        }

        struct MeshAlbedoCandidates
        {
            std::vector<std::filesystem::path> Preferred;
            std::vector<std::filesystem::path> Fallback;
            bool HasUntexturedUsedMaterial = false;
            // Where the crown's own triangles lie on a foliage map: u, v and the area
            // seen from above, by the map's path. Empty = take the whole map.
            std::unordered_map<std::string, TArray<glm::vec3>> Seen;
        };

        void AppendUniquePath(std::vector<std::filesystem::path>& list, const std::filesystem::path& path)
        {
            if (std::ranges::find(list, path) == list.end())
                list.push_back(path);
        }

        // glTF names its images by URI, so "My%20Tree.png" is "My Tree.png" on disk.
        std::string DecodeUri(std::string_view uri)
        {
            const auto hex = [](char ch)
            { return ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10
                                                     : ch >= 'A' && ch <= 'F'   ? ch - 'A' + 10
                                                                                : -1; };
            std::string out;
            out.reserve(uri.size());
            for (sizet i = 0; i < uri.size(); ++i)
            {
                if (uri[i] == '%' && i + 2 < uri.size() && hex(uri[i + 1]) >= 0 && hex(uri[i + 2]) >= 0)
                {
                    out.push_back(static_cast<char>(hex(uri[i + 1]) * 16 + hex(uri[i + 2])));
                    i += 2;
                }
                else
                    out.push_back(uri[i]);
            }
            return out;
        }

        // One accessor of a glTF file with its buffer beside it, as floats. Empty when the
        // file stores it in a way this does not read; the caller then does without it.
        TArray<f32> ReadGltfFloats(const std::filesystem::path& meshFile, const nlohmann::json& gltf, u64 accessorIndex,
                                   u32 components, std::unordered_map<u64, std::string>& buffers)
        {
            const auto at = [&](const char* list, u64 index) -> const nlohmann::json*
            {
                const auto it = gltf.find(list);
                return it != gltf.end() && it->is_array() && index < it->size() && (*it)[index].is_object() ? &(*it)[index] : nullptr;
            };
            const auto number = [](const nlohmann::json& object, const char* key, u64 fallback)
            {
                const auto it = object.find(key);
                return it != object.end() && it->is_number_unsigned() ? it->get<u64>() : fallback;
            };
            constexpr u64 kNone = ~0ull;
            constexpr u64 kLargest = 1ull << 31;
            const auto* accessor = at("accessors", accessorIndex);
            const auto* view = accessor && !accessor->contains("sparse") ? at("bufferViews", number(*accessor, "bufferView", kNone)) : nullptr;
            if (!view)
                return {};
            const u64 bufferIndex = number(*view, "buffer", kNone);
            const auto* buffer = at("buffers", bufferIndex);
            const auto uri = buffer ? buffer->find("uri") : nlohmann::json::const_iterator{};
            if (!buffer || uri == buffer->end() || !uri->is_string())
                return {};
            auto [bytes, added] = buffers.try_emplace(bufferIndex);
            if (added)
            {
                const std::filesystem::path name = DecodeUri(uri->get_ref<const std::string&>());
                if (name.is_absolute() || name.has_parent_path())
                    return {};
                std::ifstream in(meshFile.parent_path() / name, std::ios::binary);
                bytes->second.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            }
            const std::string& data = bytes->second;
            const u64 type = number(*accessor, "componentType", 0);
            const u64 size = type == 5126 || type == 5125 ? 4 : type == 5123 ? 2
                                                                             : 0;
            const u64 count = number(*accessor, "count", 0);
            const u64 stride = number(*view, "byteStride", size * components);
            const u64 begin = number(*view, "byteOffset", 0);
            const u64 offset = number(*accessor, "byteOffset", 0);
            if (!size || !count || count > kLargest / 64 || stride < size * components || stride > 252 || begin > kLargest || offset > kLargest ||
                begin + offset + (count - 1) * stride + size * components > data.size())
                return {};
            // A normalized short is a share of its range: a texture coordinate, not a texel.
            const auto normalized = accessor->find("normalized");
            const bool isShare = normalized != accessor->end() && normalized->is_boolean() && normalized->get<bool>();
            TArray<f32> out;
            out.SetNumUninitialized(static_cast<i32>(count * components));
            for (u64 i = 0; i < count; ++i)
            {
                for (u32 c = 0; c < components; ++c)
                {
                    const char* from = data.data() + begin + offset + i * stride + c * size;
                    f32& to = out[static_cast<i32>(i * components + c)];
                    if (type == 5126)
                        std::memcpy(&to, from, 4);
                    else if (type == 5125)
                    {
                        u32 whole = 0;
                        std::memcpy(&whole, from, 4);
                        to = static_cast<f32>(whole);
                    }
                    else
                    {
                        u16 whole = 0;
                        std::memcpy(&whole, from, 2);
                        to = isShare ? static_cast<f32>(whole) / 65535.0f : static_cast<f32>(whole);
                    }
                    if (!std::isfinite(to))
                        return {};
                }
            }
            return out;
        }

        // Six points on every triangle of `primitive`, each with its share of the
        // triangle's area as seen from above.
        void AppendSeenFromAbove(const std::filesystem::path& meshFile, const nlohmann::json& gltf, const nlohmann::json& primitive,
                                 std::unordered_map<u64, std::string>& buffers, TArray<glm::vec3>& seen)
        {
            const auto attributes = primitive.find("attributes");
            const auto index = primitive.find("indices");
            if (attributes == primitive.end() || !attributes->is_object() || index == primitive.end() || !index->is_number_unsigned())
                return;
            const auto position = attributes->find("POSITION");
            const auto uv = attributes->find("TEXCOORD_0");
            if (position == attributes->end() || uv == attributes->end() || !position->is_number_unsigned() || !uv->is_number_unsigned())
                return;
            const auto points = ReadGltfFloats(meshFile, gltf, position->get<u64>(), 3, buffers);
            const auto uvs = ReadGltfFloats(meshFile, gltf, uv->get<u64>(), 2, buffers);
            const auto corners = ReadGltfFloats(meshFile, gltf, index->get<u64>(), 1, buffers);
            const auto vertices = static_cast<sizet>(std::min(points.Num() / 3, uvs.Num() / 2));
            constexpr std::array<glm::vec3, 6> kInside{ { { 0.66f, 0.17f, 0.17f }, { 0.17f, 0.66f, 0.17f }, { 0.17f, 0.17f, 0.66f }, { 0.44f, 0.44f, 0.12f }, { 0.44f, 0.12f, 0.44f }, { 0.12f, 0.44f, 0.44f } } };
            for (i32 i = 0; i + 2 < corners.Num(); i += 3)
            {
                const std::array<sizet, 3> v{ static_cast<sizet>(corners[i]), static_cast<sizet>(corners[i + 1]), static_cast<sizet>(corners[i + 2]) };
                if (std::max({ v[0], v[1], v[2] }) >= vertices)
                    continue;
                const auto ground = [&](sizet k)
                { return glm::vec2(points[static_cast<i32>(v[k] * 3)], points[static_cast<i32>(v[k] * 3 + 2)]); };
                const auto map = [&](sizet k)
                { return glm::vec2(uvs[static_cast<i32>(v[k] * 2)], uvs[static_cast<i32>(v[k] * 2 + 1)]); };
                const glm::vec2 a = ground(1) - ground(0);
                const glm::vec2 b = ground(2) - ground(0);
                const f32 area = std::abs(a.x * b.y - a.y * b.x);
                if (!(area > 0.0f) || !std::isfinite(area))
                    continue;
                for (const auto& w : kInside)
                    seen.Add(glm::vec3(map(0) * w.x + map(1) * w.y + map(2) * w.z, area));
            }
        }

        MeshAlbedoCandidates FindFoliageAlbedosForGltf(const std::filesystem::path& meshFile)
        {
            MeshAlbedoCandidates candidates;
            std::ifstream file(meshFile);
            const auto gltf = nlohmann::json::parse(file, nullptr, false);
            if (!gltf.is_object())
            {
                OLO_CORE_WARN("ForestCanopy: '{}' is not readable glTF; its far trees are drawn white", meshFile.string());
                return candidates;
            }
            // Element `index` of a top-level array, or null.
            const auto element = [&](const char* list, const nlohmann::json& index) -> const nlohmann::json*
            {
                const auto it = gltf.find(list);
                if (it == gltf.end() || !it->is_array() || !index.is_number_unsigned() || index.get<u64>() >= it->size())
                    return nullptr;
                const nlohmann::json& found = (*it)[index.get<u64>()];
                return found.is_object() ? &found : nullptr;
            };
            const auto field = [](const nlohmann::json* object, const char* key) -> const nlohmann::json*
            {
                if (!object || !object->is_object())
                    return nullptr;
                const auto it = object->find(key);
                return it == object->end() ? nullptr : &*it;
            };

            const std::filesystem::path projectAssets =
                Project::GetActive() ? std::filesystem::path(Project::GetAssetDirectory()) : std::filesystem::path();
            std::unordered_map<u64, std::string> buffers;
            const auto addMaterial = [&](const nlohmann::json* material, const nlohmann::json& primitive)
            {
                const auto* textureIndex = field(field(field(material, "pbrMetallicRoughness"), "baseColorTexture"), "index");
                const auto* imageIndex = textureIndex ? field(element("textures", *textureIndex), "source") : nullptr;
                const auto* uri = imageIndex ? field(element("images", *imageIndex), "uri") : nullptr;
                if (!uri || !uri->is_string() || uri->get_ref<const std::string&>().starts_with("data:"))
                {
                    if (textureIndex)
                        OLO_CORE_WARN("ForestCanopy: '{}' embeds a base colour texture; the far forest reads image files only", meshFile.string());
                    candidates.HasUntexturedUsedMaterial = true;
                    return;
                }
                const std::string texName = DecodeUri(uri->get_ref<const std::string&>());
                std::string refusal;
                const auto resolved = ModelTexturePath::Resolve(meshFile.parent_path(), std::filesystem::path(texName), projectAssets, refusal);
                if (!resolved)
                {
                    OLO_CORE_WARN("ForestCanopy: rejecting material texture path '{}' from '{}': {}", texName, meshFile.string(), refusal);
                    candidates.HasUntexturedUsedMaterial = true;
                    return;
                }
                const auto* name = field(material, "name");
                const bool isBark = ForestCanopy::IsBarkMaterial(name && name->is_string() ? name->get_ref<const std::string&>() : "", texName);
                AppendUniquePath(isBark ? candidates.Fallback : candidates.Preferred, *resolved);
                if (!isBark)
                    AppendSeenFromAbove(meshFile, gltf, primitive, buffers, candidates.Seen[resolved->generic_string()]);
            };

            const auto* meshes = field(&gltf, "meshes");
            if (!meshes || !meshes->is_array())
                return candidates;
            for (const auto& mesh : *meshes)
            {
                const auto* primitives = field(&mesh, "primitives");
                if (!primitives || !primitives->is_array())
                    continue;
                for (const auto& primitive : *primitives)
                {
                    const auto* index = field(&primitive, "material");
                    addMaterial(index ? element("materials", *index) : nullptr, primitive);
                }
            }
            return candidates;
        }

        MeshAlbedoCandidates FindFoliageAlbedosForMesh(const std::filesystem::path& meshFile)
        {
            MeshAlbedoCandidates candidates;
            if (meshFile.empty())
                return candidates;
            const std::string extension = LowerAscii(meshFile.extension().string());
            if (extension == ".gltf")
                return FindFoliageAlbedosForGltf(meshFile);
            if (extension != ".obj")
            {
                OLO_CORE_WARN("ForestCanopy: cannot read the materials of '{}'; the far forest takes the layer's AlbedoPath, or white", meshFile.string());
                return candidates;
            }
            std::ifstream obj(meshFile);
            if (!obj)
                return candidates;
            std::string line;
            std::filesystem::path mtlPath;
            std::unordered_set<std::string> usedMaterials;
            const std::filesystem::path meshDir = meshFile.parent_path();
            const std::filesystem::path projectAssets =
                Project::GetActive() ? std::filesystem::path(Project::GetAssetDirectory()) : std::filesystem::path();
            while (std::getline(obj, line))
            {
                std::istringstream iss(line);
                std::string keyword;
                if (!(iss >> keyword))
                    continue;
                if (keyword == "mtllib" && mtlPath.empty())
                {
                    std::string rest;
                    std::getline(iss, rest);
                    const std::string mtlName = TrimAscii(rest);
                    if (!mtlName.empty())
                    {
                        std::string refusal;
                        if (const auto resolved = ModelTexturePath::Resolve(meshDir, std::filesystem::path(mtlName), projectAssets, refusal))
                            mtlPath = *resolved;
                        else
                            OLO_CORE_WARN("ForestCanopy: rejecting material library path '{}' from '{}': {}", mtlName, meshFile.string(), refusal);
                    }
                }
                else if (keyword == "usemtl")
                {
                    std::string rest;
                    std::getline(iss, rest);
                    const std::string matName = TrimAscii(rest);
                    if (!matName.empty())
                        usedMaterials.insert(matName);
                }
            }
            if (mtlPath.empty())
                return candidates;
            std::ifstream mtl(mtlPath);
            if (!mtl)
                return candidates;
            std::string currentMat;
            std::unordered_set<std::string> texturedUsedMaterials;
            while (std::getline(mtl, line))
            {
                std::istringstream iss(line);
                std::string keyword;
                if (!(iss >> keyword))
                    continue;
                if (keyword == "newmtl")
                {
                    std::string rest;
                    std::getline(iss, rest);
                    currentMat = TrimAscii(rest);
                }
                else if (keyword == "map_Kd")
                {
                    if (!usedMaterials.empty() && !usedMaterials.contains(currentMat))
                        continue;
                    std::string rest;
                    std::getline(iss, rest);
                    const std::string texName = TrimAscii(rest);
                    if (texName.empty())
                        continue;
                    // Resolve relative to meshDir (matching Model::LoadMaterialTextures / AnimatedModel),
                    // so canopy and rendered mesh parts always enforce identical path roots.
                    std::string refusal;
                    const auto resolved = ModelTexturePath::Resolve(meshDir, std::filesystem::path(texName), projectAssets, refusal);
                    if (!resolved)
                    {
                        OLO_CORE_WARN("ForestCanopy: rejecting material texture path '{}' from '{}': {}", texName, mtlPath.string(), refusal);
                        continue;
                    }
                    const std::filesystem::path& texPath = *resolved;
                    if (!currentMat.empty())
                        texturedUsedMaterials.insert(currentMat);
                    const bool isBark = ForestCanopy::IsBarkMaterial(currentMat, texName);
                    if (!isBark)
                        AppendUniquePath(candidates.Preferred, texPath);
                    else
                        AppendUniquePath(candidates.Fallback, texPath);
                }
            }
            if (!usedMaterials.empty())
            {
                for (const auto& mat : usedMaterials)
                {
                    if (!texturedUsedMaterials.contains(mat))
                    {
                        candidates.HasUntexturedUsedMaterial = true;
                        break;
                    }
                }
            }
            return candidates;
        }

        ResolvedCrownColor ComputeMeanFromUnorm8Pixels(const u8* pixels, u64 pixelCount, u32 channels, f32 alphaCutoff)
        {
            if (!pixels || pixelCount == 0u || channels < 1u || channels > 4u)
                return { glm::vec3(1.0f), true };
            // One- and two-channel images upload as linear R8 / RG8 with no swizzle
            // (OpenGLTexture2D / VulkanTexture2D), so the card samples (r, 0, 0, 1)
            // and (r, g, 0, 1): no sRGB decode and no alpha to test against.
            if (channels <= 2u)
            {
                glm::dvec3 linear(0.0);
                for (u64 i = 0; i < pixelCount; ++i)
                {
                    const u8* p = pixels + i * static_cast<u64>(channels);
                    linear.r += p[0] / 255.0;
                    if (channels == 2u)
                        linear.g += p[1] / 255.0;
                }
                return { glm::vec3(linear / static_cast<f64>(pixelCount)), true };
            }
            const f32 cutoff = std::isfinite(alphaCutoff) ? std::clamp(alphaCutoff, 0.0f, 1.0f) : 0.5f;
            glm::dvec3 sum(0.0);
            u64 count = 0;
            for (u64 i = 0; i < pixelCount; ++i)
            {
                const u8* p = pixels + i * static_cast<u64>(channels);
                u8 r = 255u;
                u8 g = 255u;
                u8 b = 255u;
                u8 a = 255u;
                if (channels == 4u)
                {
                    r = p[0];
                    g = p[1];
                    b = p[2];
                    a = p[3];
                }
                else
                {
                    r = p[0];
                    g = p[1];
                    b = p[2];
                }
                // Match GPU unorm8 alpha test (tex.a < cutoff) without integer truncation.
                if (static_cast<f32>(a) / 255.0f < cutoff)
                    continue;
                sum.r += SrgbByteToLinear(r);
                sum.g += SrgbByteToLinear(g);
                sum.b += SrgbByteToLinear(b);
                ++count;
            }
            return count > 0
                       ? ResolvedCrownColor{ glm::vec3(sum / static_cast<f64>(count)), true }
                       : ResolvedCrownColor{ glm::vec3(0.0f), false };
        }

        ResolvedCrownColor ComputeMeanFromFloat32Pixels(const f32* pixels, u64 pixelCount, u32 channels, f32 alphaCutoff)
        {
            if (!pixels || pixelCount == 0u || (channels != 3u && channels != 4u))
                return { glm::vec3(1.0f), true };
            const f32 cutoff = std::isfinite(alphaCutoff) ? std::clamp(alphaCutoff, 0.0f, 1.0f) : 0.5f;
            glm::dvec3 sum(0.0);
            u64 count = 0;
            for (u64 i = 0; i < pixelCount; ++i)
            {
                const f32* p = pixels + i * static_cast<u64>(channels);
                const f32 a = channels == 4u ? (std::isfinite(p[3]) ? p[3] : 0.0f) : 1.0f;
                if (a < cutoff)
                    continue;
                const f32 r = std::isfinite(p[0]) ? std::clamp(p[0], 0.0f, 1.0f) : 0.0f;
                const f32 g = std::isfinite(p[1]) ? std::clamp(p[1], 0.0f, 1.0f) : 0.0f;
                const f32 b = std::isfinite(p[2]) ? std::clamp(p[2], 0.0f, 1.0f) : 0.0f;
                sum.r += r;
                sum.g += g;
                sum.b += b;
                ++count;
            }
            return count > 0
                       ? ResolvedCrownColor{ glm::vec3(sum / static_cast<f64>(count)), true }
                       : ResolvedCrownColor{ glm::vec3(0.0f), false };
        }

        ResolvedCrownColor ComputeMeanFromHalfRgbaPixels(const u16* pixels, u64 pixelCount, f32 alphaCutoff)
        {
            if (!pixels || pixelCount == 0u)
                return { glm::vec3(1.0f), true };
            const f32 cutoff = std::isfinite(alphaCutoff) ? std::clamp(alphaCutoff, 0.0f, 1.0f) : 0.5f;
            glm::dvec3 sum(0.0);
            u64 count = 0;
            for (u64 i = 0; i < pixelCount; ++i)
            {
                const u16* p = pixels + i * 4u;
                const f32 a = glm::unpackHalf1x16(p[3]);
                if (!std::isfinite(a) || a < cutoff)
                    continue;
                const f32 r = glm::unpackHalf1x16(p[0]);
                const f32 g = glm::unpackHalf1x16(p[1]);
                const f32 b = glm::unpackHalf1x16(p[2]);
                sum.r += std::isfinite(r) ? std::clamp(r, 0.0f, 1.0f) : 0.0f;
                sum.g += std::isfinite(g) ? std::clamp(g, 0.0f, 1.0f) : 0.0f;
                sum.b += std::isfinite(b) ? std::clamp(b, 0.0f, 1.0f) : 0.0f;
                ++count;
            }
            return count > 0
                       ? ResolvedCrownColor{ glm::vec3(sum / static_cast<f64>(count)), true }
                       : ResolvedCrownColor{ glm::vec3(0.0f), false };
        }

        // The mean over the crown's own triangles, weighted by how much of each is seen from
        // above. A map that needles share with bark and dead twigs has a mean of its own that
        // no crown shows. False when nothing usable is seen.
        bool MeanOverSeen(const u8* pixels, glm::ivec2 size, i32 channels, const TArray<glm::vec3>& seen, f32 cutoff, glm::vec3& mean)
        {
            glm::dvec3 sum(0.0);
            f64 weight = 0.0;
            for (const auto& point : seen)
            {
                const glm::vec2 uv = glm::fract(glm::vec2(point));
                const glm::ivec2 texel = glm::min(glm::ivec2(uv * glm::vec2(size)), size - 1);
                const u8* p = pixels + (static_cast<sizet>(texel.y) * static_cast<sizet>(size.x) + static_cast<sizet>(texel.x)) * static_cast<sizet>(channels);
                if (channels == 4 && static_cast<f32>(p[3]) / 255.0f < cutoff)
                    continue;
                sum += static_cast<f64>(point.z) * glm::dvec3(SrgbByteToLinear(p[0]), SrgbByteToLinear(p[1]), SrgbByteToLinear(p[2]));
                weight += point.z;
            }
            if (!(weight > 0.0))
                return false;
            mean = glm::vec3(sum / weight);
            return true;
        }

        ResolvedCrownColor MeanOpaqueLinearAlbedo(const std::filesystem::path& imagePath, f32 alphaCutoff,
                                                  const TArray<glm::vec3>* seen = nullptr)
        {
            if (imagePath.empty())
                return { glm::vec3(1.0f), true };
            std::error_code ec;
            const auto fileSize = std::filesystem::file_size(imagePath, ec);
            const auto writeTime = std::filesystem::last_write_time(imagePath, ec);
            if (ec || fileSize == 0)
                return { glm::vec3(1.0f), true };

            struct CachedMean
            {
                u64 Size = 0;
                std::filesystem::file_time_type Mtime{};
                f32 Cutoff = 0.0f;
                ResolvedCrownColor Resolved{};
            };
            static std::mutex s_CacheMutex;
            static std::unordered_map<std::string, CachedMean> s_Cache;
            std::string key = imagePath.generic_string();
            if (seen && !seen->IsEmpty())
            {
                // Two meshes on one map show different parts of it.
                const std::string_view bytes(reinterpret_cast<const char*>(seen->GetData()), static_cast<sizet>(seen->Num()) * sizeof(glm::vec3));
                key += "|" + std::to_string(seen->Num()) + "|" + std::to_string(std::hash<std::string_view>{}(bytes));
            }
            const f32 cutoff = std::isfinite(alphaCutoff) ? std::clamp(alphaCutoff, 0.0f, 1.0f) : 0.5f;
            {
                std::scoped_lock lock(s_CacheMutex);
                if (const auto it = s_Cache.find(key);
                    it != s_Cache.end() && it->second.Size == fileSize && it->second.Mtime == writeTime &&
                    Math::BitwiseEqual(it->second.Cutoff, cutoff))
                {
                    return it->second.Resolved;
                }
            }

            int width = 0, height = 0, channels = 0;
            // Native channels, as Texture2D uploads them: a grey or grey-alpha PNG is
            // R8 / RG8 on the GPU, not the RGBA that stbi would expand it to.
            ::stbi_set_flip_vertically_on_load_thread(0); // glTF counts V from the top row
            stbi_uc* pixels = stbi_load(imagePath.string().c_str(), &width, &height, &channels, 0);
            if (!pixels || width <= 0 || height <= 0 || channels < 1 || channels > 4)
            {
                stbi_image_free(pixels);
                return { glm::vec3(1.0f), true };
            }

            ResolvedCrownColor resolved;
            if (!seen || channels < 3 || !MeanOverSeen(pixels, { width, height }, channels, *seen, cutoff, resolved.Color))
                resolved = ComputeMeanFromUnorm8Pixels(
                    pixels, static_cast<u64>(width) * static_cast<u64>(height), static_cast<u32>(channels), cutoff);
            stbi_image_free(pixels);
            {
                std::scoped_lock lock(s_CacheMutex);
                s_Cache[key] = CachedMean{ fileSize, writeTime, cutoff, resolved };
            }
            return resolved;
        }

        ResolvedCrownColor ResolveCardAlbedoTextureMean(const FoliageLayer& layer)
        {
            if (layer.AlbedoPath.IsEmpty())
                return { glm::vec3(1.0f), true };
            const auto albedoFile = ResolveContentPath(layer.AlbedoPath.ToView());
            if (albedoFile.empty())
                return { glm::vec3(1.0f), true };
            return MeanOpaqueLinearAlbedo(albedoFile, layer.AlphaCutoff);
        }

        // Effective linear texture multiplier for a participating species layer:
        //  - Inactive layers (disabled or zero density) skip all file I/O.
        //  - Authored meshes inspect their used OBJ or glTF material maps in precedence
        //    order (non-bark foliage before bark), falling through to other
        //    visible parts (or untextured parts via card AlbedoPath / white)
        //    when one map has zero texels surviving AlphaCutoff.
        //  - Card layers (or meshes without material textures) resolve the
        //    layer's AlbedoPath before falling back to untextured white.
        // Returns HasVisibleTexels = false only when every visible material
        // part's texture is completely discarded by AlphaCutoff.
        ResolvedCrownColor ResolveLayerTextureMean(const FoliageLayer& layer)
        {
            if (!MakesForest(layer))
                return { glm::vec3(0.0f), false };

            if ((layer.UseAuthoredMesh || layer.UseImpostor) && !layer.MeshPath.IsEmpty())
            {
                const auto meshFile = ResolveContentPath(layer.MeshPath.ToView());
                const auto candidates = FindFoliageAlbedosForMesh(meshFile);
                if (!candidates.Preferred.empty() || !candidates.Fallback.empty())
                {
                    for (const auto& texPath : candidates.Preferred)
                    {
                        const auto seen = candidates.Seen.find(texPath.generic_string());
                        const auto mean = MeanOpaqueLinearAlbedo(texPath, layer.AlphaCutoff, seen == candidates.Seen.end() ? nullptr : &seen->second);
                        if (mean.HasVisibleTexels)
                            return mean;
                    }
                    for (const auto& texPath : candidates.Fallback)
                    {
                        const auto mean = MeanOpaqueLinearAlbedo(texPath, layer.AlphaCutoff);
                        if (mean.HasVisibleTexels)
                            return mean;
                    }
                    if (candidates.HasUntexturedUsedMaterial)
                        return ResolveCardAlbedoTextureMean(layer);
                    return { glm::vec3(0.0f), false };
                }
            }

            return ResolveCardAlbedoTextureMean(layer);
        }

        glm::vec4 PackTextureMean(const ResolvedCrownColor& mean)
        {
            return glm::vec4(mean.Color, mean.HasVisibleTexels ? 1.0f : 0.0f);
        }

        glm::vec4 ApplyBaseColor(const glm::vec4& packedTextureMean, const glm::vec3& baseColor)
        {
            if (packedTextureMean.a < 0.5f)
                return glm::vec4(0.0f);
            return glm::vec4(baseColor * glm::vec3(packedTextureMean), 1.0f);
        }

        TArray<glm::vec4> ResolveAllCrownColors(const TArray<FoliageLayer>& layers)
        {
            TArray<glm::vec4> out;
            out.Reserve(layers.Num());
            for (const auto& layer : layers)
                out.Add(ApplyBaseColor(PackTextureMean(ResolveLayerTextureMean(layer)), layer.BaseColor));
            return out;
        }

        bool SameCrownColors(const TArray<glm::vec4>& lhs, const TArray<glm::vec4>& rhs)
        {
            if (lhs.Num() != rhs.Num())
                return false;
            for (i32 i = 0; i < lhs.Num(); ++i)
            {
                if (!Math::BitwiseEqual(lhs[i], rhs[i]))
                    return false;
            }
            return true;
        }

        // A crown's instance tint relative to its layer tint, as the impostor shader
        // applies it to the drawn atlas: clamped, so a zero layer channel keeps half
        // of the crown colour's channel (which a retained atlas's baked tint sets).
        glm::vec3 RelativeInstanceTint(const glm::vec3& instanceTint, const glm::vec3& layerTint)
        {
            return glm::clamp(instanceTint / glm::max(layerTint, glm::vec3(1.0e-4f)), glm::vec3(0.5f), glm::vec3(1.5f));
        }

        ForestImage BakeTrees(u32 size, glm::vec2 extent, const TArray<FoliageLayer>& layers,
                              const TArray<glm::vec4>& crownColors, const ForestPlacements& trees,
                              std::span<const ForestCorridor> clearings, const ForestPlacements* beyond = nullptr);

        ForestImage BakeHabitat(u32 size, const TerrainData& tile, glm::vec2 origin, glm::vec3 dimensions,
                                const TArray<FoliageLayer>& layers, const TArray<glm::vec4>& crownColors,
                                const ForestMask& mask, std::span<const ForestCorridor> clearings);

        // OLO_FOREST_MAP_SIZE in TerrainLayerSampling.glsl.
        constexpr u32 kCentreMapSize = 4096;

        ForestImage EmptyImage(u32 size)
        {
            ForestImage image;
            if (size > 0 && size <= 4096)
            {
                image.Size = size;
                image.Pixels.Init(0, size * size * 4);
            }
            return image;
        }

        void Store(u8* pixel, glm::vec3 color, f32 cover)
        {
            const glm::vec4 value{ color * cover, cover };
            for (i32 channel = 0; channel < 4; ++channel)
                pixel[channel] = std::isfinite(value[channel])
                                     ? static_cast<u8>(255.0f * std::clamp(value[channel], 0.0f, 1.0f) + 0.5f)
                                     : 0;
        }

        Ref<Texture2D> Upload(ForestImage image)
        {
            if (image.Pixels.IsEmpty())
                return {};
            TextureSpecification spec;
            spec.Width = spec.Height = image.Size;
            spec.Format = ImageFormat::RGBA8;
            spec.GenerateMips = true;
            auto texture = Texture2D::Create(spec);
            if (!texture || !texture->TrySetData(image.Pixels.GetData(), static_cast<u32>(image.Pixels.Num())))
            {
                OLO_CORE_ERROR("Canopy texture upload failed at {} x {}", image.Size, image.Size);
                return {};
            }
            RenderCommand::SetTextureWrap(texture->GetRHIHandle(), RHI::AddressMode::ClampToEdge);
            return texture;
        }

        // The map of a tile around the terrain. Nothing paints in it later, so it can be packed:
        // a quarter of the memory.
        Ref<Texture2D> Upload(const CompressedTextureImage& image)
        {
            if (!image.IsValid())
                return {};
            auto texture = Texture2D::Create(image);
            if (!texture || !texture->IsLoaded())
            {
                OLO_CORE_WARN("Canopy: this device takes no BC7 map of {} x {}; it is uploaded unpacked, at four times the memory", image.Width, image.Height);
                return {};
            }
            RenderCommand::SetTextureWrap(texture->GetRHIHandle(), RHI::AddressMode::ClampToEdge);
            return texture;
        }

        // Paints the texels of `rect` (first, then one past the last) of a size x size map into
        // `pixels`, which holds just them. A tree outside the rectangle paints the part of its
        // crown that is in it. `beyond` holds more trees, parallel to the layers. `outlined` draws the
        // scallops of a crown. Without it a crown is a disk of the same area, for texels too wide to show them.
        bool PaintTrees(u8* pixels, const glm::ivec4& rect, u32 size, glm::vec2 extent, const TArray<FoliageLayer>& layers,
                        const TArray<glm::vec4>& crownColors, const ForestPlacements& trees, std::span<const ForestCorridor> clearings,
                        const ForestPlacements* beyond, bool outlined = true)
        {
            if (!std::isfinite(extent.x) || !std::isfinite(extent.y) || !(extent.x > 0.0f && extent.y > 0.0f))
                return false;
            const auto step = extent / static_cast<f32>(size);
            if (!(step.x > 0.0f && step.y > 0.0f))
                return false;
            const i32 width = rect.z - rect.x;
            const auto texel = [step, size](glm::vec2 p)
            {
                return glm::ivec2(glm::clamp(p / step, glm::vec2(0), glm::vec2(size - 1)));
            };
            if (trees.Num() != layers.Num() || crownColors.Num() != layers.Num() || (beyond && beyond->Num() != layers.Num()))
                return false;
            // Keep the baked canopy sun-independent: directional lighting and
            // shading are evaluated dynamically against the live sun/moon in
            // TerrainLayerSampling.glsl via the coverage-gradient normal relief,
            // so moving time-of-day light never conflicts with baked highlights or
            // fixed cast shadows.
            i32 index = 0;
            for (const auto& placements : trees)
            {
                const auto& layer = layers[index];
                const auto* others = beyond ? &(*beyond)[index] : nullptr;
                const i32 own = placements.Num();
                const auto rowOf = [&placements, others, own](i32 i) -> const FoliageInstanceData&
                {
                    return i < own ? placements[i].m_Row : (*others)[i - own].m_Row;
                };
                const glm::vec4 packedCrown = crownColors[index++];
                if (packedCrown.a < 0.5f || !MakesForest(layer))
                    continue;
                const glm::vec3 crownBase(packedCrown);
                // A crown can cross a band boundary. Visit it in both bands,
                // clipping writes to each band's rows. Preserve the original
                // order at every pixel, including ties in quantized coverage.
                constexpr i32 bandHeight = 64;
                TArray<TArray<i32>> bands;
                bands.SetNum((rect.w - rect.y + bandHeight - 1) / bandHeight);
                for (i32 i = 0, count = own + (others ? others->Num() : 0); i < count; ++i)
                {
                    const auto& row = rowOf(i);
                    const auto root = glm::vec2(row.PositionScale.x, row.PositionScale.z);
                    const f32 radius = kCrownRadiusRatio * row.PositionScale.w * row.RotationHeight.y;
                    if (!(radius > 0.0f) || !std::isfinite(radius) || !std::isfinite(root.x) ||
                        !std::isfinite(root.y) || IsForestCleared(clearings, root))
                        continue;
                    const f32 reach = radius * (kCrownMaxStarFactor + 0.02f);
                    const auto lo = glm::max(texel(root - reach), glm::ivec2(rect));
                    const auto hi = glm::min(texel(root + reach), glm::ivec2(rect.z, rect.w) - 1);
                    if (lo.x > hi.x)
                        continue;
                    for (i32 y = lo.y; y <= hi.y; y = ((y - rect.y) / bandHeight + 1) * bandHeight + rect.y)
                        bands[(y - rect.y) / bandHeight].Add(i);
                }
                const auto paintBand = [&](i32 band)
                {
                    TArray<ForestCorridor> nearCuts;
                    for (const i32 i : bands[band])
                    {
                        const auto& row = rowOf(i);
                        const auto root = glm::vec2(row.PositionScale.x, row.PositionScale.z);
                        const f32 height = row.RotationHeight.y;
                        const f32 yaw = row.RotationHeight.x;
                        const f32 radius = kCrownRadiusRatio * row.PositionScale.w * height;
                        const glm::vec3 relTint = RelativeInstanceTint(glm::vec3(row.ColorAlpha), layer.BaseColor);
                        const f32 heightBoost = glm::mix(0.84f, 1.14f, std::clamp((height - 9.0f) / 14.0f, 0.0f, 1.0f));
                        const glm::vec3 treeColor = crownBase * relTint * heightBoost;
                        const f32 reach = radius * (kCrownMaxStarFactor + 0.02f);
                        const auto lo = glm::max(texel(root - reach), glm::ivec2(rect));
                        const auto hi = glm::min(texel(root + reach), glm::ivec2(rect.z, rect.w) - 1);
                        // Of all the clearings only these can cut into this crown. A
                        // texel's centre lies up to one texel outside the crown's box.
                        nearCuts.Reset();
                        for (const auto& cut : clearings)
                            if (MayReach(cut, root, reach + std::max(step.x, step.y)))
                                nearCuts.Add(cut);
                        const std::span<const ForestCorridor> cuts(nearCuts.GetData(), static_cast<sizet>(nearCuts.Num()));
                        const i32 lastRow = std::min(hi.y, rect.y + (band + 1) * bandHeight - 1);
                        for (i32 y = std::max(lo.y, rect.y + band * bandHeight); y <= lastRow; ++y)
                            for (i32 x = lo.x; x <= hi.x; ++x)
                            {
                                const auto point = (glm::vec2(x, y) + 0.5f) * step;
                                if (IsForestCleared(cuts, point))
                                    continue;
                                auto* pixel = pixels + (static_cast<sizet>(y - rect.y) * width + (x - rect.x)) * 4u;
                                const glm::vec2 delta = point - root;
                                const f32 dist = glm::length(delta);
                                if (dist > reach)
                                    continue;
                                // Not even its longest lobe covers more than what is there: in a
                                // closed forest that is most texels, and the outline is the dear part.
                                if ((1.0f - glm::smoothstep(kCrownSmoothStart, 1.0f, dist / (radius * (kCrownMaxStarFactor + 0.001f)))) * 255.0f <= pixel[3])
                                    continue;
                                f32 star = kCrownMeanStarFactor;
                                if (outlined)
                                {
                                    // Scalloped 5-lobe conifer whorl outline rather than a flat polka dot.
                                    const f32 angle = std::atan2(delta.y, delta.x) - yaw;
                                    star = 1.0f + kCrownLobe5Amp * std::cos(5.0f * angle) +
                                           kCrownLobe9Amp * std::cos(9.0f * angle + 1.1f);
                                }
                                const f32 d = dist / (radius * star);
                                if (d < 1.0f)
                                {
                                    const f32 cover = 1.0f - glm::smoothstep(kCrownSmoothStart, 1.0f, d);
                                    if (cover * 255.0f > pixel[3])
                                    {
                                        // Isotropic apex-to-skirt ambient self-occlusion (sun-independent).
                                        const f32 apex = (1.0f - d) * (1.0f - d);
                                        const f32 crownAo = 0.72f + 0.28f * apex;
                                        Store(pixel, treeColor * crownAo, cover);
                                    }
                                }
                            }
                    }
                };
                ParallelFor("ForestCrownBands", bands.Num(), paintBand);
            }
            return true;
        }

        ForestImage BakeTrees(u32 size, glm::vec2 extent, const TArray<FoliageLayer>& layers,
                              const TArray<glm::vec4>& crownColors, const ForestPlacements& trees,
                              std::span<const ForestCorridor> clearings, const ForestPlacements* beyond)
        {
            auto image = EmptyImage(size);
            const auto side = static_cast<i32>(image.Size);
            if (!side || !PaintTrees(image.Pixels.GetData(), { 0, 0, side, side }, size, extent, layers, crownColors, trees, clearings, beyond))
                return {};
            return image;
        }

        // Paints every texel `change` can have touched and hands the pieces out: a rectangle
        // (first texel, then one past the last) and its pixels.
        template<typename TakeFn>
        bool RepaintTrees(u32 size, glm::vec2 extent, const TArray<FoliageLayer>& layers, const TArray<glm::vec4>& crownColors,
                          const ForestPlacements& trees, std::span<const ForestCorridor> clearings,
                          const FoliagePlacement::ClearingChange& change, i32 squares, const ForestPlacements* beyond, TakeFn&& take)
        {
            const i32 texelsASquare = static_cast<i32>(size) / FoliagePlacement::ClearingChange::kSize;
            if (texelsASquare * FoliagePlacement::ClearingChange::kSize != static_cast<i32>(size))
                return false;
            const TArray<glm::ivec4> rectangles = change.Rectangles(squares);
            if (rectangles.IsEmpty())
                return true;
            glm::ivec2 low(std::numeric_limits<i32>::max());
            glm::ivec2 high(0);
            for (const glm::ivec4& rectangle : rectangles)
            {
                low = glm::min(low, glm::ivec2(rectangle));
                high = glm::max(high, glm::ivec2(rectangle.z, rectangle.w));
            }
            low *= texelsASquare;
            high *= texelsASquare;

            // One picture around all of them. Only what lies in the rectangles is complete.
            const i32 width = high.x - low.x;
            TArray<u8> pixels;
            pixels.Init(0, width * (high.y - low.y) * 4);
            if (!PaintTrees(pixels.GetData(), { low, high }, size, extent, layers, crownColors, trees, clearings, beyond))
                return false;
            TArray<u8> piece;
            for (const glm::ivec4& rectangle : rectangles)
            {
                const glm::ivec4 texels = rectangle * texelsASquare;
                const sizet rowBytes = static_cast<sizet>(texels.z - texels.x) * 4u;
                piece.SetNumUninitialized(static_cast<i32>(rowBytes) * (texels.w - texels.y));
                for (i32 y = texels.y; y < texels.w; ++y)
                    std::memcpy(piece.GetData() + static_cast<sizet>(y - texels.y) * rowBytes,
                                pixels.GetData() + (static_cast<sizet>(y - low.y) * width + (texels.x - low.x)) * 4u, rowBytes);
                take(texels, piece);
            }
            return true;
        }

        ForestImage BakeHabitat(u32 size, const TerrainData& tile, glm::vec2 origin, glm::vec3 dimensions,
                                const TArray<FoliageLayer>& layers, const TArray<glm::vec4>& crownColors,
                                const ForestMask& mask, std::span<const ForestCorridor> clearings)
        {
            auto image = EmptyImage(size);
            const auto& heights = tile.GetHeightData();
            const auto resolution = tile.GetResolution();
            if (!image.Size || resolution < 2 || heights.IsEmpty() || crownColors.Num() != layers.Num())
                return {};
            const ForestGround ground{ .Heights = { heights.GetData(), static_cast<sizet>(heights.Num()) },
                                       .Resolution = resolution,
                                       .Origin = origin,
                                       .Size = dimensions };
            const ForestBroadField broad = ForestBroadField::Sample(mask, ground, 257u);
            // The habitat image has no overlapping crowns to blend. Keep
            // layer order within a pixel, and fill independent rows together.
            ParallelFor("ForestHabitatRows", static_cast<i32>(size), 16, [&](i32 row)
                        {
                const u32 z = static_cast<u32>(row);
                for (u32 x = 0; x < size; ++x)
                {
                    const auto uv = (glm::vec2(x, z) + 0.5f) / static_cast<f32>(size);
                    const auto point = origin + uv * glm::vec2(dimensions);
                    if (IsForestCleared(clearings, point))
                        continue;
                    const f32 height = TerrainData::SampleHeight(heights, resolution, uv.x, uv.y);
                    const auto normal =
                        TerrainData::SampleNormal(heights, resolution, uv.x, uv.y, dimensions.x, dimensions.y, dimensions.z);
                    // Most of a mountain grows no species, and the mask costs far
                    // more than the habitat, so it is read at the first that grows.
                    std::array<ForestStand, 4> stands;
                    i32 standCount = 0;
                    glm::vec3 color(0);
                    f32 area = 0.0f;
                    for (i32 layerIdx = 0; layerIdx < layers.Num(); ++layerIdx)
                    {
                        const auto& layer = layers[layerIdx];
                        if (!MakesForest(layer) || crownColors[layerIdx].a < 0.5f)
                            continue;
                        const f32 habitat = FoliagePlacement::HabitatSuitability(layer, height * dimensions.z, height, normal.y);
                        if (!(habitat > 0.0f))
                            continue;
                        if (standCount == 0)
                        {
                            // A forest that follows the terrain has edges finer than
                            // a wide texel: average four places in it.
                            standCount = mask.FollowsTerrain && std::max(dimensions.x, dimensions.y) > 25.0f * static_cast<f32>(size) ? 4 : 1;
                            for (i32 i = 0; i < standCount; ++i)
                            {
                                const glm::vec2 inTexel = standCount == 1 ? glm::vec2(0.0f) : glm::vec2(i & 1, i >> 1) * 0.5f - 0.25f;
                                stands[static_cast<sizet>(i)] = broad.IsEmpty() ? mask.At(point) : mask.At(point + inTexel * glm::vec2(dimensions) / static_cast<f32>(size), broad);
                            }
                        }
                        f32 share = 0.0f;
                        for (i32 i = 0; i < standCount; ++i)
                            share += stands[static_cast<sizet>(i)].Share(habitat);
                        const f32 r =
                            kCrownRadiusRatio * 0.25f * (layer.MinHeight + layer.MaxHeight) * (layer.MinScale + layer.MaxScale);
                        const f32 contribution = share / static_cast<f32>(standCount) * layer.Density * layer.PopulationShare * kCrownAreaFactor * r * r;
                        area += contribution;
                        // Instance tints vary around the layer tint, so BakeTrees's relative
                        // tint averages to the layer tint's own: 1 per channel, except the
                        // half it keeps of a zero layer channel.
                        color += glm::vec3(crownColors[layerIdx]) * RelativeInstanceTint(layer.BaseColor, layer.BaseColor) *
                                 contribution;
                    }
                    // Independent overlapping crowns cover a fraction 1-exp(-area).
                    if (area > 0.0f)
                        Store(image.Pixels.GetData() + (z * size + x) * 4, color * (0.86f / area), 1.0f - std::exp(-area));
                } });
            return image;
        }
    } // namespace

    ForestImage ForestImage::FromTrees(u32 size, glm::vec2 extent, const TArray<FoliageLayer>& layers,
                                       const ForestPlacements& trees,
                                       std::span<const ForestCorridor> clearings)
    {
        return BakeTrees(size, extent, layers, ResolveAllCrownColors(layers), trees, clearings);
    }

    bool ForestImage::Repaint(glm::vec2 extent, const TArray<FoliageLayer>& layers, const ForestPlacements& trees,
                              std::span<const ForestCorridor> clearings, const FoliagePlacement::ClearingChange& change, i32 squares)
    {
        return RepaintTrees(Size, extent, layers, ResolveAllCrownColors(layers), trees, clearings, change, squares, nullptr,
                            [this](const glm::ivec4& texels, const TArray<u8>& piece)
                            {
                                const sizet rowBytes = static_cast<sizet>(texels.z - texels.x) * 4u;
                                for (i32 y = texels.y; y < texels.w; ++y)
                                    std::memcpy(Pixels.GetData() + (static_cast<sizet>(y) * Size + texels.x) * 4u,
                                                piece.GetData() + static_cast<sizet>(y - texels.y) * rowBytes, rowBytes);
                            });
    }

    ForestImage ForestImage::FromHabitat(u32 size, const TerrainData& tile, glm::vec2 origin, glm::vec3 dimensions,
                                         const TArray<FoliageLayer>& layers, const ForestMask& mask,
                                         std::span<const ForestCorridor> clearings)
    {
        return BakeHabitat(size, tile, origin, dimensions, layers, ResolveAllCrownColors(layers), mask, clearings);
    }

    ForestLand::ForestLand(const TerrainData& terrain, glm::vec3 dimensions, const TArray<FoliageLayer>& layers,
                           const ForestPlacements& trees, const TArray<Ref<TerrainTile>>& tiles)
        : m_Terrain(terrain), m_Dimensions(dimensions), m_Layers(layers), m_Trees(trees), m_Tiles(tiles),
          m_Reach(ForestCanopy::CrownReach(layers))
    {
        if (const auto& recipe = terrain.GetRecipe(); recipe && recipe->Forest)
            m_Mask = *recipe->Forest;
        m_Rim.SetNum(layers.Num());
        if (tiles.IsEmpty())
            return;
        const glm::vec2 inside = glm::vec2(dimensions) - m_Reach;
        for (i32 layer = 0; layer < std::min(layers.Num(), trees.Num()); ++layer)
        {
            if (!MakesForest(layers[layer]))
                continue;
            for (const auto& tree : trees[layer])
            {
                const glm::vec2 root(tree.m_Row.PositionScale.x, tree.m_Row.PositionScale.z);
                if (root.x < m_Reach || root.y < m_Reach || root.x > inside.x || root.y > inside.y)
                    m_Rim[layer].Add(tree);
            }
        }
    }

    u32 ForestLand::MapSize(glm::ivec2 square)
    {
        // Metres a texel on a 10 km tile: 2.4, 4.9, 20, then 39.
        switch (std::max(std::abs(square.x), std::abs(square.y)))
        {
            case 0:
                return kCentreMapSize;
            case 1:
                return 2048;
            case 2:
                return 512;
            default:
                return 256;
        }
    }

    bool ForestLand::ShowsCrowns(glm::ivec2 square)
    {
        return std::max(std::abs(square.x), std::abs(square.y)) <= 1;
    }

    glm::ivec2 ForestLand::SquareOf(const TerrainTile& tile) const
    {
        return glm::ivec2(glm::round(glm::vec2(tile.WorldOrigin.x, tile.WorldOrigin.z) / glm::max(glm::vec2(m_Dimensions), glm::vec2(1.0e-3f))));
    }

    u64 ForestLand::StampOf(const TerrainTile& tile) const
    {
        const auto ground = tile.GetTerrainData();
        if (!ground)
            return 0;
        // Added up, because the streamer hands the tiles out in no fixed order.
        constexpr u64 kMix = 0x9E3779B97F4A7C15ull;
        u64 stamp = (ground->GetHeightRevision() + 1u) * kMix;
        const glm::ivec2 square = SquareOf(tile);
        if (!ShowsCrowns(square))
            return stamp;
        for (const auto& other : m_Tiles)
        {
            const auto beside = other ? other->GetTerrainData() : nullptr;
            if (!beside || beside == ground)
                continue;
            const glm::ivec2 step = glm::abs(SquareOf(*other) - square);
            if (std::max(step.x, step.y) > 1)
                continue;
            u64 id = beside->GetRuntimeId() * kMix;
            id = (id ^ (id >> 29u)) * 0xBF58476D1CE4E5B9ull;
            stamp += id ^ (id >> 32u);
        }
        // Adjacent tiles draw central rim crowns (TreesBeyond): hash the rim trees that reach
        // this tile so a height or clearing edit on the shared rim invalidates only this tile.
        if (square != glm::ivec2(0))
        {
            const glm::vec2 extent(m_Dimensions);
            const glm::vec2 offset = glm::vec2(-square) * extent;
            u64 rimHash = 0;
            for (i32 layer = 0; layer < m_Rim.Num(); ++layer)
            {
                for (const auto& tree : m_Rim[layer])
                {
                    const f32 x = tree.m_Row.PositionScale.x + offset.x;
                    const f32 z = tree.m_Row.PositionScale.z + offset.y;
                    if (x > -m_Reach && z > -m_Reach && x < extent.x + m_Reach && z < extent.y + m_Reach)
                    {
                        u64 h = (static_cast<u64>(layer) << 48u) ^ (static_cast<u64>(tree.m_CellX) << 24u) ^ tree.m_CellZ;
                        h ^= static_cast<u64>(std::bit_cast<u32>(tree.m_Row.PositionScale.w)) << 32u;
                        h ^= static_cast<u64>(std::bit_cast<u32>(tree.m_Row.RotationHeight.y));
                        h = (h ^ (h >> 29u)) * 0xBF58476D1CE4E5B9ull;
                        rimHash += h ^ (h >> 32u);
                    }
                }
            }
            stamp ^= rimHash * kMix;
        }
        return stamp;
    }

    FoliagePlacement::MaskSnapshot ForestLand::MasksOf(glm::ivec2 square, const TerrainData& ground) const
    {
        FoliagePlacement::MaskSnapshot masks;
        masks.Forest = m_Mask;
        if (m_Mask.FollowsTerrain)
        {
            masks.Ground = ground.GetHeightData();
            masks.GroundResolution = ground.GetResolution();
        }
        masks.Origin = glm::vec2(square) * glm::vec2(m_Dimensions);
        // Every tree and every texel asks each of these, and a resort has hundreds. Only one that
        // comes as near as a crown is long can cut anything here: outside, usually none.
        const glm::vec2 half = 0.5f * glm::vec2(m_Dimensions);
        for (const auto& cut : m_Terrain.GetForestClearings())
            if (MayReach(cut, masks.Origin + half, std::max(half.x, half.y) + m_Reach))
                masks.Clearings.Add(cut);
        // An opening reaches one and a half times its radius (ForestMask::ApplyOpenings), and most
        // are kilometres away. Each tree would ask every one of them.
        masks.Forest->Openings.RemoveAll([&](const glm::vec3& disk)
                                         {
            const glm::vec2 nearest = glm::clamp(glm::vec2(disk), masks.Origin, masks.Origin + glm::vec2(m_Dimensions));
            return glm::distance(glm::vec2(disk), nearest) > 1.5f * disk.z; });
        return masks;
    }

    ForestPlacements ForestLand::Place(const TerrainData& ground, const FoliagePlacement::MaskSnapshot& masks, glm::vec2 low, glm::vec2 high) const
    {
        const glm::vec2 extent(m_Dimensions);
        ForestPlacements out;
        out.SetNum(m_Layers.Num());
        for (i32 layer = 0; layer < m_Layers.Num(); ++layer)
        {
            // A map shows no rock and no grass.
            if (m_Layers[layer].KindOf >= 0 || !MakesForest(m_Layers[layer]))
                continue;
            const f32 spacing = FoliagePlacement::SpacingForDensity(m_Layers[layer].Density);
            const FoliagePlacement::CellWindow window{ glm::uvec2(glm::floor(glm::max(low, glm::vec2(0.0f)) / spacing)),
                                                       glm::uvec2(glm::ceil(glm::clamp(high, glm::vec2(0.0f), extent) / spacing)) };
            const i32 firstKind = FoliageKinds::FirstKind(m_Layers, layer);
            TArray<FoliagePlacement::Placement> plants;
            FoliagePlacement::GenerateCells(m_Layers[layer], static_cast<u32>(layer), ground.GetHeightData(), ground.GetResolution(),
                                            masks, extent.x, extent.y, m_Dimensions.z, { window }, firstKind < 0 ? out[layer] : plants);
            // Which kind stands at the forest's edge is not known from a window. It counts as inside.
            for (auto& plant : plants)
                out[FoliageKinds::DealToKind(m_Layers, layer, firstKind, {}, plant)].Add(plant);
        }
        return out;
    }

    ForestPlacements ForestLand::TreesBeyond(glm::ivec2 square) const
    {
        const glm::vec2 extent(m_Dimensions);
        ForestPlacements out;
        out.SetNum(m_Layers.Num());
        // Takes the trees near the square from one of the eight around it.
        const auto take = [&](const ForestPlacements& trees, glm::ivec2 step)
        {
            const glm::vec2 offset = glm::vec2(step) * extent;
            for (i32 layer = 0; layer < trees.Num(); ++layer)
                for (auto tree : trees[layer])
                {
                    auto& at = tree.m_Row.PositionScale;
                    at.x += offset.x;
                    at.z += offset.y;
                    if (at.x > -m_Reach && at.z > -m_Reach && at.x < extent.x + m_Reach && at.z < extent.y + m_Reach)
                        out[layer].Add(tree);
                }
        };
        if (square != glm::ivec2(0) && std::max(std::abs(square.x), std::abs(square.y)) <= 1)
            take(m_Rim, -square);
        for (const auto& tile : m_Tiles)
        {
            const auto ground = tile ? tile->GetTerrainData() : nullptr;
            if (!ground)
                continue;
            const glm::ivec2 step = SquareOf(*tile) - square;
            if (step == glm::ivec2(0) || std::max(std::abs(step.x), std::abs(step.y)) > 1)
                continue;
            const auto masks = MasksOf(square + step, *ground);
            // The strip along the line the two share, or the corner.
            const glm::vec2 low(step.x < 0 ? extent.x - m_Reach : 0.0f, step.y < 0 ? extent.y - m_Reach : 0.0f);
            const glm::vec2 high(step.x > 0 ? m_Reach : extent.x, step.y > 0 ? m_Reach : extent.y);
            take(Place(*ground, masks, low, high), step);
        }
        return out;
    }

    ForestImage ForestLand::Bake(glm::ivec2 square, const TArray<glm::vec4>& crownColors) const
    {
        OLO_PROFILE_FUNCTION();
        const TArray<glm::vec4> resolved = crownColors.IsEmpty() ? ResolveAllCrownColors(m_Layers) : TArray<glm::vec4>{};
        const auto& colors = crownColors.IsEmpty() ? resolved : crownColors;
        const glm::vec2 extent(m_Dimensions);
        const u32 size = MapSize(square);
        if (square == glm::ivec2(0))
        {
            const ForestPlacements beyond = TreesBeyond(square);
            return BakeTrees(size, extent, m_Layers, colors, m_Trees, m_Terrain.GetForestClearings(), &beyond);
        }
        for (const auto& tile : m_Tiles)
        {
            const auto ground = tile ? tile->GetTerrainData() : nullptr;
            if (!ground || SquareOf(*tile) != square)
                continue;
            auto masks = MasksOf(square, *ground);
            if (!ShowsCrowns(square))
                return BakeHabitat(size, *ground, masks.Origin, m_Dimensions, m_Layers, colors, *masks.Forest,
                                   { masks.Clearings.GetData(), static_cast<sizet>(masks.Clearings.Num()) });
            // A post every 20 m on a 10 km tile. The field takes the slope over 60 m to each side.
            masks.Broad = ForestBroadField::Sample(m_Mask,
                                                   { .Heights = { masks.Ground.GetData(), static_cast<sizet>(masks.Ground.Num()) },
                                                     .Resolution = masks.GroundResolution,
                                                     .Origin = masks.Origin,
                                                     .Size = m_Dimensions },
                                                   513u);
            const ForestPlacements beyond = TreesBeyond(square);
            // The trees count from the tile's corner, so the clearings have to as well.
            TArray<ForestCorridor> clearings = masks.Clearings;
            for (auto& cut : clearings)
            {
                cut.From -= masks.Origin;
                cut.To -= masks.Origin;
            }
            ForestImage image = EmptyImage(size);
            if (image.Pixels.IsEmpty())
                return {};
            // Each strip places the trees whose crowns reach into it and paints them, then forgets
            // them: a tile holds more than a million. They come in the order of the whole tile, so
            // the picture is the one a single list would paint.
            constexpr i32 kRows = 32;
            const auto side = static_cast<i32>(size);
            std::atomic<bool> painted{ true };
            ParallelFor("ForestTileStrips", (side + kRows - 1) / kRows, 1, [&](i32 strip)
                        {
                const i32 top = strip * kRows;
                const i32 bottom = std::min(top + kRows, side);
                const f32 low = extent.y * static_cast<f32>(top) / static_cast<f32>(side) - m_Reach;
                const f32 high = extent.y * static_cast<f32>(bottom) / static_cast<f32>(side) + m_Reach;
                const ForestPlacements trees = Place(*ground, masks, { 0.0f, low }, { extent.x, high });
                if (!PaintTrees(image.Pixels.GetData() + static_cast<sizet>(top) * size * 4u, { 0, top, side, bottom }, size, extent, m_Layers,
                                colors, trees, { clearings.GetData(), static_cast<sizet>(clearings.Num()) }, &beyond, /*outlined*/ false))
                    painted = false; });
            return painted ? std::move(image) : ForestImage{};
        }
        return {};
    }

    TArray<CompressedTextureImage> ForestLand::Pack(std::span<const glm::ivec2> squares, const TArray<glm::vec4>& crownColors) const
    {
        TArray<CompressedTextureImage> packed;
        packed.SetNum(static_cast<i32>(squares.size()));
        ParallelFor("ForestTiles", packed.Num(), 1, [&](i32 i)
                    {
            const ForestImage image = Bake(squares[static_cast<sizet>(i)], crownColors);
            TArray64<u8> texels;
            texels.Append(image.Pixels.GetData(), image.Pixels.Num());
            packed[i] = TextureCompression::EncodeBC7Quick(std::move(texels), image.Size, image.Size, /*generateMips*/ true); });
        return packed;
    }

    bool ForestCanopy::IsBarkMaterial(std::string_view materialName, std::string_view texturePath)
    {
        const std::string lowerMat = LowerAscii(materialName);
        const std::string lowerTex = LowerAscii(texturePath);
        return lowerMat.find("bark") != std::string::npos ||
               lowerMat.find("trunk") != std::string::npos ||
               lowerTex.find("bark") != std::string::npos ||
               lowerTex.find("trunk") != std::string::npos;
    }

    glm::vec4 ForestCanopy::ResolveCardAlbedoMean(const FoliageLayer& layer)
    {
        if (!MakesForest(layer))
            return glm::vec4(0.0f);
        return PackTextureMean(ResolveCardAlbedoTextureMean(layer));
    }

    glm::vec4 ForestCanopy::ComputeTextureMeanFromRgba(const u8* rgbaPixels, u64 pixelCount, f32 alphaCutoff)
    {
        if (!rgbaPixels || pixelCount == 0u)
            return glm::vec4(1.0f);
        return PackTextureMean(ComputeMeanFromUnorm8Pixels(rgbaPixels, pixelCount, 4u, alphaCutoff));
    }

    namespace
    {
        // The texels under a list of UVs, one after the other, in the image's own format. A UV outside the
        // square repeats, as the plant's sampler does.
        TArray64<u8> GatherTexels(const u8* pixels, u32 width, u32 height, u64 texelBytes, std::span<const glm::vec2> surface)
        {
            TArray64<u8> gathered;
            gathered.Reserve(static_cast<i64>(surface.size() * texelBytes));
            for (const glm::vec2& uv : surface)
            {
                if (!std::isfinite(uv.x) || !std::isfinite(uv.y))
                    continue;
                const glm::vec2 inside = glm::fract(uv);
                const u64 x = std::min(static_cast<u32>(inside.x * static_cast<f32>(width)), width - 1u);
                const u64 y = std::min(static_cast<u32>(inside.y * static_cast<f32>(height)), height - 1u);
                gathered.Append(pixels + (y * width + x) * texelBytes, static_cast<i64>(texelBytes));
            }
            return gathered;
        }
    } // namespace

    glm::vec4 ForestCanopy::ComputeSurfaceMeanFromRgba(const u8* rgbaPixels, u32 width, u32 height, f32 alphaCutoff,
                                                       std::span<const glm::vec2> surface)
    {
        if (rgbaPixels && width > 0u && height > 0u && !surface.empty())
        {
            const auto texels = GatherTexels(rgbaPixels, width, height, 4u, surface);
            const glm::vec4 mean = ComputeTextureMeanFromRgba(texels.GetData(), static_cast<u64>(texels.Num()) / 4u, alphaCutoff);
            if (texels.Num() > 0 && mean.a >= 0.5f)
                return mean;
        }
        return ComputeTextureMeanFromRgba(rgbaPixels, static_cast<u64>(width) * height, alphaCutoff);
    }

    namespace
    {
        struct FailedResidentReadbacks
        {
            std::mutex Mutex;
            std::filesystem::path FileName;
            u32 Remaining = 0;
        };

        std::atomic<bool> s_ForceFullRebuildForTesting{ false };

        FailedResidentReadbacks& GetFailedResidentReadbacks()
        {
            static FailedResidentReadbacks s_Failures;
            return s_Failures;
        }

        bool ConsumeFailedResidentReadback(const Texture2D& texture)
        {
            auto& failures = GetFailedResidentReadbacks();
            std::scoped_lock lock(failures.Mutex);
            if (failures.Remaining == 0u || std::filesystem::path(texture.GetPath()).filename() != failures.FileName)
                return false;
            --failures.Remaining;
            return true;
        }
    } // namespace

    void ForestCanopy::SetForceFullRebuildForTesting(bool force)
    {
        s_ForceFullRebuildForTesting.store(force);
    }

    bool ForestCanopy::IsForceFullRebuildForTesting()
    {
        return s_ForceFullRebuildForTesting.load();
    }

    void ForestCanopy::FailResidentReadbacksForTesting(std::string_view textureFileName, u32 count)
    {
        auto& failures = GetFailedResidentReadbacks();
        std::scoped_lock lock(failures.Mutex);
        failures.FileName = std::filesystem::path(textureFileName);
        failures.Remaining = count;
    }

    u32 ForestCanopy::GetPendingFailedResidentReadbacksForTesting()
    {
        auto& failures = GetFailedResidentReadbacks();
        std::scoped_lock lock(failures.Mutex);
        return failures.Remaining;
    }

    std::optional<glm::vec4> ForestCanopy::TryComputeTextureMeanFromResident(const Texture2D& texture, f32 alphaCutoff,
                                                                             std::span<const glm::vec2> surface)
    {
        // Only the readback itself can fail and succeed later. A texture whose
        // format or size this cannot measure is measured as opaque white, as before.
        if (ConsumeFailedResidentReadback(texture))
            return std::nullopt;
        // A texture that failed to load has nothing to read back, now or later.
        if (!texture.IsLoaded())
            return glm::vec4(1.0f);
        TArray64<u8> image;
        if (!texture.GetData(image, 0))
            return std::nullopt;
        const u64 imagePixels = static_cast<u64>(texture.GetWidth()) * static_cast<u64>(texture.GetHeight());
        const u64 imageBytes = static_cast<u64>(image.Num());
        if (imageBytes == 0u && imagePixels != 0u)
            return std::nullopt;
        if (imagePixels == 0u)
            return glm::vec4(1.0f);
        const auto measure = [&texture, alphaCutoff](const TArray64<u8>& pixels, u64 pixelCount) -> glm::vec4
        {
            const auto byteCount = static_cast<u64>(pixels.Num());
            const ImageFormat format = texture.GetSpecification().Format;
            if (IsCompressedFormat(format) || format == ImageFormat::RGBA8)
            {
                if (byteCount < pixelCount * 4u)
                    return glm::vec4(1.0f);
                return PackTextureMean(ComputeMeanFromUnorm8Pixels(pixels.GetData(), pixelCount, 4u, alphaCutoff));
            }
            if (format == ImageFormat::RGB8)
            {
                // Vulkan widens RGB8 to RGBA8 on readback; OpenGL returns native 3-byte RGB8.
                if (byteCount == pixelCount * 4u)
                    return PackTextureMean(ComputeMeanFromUnorm8Pixels(pixels.GetData(), pixelCount, 4u, alphaCutoff));
                if (byteCount == pixelCount * 3u)
                    return PackTextureMean(ComputeMeanFromUnorm8Pixels(pixels.GetData(), pixelCount, 3u, alphaCutoff));
                return glm::vec4(1.0f);
            }
            if (format == ImageFormat::RG8 || format == ImageFormat::R8)
            {
                // Sampled as (r, g, 0, 1) / (r, 0, 0, 1). Accept a native-width
                // readback or one widened to four bytes per texel.
                const u32 channels = format == ImageFormat::RG8 ? 2u : 1u;
                if (byteCount == pixelCount * channels)
                    return PackTextureMean(ComputeMeanFromUnorm8Pixels(pixels.GetData(), pixelCount, channels, alphaCutoff));
                if (byteCount != pixelCount * 4u)
                    return glm::vec4(1.0f);
                TArray64<u8> packed;
                packed.SetNumUninitialized(static_cast<i64>(pixelCount * channels));
                for (u64 i = 0; i < pixelCount; ++i)
                    for (u32 c = 0; c < channels; ++c)
                        packed[static_cast<i64>(i * channels + c)] = pixels[static_cast<i64>(i * 4u + c)];
                return PackTextureMean(ComputeMeanFromUnorm8Pixels(packed.GetData(), pixelCount, channels, alphaCutoff));
            }
            if (format == ImageFormat::RGBA32F || format == ImageFormat::RGB32F || format == ImageFormat::RGBA16F)
            {
                if (byteCount == pixelCount * 16u)
                {
                    return PackTextureMean(ComputeMeanFromFloat32Pixels(
                        reinterpret_cast<const f32*>(pixels.GetData()), pixelCount, 4u, alphaCutoff));
                }
                if (byteCount == pixelCount * 12u)
                {
                    return PackTextureMean(ComputeMeanFromFloat32Pixels(
                        reinterpret_cast<const f32*>(pixels.GetData()), pixelCount, 3u, alphaCutoff));
                }
                if (format == ImageFormat::RGBA16F && byteCount == pixelCount * 8u)
                {
                    return PackTextureMean(ComputeMeanFromHalfRgbaPixels(
                        reinterpret_cast<const u16*>(pixels.GetData()), pixelCount, alphaCutoff));
                }
            }
            return glm::vec4(1.0f);
        };
        if (!surface.empty() && imageBytes % imagePixels == 0u)
        {
            const u64 texelBytes = imageBytes / imagePixels;
            const auto texels = GatherTexels(image.GetData(), texture.GetWidth(), texture.GetHeight(), texelBytes, surface);
            // A surface whose every texel is cut away says nothing about a colour.
            if (texels.Num() > 0)
                if (const glm::vec4 mean = measure(texels, static_cast<u64>(texels.Num()) / texelBytes); mean.a >= 0.5f)
                    return mean;
        }
        return measure(image, imagePixels);
    }

    glm::vec4 ForestCanopy::ComputeTextureMeanFromResident(const Texture2D& texture, f32 alphaCutoff, std::span<const glm::vec2> surface)
    {
        if (auto mean = TryComputeTextureMeanFromResident(texture, alphaCutoff, surface))
            return *mean;
        OLO_CORE_WARN("ForestCanopy: readback of resident texture '{}' ({}x{}) failed; this canopy mean uses white",
                      texture.GetPath(), texture.GetWidth(), texture.GetHeight());
        return glm::vec4(1.0f);
    }

    bool ForestCanopy::Prepare(const TerrainData& terrain, glm::vec3 dimensions,
                               const TArray<FoliageLayer>& layers, const ForestPlacements& trees,
                               const TArray<Ref<TerrainTile>>& tiles, bool refuseUpload,
                               std::span<const CanopyLayerTextureSource> layerTextureSources)
    {
        const auto& recipe = terrain.GetRecipe();
        if (!recipe || !recipe->Forest || layers.IsEmpty())
        {
            m_Maps.clear();
            m_TileStamps.clear();
            m_Beyond.Reset();
            m_ResolvedTextureMeans.Reset();
            m_ResolvedTextureValid.Reset();
            m_ResolvedCrownColors.Reset();
            m_CentreId = 0;
            m_HeightRevision = 0;
            m_ClearingRevision = 0;
            m_Clearings.Reset();
            m_Start = m_End = 0.0f;
            return true;
        }
        TArray<glm::vec4> resolvedTextureMeans;
        TArray<u8> resolvedTextureValid;
        TArray<glm::vec4> resolvedColors;
        resolvedTextureMeans.Reserve(layers.Num());
        resolvedTextureValid.Reserve(layers.Num());
        resolvedColors.Reserve(layers.Num());
        for (i32 i = 0; i < layers.Num(); ++i)
        {
            const auto& layer = layers[i];
            const CanopyLayerTextureSource source =
                static_cast<sizet>(i) < layerTextureSources.size()
                    ? layerTextureSources[static_cast<sizet>(i)]
                    : CanopyLayerTextureSource{};
            const bool hasCached = i < m_ResolvedTextureMeans.Num() && i < m_ResolvedTextureValid.Num() &&
                                   m_ResolvedTextureValid[i] != 0u;
            if (!MakesForest(layer))
            {
                // Preserve cached asset revision across temporary disable/zero-density toggles
                // when FoliageRenderer kept the layer's resident GPU textures alive.
                if (source.Mode == CanopyTextureSourceMode::RetainCached && hasCached)
                {
                    resolvedTextureMeans.Add(m_ResolvedTextureMeans[i]);
                    resolvedTextureValid.Add(1u);
                }
                else
                {
                    resolvedTextureMeans.Add(glm::vec4(0.0f));
                    resolvedTextureValid.Add(0u);
                }
                resolvedColors.Add(glm::vec4(0.0f));
                continue;
            }
            glm::vec4 texMean;
            if (source.Mode == CanopyTextureSourceMode::UseOverride)
                texMean = source.OverrideMean;
            else if (source.Mode == CanopyTextureSourceMode::RetainCached && hasCached)
                texMean = m_ResolvedTextureMeans[i];
            else
                texMean = PackTextureMean(ResolveLayerTextureMean(layer));
            resolvedTextureMeans.Add(texMean);
            resolvedTextureValid.Add(1u);
            resolvedColors.Add(ApplyBaseColor(texMean, source.UseOverrideTint ? source.OverrideTint : layer.BaseColor));
        }
        const u64 centreId = terrain.GetRuntimeId();
        const auto clearings = terrain.GetForestClearings();
        const bool clearingChanged = m_ClearingRevision != terrain.GetClearingRevision();
        // Interior construction changes only the central map. Keep all
        // horizon uploads unless the habitat or a resolved foliage crown texture
        // changes; when clearings change, repaint only the surrounding tiles
        // that a changed clearing can reach (even if an unchanged clearing such
        // as an access road already crosses the terrain edge). A grade that
        // moved a post a tile shares changes that tile's stamp.
        const bool forceFull = IsForceFullRebuildForTesting();
        const bool oldHorizon = forceFull && clearingChanged &&
                                (ClearingReachesHorizon(clearings, dimensions) ||
                                 ClearingReachesHorizon({ m_Clearings.GetData(), static_cast<sizet>(m_Clearings.Num()) }, dimensions));
        const ForestLand land(terrain, dimensions, layers, trees, tiles);
        if (!m_Maps.contains(centreId) || oldHorizon ||
            !Math::BitwiseEqual(m_Dimensions, dimensions) || !(layers == m_Layers) || !SameCrownColors(resolvedColors, m_ResolvedCrownColors) ||
            !(*recipe->Forest == m_Mask))
        {
            m_Maps.clear();
        }
        else
        {
            const TArray<ForestCorridor> changed = clearingChanged
                                                       ? ChangedClearings({ m_Clearings.GetData(), static_cast<sizet>(m_Clearings.Num()) }, clearings)
                                                       : TArray<ForestCorridor>{};
            const std::span<const ForestCorridor> changedSpan(changed.GetData(), static_cast<sizet>(changed.Num()));
            const f32 crownReach = CrownReach(layers);
            std::unordered_map<u64, u64> active;
            active.reserve(static_cast<sizet>(tiles.Num()));
            for (const auto& tile : tiles)
            {
                if (const auto data = tile ? tile->GetTerrainData() : nullptr)
                {
                    if (!ClearingReachesTile(changedSpan, land.SquareOf(*tile), dimensions, crownReach))
                        active.emplace(data->GetRuntimeId(), land.StampOf(*tile));
                }
            }
            std::erase_if(m_Maps, [this, &active](const auto& entry)
                          {
                const auto now = active.find(entry.first);
                const auto made = m_TileStamps.find(entry.first);
                return now == active.end() || made == m_TileStamps.end() || now->second != made->second; });
        }
        m_Maps.erase(centreId);
        std::erase_if(m_TileStamps, [this](const auto& entry)
                      { return !m_Maps.contains(entry.first); });
        m_CentreId = centreId;
        m_Layers = layers;
        m_ResolvedTextureMeans = std::move(resolvedTextureMeans);
        m_ResolvedTextureValid = std::move(resolvedTextureValid);
        m_ResolvedCrownColors = std::move(resolvedColors);
        m_Mask = *recipe->Forest;
        m_Dimensions = dimensions;
        m_HeightRevision = terrain.GetHeightRevision();
        m_ClearingRevision = terrain.GetClearingRevision();
        m_Clearings.Reset();
        m_Clearings.Reserve(static_cast<i32>(clearings.size()));
        for (const auto& cut : clearings)
            m_Clearings.Add(cut);
        const glm::vec2 handover = FitHandover(layers, 0.0f);
        m_Start = handover.x;
        m_End = handover.y;
        m_HandoverPixelScale = -1.0f;
        ForestImage image;
        const LaunchTimeline::ScopedActivity forest(LaunchTimeline::Activity::Forest);
        RunForestPreparation([&]()
                             {
            m_Beyond = land.TreesBeyond({ 0, 0 });
            image = BakeTrees(kCentreMapSize, glm::vec2(dimensions), layers, m_ResolvedCrownColors, trees, clearings, &m_Beyond); });
        if (auto map = refuseUpload ? Ref<Texture2D>{} : Upload(std::move(image)))
            m_Maps.emplace(centreId, std::move(map));
        else
            return false;
        const auto started = std::chrono::steady_clock::now();
        u64 completed = 0;
        u32 painted = 0;
        u64 bytes = 0;
        std::chrono::steady_clock::duration paintTime{};
        TArray<Ref<TerrainTile>> missing;
        for (const auto& tile : tiles)
            if (const auto data = tile ? tile->GetTerrainData() : nullptr; data && !m_Maps.contains(data->GetRuntimeId()))
                missing.Add(tile);
        // The tiles with crowns first: they take the most and there are eight, one group.
        std::stable_sort(missing.begin(), missing.end(), [&land](const auto& a, const auto& b)
                         { return ForestLand::MapSize(land.SquareOf(*a)) > ForestLand::MapSize(land.SquareOf(*b)); });
        constexpr i32 kTogether = 8;
        for (i32 first = 0; first < missing.Num(); first += kTogether)
        {
            LaunchProgressChannel::Report({ "Painting distant forests", completed, static_cast<u64>(missing.Num()) });
            const i32 count = std::min(kTogether, missing.Num() - first);
            TArray<glm::ivec2> squares;
            for (i32 i = 0; i < count; ++i)
                squares.Add(land.SquareOf(*missing[first + i]));
            TArray<CompressedTextureImage> packed;
            const auto painting = std::chrono::steady_clock::now();
            RunForestPreparation([&]()
                                 { packed = land.Pack({ squares.GetData(), static_cast<sizet>(count) }, m_ResolvedCrownColors); });
            paintTime += std::chrono::steady_clock::now() - painting;
            for (i32 i = 0; i < count; ++i, ++completed)
            {
                const auto& tile = missing[first + i];
                const u64 id = tile->GetTerrainData()->GetRuntimeId();
                auto map = Upload(packed[i]);
                const u64 texelBytes = map ? 1u : 4u;
                if (!map)
                    map = Upload(land.Bake(squares[i], m_ResolvedCrownColors));
                if (!map)
                    return false;
                bytes += static_cast<u64>(packed[i].Width) * packed[i].Height * texelBytes * 4u / 3u;
                packed[i] = {};
                m_Maps.insert_or_assign(id, std::move(map));
                m_TileStamps.insert_or_assign(id, land.StampOf(*tile));
                ++painted;
            }
        }
        if (painted > 0)
            OLO_CORE_INFO("Forest canopy: painted {} maps around the terrain in {} ms, {} of them for the upload, {} MB with mips", painted,
                          std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count(),
                          std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started - paintTime).count(), bytes >> 20u);
        return true;
    }

    TArray<ForestCorridor> ForestCanopy::ChangedClearings(std::span<const ForestCorridor> before,
                                                          std::span<const ForestCorridor> after)
    {
        TArray<ForestCorridor> changed;
        const auto appendDiff = [&changed](std::span<const ForestCorridor> in, std::span<const ForestCorridor> notIn)
        {
            for (const ForestCorridor& cut : in)
            {
                const bool kept = std::ranges::any_of(notIn, [&cut](const ForestCorridor& other)
                                                      { return Math::BitwiseEqual(cut, other); });
                if (!kept)
                    changed.Add(cut);
            }
        };
        appendDiff(before, after);
        appendDiff(after, before);
        return changed;
    }

    bool ForestCanopy::ClearingReachesHorizon(std::span<const ForestCorridor> clearings, glm::vec3 dimensions)
    {
        return std::ranges::any_of(clearings, [dimensions](const ForestCorridor& cut)
                                   {
            const auto lo = glm::min(cut.From, cut.To) - 0.5f * cut.Width;
            const auto hi = glm::max(cut.From, cut.To) + 0.5f * cut.Width;
            return lo.x < 0.0f || lo.y < 0.0f || hi.x > dimensions.x || hi.y > dimensions.y; });
    }

    bool ForestCanopy::ClearingReachesBorder(std::span<const ForestCorridor> clearings, glm::vec3 dimensions, f32 crownReach)
    {
        const f32 margin = std::max(crownReach, 0.0f);
        return std::ranges::any_of(clearings, [dimensions, margin](const ForestCorridor& cut)
                                   {
            const auto lo = glm::min(cut.From, cut.To) - 0.5f * cut.Width;
            const auto hi = glm::max(cut.From, cut.To) + 0.5f * cut.Width;
            return lo.x < margin || lo.y < margin || hi.x > dimensions.x - margin || hi.y > dimensions.y - margin; });
    }

    bool ForestCanopy::ClearingReachesTile(std::span<const ForestCorridor> clearings, glm::ivec2 square,
                                           glm::vec3 dimensions, f32 crownReach)
    {
        if (clearings.empty())
            return false;
        const glm::vec2 extent(dimensions);
        const glm::vec2 origin = glm::vec2(square) * extent;
        const glm::vec2 half = 0.5f * extent;
        const f32 halfSize = std::max(half.x, half.y) + std::max(crownReach, 0.0f);
        return std::ranges::any_of(clearings, [&](const ForestCorridor& cut)
                                   { return MayReach(cut, origin + half, halfSize); });
    }

    bool ForestCanopy::CanRepaint(const TerrainData& terrain, glm::vec3 dimensions, bool allowHeightEdit,
                                  std::optional<glm::vec4> heightEditRegion) const
    {
        if (IsForceFullRebuildForTesting())
            return false;
        const auto map = m_Maps.find(m_CentreId);
        if (map == m_Maps.end() || !map->second || m_CentreId != terrain.GetRuntimeId() ||
            (!allowHeightEdit && m_HeightRevision != terrain.GetHeightRevision()) || !Math::BitwiseEqual(m_Dimensions, dimensions) ||
            map->second->GetWidth() != kCentreMapSize || map->second->GetHeight() != kCentreMapSize)
            return false;
        const bool hasNeighbours = m_Maps.size() > 1u;
        const f32 reach = hasNeighbours ? CrownReach(m_Layers) : 0.0f;
        if (hasNeighbours && allowHeightEdit && m_HeightRevision != terrain.GetHeightRevision())
        {
            if (!heightEditRegion || heightEditRegion->x < reach || heightEditRegion->y < reach ||
                heightEditRegion->z > dimensions.x - reach || heightEditRegion->w > dimensions.y - reach)
                return false;
        }
        if (m_ClearingRevision == terrain.GetClearingRevision())
            return true;
        const TArray<ForestCorridor> changed =
            ChangedClearings({ m_Clearings.GetData(), static_cast<sizet>(m_Clearings.Num()) }, terrain.GetForestClearings());
        const std::span<const ForestCorridor> changedSpan(changed.GetData(), static_cast<sizet>(changed.Num()));
        return hasNeighbours ? !ClearingReachesBorder(changedSpan, dimensions, reach)
                             : !ClearingReachesHorizon(changedSpan, dimensions);
    }

    f32 ForestCanopy::CrownReach(const TArray<FoliageLayer>& layers)
    {
        f32 reach = 0.0f;
        for (const auto& layer : layers)
        {
            // A clump can grow its trees by half (FoliagePlacement::GenerateCells).
            const f32 scale = layer.MaxScale * (layer.ClumpScaleInfluence > 0.0f ? 1.5f : 1.0f);
            if (MakesForest(layer))
                reach = std::max(reach, kCrownRadiusRatio * (kCrownMaxStarFactor + 0.02f) * std::max(scale, layer.MinScale) *
                                            std::max(layer.MinHeight, layer.MaxHeight));
        }
        return std::isfinite(reach) ? reach : 0.0f;
    }

    bool ForestCanopy::NeedsRepaintForEdit(const TArray<FoliageLayer>& layers, const ForestPlacements& trees,
                                           const FoliagePlacement::ClearingChange& change, glm::vec2 extent,
                                           bool chunksChanged, bool clearingsChanged)
    {
        if (chunksChanged)
            return true;
        if (!clearingsChanged || change.IsEmpty())
            return false;
        const i32 count = std::min(layers.Num(), trees.Num());
        for (i32 i = 0; i < count; ++i)
        {
            if (MakesForest(layers[i]) && !trees[i].IsEmpty())
                return true;
        }
        const f32 reach = CrownReach(layers);
        if (reach > 0.0f)
        {
            if (change.Touches({ 0.0f, 0.0f }, { reach, extent.y }) ||
                change.Touches({ extent.x - reach, 0.0f }, { extent.x, extent.y }) ||
                change.Touches({ 0.0f, 0.0f }, { extent.x, reach }) ||
                change.Touches({ 0.0f, extent.y - reach }, { extent.x, extent.y }))
                return true;
        }
        return false;
    }

    void ForestCanopy::SyncEditRevisions(const TerrainData& terrain)
    {
        m_HeightRevision = terrain.GetHeightRevision();
        m_ClearingRevision = terrain.GetClearingRevision();
        const auto clearings = terrain.GetForestClearings();
        m_Clearings.Reset();
        m_Clearings.Reserve(static_cast<i32>(clearings.size()));
        for (const auto& cut : clearings)
            m_Clearings.Add(cut);
    }

    void ForestCanopy::Repaint(const TerrainData& terrain, const ForestPlacements& trees,
                               const FoliagePlacement::ClearingChange& change, i32 squares)
    {
        OLO_PROFILE_FUNCTION();
        const auto map = m_Maps.find(m_CentreId);
        m_HeightRevision = terrain.GetHeightRevision();
        m_ClearingRevision = terrain.GetClearingRevision();
        const auto clearings = terrain.GetForestClearings();
        m_Clearings.Reset();
        m_Clearings.Reserve(static_cast<i32>(clearings.size()));
        for (const auto& cut : clearings)
            m_Clearings.Add(cut);
        if (map == m_Maps.end())
            return;
        const auto upload = [&map](const glm::ivec4& texels, const TArray<u8>& piece)
        {
            map->second->SubImage(static_cast<u32>(texels.x), static_cast<u32>(texels.y), static_cast<u32>(texels.z - texels.x),
                                  static_cast<u32>(texels.w - texels.y), piece.GetData(), static_cast<u32>(piece.Num()));
        };
        if (!RepaintTrees(kCentreMapSize, glm::vec2(m_Dimensions), m_Layers, m_ResolvedCrownColors, trees,
                          terrain.GetForestClearings(), change, squares, &m_Beyond, upload))
        {
            OLO_CORE_ERROR("Forest canopy: a clearing could not be painted; the map keeps the trees that stood there");
            return;
        }
        if (!map->second->RegenerateMips())
            OLO_CORE_ERROR("Forest canopy: the mips of a repainted map were not made again; far views keep the trees that stood there");
    }

    Ref<Texture2D> ForestCanopy::Find(const TerrainData* tile) const
    {
        if (!tile)
            return {};
        if (const auto it = m_Maps.find(tile->GetRuntimeId()); it != m_Maps.end())
            return it->second;
        return {};
    }

    f32 ForestCanopy::DrawnCover(const TArray<FoliageLayer>& layers, f32 pixelScale, f32 dist)
    {
        f32 drawn = 0.0f;
        f32 all = 0.0f;
        for (const auto& layer : layers)
        {
            if (!MakesForest(layer))
                continue;
            FoliageLod::Params lod;
            lod.Enabled = layer.UseDensityLod;
            lod.SolidFade = layer.LodSolidFade;
            lod.Start = layer.DensityLodStartDistance;
            lod.End = layer.DensityLodEndDistance;
            lod.MinFraction = layer.DensityLodMinFraction;
            lod.FadeFraction = layer.DensityLodFadeFraction;
            lod.MaxScale = layer.DensityLodMaxScale;
            const f32 scale = 0.5f * (layer.MinScale + layer.MaxScale);
            const f32 height = 0.5f * (layer.MinHeight + layer.MaxHeight) * scale;
            // As much of the canopy as the layer's crowns cover.
            const f32 weight = layer.Density * layer.PopulationShare * height * height;
            if (!(weight > 0.0f) || !std::isfinite(weight))
                continue;
            drawn += weight * FoliageLod::DrawnCover(FoliageLod::Sanitise(lod), std::max(layer.FadeStartDistance, 0.0f), layer.ViewDistance,
                                                     layer.MinHeight * scale, layer.MaxHeight * scale,
                                                     FoliageLod::ScreenReach(pixelScale, layer.MinScreenHeight), dist);
            all += weight;
        }
        return all > 0.0f ? drawn / all : 0.0f;
    }

    f32 ForestCanopy::TreesLeft(glm::vec2 handover, f32 dist)
    {
        return std::pow(1.0f - glm::smoothstep(handover.x, handover.y, dist), 1.8f);
    }

    glm::vec2 ForestCanopy::FitHandover(const TArray<FoliageLayer>& layers, f32 pixelScale)
    {
        f32 farthest = 0.0f;
        for (const auto& layer : layers)
            if (MakesForest(layer) && std::isfinite(layer.ViewDistance))
                farthest = std::max(farthest, layer.ViewDistance);
        if (!(farthest > 0.0f))
            return { 0.0f, 1.0f };
        // The cover only falls with distance, so halving finds where it passes a value.
        const auto distanceAt = [&](f32 cover)
        {
            f32 low = 0.0f;
            f32 high = farthest;
            for (i32 i = 0; i < 20; ++i)
            {
                const f32 middle = 0.5f * (low + high);
                (DrawnCover(layers, pixelScale, middle) > cover ? low : high) = middle;
            }
            return high;
        };
        // How far between the ends TreesLeft is at nine tenths and at one tenth.
        constexpr f32 kNineTenthsLeft = 0.1448f;
        constexpr f32 kTenthLeft = 0.6526f;
        const f32 first = distanceAt(0.9f);
        const f32 last = distanceAt(0.1f);
        const f32 length = (last - first) / (kTenthLeft - kNineTenthsLeft);
        glm::vec2 best(std::max(first - kNineTenthsLeft * length, 0.0f), 0.0f);
        best.y = best.x + std::max(length, 1.0f);

        // From there, move both ends while that brings the two curves closer at their worst point.
        constexpr i32 kSamples = 48;
        std::array<f32, kSamples> left{};
        for (i32 i = 0; i < kSamples; ++i)
            left[static_cast<sizet>(i)] = DrawnCover(layers, pixelScale, farthest * (static_cast<f32>(i) + 0.5f) / kSamples);
        const auto worst = [&left, farthest](const glm::vec2& ends)
        {
            f32 error = 0.0f;
            for (i32 i = 0; i < kSamples; ++i)
                error = std::max(error, std::abs(left[static_cast<sizet>(i)] - TreesLeft(ends, farthest * (static_cast<f32>(i) + 0.5f) / kSamples)));
            return error;
        };
        f32 error = worst(best);
        for (f32 step = 0.25f * (best.y - best.x); step > 2.0f;)
        {
            glm::vec2 better = best;
            f32 least = error;
            for (i32 at = 0; at < 9; ++at)
            {
                glm::vec2 ends(std::max(best.x + static_cast<f32>(at % 3 - 1) * step, 0.0f), best.y + static_cast<f32>(at / 3 - 1) * step);
                ends.y = std::max(ends.y, ends.x + 1.0f);
                if (const f32 candidate = worst(ends); candidate < least)
                {
                    least = candidate;
                    better = ends;
                }
            }
            if (least < error - 1e-6f)
            {
                best = better;
                error = least;
            }
            else
            {
                step *= 0.5f;
            }
        }
        return best;
    }

    glm::vec4 ForestCanopy::Parameters(bool horizon, f32 pixelScale) const
    {
        glm::vec2 handover(m_Start, m_End);
        const bool usesPixels = pixelScale > 0.0f && std::ranges::any_of(m_Layers, [](const FoliageLayer& layer)
                                                                         { return layer.MinScreenHeight > 0.0f; });
        if (usesPixels)
        {
            if (!Math::BitwiseEqual(m_HandoverPixelScale, pixelScale))
            {
                m_Handover = FitHandover(m_Layers, pixelScale);
                m_HandoverPixelScale = pixelScale;
            }
            handover = m_Handover;
        }
        return { -1.0f, handover.x, handover.y, horizon ? 1.0f : 0.0f };
    }

    bool ForestCanopy::HasSameVisibleSurface(const ForestCanopy& other) const
    {
        if (m_Maps.empty() && other.m_Maps.empty())
            return true;
        if (m_Maps.size() != other.m_Maps.size() ||
            m_CentreId != other.m_CentreId ||
            m_HeightRevision != other.m_HeightRevision ||
            m_ClearingRevision != other.m_ClearingRevision ||
            !Math::BitwiseEqual(m_Dimensions, other.m_Dimensions) ||
            !Math::BitwiseEqual(m_Start, other.m_Start) ||
            !Math::BitwiseEqual(m_End, other.m_End) ||
            !(m_Layers == other.m_Layers) ||
            !SameCrownColors(m_ResolvedCrownColors, other.m_ResolvedCrownColors))
        {
            return false;
        }
        for (const auto& [id, texture] : m_Maps)
        {
            const auto it = other.m_Maps.find(id);
            if (it == other.m_Maps.end())
                return false;
            if (id != m_CentreId && texture != it->second)
                return false;
        }
        return true;
    }
} // namespace OloEngine
