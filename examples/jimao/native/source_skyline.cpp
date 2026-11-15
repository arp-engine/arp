#include "source_backdrop_geometry.h"
#include "source_materials.h"
#include "source_random.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <span>

namespace arp::jimao::native {
BackdropMesh SourceBackdropGeometry::skylineContainers() const
{
    using V = RecipeVector3;
    BackdropMesh out;
    SourceLinearRandom random(90417);
    constexpr std::uint32_t hex[] = {8200729,
        8200729,
        6957596,
        2047846,
        2047846,
        2307146,
        2906692,
        2906692,
        11751962,
        9062946,
        5922920,
        5922920,
        4146764,
        2055523,
        10121752,
        8093308,
        6962468,
        6962468};
    const auto base = SourceMaterialFactory::linearColor(12172214);
    std::array<V, std::size(hex)> palette;
    for (std::size_t i = 0; i < palette.size(); ++i) {
        const auto c = SourceMaterialFactory::linearColor(hex[i]);
        palette[i] = {c[0] / base[0], c[1] / base[1], c[2] / base[2]};
    }
    const auto emit =
        [&](const std::array<V, 4>& p, V n, V c, double attenuation, bool groundDark = false) {
            std::array<V, 4> colors, normals{n, n, n, n};
            std::array<ProfilePoint, 4> uv;
            for (unsigned i = 0; i < 4; ++i) {
                colors[i] = skylineTint(p[i], c, attenuation);
                if (groundDark && i < 2)
                    colors[i] = colors[i] * .62;
                uv[i] = std::abs(n.x) > .5 ? ProfilePoint{p[i].z, p[i].y}
                    : std::abs(n.y) > .5   ? ProfilePoint{p[i].x, p[i].z}
                                           : ProfilePoint{p[i].x, p[i].y};
            }
            appendQuad(out, p, normals, uv, colors);
        };
    const auto box = [&](double x,
                         double y,
                         double z,
                         double X,
                         double Y,
                         double Z,
                         V color,
                         std::string_view faces,
                         double attenuation) {
        for (char face : faces) {
            std::array<V, 4> p;
            V n;
            if (face == 'E') {
                p = {V{X, y, Z}, V{X, y, z}, V{X, Y, z}, V{X, Y, Z}};
                n = {.866, -.5, 0};
            } else if (face == 'W') {
                p = {V{x, y, z}, V{x, y, Z}, V{x, Y, Z}, V{x, Y, z}};
                n = {-1, 0, 0};
            } else if (face == 'S') {
                p = {V{x, y, Z}, V{X, y, Z}, V{X, Y, Z}, V{x, Y, Z}};
                n = {0, 0, 1};
            } else if (face == 'N') {
                p = {V{X, y, z}, V{x, y, z}, V{x, Y, z}, V{X, Y, z}};
                n = {0, 0, -1};
            } else {
                p = {V{x, Y, Z}, V{X, Y, Z}, V{X, Y, z}, V{x, Y, z}};
                n = {0, 1, 0};
            }
            emit(p,
                n,
                color,
                attenuation
                    * (face == 'T'        ? .8
                            : face == 'E' ? .92
                                          : 1),
                y < .1 && face != 'T');
        }
    };

    struct Row {
        double z;
        unsigned block;
        bool first;
    };

    const auto yard = [&](std::span<const double> columns,
                          double begin,
                          double end,
                          int faceZ,
                          bool ribs,
                          unsigned doorRows,
                          bool west) {
        const int direction = end > begin ? 1 : -1;
        core::pmr::Vector<Row> rows{&core::defaultCpuMemoryResource()};
        for (double z = begin, index = 1; direction > 0 ? z < end : z > end;
            z += direction * 2.62, ++index) {
            const auto number = unsigned(index);
            if (number % 8 >= 1 && number % 8 <= 5)
                rows.push_back({z, number / 8, number == 1});
        }
        core::pmr::Vector<unsigned> heights{&core::defaultCpuMemoryResource()};
        heights.reserve(rows.size() * columns.size());
        for (const auto& row : rows)
            for (double x : columns) {
                int h = int(std::floor(.2 + noise(x * .04 + 3, .5, row.z * .05 + 7) * 5.4
                    + (random.next() - .5) * 2.4 + .5));
                if (!row.first && random.next() < .07)
                    h = 0;
                heights.push_back(unsigned(std::max(row.first ? 2 : 0, std::min(5, h))));
            }
        const auto height = [&](int r, int c) {
            return r >= 0 && std::size_t(r) < rows.size() && c >= 0
                    && std::size_t(c) < columns.size()
                ? heights[std::size_t(r) * columns.size() + std::size_t(c)]
                : 0;
        };
        const auto adjacent = [&](int a, int b) {
            return a >= 0 && b >= 0 && std::size_t(a) < columns.size()
                && std::size_t(b) < columns.size() && std::abs(columns[a] - columns[b]) < 12.8;
        };
        for (std::size_t row = 0; row < rows.size(); ++row)
            for (std::size_t column = 0; column < columns.size(); ++column) {
                const auto& r = rows[row];
                const double centerX = columns[column], centerZ = r.z,
                             attenuation = skylineAttenuation(centerX, centerZ);
                const bool near = std::max(std::abs(centerX + 5) - 40, std::abs(centerZ) - 30) < 55;
                const auto total = height(int(row), int(column));
                for (unsigned layer = 0; layer < total; ++layer) {
                    const auto tint =
                        palette[std::size_t(std::floor(random.next() * palette.size()))];
                    const double gain = .6 + random.next() * .4;
                    const auto color = tint * gain;
                    const double jitter = (random.next() - .5) * .22, y = layer * 2.6,
                                 x = centerX - 6.095 + jitter, X = centerX + 6.095 + jitter,
                                 z = centerZ - 1.22, Z = centerZ + 1.22;
                    std::array<char, 5> flags{};
                    std::size_t count = 0;
                    if (layer == total - 1)
                        flags[count++] = 'T';
                    for (int side : {-1, 1}) {
                        if (faceZ && side != faceZ)
                            continue;
                        const int neighbor = int(row) + side * direction;
                        if (!(neighbor >= 0 && std::size_t(neighbor) < rows.size()
                                && rows[neighbor].block == r.block
                                && std::abs(rows[neighbor].z - centerZ) < 2.7)
                            || height(neighbor, int(column)) <= layer)
                            flags[count++] = side > 0 ? 'S' : 'N';
                    }
                    const bool east = !(adjacent(int(column) - 1, int(column))
                                   && height(int(row), int(column) - 1) > layer),
                               exposedWest = !west
                        && !(adjacent(int(column) + 1, int(column))
                            && height(int(row), int(column) + 1) > layer);
                    if (east)
                        flags[count++] = 'E';
                    if (exposedWest)
                        flags[count++] = 'W';
                    const std::string_view faces(flags.data(), count);
                    box(x, y, z, X, y + 2.59, Z, color, faces, attenuation);
                    std::array<int, 2> visible{};
                    unsigned visibleCount = 0;
                    if (r.first)
                        visible[visibleCount++] = faceZ ? faceZ : -direction;
                    else if (column == 0 && west && std::abs(centerZ) < 42) {
                        for (int s : {-1, 1})
                            if (faces.find(s > 0 ? 'S' : 'N') != std::string_view::npos)
                                visible[visibleCount++] = s;
                    }
                    if (ribs && near)
                        for (unsigned s = 0; s < visibleCount; ++s) {
                            const int side = visible[s];
                            const double face = side > 0 ? Z : z, outer = face + side * .04,
                                         low = y + .15, high = y + 2.45;
                            const auto dark = color * .7;
                            for (double a = x + .24; a < X - .3; a += .575) {
                                emit({V{a, low, face},
                                         V{a + .07, low, outer},
                                         V{a + .07, high, outer},
                                         V{a, high, face}},
                                    {-.5, 0, side * .87},
                                    dark,
                                    attenuation);
                                emit({V{a + .07, low, outer},
                                         V{a + .2, low, outer},
                                         V{a + .2, high, outer},
                                         V{a + .07, high, outer}},
                                    {0, 0, double(side)},
                                    color,
                                    attenuation);
                                emit({V{a + .2, low, outer},
                                         V{a + .27, low, face},
                                         V{a + .27, high, face},
                                         V{a + .2, high, outer}},
                                    {.42, -.52, side * .74},
                                    dark,
                                    attenuation);
                            }
                            for (auto span : {ProfilePoint{y, low}, ProfilePoint{high, y + 2.59}}) {
                                const double b = face + side * .05;
                                emit({V{x, span[0], b},
                                         V{X, span[0], b},
                                         V{X, span[1], b},
                                         V{x, span[1], b}},
                                    {0, 0, double(side)},
                                    color * .45,
                                    attenuation);
                                emit({V{x, span[1], face},
                                         V{X, span[1], face},
                                         V{X, span[1], b},
                                         V{x, span[1], b}},
                                    {0, span[0] == y ? 1. : -1., 0},
                                    color * .45,
                                    attenuation);
                            }
                        }
                    if (east && column == 0 && row < doorRows) {
                        const double face = X + .03, outer = X + .055, low = y + .02,
                                     high = y + 2.57;
                        const auto dark = color * .55;
                        const V steel{.34, .35, .36}, gap{.05, .05, .055};
                        const auto strip =
                            [&](double plane, double a, double b, double bottom, double top, V c) {
                                emit({V{plane, bottom, b},
                                         V{plane, bottom, a},
                                         V{plane, top, a},
                                         V{plane, top, b}},
                                    {.866, -.5, 0},
                                    c,
                                    attenuation,
                                    y < .1 && bottom < .3);
                            };
                        strip(face, z, z + .13, low, high, dark);
                        strip(face, Z - .13, Z, low, high, dark);
                        strip(face, z + .13, Z - .13, y, y + .15, dark);
                        strip(face, z + .13, Z - .13, y + 2.44, y + 2.59, dark);
                        strip(face, centerZ - .018, centerZ + .018, y + .15, y + 2.44, gap);
                        for (double a : {-.8, -.32, .32, .8}) {
                            strip(outer,
                                centerZ + a - .024,
                                centerZ + a + .024,
                                y + .1,
                                y + 2.5,
                                steel);
                            if (row < 8)
                                for (double h : {.32, 2.2})
                                    strip(outer + .01,
                                        centerZ + a - .07,
                                        centerZ + a + .07,
                                        y + h,
                                        y + h + .09,
                                        steel);
                        }
                        if (row < 8)
                            for (double a : {-.56, .56})
                                strip(outer + .01,
                                    centerZ + a - .1,
                                    centerZ + a + .1,
                                    y + 1.02,
                                    y + 1.1,
                                    steel);
                    }
                }
            }
    };
    constexpr double west[] = {-48.6, -61.2, -73.8, -90.5, -103.1, -115.7, -132, -144.6},
                     middle[] = {6.3, -6.3, -18.9, -31.5};
    yard(west, -4.9, -112, 0, true, 15, true);
    yard(west, 14.9, 112, 0, true, 15, true);
    yard(middle, -36.4, -110, 1, true, 12, false);
    yard(middle, 33.9, 110, -1, true, 12, false);
    SourceGeometryFactory::refreshBounds(out.mesh);
    return out;
}
} // namespace arp::jimao::native
