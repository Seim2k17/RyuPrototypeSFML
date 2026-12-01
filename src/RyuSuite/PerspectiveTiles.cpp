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
    g.height = std::max(2, params.tileHeightPx);
    const float rad = std::clamp(params.angleDeg, 5.f, 85.f)
        * 3.14159265358979f / 180.f;
    g.shear = std::clamp(
        static_cast<int>(std::lround(
            static_cast<float>(g.height) / std::tan(rad))),
        1, g.width - 2);
    g.seamWidth = std::clamp((g.shear + 4) / 8, 1, g.width / 4);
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
    const int sw = g.seamWidth;
    const auto fx = [&](float x) { return static_cast<float>(x); };

    // variants 5-8 are the horizontal flips of 0-3
    const bool mirror = variant >= TopStartM;
    const int base = mirror ? variant - TopStartM : variant;

    // maps a point to the (possibly mirrored) tile; the box's
    // perspective end diagonal rises at the angle: it runs from
    // (w-s,0) down to (w,h) (slope s/h = tan(angle))
    const auto diag = [&](float x, float y)
    {
        return sf::Vector2f{ mirror ? fx(w - x) : x, y };
    };
    const int d = w - s; // x of the diagonal at the top edge

    // dark seam strip along the cell-boundary diagonal
    // (w-s,0)->(w,h), seamWidth to its right
    const std::vector<sf::Vector2f> seam = {
        diag(fx(d), 0.f), diag(fx(d + sw), 0.f),
        diag(fx(w + sw), fx(h)), diag(fx(w), fx(h))
    };

    switch (base)
    {
    case TopStart:
        // near end of the top band: dark side face left of the
        // end diagonal (bounded by the vertical silhouette at w-s),
        // light top right of it, transparent left of the silhouette
        fillPoly(tile, { diag(fx(d), 0.f), diag(fx(d), fx(h)),
                         diag(fx(w), fx(h)) }, params.sideColor);
        fillPoly(tile, { diag(fx(d), 0.f), diag(fx(w), 0.f),
                         diag(fx(w), fx(h)) }, params.topColor);
        break;
    case TopFull:
        // light top cell with the dark seam of the next boundary
        fillRect(tile, 0, 0, w - 1, h - 1, params.topColor);
        fillPoly(tile, seam, params.sideColor);
        break;
    case TopEnd:
        // far end of the top band: light left of the end diagonal,
        // dark sliver, transparent beyond
        fillPoly(tile, { diag(0.f, 0.f), diag(fx(d), 0.f),
                         diag(fx(w), fx(h)), diag(0.f, fx(h)) },
                 params.topColor);
        fillPoly(tile, seam, params.sideColor);
        break;
    case FrontStart:
        // near end of the front band: dark side face right of the
        // end diagonal, transparent left of it
        fillPoly(tile, { diag(fx(d), 0.f), diag(fx(w), 0.f),
                         diag(fx(w), fx(h)) }, params.sideColor);
        break;
    case FrontFull:
        fillRect(tile, 0, 0, w - 1, h - 1, params.frontColor);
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
