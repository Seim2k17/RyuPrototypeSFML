#include <RyuSuite/PerspectiveTiles.h>

#include <Ryu/Core/TextureRegistry.h>

#include <fmt/core.h>
#include <nlohmann/json.hpp>

#include <SFML/System/Vector2.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

namespace
{

/// axis-aligned solid rect fill
void
fillRect(sf::Image& image, int x0, int y0, int x1, int y1,
         const sf::Color color)
{
    x0 = std::max(0, x0);
    y0 = std::max(0, y0);
    x1 = std::min(static_cast<int>(image.getSize().x) - 1, x1);
    y1 = std::min(static_cast<int>(image.getSize().y) - 1, y1);
    for (int y = y0; y <= y1; ++y)
    {
        for (int x = x0; x <= x1; ++x)
        {
            image.setPixel({ static_cast<unsigned>(x),
                             static_cast<unsigned>(y) }, color);
        }
    }
}

/// convex polygon fill (scanline, clipped to the tile image)
void
fillPoly(sf::Image& image, const std::vector<sf::Vector2f>& poly,
         const sf::Color color)
{
    if (poly.size() < 3) { return; }
    auto pointY = [](const sf::Vector2f& p) { return p.y; };
    const auto [minYIt, maxYIt] = std::minmax_element(
        poly.begin(), poly.end(), [&](const auto& a, const auto& b)
        { return pointY(a) < pointY(b); });
    const int y0 = std::max(0, static_cast<int>(std::floor(minYIt->y)));
    const int y1 = std::min(static_cast<int>(image.getSize().y) - 1,
                            static_cast<int>(std::ceil(maxYIt->y)));
    const unsigned width = image.getSize().x;
    for (int y = y0; y <= y1; ++y)
    {
        float xMin = static_cast<float>(width);
        float xMax = 0.f;
        int hits = 0;
        for (std::size_t i = 0; i < poly.size(); ++i)
        {
            const sf::Vector2f& a = poly.at(i);
            const sf::Vector2f& b = poly.at((i + 1) % poly.size());
            const bool crosses = (a.y <= y and b.y > y)
                or (b.y <= y and a.y > y);
            if (not crosses) { continue; }
            const float t = (y - a.y) / (b.y - a.y);
            const float x = a.x + t * (b.x - a.x);
            xMin = std::min(xMin, x);
            xMax = std::max(xMax, x);
            ++hits;
        }
        if (hits < 2) { continue; }
        const int xa = std::max(0, static_cast<int>(std::ceil(xMin - 0.5f)));
        const int xb = std::min(static_cast<int>(width) - 1,
                                static_cast<int>(std::floor(xMax + 0.5f)));
        for (int x = xa; x <= xb; ++x)
        {
            image.setPixel({ static_cast<unsigned>(x),
                             static_cast<unsigned>(y) }, color);
        }
    }
}

} // anonymous namespace

namespace RyuSuite
{

PerspectiveTileGenerator::Geometry
PerspectiveTileGenerator::computeGeometry(const Params& params)
{
    Geometry g;
    g.width = std::max(4, params.tileWidthPx);
    g.height = std::max(2, params.tileHeightPx);
    // angle 5..175 deg: < 90 shears left, exactly 90 is a flat
    // facade (shear 0), > 90 shears RIGHT (negative shear = the
    // tile content is mirrored, slope of 180-angle)
    const float rad = std::clamp(params.angleDeg, 5.f, 175.f)
        * 3.14159265358979f / 180.f;
    const float tan = std::tan(rad);
    if (std::abs(tan) < 1e-3f)
    {
        g.shear = 0; // 90 deg: no shear, plain block facade
    }
    else
    {
        g.shear = std::clamp(
            static_cast<int>(std::lround(
                static_cast<float>(g.height) / tan)),
            -(g.width - 2), g.width - 2);
    }
    const int sAbs = std::abs(g.shear);
    g.seamWidth = sAbs == 0
        ? 0
        : std::clamp((sAbs + 4) / 8, 1, g.width / 4);
    // plate depth -> top band rows (rounded); the band's silhouette
    // needs k*shear inside the cell: k <= (w-1)/shear
    const int maxRows = sAbs == 0
        ? 64 // flat facade: depth is only limited by sense
        : std::max(1, (g.width - 1) / sAbs);
    g.topRows = std::clamp(
        (std::max(2, params.depthPx) + g.height / 2) / g.height,
        1, maxRows);
    g.depth = g.topRows * g.height;
    return g;
}

// ---- kit column indices (see PerspectiveTiles.h) ------------------------

int
PerspectiveTileGenerator::kitColumnCount(const Params& params)
{
    return 6 * computeGeometry(params).topRows + 3;
}

int
PerspectiveTileGenerator::topStartIndex(const Params& params,
                                        int rowFromBottom)
{
    return 3 * rowFromBottom;
}

int
PerspectiveTileGenerator::topFullIndex(const Params& params,
                                       int rowFromBottom)
{
    return 3 * rowFromBottom + 1;
}

int
PerspectiveTileGenerator::topEndIndex(const Params& params,
                                      int rowFromBottom)
{
    return 3 * rowFromBottom + 2;
}

int
PerspectiveTileGenerator::frontStartIndex(const Params& params)
{
    return 3 * computeGeometry(params).topRows;
}

int
PerspectiveTileGenerator::frontFullIndex(const Params& params)
{
    return 3 * computeGeometry(params).topRows + 1;
}

int
PerspectiveTileGenerator::topStartMIndex(const Params& params,
                                         int rowFromBottom)
{
    return 3 * computeGeometry(params).topRows + 2 + 3 * rowFromBottom;
}

int
PerspectiveTileGenerator::topFullMIndex(const Params& params,
                                        int rowFromBottom)
{
    return topStartMIndex(params, rowFromBottom) + 1;
}

int
PerspectiveTileGenerator::topEndMIndex(const Params& params,
                                        int rowFromBottom)
{
    return topStartMIndex(params, rowFromBottom) + 2;
}

int
PerspectiveTileGenerator::frontStartMIndex(const Params& params)
{
    return 6 * computeGeometry(params).topRows + 2;
}

void
PerspectiveTileGenerator::renderTile(sf::Image& tile, const Params& params,
                                     int variant)
{
    const Geometry g = computeGeometry(params);
    const int w = g.width;
    const int h = g.height;
    const int s = std::abs(g.shear);
    const int sw = g.seamWidth;
    const int k = g.topRows;
    const auto fx = [&](float x) { return static_cast<float>(x); };
    // angle > 90 deg: negative shear = the whole kit content is
    // mirrored (shear direction flips); exactly 90 deg: flat facade
    const bool flip = g.shear < 0;
    const bool flat = s == 0;

    // kit layout: cols 0..3k-1 = top tiles of band row r (from the
    // band bottom, r = variant/3), 3k/3k+1 = FrontStart/FrontFull,
    // 3k+2..6k+1 = mirrored top tiles, 6k+2 = FrontStartM
    const int colBase = 3 * k;
    bool mirror = false;
    int base = variant;
    if (variant == frontStartMIndex(params))
    {
        base = colBase; // FrontStart, mirrored below
        mirror = true;
    }
    else if (variant >= colBase + 2)
    {
        mirror = true;
        base = variant - (colBase + 2);
    }
    mirror = (mirror != flip);

    // maps a point to the (possibly mirrored) tile; the box's
    // perspective diagonals rise at the angle with slope s/h
    const auto diag = [&](float x, float y)
    {
        return sf::Vector2f{ mirror ? fx(w - x) : x, y };
    };

    if (base >= colBase)
    {
        // front band tiles
        if (base == colBase and not flat)
        {
            // near end of the front band: dark side face right of
            // the end diagonal, transparent left of it
            fillPoly(tile, { diag(fx(w - s), 0.f), diag(fx(w), 0.f),
                             diag(fx(w), fx(h)) }, params.sideColor);
        }
        else
        {
            fillRect(tile, 0, 0, w - 1, h - 1, params.frontColor);
        }
        return;
    }

    if (flat)
    {
        // 90 deg: plain facade, every top tile is a full fill
        fillRect(tile, 0, 0, w - 1, h - 1, params.topColor);
        return;
    }

    // top band tiles: band row r counted from the band bottom; the
    // end/seam diagonals of row r run from (d,0) down to (d+s,h),
    // the plate silhouette is the vertical at sil = w - k*s
    const int r = base / 3;
    const int kind = base % 3;
    const int d = w - (r + 1) * s; // diagonal x at the row's top edge
    // dark seam strip along the diagonal, seamWidth to its right
    const std::vector<sf::Vector2f> seam = {
        diag(fx(d), 0.f), diag(fx(d + sw), 0.f),
        diag(fx(d + s + sw), fx(h)), diag(fx(d + s), fx(h))
    };
    switch (kind)
    {
    case 0:
        // near end: the side face is a diagonal STRIP of width s per
        // band row (sliding right by s each row - the shear affects
        // every cell), capped by the apex triangle at the rearmost
        // row (vertical silhouette at w-k*s). The strip is bounded
        // right by the end diagonal, left by the box's bottom-left
        // edge; light top right of the diagonal.
        {
            const int a0 = std::min(k, r + 2) * s;
            const int b0 = std::min(k, r + 1) * s;
            const int a1 = std::min(k, r + 1) * s;
            const int b1 = r * s;
            fillPoly(tile, { diag(fx(w - a0), 0.f), diag(fx(w - b0), 0.f),
                             diag(fx(w - b1), fx(h)),
                             diag(fx(w - a1), fx(h)) },
                     params.sideColor);
        }
        fillPoly(tile, { diag(fx(d), 0.f), diag(fx(w), 0.f),
                         diag(fx(w), fx(h)), diag(fx(d + s), fx(h)) },
                 params.topColor);
        break;
    case 1:
        // light top cell with the dark seam of the next boundary
        fillRect(tile, 0, 0, w - 1, h - 1, params.topColor);
        fillPoly(tile, seam, params.sideColor);
        break;
    case 2:
        // far end: light left of the end diagonal, dark sliver,
        // transparent beyond
        fillPoly(tile, { diag(0.f, 0.f), diag(fx(d), 0.f),
                         diag(fx(d + s), fx(h)), diag(0.f, fx(h)) },
                 params.topColor);
        fillPoly(tile, seam, params.sideColor);
        break;
    default:
        break;
    }
}

sf::Image
PerspectiveTileGenerator::renderTileset(const Params& params)
{
    const Geometry g = computeGeometry(params);
    const int count = kitColumnCount(params);
    sf::Image tileset{ sf::Vector2u{
                           static_cast<unsigned>(g.width * count),
                           static_cast<unsigned>(g.height) },
                       sf::Color::Transparent };
    sf::Image tile{ sf::Vector2u{ static_cast<unsigned>(g.width),
                                   static_cast<unsigned>(g.height) },
                    sf::Color::Transparent };
    for (int col = 0; col < count; ++col)
    {
        tile = sf::Image{ sf::Vector2u{ static_cast<unsigned>(g.width),
                                        static_cast<unsigned>(g.height) },
                          sf::Color::Transparent };
        renderTile(tile, params, col);
        tileset.copy(tile, sf::Vector2u{
                               static_cast<unsigned>(col * g.width), 0 });
    }
    return tileset;
}

bool
PerspectiveTileGenerator::generate(const Params& params,
                                   SceneTextureRegistry& registry)
{
    const std::filesystem::path dir = "assets/scenes/tilesets";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const std::filesystem::path png
        = dir / (params.tilesetId + ".png");
    const std::filesystem::path sidecar
        = dir / (params.tilesetId + ".json");

    const sf::Image tileset = renderTileset(params);
    if (not tileset.saveToFile(png))
    {
        fmt::print("PerspectiveTiles: could not write {}.\n",
                   png.string());
        return false;
    }

    // sidecar: uniform grid in the tile size; collision defaults
    // (thin walkable strip on the top band, decorative front band)
    // can be refined per tile with the tile collision editor
    const Geometry g = computeGeometry(params);
    const int kitCols = kitColumnCount(params);
    nlohmann::json tiles = nlohmann::json::object();
    if (params.thinWalkCollision)
    {
        // solid strip at the very top of every top-band tile: the
        // character walks on the plate's top edge, everything below
        // (top band depth + front band) is intangible decoration
        const int stripH = std::max(1, (g.height + 3) / 4);
        for (int col = 0; col < kitCols; ++col)
        {
            const bool frontTile = col == 3 * g.topRows
                or col == 3 * g.topRows + 1 or col == kitCols - 1;
            tiles[fmt::format("{},0", col)] = frontTile
                ? nlohmann::json{ { "collision", "none" } }
                : nlohmann::json{ { "collision", "rect" },
                                  { "rect", nlohmann::json::array(
                                      { 0, 0, g.width, stripH }) } };
        }
    }
    const nlohmann::json json = {
        { "tileSize", nlohmann::json::array({ params.tileWidthPx,
                                              params.tileHeightPx }) },
        { "margin", 0 },
        { "spacing", 0 },
        { "tiles", tiles },
    };
    {
        std::ofstream out(sidecar);
        if (not out.is_open())
        {
            fmt::print("PerspectiveTiles: could not write {}.\n",
                       sidecar.string());
            return false;
        }
        out << json.dump(2) << "\n";
    }

    if (not registry.refreshTileset(params.tilesetId))
    {
        return false;
    }
    fmt::print("PerspectiveTiles: generated plate kit '{}' ({} tiles of "
               "{}x{}, depth {} px = {} rows, angle {} deg).\n",
               params.tilesetId, kitColumnCount(params),
               params.tileWidthPx, params.tileHeightPx, g.depth, g.topRows,
               params.angleDeg);
    return true;
}

std::string
PerspectiveTileGenerator::bakedTilesetId(const Params& params)
{
    // FNV-1a over every rendering-relevant parameter: the id (and
    // with it the png file) changes exactly when the look changes
    std::uint32_t hash = 2166136261u;
    const auto mix = [&hash](const std::uint32_t v)
    {
        hash ^= v;
        hash *= 16777619u;
    };
    const auto mixf = [&mix](const float f)
    {
        std::uint32_t bits = 0;
        std::memcpy(&bits, &f, sizeof(bits));
        mix(bits);
    };
    mix(static_cast<std::uint32_t>(params.tileWidthPx));
    mix(static_cast<std::uint32_t>(params.tileHeightPx));
    mix(static_cast<std::uint32_t>(params.depthPx));
    mixf(params.angleDeg);
    mix(params.topColor.toInteger());
    mix(params.frontColor.toInteger());
    mix(params.sideColor.toInteger());
    mix(params.thinWalkCollision ? 1u : 0u);
    return fmt::format("{}_{:08x}", params.tilesetId, hash);
}

} // namespace RyuSuite
