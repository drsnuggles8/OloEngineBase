#include "OloEnginePCH.h"
#include "OloEngine/Terrain/Import/ElevationImport.h"
#include "OloEngine/Core/FileSystem.h"
#include "OloEngine/Math/Math.h"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <fstream>
#include <limits>
#include <numbers>
#include <string_view>

namespace OloEngine
{
    namespace
    {
        // WGS 84 (NIMA TR8350.2).
        constexpr f64 SemiMajorAxis = 6378137.0;
        constexpr f64 Flattening = 1.0 / 298.257223563;
        constexpr f64 EccentricitySq = Flattening * (2.0 - Flattening);

        // Nodes per side, at most: 16385^2 heights and a 16-bit PNG's
        // scanlines both stay under 2^31 bytes.
        constexpr u32 MaxResolution = 16385;

        [[nodiscard]] f64 Radians(f64 degrees)
        {
            return degrees * (std::numbers::pi / 180.0);
        }
        [[nodiscard]] f64 Degrees(f64 radians)
        {
            return radians * (180.0 / std::numbers::pi);
        }

        // Earth-centred, earth-fixed position of a point on the ellipsoid.
        [[nodiscard]] glm::dvec3 GeodeticToEcef(f64 latRad, f64 lonRad)
        {
            const f64 sinLat = std::sin(latRad);
            const f64 n = SemiMajorAxis / std::sqrt(1.0 - EccentricitySq * sinLat * sinLat);
            return { n * std::cos(latRad) * std::cos(lonRad), n * std::cos(latRad) * std::sin(lonRad),
                     n * (1.0 - EccentricitySq) * sinLat };
        }

        struct TangentFrame
        {
            glm::dvec3 Origin;
            glm::dvec3 East;
            glm::dvec3 North;
        };

        [[nodiscard]] TangentFrame MakeFrame(f64 centreLatDeg, f64 centreLonDeg)
        {
            const f64 lat = Radians(centreLatDeg);
            const f64 lon = Radians(centreLonDeg);
            return { GeodeticToEcef(lat, lon), { -std::sin(lon), std::cos(lon), 0.0 }, { -std::sin(lat) * std::cos(lon), -std::sin(lat) * std::sin(lon), std::cos(lat) } };
        }

        // Geodetic latitude / longitude (radians) of an ECEF point, by the
        // fixed-point iteration on latitude; converges to well under a
        // millimetre in a handful of steps for points near the surface.
        [[nodiscard]] glm::dvec2 EcefToGeodetic(const glm::dvec3& p)
        {
            const f64 lon = std::atan2(p.y, p.x);
            const f64 r = std::hypot(p.x, p.y);
            f64 lat = std::atan2(p.z, r * (1.0 - EccentricitySq));
            for (int i = 0; i < 8; ++i)
            {
                const f64 sinLat = std::sin(lat);
                const f64 n = SemiMajorAxis / std::sqrt(1.0 - EccentricitySq * sinLat * sinLat);
                const f64 h = r / std::cos(lat) - n;
                lat = std::atan2(p.z, r * (1.0 - EccentricitySq * n / (n + h)));
            }
            return { lat, lon };
        }

        [[nodiscard]] bool FailImport(FString& outError, std::string_view message)
        {
            outError = FString(message);
            return false;
        }

        [[nodiscard]] f64 CatmullRomWeight(f64 t, int k)
        {
            // Weights of posts -1, 0, 1, 2 for a parameter t in [0, 1).
            const f64 t2 = t * t;
            const f64 t3 = t2 * t;
            switch (k)
            {
                case 0:
                    return 0.5 * (-t3 + 2.0 * t2 - t);
                case 1:
                    return 0.5 * (3.0 * t3 - 5.0 * t2 + 2.0);
                case 2:
                    return 0.5 * (-3.0 * t3 + 4.0 * t2 + t);
                default:
                    return 0.5 * (t3 - t2);
            }
        }

        [[nodiscard]] bool IsNoData(const GeoRaster& dem, f32 v)
        {
            if (!std::isfinite(v))
                return true;
            if (!dem.NoData.has_value() || std::isnan(*dem.NoData))
                return false;
            // Numeric equality: a -0.0 sample is the marker 0 too.
            const bool bothZero = std::fpclassify(v) == FP_ZERO && std::fpclassify(*dem.NoData) == FP_ZERO;
            return bothZero || Math::BitwiseEqual(v, *dem.NoData);
        }

        enum class SampleResult : u8
        {
            Ok,
            OutsideRaster,
            NoData,
        };

        // The DEM interpolated at fractional post (col, row). Bilinear reads
        // posts floor and floor + 1 (a node exactly on the last post reads only
        // that post); Catmull-Rom reads floor - 1 to floor + 2. Every post read
        // must exist and hold data.
        // On NoData, `outPost` names the post (column, row) that held it.
        [[nodiscard]] SampleResult SampleDem(const GeoRaster& dem, f64 col, f64 row, bool catmullRom, f64& outValue,
                                             glm::uvec2& outPost)
        {
            const f64 col0 = std::floor(col);
            const f64 row0 = std::floor(row);
            const f64 lastCol = static_cast<f64>(dem.Width - 1);
            const f64 lastRow = static_cast<f64>(dem.Height - 1);
            const bool inside = catmullRom ? (col0 - 1.0 >= 0.0 && row0 - 1.0 >= 0.0 && col0 + 2.0 <= lastCol &&
                                              row0 + 2.0 <= lastRow)
                                           : (col0 >= 0.0 && row0 >= 0.0 && col <= lastCol && row <= lastRow);
            if (!inside)
                return SampleResult::OutsideRaster;

            const f64 tx = col - col0;
            const f64 ty = row - row0;
            const auto cx = static_cast<u32>(col0);
            const auto cy = static_cast<u32>(row0);
            if (!catmullRom)
            {
                const u32 x1 = std::min(cx + 1, dem.Width - 1);
                const u32 y1 = std::min(cy + 1, dem.Height - 1);
                const std::array<glm::uvec2, 4> posts = { glm::uvec2{ cx, cy }, glm::uvec2{ x1, cy }, glm::uvec2{ cx, y1 },
                                                          glm::uvec2{ x1, y1 } };
                std::array<f32, 4> s{};
                for (sizet k = 0; k < posts.size(); ++k)
                {
                    s[k] = dem.At(posts[k].x, posts[k].y);
                    if (IsNoData(dem, s[k]))
                    {
                        outPost = posts[k];
                        return SampleResult::NoData;
                    }
                }
                outValue = (1.0 - ty) * ((1.0 - tx) * s[0] + tx * s[1]) + ty * ((1.0 - tx) * s[2] + tx * s[3]);
                return SampleResult::Ok;
            }
            f64 value = 0.0;
            for (u32 ky = 0; ky < 4; ++ky)
            {
                const f64 wy = CatmullRomWeight(ty, static_cast<int>(ky));
                for (u32 kx = 0; kx < 4; ++kx)
                {
                    const f32 sample = dem.At(cx - 1 + kx, cy - 1 + ky);
                    if (IsNoData(dem, sample))
                    {
                        outPost = { cx - 1 + kx, cy - 1 + ky };
                        return SampleResult::NoData;
                    }
                    value += wy * CatmullRomWeight(tx, static_cast<int>(kx)) * static_cast<f64>(sample);
                }
            }
            outValue = value;
            return SampleResult::Ok;
        }

        void PutU32BigEndian(TArray<u8>& out, u32 v)
        {
            out.Add(static_cast<u8>(v >> 24));
            out.Add(static_cast<u8>(v >> 16));
            out.Add(static_cast<u8>(v >> 8));
            out.Add(static_cast<u8>(v));
        }

        void PutPngChunk(TArray<u8>& out, const char (&type)[5], const u8* data, sizet size)
        {
            PutU32BigEndian(out, static_cast<u32>(size));
            const auto typeAt = static_cast<sizet>(out.Num());
            out.Append(reinterpret_cast<const u8*>(type), 4);
            if (size > 0)
                out.Append(data, static_cast<TArray<u8>::SizeType>(size));
            const uLong crc = crc32(crc32(0L, Z_NULL, 0), out.GetData() + typeAt, static_cast<uInt>(4 + size));
            PutU32BigEndian(out, static_cast<u32>(crc));
        }
    } // namespace

    glm::dvec2 GeodeticToTangentPlane(f64 centreLatDeg, f64 centreLonDeg, f64 latDeg, f64 lonDeg)
    {
        const TangentFrame frame = MakeFrame(centreLatDeg, centreLonDeg);
        const glm::dvec3 d = GeodeticToEcef(Radians(latDeg), Radians(lonDeg)) - frame.Origin;
        return { glm::dot(d, frame.East), glm::dot(d, frame.North) };
    }

    glm::dvec2 TangentPlaneToGeodetic(f64 centreLatDeg, f64 centreLonDeg, f64 eastMetres, f64 northMetres)
    {
        const TangentFrame frame = MakeFrame(centreLatDeg, centreLonDeg);
        const glm::dvec2 latLon = EcefToGeodetic(frame.Origin + eastMetres * frame.East + northMetres * frame.North);
        return { Degrees(latLon.x), Degrees(latLon.y) };
    }

    namespace
    {
        // The offset along the plane's east (or north) axis whose geodetic
        // longitude (latitude) is `targetDeg`: TangentPlaneToGeodetic inverted
        // by bisection, so a box's edges land on the meridians and parallels
        // it was asked for, exactly as ImportElevation will sample them (the
        // forward projection GeodeticToTangentPlane would fall short: a plane
        // point's longitude is atan of its offset, not asin). Monotone along
        // each axis; a target the axis never reaches gives an infinite offset,
        // which ImportElevation refuses.
        [[nodiscard]] f64 PlaneOffsetReaching(f64 centreLatDeg, f64 centreLonDeg, bool eastAxis, f64 targetDeg)
        {
            const auto coordinate = [&](f64 offset)
            {
                const glm::dvec2 ll = eastAxis ? TangentPlaneToGeodetic(centreLatDeg, centreLonDeg, offset, 0.0)
                                               : TangentPlaneToGeodetic(centreLatDeg, centreLonDeg, 0.0, offset);
                if (!eastAxis)
                    return ll.x - centreLatDeg;
                return ll.y - centreLonDeg - 360.0 * std::round((ll.y - centreLonDeg) / 360.0);
            };
            const f64 want = eastAxis ? targetDeg - centreLonDeg - 360.0 * std::round((targetDeg - centreLonDeg) / 360.0)
                                      : targetDeg - centreLatDeg;
            const f64 sign = want < 0.0 ? -1.0 : 1.0;
            // Searched only up to the importer's largest half-extent (100 km):
            // with the centre below 89 degrees that stays on the near side of
            // the pole, where each axis is monotone. A target past it is out
            // of an importable box's reach.
            constexpr f64 maxHalfExtent = 100000.0;
            f64 lo = 0.0;
            f64 hi = 1000.0;
            while (sign * coordinate(sign * hi) < sign * want)
            {
                if (hi >= maxHalfExtent)
                    return sign * std::numeric_limits<f64>::infinity();
                lo = hi;
                hi = std::min(2.0 * hi, maxHalfExtent);
            }
            for (u32 i = 0; i < 200 && hi - lo > 1.0e-9; ++i)
            {
                const f64 mid = 0.5 * (lo + hi);
                (sign * coordinate(sign * mid) < sign * want ? lo : hi) = mid;
            }
            return sign * 0.5 * (lo + hi);
        }
    } // namespace

    ElevationImportSettings ElevationImportSettings::FromLatLonBox(f64 southDeg, f64 westDeg, f64 northDeg, f64 eastDeg,
                                                                   u32 resolution)
    {
        ElevationImportSettings s;
        // A box may cross the antimeridian: east is then numerically below
        // west, and the box runs eastward through 180. Only a box narrower
        // than half the globe is read that way; a swapped pair (west 13,
        // east 12) keeps its negative extent, which ImportElevation refuses.
        if (eastDeg < westDeg && eastDeg + 360.0 - westDeg <= 180.0)
            eastDeg += 360.0;
        // A span past half the globe would fold on the tangent plane into a
        // small box around the opposite meridian, and a latitude past a pole
        // does not exist; refuse both (NaN extents are refused by
        // ImportElevation) rather than project them.
        const bool latitudesExist = std::isfinite(southDeg) && std::isfinite(northDeg) && std::abs(southDeg) <= 90.0 &&
                                    std::abs(northDeg) <= 90.0;
        if (!latitudesExist || !std::isfinite(westDeg) || !std::isfinite(eastDeg) || eastDeg - westDeg > 180.0)
        {
            s.CentreLatDeg = 0.5 * (southDeg + northDeg);
            s.CentreLonDeg = 0.5 * (westDeg + eastDeg);
            s.ExtentEastMetres = std::numeric_limits<f64>::quiet_NaN();
            s.ExtentNorthMetres = std::numeric_limits<f64>::quiet_NaN();
            s.Resolution = resolution;
            return s;
        }
        s.CentreLonDeg = 0.5 * (westDeg + eastDeg);
        if (s.CentreLonDeg > 180.0)
            s.CentreLonDeg -= 360.0;
        // The importer samples +-extent / 2 around the centre, so the centre
        // latitude is the one whose plane puts the north and south parallels
        // equally far (a hair off the mid-latitude: the plane's offset to a
        // parallel is not symmetric). Bisection on that balance, which falls
        // as the centre moves north.
        f64 lo = southDeg;
        f64 hi = northDeg;
        const auto balance = [&](f64 lat)
        {
            return PlaneOffsetReaching(lat, s.CentreLonDeg, false, northDeg) +
                   PlaneOffsetReaching(lat, s.CentreLonDeg, false, southDeg);
        };
        for (u32 i = 0; i < 200 && hi - lo > 1.0e-13; ++i)
        {
            const f64 mid = 0.5 * (lo + hi);
            (balance(mid) > 0.0 ? lo : hi) = mid;
        }
        s.CentreLatDeg = 0.5 * (lo + hi);
        s.ExtentEastMetres = PlaneOffsetReaching(s.CentreLatDeg, s.CentreLonDeg, true, eastDeg) -
                             PlaneOffsetReaching(s.CentreLatDeg, s.CentreLonDeg, true, westDeg);
        s.ExtentNorthMetres = PlaneOffsetReaching(s.CentreLatDeg, s.CentreLonDeg, false, northDeg) -
                              PlaneOffsetReaching(s.CentreLatDeg, s.CentreLonDeg, false, southDeg);
        s.Resolution = resolution;
        return s;
    }

    bool ImportElevation(const GeoRaster& dem, const ElevationImportSettings& requestedSettings, ImportedElevation& out,
                         FString& outError)
    {
        OLO_PROFILE_FUNCTION();
        // A copy first: the caller may pass out.Settings, which the reset clears.
        const ElevationImportSettings settings = requestedSettings;
        out = ImportedElevation{};

        if (dem.Width < 2 || dem.Height < 2 || static_cast<sizet>(dem.Samples.Num()) != static_cast<sizet>(dem.Width) * dem.Height)
            return FailImport(outError, "the DEM has no samples or the wrong number of them");
        if (!(dem.PixelLonDeg > 0.0) || !(dem.PixelLatDeg > 0.0))
            return FailImport(outError, "the DEM's pixel size is not positive");
        if (settings.Resolution < 2 || settings.Resolution > MaxResolution)
            return FailImport(outError, std::format("resolution {} is outside [2, {}]", settings.Resolution, MaxResolution));
        if (!std::isfinite(settings.CentreLatDeg) || !std::isfinite(settings.CentreLonDeg) ||
            std::abs(settings.CentreLatDeg) >= 89.0)
            return FailImport(outError, "the box centre is not a usable latitude / longitude");
        if (!std::isfinite(settings.ExtentEastMetres) || !std::isfinite(settings.ExtentNorthMetres) ||
            !(settings.ExtentEastMetres > 0.0) || !(settings.ExtentNorthMetres > 0.0) ||
            settings.ExtentEastMetres > 200000.0 || settings.ExtentNorthMetres > 200000.0)
            return FailImport(outError, "box extents must be positive and at most 200 km (the tangent plane's flat-world "
                                        "error grows with the square of the size)");

        const bool catmullRom = settings.Filter == ElevationResampleFilter::CatmullRom;
        const auto frame = MakeFrame(settings.CentreLatDeg, settings.CentreLonDeg);
        const glm::dvec3 up = glm::cross(frame.East, frame.North);
        const u32 n = settings.Resolution;
        const f64 rasterMidLon = dem.OriginLonDeg + 0.5 * static_cast<f64>(dem.Width - 1) * dem.PixelLonDeg;
        const f64 step = 1.0 / static_cast<f64>(n - 1);
        out.Resolution = n;
        out.Settings = settings;
        out.HeightsMetres.SetNumUninitialized(static_cast<TArray<f32>::SizeType>(static_cast<sizet>(n) * n));
        f32 lo = std::numeric_limits<f32>::max();
        f32 hi = std::numeric_limits<f32>::lowest();

        for (u32 j = 0; j < n; ++j)
        {
            const f64 northMetres = (0.5 - static_cast<f64>(j) * step) * settings.ExtentNorthMetres;
            for (u32 i = 0; i < n; ++i)
            {
                const f64 eastMetres = (static_cast<f64>(i) * step - 0.5) * settings.ExtentEastMetres;
                const glm::dvec2 latLon =
                    TangentPlaneToGeodetic(settings.CentreLatDeg, settings.CentreLonDeg, eastMetres, northMetres);
                f64 value = 0.0;
                glm::uvec2 post{ 0 };
                // The longitude in the raster's own continuous domain: across
                // the antimeridian, atan2 answers -179.99 for a raster that
                // runs 179.9 .. 180.1.
                const f64 lon = latLon.y - 360.0 * std::round((latLon.y - rasterMidLon) / 360.0);
                switch (SampleDem(dem, dem.ColumnOf(lon), dem.RowOf(latLon.x), catmullRom, value, post))
                {
                    case SampleResult::Ok:
                        break;
                    case SampleResult::OutsideRaster:
                        return FailImport(outError,
                                          std::format("the box leaves the DEM: terrain node ({}, {}) at {:.6f} N, {:.6f} E needs "
                                                      "DEM posts the raster ({}x{} from {:.6f} N, {:.6f} E) does not have",
                                                      i, j, latLon.x, lon, dem.Width, dem.Height, dem.OriginLatDeg,
                                                      dem.OriginLonDeg));
                    case SampleResult::NoData:
                        return FailImport(outError, std::format("DEM post (column {}, row {}) is no-data; terrain node ({}, {}) at "
                                                                "{:.6f} N, {:.6f} E reads it",
                                                                post.x, post.y, i, j, latLon.x, lon));
                }

                if (settings.ApplyCurvature)
                {
                    // Signed height of the ellipsoid above the shared plane.
                    const auto surface = GeodeticToEcef(Radians(latLon.x), Radians(latLon.y));
                    value += glm::dot(surface - frame.Origin, up);
                }

                // Catmull-Rom overshoots its posts; between -M, M, M, -M (M =
                // FLT_MAX) it reaches 1.125 M, which narrowing would make
                // undefined. Refused, naming the node.
                if (!(std::abs(value) <= static_cast<f64>(std::numeric_limits<f32>::max())))
                    return FailImport(outError, std::format("terrain node ({}, {}) at {:.6f} N, {:.6f} E resamples to {} m, "
                                                            "outside the float range",
                                                            i, j, latLon.x, lon, value));
                const f32 h = static_cast<f32>(value);
                out.HeightsMetres[static_cast<sizet>(j) * n + i] = h;
                lo = std::min(lo, h);
                hi = std::max(hi, h);
            }
        }
        out.MinMetres = lo;
        out.MaxMetres = hi;
        return true;
    }

    bool CropWindowForBox(const GeoRaster& dem, const ElevationImportSettings& settings, u32 marginPosts, PostWindow& out,
                          FString& outError)
    {
        OLO_PROFILE_FUNCTION();
        if (dem.Width == 0 || dem.Height == 0 || !(dem.PixelLonDeg > 0.0) || !(dem.PixelLatDeg > 0.0))
            return FailImport(outError, "the DEM has no posts");
        const f64 east = settings.ExtentEastMetres;
        const f64 north = settings.ExtentNorthMetres;
        // ImportElevation's own limits: the monotonicity argument below needs
        // the outline clear of the poles.
        if (!std::isfinite(east) || !std::isfinite(north) || !(east > 0.0) || !(north > 0.0) || east > 200000.0 ||
            north > 200000.0 || !std::isfinite(settings.CentreLatDeg) || !std::isfinite(settings.CentreLonDeg) ||
            std::abs(settings.CentreLatDeg) >= 89.0)
            return FailImport(outError, "the box needs a centre below 89 degrees of latitude and extents of at most 200 km");

        // ImportElevation samples inside the box outline on the tangent plane,
        // mapped exactly by TangentPlaneToGeodetic. Along a meridian edge (east
        // fixed) latitude and longitude are monotone in the north offset;
        // along a parallel edge longitude is monotone in the east offset, and
        // latitude is even in it and monotone in its magnitude (the ellipsoid
        // is symmetric about the central meridian). So every extreme row and
        // column lies at a corner or an edge midpoint: those eight points
        // bound the window exactly. Dense samples along each edge are added on
        // top; they can only widen it.
        const f64 halfE = 0.5 * east;
        const f64 halfN = 0.5 * north;
        TArray<glm::dvec2> outline;
        for (const f64 se : { -1.0, 1.0 })
        {
            for (const f64 sn : { -1.0, 1.0 })
                outline.Add({ se * halfE, sn * halfN });
        }
        outline.Add({ 0.0, halfN });
        outline.Add({ 0.0, -halfN });
        outline.Add({ halfE, 0.0 });
        outline.Add({ -halfE, 0.0 });
        const u32 steps = 2 * std::max(4u, static_cast<u32>(std::min(std::max(east, north) / 50.0, 1.0e5)));
        for (u32 k = 0; k <= steps; ++k)
        {
            const f64 t = static_cast<f64>(k) / steps - 0.5;
            outline.Add({ t * east, halfN });
            outline.Add({ t * east, -halfN });
            outline.Add({ halfE, t * north });
            outline.Add({ -halfE, t * north });
        }

        // Longitudes in the raster's continuous domain, as ImportElevation
        // takes them: across the antimeridian atan2 answers -179.99 for a
        // raster that runs 179.9 .. 180.1.
        const f64 rasterMidLon = dem.OriginLonDeg + 0.5 * static_cast<f64>(dem.Width - 1) * dem.PixelLonDeg;
        f64 minRow = std::numeric_limits<f64>::infinity();
        f64 maxRow = -minRow;
        f64 minCol = minRow;
        f64 maxCol = -minRow;
        for (const glm::dvec2& point : outline)
        {
            const glm::dvec2 latLon = TangentPlaneToGeodetic(settings.CentreLatDeg, settings.CentreLonDeg, point.x, point.y);
            const f64 lon = latLon.y - 360.0 * std::round((latLon.y - rasterMidLon) / 360.0);
            const f64 row = dem.RowOf(latLon.x);
            const f64 col = dem.ColumnOf(lon);
            if (!std::isfinite(row) || !std::isfinite(col))
                return FailImport(outError, "the box outline maps to no DEM post");
            minRow = std::min(minRow, row);
            maxRow = std::max(maxRow, row);
            minCol = std::min(minCol, col);
            maxCol = std::max(maxCol, col);
        }
        const f64 margin = static_cast<f64>(marginPosts);
        const f64 row0 = std::floor(minRow) - margin;
        const f64 row1 = std::ceil(maxRow) + margin;
        const f64 col0 = std::floor(minCol) - margin;
        const f64 col1 = std::ceil(maxCol) + margin;
        if (!std::isfinite(row0) || !std::isfinite(row1) || !std::isfinite(col0) || !std::isfinite(col1) || row0 < 0.0 ||
            col0 < 0.0 || row1 >= static_cast<f64>(dem.Height) || col1 >= static_cast<f64>(dem.Width))
            return FailImport(outError, std::format("the box with its {}-post margin needs rows {} .. {} and columns {} .. {}, "
                                                    "outside the {}x{} DEM",
                                                    marginPosts, row0, row1, col0, col1, dem.Width, dem.Height));
        out.Row = static_cast<u32>(row0);
        out.Column = static_cast<u32>(col0);
        out.Rows = static_cast<u32>(row1 - row0) + 1;
        out.Columns = static_cast<u32>(col1 - col0) + 1;
        return true;
    }

    bool CropRaster(const GeoRaster& dem, const PostWindow& window, GeoRaster& out, FString& outError)
    {
        OLO_PROFILE_FUNCTION();
        if (static_cast<sizet>(dem.Samples.Num()) != static_cast<sizet>(dem.Width) * dem.Height)
            return FailImport(outError, "the DEM has the wrong number of samples");
        if (window.Rows == 0 || window.Columns == 0 || u64{ window.Row } + window.Rows > dem.Height ||
            u64{ window.Column } + window.Columns > dem.Width)
            return FailImport(outError, std::format("crop window {} x {} at row {}, column {} leaves the {}x{} DEM", window.Rows,
                                                    window.Columns, window.Row, window.Column, dem.Width, dem.Height));
        GeoRaster crop;
        crop.Width = window.Columns;
        crop.Height = window.Rows;
        crop.OriginLonDeg = dem.OriginLonDeg + static_cast<f64>(window.Column) * dem.PixelLonDeg;
        crop.OriginLatDeg = dem.OriginLatDeg - static_cast<f64>(window.Row) * dem.PixelLatDeg;
        crop.PixelLonDeg = dem.PixelLonDeg;
        crop.PixelLatDeg = dem.PixelLatDeg;
        crop.NoData = dem.NoData;
        crop.Samples.SetNumUninitialized(static_cast<TArray<f32>::SizeType>(u64{ window.Rows } * window.Columns));
        for (u32 r = 0; r < window.Rows; ++r)
        {
            const f32* src = dem.Samples.GetData() + (u64{ window.Row } + r) * dem.Width + window.Column;
            std::copy_n(src, window.Columns, crop.Samples.GetData() + u64{ r } * window.Columns);
        }
        out = std::move(crop);
        return true;
    }

    bool MosaicEast(const GeoRaster& west, const GeoRaster& east, GeoRaster& out, FString& outError)
    {
        const auto valid = [](const GeoRaster& grid)
        {
            return grid.Width > 0 && grid.Height > 0 && u64{ grid.Width } * grid.Height == static_cast<u64>(grid.Samples.Num()) &&
                   std::isfinite(grid.OriginLonDeg) && std::isfinite(grid.OriginLatDeg) &&
                   std::isfinite(grid.PixelLonDeg) && std::isfinite(grid.PixelLatDeg) &&
                   grid.PixelLonDeg > 0.0 && grid.PixelLatDeg > 0.0;
        };
        if (!valid(west) || !valid(east) || west.Height != east.Height ||
            std::abs(west.ColumnOf(east.OriginLonDeg) - west.Width) > 1e-6 ||
            std::abs(west.RowOf(east.OriginLatDeg)) > 1e-6 ||
            std::abs(east.PixelLonDeg / west.PixelLonDeg - 1.0) * east.Width > 1e-6 ||
            std::abs(east.PixelLatDeg / west.PixelLatDeg - 1.0) * east.Height > 1e-6)
            return FailImport(outError, "mosaic requires adjacent, aligned west and east post grids");

        const u64 count = (u64{ west.Width } + east.Width) * west.Height;
        if (count > static_cast<u64>(std::numeric_limits<i32>::max()))
            return FailImport(outError, "mosaic exceeds the sample limit");
        GeoRaster joined;
        joined.Width = west.Width + east.Width;
        joined.Height = west.Height;
        joined.PixelLonDeg = west.PixelLonDeg;
        joined.PixelLatDeg = west.PixelLatDeg;
        joined.OriginLonDeg = west.OriginLonDeg;
        joined.OriginLatDeg = west.OriginLatDeg;
        // A numeric marker in one source can be valid data in the other.
        joined.NoData = std::numeric_limits<f32>::quiet_NaN();
        joined.Samples.SetNumUninitialized(static_cast<i32>(count));
        auto* dst = joined.Samples.GetData();
        for (u32 row = 0; row < joined.Height; ++row)
            for (const GeoRaster* source : { &west, &east })
                for (u32 col = 0; col < source->Width; ++col)
                {
                    const f32 sample = source->At(col, row);
                    *dst++ = IsNoData(*source, sample) ? *joined.NoData : sample;
                }
        out = std::move(joined);
        return true;
    }

    bool ExtractElevationTile(const ImportedElevation& field, u32 tilesWide, u32 x, u32 z, ImportedElevation& tile, FString& error)
    {
        const u32 n = field.Resolution;
        if (n < 2 || n > MaxResolution || u64{ n } * n != static_cast<u64>(field.HeightsMetres.Num()) ||
            x >= tilesWide || z >= tilesWide || (n - 1) % tilesWide != 0)
            return FailImport(error, "invalid tile coordinates or uneven elevation grid");

        const u32 stride = (n - 1) / tilesWide;
        ImportedElevation result;
        result.Settings = field.Settings;
        result.Resolution = stride + 1;
        result.HeightsMetres.Reserve(static_cast<i32>(result.Resolution * result.Resolution));
        for (u32 row = 0; row <= stride; ++row)
        {
            const u32 start = (z * stride + row) * n + x * stride;
            result.HeightsMetres.Append(field.HeightsMetres.GetData() + start, static_cast<i32>(stride + 1));
        }
        const auto [low, high] = std::minmax_element(result.HeightsMetres.begin(), result.HeightsMetres.end());
        result.MinMetres = *low;
        result.MaxMetres = *high;
        tile = std::move(result);
        return true;
    }

    bool NormaliseElevation(const ImportedElevation& elevation, f32 baseMetres, f32 heightScaleMetres,
                            TArray<f32>& outNormalised, FString& outError)
    {
        if (!std::isfinite(baseMetres) || !std::isfinite(heightScaleMetres) || !(heightScaleMetres > 0.0f))
            return FailImport(outError, "base and height scale must be finite and the scale positive");
        // The range of the samples being converted, not the stored MinMetres /
        // MaxMetres, which an edited field may have left stale. In f64, the
        // precision the samples are normalised in: an f32 sum of base and
        // scale can round up past a height that then normalises > 1.
        const f64 base = baseMetres;
        const f64 scale = heightScaleMetres;
        f32 lo = std::numeric_limits<f32>::infinity();
        f32 hi = -lo;
        for (const f32 h : elevation.HeightsMetres)
        {
            if (!std::isfinite(h))
                return FailImport(outError, "a height is not finite");
            lo = std::min(lo, h);
            hi = std::max(hi, h);
        }
        if (!elevation.HeightsMetres.IsEmpty() && (static_cast<f64>(lo) - base < 0.0 || (static_cast<f64>(hi) - base) / scale > 1.0))
            return FailImport(outError, std::format("heights span [{:.2f}, {:.2f}] m but the terrain's range is [{:.2f}, {:.2f}] m", lo,
                                                    hi, baseMetres, baseMetres + heightScaleMetres));
        // Into a separate array, published at the end: the caller may pass
        // elevation.HeightsMetres itself as the destination.
        TArray<f32> normalised;
        normalised.SetNumUninitialized(elevation.HeightsMetres.Num());
        const f64 inv = 1.0 / static_cast<f64>(heightScaleMetres);
        for (TArray<f32>::SizeType k = 0; k < elevation.HeightsMetres.Num(); ++k)
        {
            normalised[k] = static_cast<f32>((static_cast<f64>(elevation.HeightsMetres[k]) - baseMetres) * inv);
        }
        outNormalised = std::move(normalised);
        return true;
    }

    bool WriteHeightmapPng16(const std::filesystem::path& path, u32 resolution, const TArray<f32>& normalised,
                             FString& outError)
    {
        OLO_PROFILE_FUNCTION();
        // The importer's own resolution ceiling keeps every buffer below (2^31 - 1).
        if (resolution > MaxResolution)
            return FailImport(outError, std::format("resolution {} is above {}", resolution, MaxResolution));
        if (resolution < 2 || static_cast<sizet>(normalised.Num()) != static_cast<sizet>(resolution) * resolution)
            return FailImport(outError, "height field has no samples or the wrong number of them");

        // Scanlines, each led by its filter byte: Up (2) for every row after
        // the first. A terrain is smooth, so the row differences deflate well.
        const sizet rowBytes = static_cast<sizet>(resolution) * 2;
        TArray<u8> raw;
        raw.SetNumUninitialized(static_cast<TArray<u8>::SizeType>(static_cast<sizet>(resolution) * (rowBytes + 1)));
        TArray<u8> previous;
        TArray<u8> current;
        previous.SetNumZeroed(static_cast<TArray<u8>::SizeType>(rowBytes));
        current.SetNumZeroed(static_cast<TArray<u8>::SizeType>(rowBytes));
        for (u32 y = 0; y < resolution; ++y)
        {
            for (u32 x = 0; x < resolution; ++x)
            {
                const f32 h = normalised[static_cast<sizet>(y) * resolution + x];
                if (!std::isfinite(h) || h < 0.0f || h > 1.0f)
                    return FailImport(outError, std::format("height ({}, {}) = {} is outside [0, 1]", x, y, h));
                const auto q = static_cast<u16>(std::lround(static_cast<f64>(h) * 65535.0));
                current[2 * x] = static_cast<u8>(q >> 8);
                current[2 * x + 1] = static_cast<u8>(q & 0xFF);
            }
            u8* line = raw.GetData() + static_cast<sizet>(y) * (rowBytes + 1);
            line[0] = y == 0 ? 0 : 2;
            for (sizet b = 0; b < rowBytes; ++b)
                line[1 + b] = y == 0 ? current[b] : static_cast<u8>(current[b] - previous[b]);
            std::swap(previous, current);
        }

        uLongf packedSize = compressBound(static_cast<uLong>(raw.Num()));
        TArray<u8> packed;
        packed.SetNumUninitialized(static_cast<TArray<u8>::SizeType>(packedSize));
        if (compress2(packed.GetData(), &packedSize, raw.GetData(), static_cast<uLong>(raw.Num()), Z_BEST_COMPRESSION) != Z_OK)
            return FailImport(outError, "zlib could not compress the height field");

        TArray<u8> png = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
        TArray<u8> ihdr;
        PutU32BigEndian(ihdr, resolution);
        PutU32BigEndian(ihdr, resolution);
        ihdr.Append({ 16, 0, 0, 0, 0 }); // 16-bit, grey, deflate, adaptive filtering, no interlace
        PutPngChunk(png, "IHDR", ihdr.GetData(), static_cast<sizet>(ihdr.Num()));
        PutPngChunk(png, "IDAT", packed.GetData(), packedSize);
        PutPngChunk(png, "IEND", nullptr, 0);

        // Atomically: a failed export leaves the previous height map in place.
        std::string writeError;
        if (!FileSystem::WriteFileAtomically(path, std::span<const u8>(png.GetData(), static_cast<sizet>(png.Num())), {},
                                             &writeError))
            return FailImport(outError, std::format("cannot write '{}': {}", path.string(), writeError));
        return true;
    }
} // namespace OloEngine
