#include <RyuSuite/PerspectiveTiles.h>

#include <Ryu/Core/TextureRegistry.h>

#include <fmt/core.h>
#include <nlohmann/json.hpp>

#include <SFML/System/Vector2.hpp>

#include <algorithm>
#include <cmath>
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
    g.height = std::max(4, params.tileHeightPx);
    g.thickness = std::clamp(
        static_cast<int>(std::lround(params.thicknessPx)), 1, g.height - 2);
    g.topEdge = g.height - g.thickness;
    const float rad = std::clamp(params.angleDeg, 5.f, 85.f)
        * 3.14159265358979f / 180.f;
    g.shear = std::clamp(
        static_cast<int>(std::lround(
            static_cast<float>(g.height) / std::tan(rad))),
        0, g.width - 2);
    return g;
}

void
PerspectiveTileGenerator::renderTile(sf::Image& tile, const Params& params,
                                     int variant)
{
    const Geometry g = computeGeometry(params);
    const int w = g.width;
    const int h = g.height;
    const int tf = g.topEdge;
    const int sh = g.shear;
    const auto fx = [&](float x) { return static_cast<float>(x); };

    // the mirrored (perspective LEFT) tiles are the horizontal flips
    const bool mirror = variant == LeftEndL || variant == RightEndL;

    switch (variant)
    {
    case Top:
        // Tile 2: the fully filled light top part of the plate
        fillRect(tile, 0, 0, w - 1, tf - 1, params.topColor);
        break;
    case Front:
        // Tile 3: the visible front part (defines the thickness)
        fillRect(tile, 0, tf, w - 1, h - 1, params.frontColor);
        break;
    case Plate:
        // grid extra: top + front in one cell (interior)
        fillRect(tile, 0, 0, w - 1, tf - 1, params.topColor);
        fillRect(tile, 0, tf, w - 1, h - 1, params.frontColor);
        break;
    case LeftEndR:
        // Tile 1, perspective RIGHT: the front's end piece protrudes
        // at the left => front colour below, transparent notch above
        // the divide ((0,0) -> (shear, topEdge))
        fillRect(tile, 0, tf, w - 1, h - 1, params.frontColor);
        fillPoly(tile,
                 { { 0.f, 0.f },
                   { fx(w), 0.f },
                   { fx(w), fx(tf) },
                   { fx(sh), fx(tf) } },
                 params.topColor);
        break;
    case RightEndR:
        // Tile 4, perspective RIGHT: the top overhangs => its shadow
        // falls on the front part: shadow triangle between
        // (w, topEdge) -> (w - shear, h) and the right cell edge
        fillRect(tile, 0, 0, w - 1, tf - 1, params.topColor);
        fillRect(tile, 0, tf, w - 1, h - 1, params.frontColor);
        fillPoly(tile,
                 { { fx(w), fx(tf) },
                   { fx(w), fx(h) },
                   { fx(w - sh), fx(h) } },
                 params.shadowColor);
        break;
    case LeftEndL:
        // Tile 1, perspective LEFT: mirror of RightEndR (shadow on
        // the front part at the left)
        fillRect(tile, 0, 0, w - 1, tf - 1, params.topColor);
        fillRect(tile, 0, tf, w - 1, h - 1, params.frontColor);
        fillPoly(tile,
                 { { 0.f, fx(tf) },
                   { 0.f, fx(h) },
                   { fx(sh), fx(h) } },
                 params.shadowColor);
        break;
    case RightEndL:
        // Tile 4, perspective LEFT: mirror of LeftEndR (protruding
        // front end piece at the right + transparent notch)
        fillRect(tile, 0, tf, w - 1, h - 1, params.frontColor);
        fillPoly(tile,
                 { { fx(w), 0.f },
                   { 0.f, 0.f },
                   { 0.f, fx(tf) },
                   { fx(w - sh), fx(tf) } },
                 params.topColor);
        break;
    default:
        break;
    }
    (void)mirror;
}

sf::Image
PerspectiveTileGenerator::renderTileset(const Params& params)
{
    const Geometry g = computeGeometry(params);
    sf::Image tileset{ sf::Vector2u{
                           static_cast<unsigned>(g.width * VariantCount),
                           static_cast<unsigned>(g.height) },
                       sf::Color::Transparent };
    sf::Image tile{ sf::Vector2u{ static_cast<unsigned>(g.width),
                                   static_cast<unsigned>(g.height) },
                    sf::Color::Transparent };
    for (int col = 0; col < VariantCount; ++col)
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

    // sidecar: uniform grid in the tile size, full-cell collision
    // (refine per-tile with the tile collision editor when needed)
    const nlohmann::json json = {
        { "tileSize", nlohmann::json::array({ params.tileWidthPx,
                                              params.tileHeightPx }) },
        { "margin", 0 },
        { "spacing", 0 },
        { "tiles", nlohmann::json::object() },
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
    fmt::print("PerspectiveTiles: generated plate kit '{}' (7 tiles of "
               "{}x{}, thickness {} px, angle {} deg).\n",
               params.tilesetId, params.tileWidthPx, params.tileHeightPx,
               params.thicknessPx, params.angleDeg);
    return true;
}

} // namespace RyuSuite
