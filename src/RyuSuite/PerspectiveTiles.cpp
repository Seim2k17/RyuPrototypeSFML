#include <RyuSuite/PerspectiveTiles.h>

#include <Ryu/Core/TextureRegistry.h>

#include <fmt/core.h>
#include <nlohmann/json.hpp>

#include <SFML/System/Vector2.hpp>

#include <cstdint>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <vector>

namespace
{

/// fills the convex quad \p quad (tile-local pixel coordinates) with the
/// solid colour \p color; scanline fill, clipped to the tile image
void
fillQuad(sf::Image& image, const std::vector<sf::Vector2f>& quad,
         const sf::Color color)
{
    if (quad.size() < 3) { return; }
    auto pointY = [](const sf::Vector2f& p) { return p.y; };
    const auto [minYIt, maxYIt] = std::minmax_element(
        quad.begin(), quad.end(), [&](const auto& a, const auto& b)
        { return pointY(a) < pointY(b); });
    const int y0 = std::max(0, static_cast<int>(std::floor(minYIt->y)));
    const int y1 = std::min(static_cast<int>(image.getSize().y) - 1,
                            static_cast<int>(std::ceil(maxYIt->y)));
    const unsigned width = image.getSize().x;
    for (int y = y0; y <= y1; ++y)
    {
        // intersect the quad with the scanline; a convex quad hit by a
        // horizontal line yields exactly two edge intersections
        float xMin = static_cast<float>(width);
        float xMax = 0.f;
        int hits = 0;
        for (std::size_t i = 0; i < quad.size(); ++i)
        {
            const sf::Vector2f& a = quad.at(i);
            const sf::Vector2f& b = quad.at((i + 1) % quad.size());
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

} // anonymous namespace

namespace RyuSuite
{

void
PerspectiveTileGenerator::depthOffsets(const Params& params,
                                       int& outOffsetX, int& outOffsetY)
{
    const int tile = std::max(4, params.tileSizePx);
    const float rad = params.angleDeg * 3.14159265358979f / 180.f;
    const int ox = static_cast<int>(std::lround(
        params.depthPx * std::cos(rad)));
    const int oy = static_cast<int>(std::lround(
        params.depthPx * std::sin(rad)));
    // keep at least half of the tile as the bright front face
    outOffsetX = std::clamp(ox, 0, tile / 2);
    outOffsetY = std::clamp(oy, 0, tile / 2);
}

void
PerspectiveTileGenerator::renderTile(sf::Image& tile, const Params& params,
                                     int variant, int offsetX, int offsetY,
                                     bool mirror)
{
    const int t = std::max(4, params.tileSizePx);
    // front face sits bottom(-left/-right), extrusion goes up
    const int frontX0 = mirror ? offsetX : 0;
    const int frontX1 = mirror ? t : t - offsetX;
    const int frontY0 = offsetY;
    const int frontY1 = t;
    const auto front = [&]()
    {
        fillRect(tile, frontX0, frontY0, frontX1 - 1, frontY1 - 1,
                 params.frontColor);
    };

    // horizontal mirror: the mirrored extrusion direction is -offsetX
    const int dir = mirror ? -offsetX : offsetX;
    const auto topQuad = std::vector<sf::Vector2f>{
        { static_cast<float>(frontX0), static_cast<float>(frontY0) },
        { static_cast<float>(frontX1), static_cast<float>(frontY0) },
        { static_cast<float>(frontX1 + dir), 0.f },
        { static_cast<float>(frontX0 + dir), 0.f },
    };
    const auto sideQuad = std::vector<sf::Vector2f>{
        { static_cast<float>(frontX1), static_cast<float>(frontY0) },
        { static_cast<float>(frontX1 + dir), 0.f },
        { static_cast<float>(frontX1 + dir),
          static_cast<float>(t - offsetY) },
        { static_cast<float>(frontX1), static_cast<float>(t) },
    };

    switch (variant)
    {
    case FullCube:
        fillQuad(tile, topQuad, params.topColor);
        fillQuad(tile, sideQuad, params.sideColor);
        front();
        break;
    case FrontTop:
        fillQuad(tile, topQuad, params.topColor);
        front();
        break;
    case FrontSide:
        fillQuad(tile, sideQuad, params.sideColor);
        front();
        break;
    case FrontOnly:
    default:
        front();
        break;
    }
}

sf::Image
PerspectiveTileGenerator::renderTileset(const Params& params)
{
    int offsetX = 0;
    int offsetY = 0;
    depthOffsets(params, offsetX, offsetY);
    const int t = std::max(4, params.tileSizePx);
    sf::Image tileset{ sf::Vector2u{ static_cast<unsigned>(t
                                             * VariantCount),
                                         static_cast<unsigned>(t * 2) },
                       sf::Color::Transparent };
    sf::Image tile{ sf::Vector2u{ static_cast<unsigned>(t),
                                 static_cast<unsigned>(t) },
                    sf::Color::Transparent };
    for (int row = 0; row < 2; ++row)
    {
        for (int col = 0; col < VariantCount; ++col)
        {
            // a fresh transparent tile per variant
            tile = sf::Image{ sf::Vector2u{ static_cast<unsigned>(t),
                                            static_cast<unsigned>(t) },
                              sf::Color::Transparent };
            renderTile(tile, params, col, offsetX, offsetY, row == 1);
            tileset.copy(tile, sf::Vector2u{
                                   static_cast<unsigned>(col * t),
                                   static_cast<unsigned>(row * t) });
        }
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
        fmt::print("PerspectiveTiles: could not write {}.\\n",
                   png.string());
        return false;
    }

    // sidecar: uniform square grid, full-cell collision (the painted
    // object keeps its physics box; use the tile collision editor for
    // partial hulls / slope-free blockouts)
    const nlohmann::json json = {
        { "tileSize", nlohmann::json::array({ params.tileSizePx,
                                              params.tileSizePx }) },
        { "margin", 0 },
        { "spacing", 0 },
        { "tiles", nlohmann::json::object() },
    };
    {
        std::ofstream out(sidecar);
        if (not out.is_open())
        {
            fmt::print("PerspectiveTiles: could not write {}.\\n",
                       sidecar.string());
            return false;
        }
        out << json.dump(2) << "\\n";
    }

    if (not registry.refreshTileset(params.tilesetId))
    {
        return false;
    }
    fmt::print("PerspectiveTiles: generated tileset '{}' ({}x{} tiles of "
               "{}x{}, depth {}px at {} deg).\\n",
               params.tilesetId, static_cast<int>(VariantCount), 2,
               params.tileSizePx,
               params.tileSizePx, params.depthPx, params.angleDeg);
    return true;
}

} // namespace RyuSuite
