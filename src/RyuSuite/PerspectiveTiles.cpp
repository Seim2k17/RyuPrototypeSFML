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
    const float rad = std::clamp(params.angleDeg, 5.f, 85.f)
        * 3.14159265358979f / 180.f;
    g.shear = std::clamp(
        static_cast<int>(std::lround(
            static_cast<float>(g.height) / std::tan(rad))),
        1, g.width - 2);
    return g;
}

void
PerspectiveTileGenerator::renderTile(sf::Image& tile, const Params& params,
                                     int variant)
{
    const Geometry g = computeGeometry(params);
    const int w = g.width;
    const int h = g.height;
    const int s = g.shear;
    const auto fx = [&](float x) { return static_cast<float>(x); };

    // variants 6/7/8 are the horizontal flips of 0/2/4
    const bool mirror = variant == TopLeftEndShadowM
        or variant == TopEndM or variant == FrontEndM;
    const int base = mirror ? variant - 6 : variant;

    // perspective diagonal across the cell, rising bottom-left ->
    // top-right from (0,h) to (s,0); flipped for the mirrored variants
    const auto diag = [&](float x, float y)
    {
        return sf::Vector2f{ mirror ? fx(w - 1 - x) : x, y };
    };

    // end triangle: the part left of the diagonal
    // {(0,0),(s,0),(0,h)} (mirrored automatically)
    const std::vector<sf::Vector2f> endTriangle = {
        diag(0.f, 0.f), diag(fx(s), 0.f), diag(0.f, fx(h))
    };
    // the rest of the cell right of the diagonal
    const std::vector<sf::Vector2f> rest = {
        diag(fx(s), 0.f), diag(fx(w), 0.f), diag(fx(w), fx(h)),
        diag(0.f, fx(h))
    };

    switch (base)
    {
    case TopLeftEndShadow:
        // top band start cell: shadow triangle left of the divide,
        // light top right of it
        fillPoly(tile, endTriangle, params.shadowColor);
        fillPoly(tile, rest, params.topColor);
        break;
    case TopFull:
        fillRect(tile, 0, 0, w - 1, h - 1, params.topColor);
        break;
    case TopEnd:
        // top band end cell: the top recedes first - light triangle
        // left of the end diagonal, transparent beyond
        fillPoly(tile, endTriangle, params.topColor);
        break;
    case FrontFull:
        fillRect(tile, 0, 0, w - 1, h - 1, params.frontColor);
        break;
    case FrontEnd:
        // front band end cell: front triangle left of the end
        // diagonal (the front sticks out past the top's end)
        fillPoly(tile, endTriangle, params.frontColor);
        break;
    case TopLeftEndFront:
        // top band start cell, flipped lighting: the triangle left
        // of the divide shows the front's end piece (front colour)
        fillPoly(tile, endTriangle, params.frontColor);
        fillPoly(tile, rest, params.topColor);
        break;
    default:
        break;
    }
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
    fmt::print("PerspectiveTiles: generated plate kit '{}' (9 tiles of "
               "{}x{}, angle {} deg).\n",
               params.tilesetId, params.tileWidthPx, params.tileHeightPx,
               params.angleDeg);
    return true;
}

} // namespace RyuSuite
