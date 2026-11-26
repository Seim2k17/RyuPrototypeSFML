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

void
PerspectiveTileGenerator::geometry(const Params& params,
                                    int& outStripWidth,
                                    int& outWedgeSpread)
{
    const int w = std::max(4, params.tileWidthPx);
    const int h = std::max(4, params.tileHeightPx);
    outStripWidth = std::clamp(
        static_cast<int>(std::lround(params.depthPx)), 0, w - 2);
    const float rad = std::clamp(params.angleDeg, 5.f, 85.f)
        * 3.14159265358979f / 180.f;
    // the shadow wedge diagonal spans the full cell height with the
    // extrusion slope: cot(angle) horizontally per cell height
    const float spread = static_cast<float>(h) / std::tan(rad);
    outWedgeSpread = std::clamp(static_cast<int>(std::lround(spread)),
                                1, 4 * w);
}

void
PerspectiveTileGenerator::renderTile(sf::Image& tile, const Params& params,
                                     int variant)
{
    const int w = std::max(4, params.tileWidthPx);
    const int h = std::max(4, params.tileHeightPx);
    int strip = 0;
    int spread = 0;
    geometry(params, strip, spread);

    // mirrored (direction left) = the horizontally flipped tiles
    const bool mirror = variant == TopStartL || variant == TopEndL
        || variant == FrontStartL;

    // cap tiles: which outer edge carries the dark side strip
    // (start cap of the run) and in which direction the shadow wedge
    // diagonal runs. The wedge leans the SAME way at the start and
    // the end of a run: a direction-R run starts AND ends with the
    // diagonal falling to the right.
    const bool isTop = variant == TopStartR || variant == TopEndR
        || variant == TopFull || variant == TopStartL
        || variant == TopEndL;
    const bool isCap = variant != TopFull && variant != FrontFull;
    const bool isEnd = variant == TopEndR || variant == TopEndL;
    const sf::Color faceColor = isTop ? params.topColor
                                      : params.frontColor;

    // whole cell is the face; caps carve their shadow + strip into it
    fillRect(tile, 0, 0, w - 1, h - 1, faceColor);
    if (not isCap) { return; }

    // shadow wedge = triangle between the vertical strip edge and the
    // perspective diagonal; the diagonal leans the run's own way at
    // the START and the END (starts right -> ends right)
    const auto mirrorX = [&](float x)
    { return static_cast<float>(w) - x; };
    std::vector<sf::Vector2f> wedge;
    int stripX0 = 0;
    if (not mirror and not isEnd)
    {
        // R start: strip left, diagonal descends to the right
        wedge = { { static_cast<float>(strip), 0.f },
                  { static_cast<float>(strip),
                    static_cast<float>(h) },
                  { static_cast<float>(strip + spread),
                    static_cast<float>(h) } };
    }
    else if (not mirror and isEnd)
    {
        // R end: strip right, diagonal STILL descends to the right
        wedge = { { static_cast<float>(
                        std::max(0, w - strip - spread)), 0.f },
                  { static_cast<float>(w - strip), 0.f },
                  { static_cast<float>(w - strip),
                    static_cast<float>(h) } };
        stripX0 = w - strip;
    }
    else if (mirror and not isEnd)
    {
        // L start: strip right, diagonal descends to the left
        wedge = { { mirrorX(static_cast<float>(strip)), 0.f },
                  { mirrorX(static_cast<float>(strip)),
                    static_cast<float>(h) },
                  { mirrorX(static_cast<float>(strip + spread)),
                    static_cast<float>(h) } };
        stripX0 = w - strip;
    }
    else
    {
        // L end: strip left, diagonal STILL descends to the left
        wedge = { { mirrorX(static_cast<float>(
                        std::max(0, w - strip - spread))), 0.f },
                  { static_cast<float>(strip), 0.f },
                  { static_cast<float>(strip),
                    static_cast<float>(h) } };
    }
    fillPoly(tile, wedge, params.shadowColor);
    fillRect(tile, stripX0, 0, stripX0 + strip - 1, h - 1,
             params.sideColor);
}

sf::Image
PerspectiveTileGenerator::renderTileset(const Params& params)
{
    const int w = std::max(4, params.tileWidthPx);
    const int h = std::max(4, params.tileHeightPx);
    sf::Image tileset{ sf::Vector2u{
                           static_cast<unsigned>(w * VariantCount),
                           static_cast<unsigned>(h) },
                       sf::Color::Transparent };
    sf::Image tile{ sf::Vector2u{ static_cast<unsigned>(w),
                                   static_cast<unsigned>(h) },
                    sf::Color::Transparent };
    for (int col = 0; col < VariantCount; ++col)
    {
        tile = sf::Image{ sf::Vector2u{ static_cast<unsigned>(w),
                                        static_cast<unsigned>(h) },
                          sf::Color::Transparent };
        renderTile(tile, params, col);
        tileset.copy(tile, sf::Vector2u{ static_cast<unsigned>(col * w),
                                         0 });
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

    // sidecar: uniform grid in the tile size, full-cell collision (all
    // kit tiles are structural faces; the top band carries no physics
    // when painted above a level's geometry via its layer)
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
    fmt::print("PerspectiveTiles: generated plate kit '{}' (8 tiles of "
               "{}x{}, depth {} px at {} deg).\n",
               params.tilesetId, params.tileWidthPx, params.tileHeightPx,
               params.depthPx, params.angleDeg);
    return true;
}

} // namespace RyuSuite
