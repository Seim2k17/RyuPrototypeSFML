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
    g.rows = params.wallTiles ? 2 : 1;
    return g;
}

// ---- kit column indices (see PerspectiveTiles.h) ------------------------

int
PerspectiveTileGenerator::kitColumnCount(const Params& params)
{
    return 6 * computeGeometry(params).topRows + 5;
}

int
PerspectiveTileGenerator::kitRowCount(const Params& params)
{
    return computeGeometry(params).rows;
}

int
PerspectiveTileGenerator::wallRowIndex(const Params& params)
{
    return computeGeometry(params).rows > 1 ? 1 : -1;
}

int
PerspectiveTileGenerator::topSideIndex(const Params& params,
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
PerspectiveTileGenerator::frontSideBottomIndex(const Params& params)
{
    return 3 * computeGeometry(params).topRows;
}

int
PerspectiveTileGenerator::frontSideFullIndex(const Params& params)
{
    return 3 * computeGeometry(params).topRows + 1;
}

int
PerspectiveTileGenerator::frontFullIndex(const Params& params)
{
    return 3 * computeGeometry(params).topRows + 2;
}

int
PerspectiveTileGenerator::topSideMIndex(const Params& params,
                                       int rowFromBottom)
{
    return 3 * computeGeometry(params).topRows + 3 + 3 * rowFromBottom;
}

int
PerspectiveTileGenerator::topFullMIndex(const Params& params,
                                        int rowFromBottom)
{
    return topSideMIndex(params, rowFromBottom) + 1;
}

int
PerspectiveTileGenerator::topEndMIndex(const Params& params,
                                       int rowFromBottom)
{
    return topSideMIndex(params, rowFromBottom) + 2;
}

int
PerspectiveTileGenerator::frontSideBottomMIndex(const Params& params)
{
    return 6 * computeGeometry(params).topRows + 3;
}

int
PerspectiveTileGenerator::frontSideFullMIndex(const Params& params)
{
    return 6 * computeGeometry(params).topRows + 4;
}

// ---- wall surface tiles (kit row 1) --------------------------------------

int
PerspectiveTileGenerator::wallFrontFullIndex(const Params& params)
{
    return 3 * computeGeometry(params).topRows + 2;
}

bool
PerspectiveTileGenerator::isWallFaceColumn(const Params& params, int variant)
{
    return variant == wallFrontFullIndex(params);
}

// ---- piece assembly: which kit tile every structure cell uses ----------

PerspectiveTileGenerator::KitCell
PerspectiveTileGenerator::assemblyCell(const Params& params,
                                      const Assembly& assembly, int col,
                                      int row)
{
    const Geometry g = computeGeometry(params);
    const int k = g.topRows;
    const int frontTop = assembly.topRow + k;
    const int frontBottom = assembly.frontBottom(k);
    if (row < assembly.topRow or row > frontBottom) { return {}; }
    // the piece's near end is the one its side face is cut off on, its
    // far end the one the receding diagonal eats into; a one cell wide
    // piece is both at once (band: the tapered far-end tile, front: the
    // plain cell-filling front)
    const int startCol = assembly.rightLean ? assembly.colTo
                                           : assembly.colFrom;
    const int endCol = assembly.rightLean ? assembly.colFrom
                                         : assembly.colTo;
    const bool single = assembly.colFrom == assembly.colTo;
    const bool farEnd = single or col == endCol;
    const bool mirrored = assembly.mirroredColumns;

    // the piece's visible side face lives in the cell OUTSIDE its near
    // end (the perspective gives it room there and nowhere else): the
    // band rows carry the dark side strip of that band row, the front
    // rows the front face's side, its bottom row the cut triangle
    const int sideCol = assembly.rightLean ? assembly.colTo + 1
                                           : assembly.colFrom - 1;
    if (assembly.sideFace and col == sideCol)
    {
        // the side cell is the same for plates, pillars and walls: the
        // band row gets the wedge (dark left part + the top surface
        // overhang to its right), the bottom front row the dark
        // triangle (its far side filled) and the rows between the
        // vertical strip
        if (row < frontTop)
        {
            const int r = (frontTop - 1) - row;
            return { mirrored ? topSideMIndex(params, r)
                              : topSideIndex(params, r), 0 };
        }
        if (row == frontBottom)
        {
            return { mirrored ? frontSideBottomMIndex(params)
                              : frontSideBottomIndex(params), 0 };
        }
        return { mirrored ? frontSideFullMIndex(params)
                          : frontSideFullIndex(params), 0 };
    }

    if (col < assembly.colFrom or col > assembly.colTo) { return {}; }

    if (row < frontTop)
    {
        // top band row counted from the band bottom
        const int r = (frontTop - 1) - row;
        if (farEnd)
        {
            return { mirrored ? topEndMIndex(params, r)
                              : topEndIndex(params, r), 0 };
        }
        return { mirrored ? topFullMIndex(params, r)
                          : topFullIndex(params, r), 0 };
    }

    // front face: a wall from the wall surface row, a plate or a pillar
    // shaft from the plate front of row 0
    if (assembly.wallFace)
    {
        // a wall is built like a pillar: its own cells are the plain
        // wall face, the visible side face sits in the cell outside the
        // near end (band row -> side-top strip, front rows -> side-full
        // strip, both the same width)
        return { wallFrontFullIndex(params), wallRowIndex(params) };
    }
    return { frontFullIndex(params), 0 };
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

    // kit layout: cols 0..3k-1 = band row r tiles (from the band
    // bottom, r = variant/3), 3k/3k+1/3k+2 = side-bottom/side-full/
    // front-full, 3k+3..6k+2 = mirrored band row tiles, 6k+3/6k+4 =
    // FrontSideBottomM/FrontSideFullM
    const int colBase = 3 * k;
    const int mirrorBase = colBase + 3;
    bool mirror = false;
    int base = variant;
    if (variant >= mirrorBase)
    {
        mirror = true;
        base = variant - mirrorBase;
        // the mirrored front side tiles follow the mirrored band rows
        if (base >= 3 * k) { base = colBase + (base - 3 * k); }
    }
    mirror = (mirror != flip);

    // maps a point to the (possibly mirrored) tile; the box's
    // perspective diagonals rise at the angle with slope s/h. The
    // mirror is about the tile's CENTRE PIXEL (w-1-x, since x is a pixel
    // index), so a mirrored tile is the exact mirror image of its base -
    // mirroring about w instead leaves the mirrored tiles one pixel off
    const auto diag = [&](float x, float y)
    {
        return sf::Vector2f{ mirror ? fx(w - 1) - x : x, y };
    };

    if (base == colBase or base == colBase + 1)
    {
        // SIDE face of the piece's front rows: sits in the cell left of
        // the piece (the box's visible side needs its own cell because
        // of the perspective). The bottom row is cut by the box's
        // bottom edge (a triangle), the rows above are the vertical
        // strip the side face projects to
        if (flat) { return; }
        if (base == colBase)
        {
            fillPoly(tile, { diag(fx(w - s), 0.f), diag(fx(w), 0.f),
                             diag(fx(w), fx(h)) }, params.sideColor);
        }
        else if (mirror)
        {
            fillRect(tile, 0, 0, s - 1, h - 1, params.sideColor);
        }
        else { fillRect(tile, w - s, 0, w - 1, h - 1, params.sideColor); }
        return;
    }

    if (base >= colBase)
    {
        // front face of a plate or a pillar shaft: a plain rectangle
        // filling the whole cell, so front faces of plates, pillars
        // and (in kit row 1) walls abut seamlessly on the grid
        fillRect(tile, 0, 0, w - 1, h - 1, params.frontColor);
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
    // so the receding top surface of the cell is cut at the FAR end
    // (the background shows through above the diagonal)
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
        // SIDE face cell of band row r: only the strip next to the piece
        // is filled, and that strip is split by the perspective diagonal
        // into the box's dark side (on the piece's side) and the part of
        // the light top surface that overhangs the box's near edge (on
        // the far side). Left of the strip is background - the cell is
        // NOT filled out, it is filled the same way the top band is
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
        // far end: light left of the end diagonal, dark chamfer,
        // transparent beyond (the background wall shows through)
        fillPoly(tile, { diag(0.f, 0.f), diag(fx(d), 0.f),
                         diag(fx(d + s), fx(h)), diag(0.f, fx(h)) },
                 params.topColor);
        fillPoly(tile, seam, params.sideColor);
        break;
    default:
        break;
    }
}

void
PerspectiveTileGenerator::renderWallTile(sf::Image& tile,
                                         const Params& params, int variant)
{
    const Geometry g = computeGeometry(params);
    if (g.rows < 2 or not isWallFaceColumn(params, variant)) { return; }
    // a wall's own cells: plain cell-filling wall face, loopable in both
    // directions, so a wall of any width and height abuts plates and
    // pillars on the grid. Its SIDE face is the shared row 0 side cell,
    // so nothing about the box has to be repeated here
    fillRect(tile, 0, 0, g.width - 1, g.height - 1, params.wallColor);
}

sf::Image
PerspectiveTileGenerator::renderTileset(const Params& params)
{
    const Geometry g = computeGeometry(params);
    const int count = kitColumnCount(params);
    sf::Image tileset{ sf::Vector2u{
                           static_cast<unsigned>(g.width * count),
                           static_cast<unsigned>(g.height * g.rows) },
                       sf::Color::Transparent };
    for (int row = 0; row < g.rows; ++row)
    {
        for (int col = 0; col < count; ++col)
        {
            sf::Image tile{ sf::Vector2u{ static_cast<unsigned>(g.width),
                                          static_cast<unsigned>(g.height) },
                            sf::Color::Transparent };
            if (row == 0) { renderTile(tile, params, col); }
            else { renderWallTile(tile, params, col); }
            tileset.copy(tile, sf::Vector2u{
                                   static_cast<unsigned>(col * g.width),
                                   static_cast<unsigned>(row * g.height) });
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

    // sidecar: uniform grid in the tile size; collision defaults
    // (thin walkable strip on the top band, decorative front band)
    // can be refined per tile with the tile collision editor
    const Geometry g = computeGeometry(params);
    const int kitCols = kitColumnCount(params);
    nlohmann::json tiles = nlohmann::json::object();
    const nlohmann::json noCollision
        = nlohmann::json{ { "collision", "none" } };
    if (params.thinWalkCollision)
    {
        // solid strip on the band row ADJACENT to the front face: the
        // character walks on the plate's front edge; everything below
        // (the front face) and above (the deeper band rows = the
        // receding top surface) is intangible decoration
        const int stripH = std::max(1, (g.height + 3) / 4);
        // band row 0 are the cols 0..2 of the kit plus their mirrored
        // twins at 3k+3..3k+5; the front and side tiles are decoration
        const int bandRow0M = 3 * g.topRows + 3;
        for (int col = 0; col < kitCols; ++col)
        {
            const bool walkBand = col < 3
                or (col >= bandRow0M and col < bandRow0M + 3);
            tiles[fmt::format("{},0", col)] = not walkBand
                ? noCollision
                : nlohmann::json{ { "collision", "rect" },
                                  { "rect", nlohmann::json::array(
                                      { 0, 0, g.width, stripH }) } };
        }
    }
    if (g.rows > 1)
    {
        // wall row: the plain wall face is solid (full-cell collision);
        // every other cell of this row is transparent and must not
        // collide at all
        for (int col = 0; col < kitCols; ++col)
        {
            tiles[fmt::format("{},{}", col, 1)]
                = isWallFaceColumn(params, col)
                ? nlohmann::json{ { "collision", "rect" },
                                  { "rect", nlohmann::json::array(
                                      { 0, 0, g.width, g.height }) } }
                : noCollision;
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
    fmt::print("PerspectiveTiles: generated plate kit '{}' ({}x{} tiles of "
               "{}x{}, depth {} px = {} rows, angle {} deg{}).\n",
               params.tilesetId, kitColumnCount(params), g.rows,
               params.tileWidthPx, params.tileHeightPx, g.depth, g.topRows,
               params.angleDeg,
               g.rows > 1 ? ", incl. wall surface row" : "");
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
    // kit layout version: bump when the COLUMN LAYOUT changes, so a
    // baked copy from an older layout is never reused under the same id
    mix(7u);
    mix(static_cast<std::uint32_t>(params.tileWidthPx));
    mix(static_cast<std::uint32_t>(params.tileHeightPx));
    mix(static_cast<std::uint32_t>(params.depthPx));
    mixf(params.angleDeg);
    mix(params.topColor.toInteger());
    mix(params.frontColor.toInteger());
    mix(params.wallColor.toInteger());
    mix(params.sideColor.toInteger());
    mix(params.thinWalkCollision ? 1u : 0u);
    mix(params.wallTiles ? 1u : 0u);
    return fmt::format("{}_{:08x}", params.tilesetId, hash);
}

} // namespace RyuSuite
