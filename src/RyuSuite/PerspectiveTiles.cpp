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
PerspectiveTileGenerator::geometry(const Params& params, int& outOffsetX,
                                    int& outOffsetY, int& outFrontHeight)
{
    const int w = std::max(4, params.tileWidthPx);
    const int h = std::max(4, params.tileHeightPx);
    const float rad = params.angleDeg * 3.14159265358979f / 180.f;
    outOffsetX = std::clamp(
        static_cast<int>(std::lround(params.depthPx * std::cos(rad))),
        0, w / 2);
    outOffsetY = std::clamp(
        static_cast<int>(std::lround(params.depthPx * std::sin(rad))),
        0, h / 2);
    outFrontHeight = std::clamp(
        static_cast<int>(std::lround(params.frontHeightPx)), 1, h);
}

void
PerspectiveTileGenerator::renderTile(sf::Image& tile, const Params& params,
                                     int variant, int offsetX, int offsetY,
                                     int frontHeight, bool mirror)
{
    const int w = std::max(4, params.tileWidthPx);
    const int h = std::max(4, params.tileHeightPx);
    // horizontal mirroring: the mirrored depth direction is -offsetX
    const int dir = mirror ? -offsetX : offsetX;
    // x where the side shade stripe attaches: right edge (row 0),
    // left edge (mirrored row 1)
    const int sideX0 = mirror ? 0 : w - offsetX;
    const int sideX1 = mirror ? offsetX : w;

    // the bright block front: full cell width, \p frontHeight px tall,
    // anchored at the cell bottom
    const int frontY0 = h - frontHeight;
    const auto front = [&]()
    {
        fillRect(tile, 0, frontY0, w - 1, h - 1, params.frontColor);
    };
    // the top face: parallelogram sitting on the front's top edge
    // (\p baseY), extruded up by \p dir x \p offsetY; clipped to the
    // cell, so a run of these tiles reads as the stepped staggered
    // perspective band of the reference tiles
    const auto top = [&](int baseY)
    {
        baseY = std::clamp(baseY, 0, h);
        const int backY = std::max(0, baseY - offsetY);
        // front edge = full cell width at baseY, back edge = the same
        // width shifted by (dir, -offsetY); the canvas clips the parts
        // that reach beyond the cell
        fillQuad(tile,
                 { { 0.f, static_cast<float>(baseY) },
                   { static_cast<float>(w), static_cast<float>(baseY) },
                   { static_cast<float>(w + dir),
                     static_cast<float>(backY) },
                   { static_cast<float>(dir),
                     static_cast<float>(backY) } },
                 params.topColor);
    };
    // side face: solid shade stripe over the whole visible block + its
    // depth rise (front height + top rise, plus the mirrored delta at
    // the stripe's outer edge)
    const auto side = [&](int baseY)
    {
        baseY = std::clamp(baseY, 0, h);
        const int rise = std::max(0, baseY - offsetY);
        const int x0 = std::clamp(sideX0, 0, w);
        const int x1 = std::clamp(sideX1, 0, w);
        if (x1 <= x0) { return; }
        if (rise < h)
        {
            fillRect(tile, x0, rise, x1 - 1, h - 1, params.sideColor);
        }
        // the stripe's top edge follows the extrusion direction
        fillQuad(tile,
                 { { static_cast<float>(x0), static_cast<float>(rise) },
                   { static_cast<float>(x1), static_cast<float>(rise) },
                   { static_cast<float>(x1 + dir),
                     static_cast<float>(std::max(0, rise - offsetY)) },
                   { static_cast<float>(x0 + dir),
                     static_cast<float>(std::max(0, rise - offsetY)) } },
                 params.sideColor);
    };

    // end cap: a solid block front with the side face drawn as one
    // parallelogram leaning \p sweep way, so a run started diagonal
    // can END in the same (EndSame) or the opposite (EndCross)
    // direction
    const auto endCap = [&](int sweep)
    {
        front();
        const int topY = std::max(0, frontY0 - offsetY);
        const int x0 = std::clamp(sideX0, 0, w);
        const int x1 = std::clamp(sideX1, 0, w);
        fillQuad(tile,
                 { { static_cast<float>(x0), static_cast<float>(h) },
                   { static_cast<float>(x1), static_cast<float>(h) },
                   { static_cast<float>(x1 + sweep),
                     static_cast<float>(topY) },
                   { static_cast<float>(x0 + sweep),
                     static_cast<float>(topY) } },
                 params.sideColor);
    };

    switch (variant)
    {
    case Solid:
        // plain 2D blockout fill: connects side by side like any tile
        fillRect(tile, 0, 0, w - 1, h - 1, params.frontColor);
        break;
    case Slab:
        front();
        break;
    case SlabTop:
        front();
        top(frontY0);
        break;
    case Cube:
        front();
        side(frontY0);
        top(frontY0);
        break;
    case TopOnly:
        // cosmetic depth overlay: painted onto/above the faces of a
        // run; its band sits at the bottom of its own cell
        top(h);
        break;
    case SideOnly:
        // cosmetic side overlay: full-height shade stripe at the
        // extrusion side of the cell
        side(0);
        break;
    case SolidSide:
        // bright fill with a dark edge stripe (wall-run ends)
        fillRect(tile, 0, 0, w - 1, h - 1, params.frontColor);
        side(0);
        break;
    case EndSame:
        endCap(dir);
        break;
    case EndCross:
        endCap(-dir);
        break;
    case FilledEnd:
        // complete side silhouette: dark extrusion area with the top
        // band drawn on top, bright block front below
        fillRect(tile, 0, 0, w - 1, frontY0 - 1, params.sideColor);
        front();
        top(frontY0);
        break;
    case EndClose:
    {
        // painted into the cell AFTER the filled end: dark region
        // under the closing diagonal, leaning the row's perspective
        // direction (bottom-left corner for row 0, mirrored for row 1)
        const int reach
            = offsetY > 0
                  ? static_cast<int>(std::lround(static_cast<float>(h)
                                                  * std::abs(dir)
                                                  / offsetY))
                  : w;
        const int edge = std::clamp(reach, 1, 2 * w);
        const int cornerX = mirror ? w : 0;
        const int farX = mirror ? w - edge : edge;
        fillQuad(tile,
                 { { static_cast<float>(cornerX),
                     static_cast<float>(h) },
                   { static_cast<float>(cornerX), 0.f },
                   { static_cast<float>(farX), 0.f } },
                 params.sideColor);
        break;
    }
    default:
        break;
    }
}

sf::Image
PerspectiveTileGenerator::renderTileset(const Params& params)
{
    int offsetX = 0;
    int offsetY = 0;
    int frontHeight = 0;
    geometry(params, offsetX, offsetY, frontHeight);
    const int w = std::max(4, params.tileWidthPx);
    const int h = std::max(4, params.tileHeightPx);
    sf::Image tileset{ sf::Vector2u{
                           static_cast<unsigned>(w * VariantCount),
                           static_cast<unsigned>(h * 2) },
                       sf::Color::Transparent };
    sf::Image tile{ sf::Vector2u{ static_cast<unsigned>(w),
                                   static_cast<unsigned>(h) },
                    sf::Color::Transparent };
    for (int row = 0; row < 2; ++row)
    {
        for (int col = 0; col < VariantCount; ++col)
        {
            // a fresh transparent tile per variant
            tile = sf::Image{ sf::Vector2u{ static_cast<unsigned>(w),
                                            static_cast<unsigned>(h) },
                              sf::Color::Transparent };
            renderTile(tile, params, col, offsetX, offsetY, frontHeight,
                       row == 1);
            tileset.copy(tile, sf::Vector2u{
                                   static_cast<unsigned>(col * w),
                                   static_cast<unsigned>(row * h) });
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
        fmt::print("PerspectiveTiles: could not write {}.\n",
                   png.string());
        return false;
    }

    // sidecar: uniform grid in the tile size, full-cell collision for
    // the block faces; the pure cosmetic overlays (TopOnly/SideOnly)
    // carry no collision so they can be painted over running geometry
    nlohmann::json tiles = nlohmann::json::object();
    for (int row = 0; row < 2; ++row)
    {
        tiles[fmt::format("{},{}", static_cast<int>(TopOnly), row)]
            = { "collision", "none" };
        tiles[fmt::format("{},{}", static_cast<int>(SideOnly), row)]
            = { "collision", "none" };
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
    fmt::print("PerspectiveTiles: generated tileset '{}' (2 rows x {} "
               "tiles of {}x{}, block height {} px, depth {} px at {} "
               "deg).\n",
               params.tilesetId, static_cast<int>(VariantCount),
               params.tileWidthPx, params.tileHeightPx,
               params.frontHeightPx, params.depthPx, params.angleDeg);
    return true;
}

} // namespace RyuSuite
