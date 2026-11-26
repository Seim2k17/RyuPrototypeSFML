/**
 * Procedural perspective blockout tiles for the level editor (F3).
 *
 * Generates the 8-tile plate kit drawn in the reference: a two-row
 * perspective plate (cabinet projection) assembled from
 * - a TOP band (the receding surface, mid tone) and
 * - a FRONT band (the bright face below it),
 * each painted as its own row of tile cells. A run of tiles is
 * capped by a start tile and an end tile whose shadow wedge leans in
 * the run's OWN perspective diagonal (starts right -> ends right;
 * mirrored tiles for the left direction), so plates close correctly
 * in both directions.
 *
 * Tileset layout (1 row x 10 columns, R = perspective to the right,
 * L = mirrored to the left):
 * - col 0 TopStartR  top band start cap (dark side strip + shadow
 *                   wedge + top surface)
 * - col 1 TopFull    plain full-celled top surface
 * - col 2 TopEndR   top band end cap (top surface + side strip, NO
 *                   shadow wedge)
 * - col 3 FrontStartR front band start cap (side strip, shadow
 *                   wedge, bright front)
 * - col 4 FrontFull plain full-celled bright front face
 * - col 5 FrontEndR front band end cap (bright front + side strip,
 *                   NO shadow wedge)
 * - col 6 TopStartL mirrored top start cap
 * - col 7 TopEndL   mirrored top end cap (strip only)
 * - col 8 FrontStartL mirrored front start cap
 * - col 9 FrontEndL mirrored front end cap
 * - col 10 TopEndShadedR top band end cap variant: solid face left
 *                   of the end diagonal, shadow beyond it (the
 *                   receding side stays visible)
 * - col 11 TopEndShadedL mirrored shaded top end cap
 *
 * How to build a plate: paint the front band row with FrontStart +
 * FrontFull tiles, then paint the top band row (one cell ABOVE it)
 * with TopStart + TopFull + TopEnd. Both rows share the depth
 * parameters: the width of the dark side strip is the extrusion depth,
 * the shadow wedge diagonal is the extrusion angle.
 *
 * @author: Simon Nguyen
 * @date: 04/25/2025
 */

#pragma once

#include <SFML/Graphics/Color.hpp>
#include <SFML/Graphics/Image.hpp>

#include <string>

class SceneTextureRegistry;

namespace RyuSuite
{

class PerspectiveTileGenerator
{
  public:
    struct Params
    {
        /// pixel size of one generated tile (= paint grid cell, not
        /// necessarily square, e.g. wide PoP-style floor cells)
        int tileWidthPx = 32;
        int tileHeightPx = 32;
        /// extrusion depth in pixels = width of the dark side strip
        /// (the visible depth of the plate ends)
        float depthPx = 12.f;
        /// extrusion angle in degrees (5..85): slope of the shadow
        /// wedge diagonal; the wedge spans the full cell height
        float angleDeg = 30.f;
        /// solid blockout face colours (front bright, top mid tone,
        /// side dark, shadow darkest)
        sf::Color frontColor{ 150, 168, 168 };
        sf::Color topColor{ 96, 118, 122 };
        sf::Color sideColor{ 70, 70, 70 };
        sf::Color shadowColor{ 8, 53, 66 };
        /// tileset id (file stem in assets/scenes/tilesets/)
        std::string tilesetId = "perspective_tiles";
    };

    /// tileset column indices (see class comment)
    enum Variant {
        TopStartR = 0,
        TopFull = 1,
        TopEndR = 2,
        FrontStartR = 3,
        FrontFull = 4,
        FrontEndR = 5,
        TopStartL = 6,
        TopEndL = 7,
        FrontStartL = 8,
        FrontEndL = 9,
        TopEndShadedR = 10,
        TopEndShadedL = 11,
        VariantCount = 12
    };

    /// side-strip width (extrusion depth) + shadow-wedge diagonal
    /// spread, both clamped against the tile cell
    static void geometry(const Params& params, int& outStripWidth,
                         int& outWedgeSpread);

    /// renders one variant tile into \p tile (full cell, opaque:
    /// face colour + shadow wedge + dark side strip as per variant)
    static void renderTile(sf::Image& tile, const Params& params,
                           int variant);

    /// renders the whole 1x8 tileset image from \p params
    static sf::Image renderTileset(const Params& params);

    /// renders the tileset image and writes it + its json sidecar into
    /// assets/scenes/tilesets/<tilesetId>.{png,json}, then registers or
    /// refreshes the tileset in \p registry; false when writing or
    /// loading the png fails
    static bool generate(const Params& params, SceneTextureRegistry& registry);
};

} // namespace RyuSuite
