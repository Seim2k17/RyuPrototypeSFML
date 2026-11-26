/**
 * Procedural perspective blockout tiles for the level editor (F3).
 *
 * Generates a tileset of cabinet-projection blockout tiles out of
 * tweakable parameters (tile size, block height, extrusion depth,
 * extrusion angle, solid face colours: bright front, shaded top +
 * side) and writes it as a normal png + json-sidecar tileset into
 * assets/scenes/tilesets/, so it is picked up by the texture registry,
 * the texture picker and the tile paint tools like any hand-drawn
 * tileset.
 *
 * The faces are AVAILABLE SEPARATELY so painted blocks connect side by
 * side like with a normal 2D tileset: the front faces span the full
 * cell width/height and the depth extrusion (top band) + side shading
 * are offered as their own cosmetic-only overlay tiles to paint on top
 * of / next to solid runs, plus a few combined presets for quick
 * floors and standalone blocks.
 *
 * Tileset layout (2 rows x 7 columns of square tiles):
 * - column 0: solid - full-cell front face (plain 2D blockout fill)
 * - column 1: slab - front strip of the chosen block height at the
 *            bottom of the cell (transparent above)
 * - column 2: slab + depth top band - the floor tile (Prince-of-Persia
 *            style: bright front strip, shaded perspective band above)
 * - column 3: cube - slab + top band + side shade, the standalone
 *            stepped block
 * - column 4: top band only - cosmetic depth overlay, no collision
 * - column 5: side shade only - cosmetic side overlay, no collision
 * - column 6: solid + side shade - bright fill with a dark edge strip
 * - column 7: end cap, diagonal CONTINUES the row's perspective
 *            direction (row 0 = starts right, ends right; row 1 =
 *            starts left, ends left)
 * - column 8: end cap with the CROSSED diagonal (ends against the
 *            row's perspective direction)
 * - column 9: filled end - the block continues into this cell with a
 *            completely filled side silhouette (dark extrusion area,
 *            top band drawn on top, bright front below)
 * - column 10: closing diagonal - painted into the cell AFTER the
 *            filled end: dark region leaning the row's perspective
 *            diagonal (a run started diagonal-to-the-right ends with
 *            the diagonal on the LEFT side of this tile, going up-
 *            right; row 1 mirrored: diagonal on the RIGHT side)
 * - row 0 extrudes up-right, row 1 is the mirrored up-left variant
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
        /// visible block-front height in pixels (slab/cube floors and
        /// blocks need not be full cell height)
        float frontHeightPx = 16.f;
        /// extrusion depth in pixels along the viewing direction
        float depthPx = 12.f;
        /// extrusion angle in degrees (0 = flat to the right, 90 = up)
        float angleDeg = 30.f;
        /// solid blockout face colours
        sf::Color frontColor{ 188, 184, 170 };
        sf::Color topColor{ 132, 128, 118 };
        sf::Color sideColor{ 96, 94, 88 };
        /// tileset id (file stem in assets/scenes/tilesets/)
        std::string tilesetId = "perspective_tiles";
    };

    /// tileset column indices (see class comment)
    enum Variant {
        Solid = 0,
        Slab = 1,
        SlabTop = 2,
        Cube = 3,
        TopOnly = 4,
        SideOnly = 5,
        SolidSide = 6,
        EndSame = 7,
        EndCross = 8,
        FilledEnd = 9,
        EndClose = 10,
        VariantCount = 11
    };

    /// extrusion depth split (horizontal/vertical) + front-face height,
    /// all clamped against the tile size; the front face keeps at least
    /// a quarter of the tile so the shading stays readable
    static void geometry(const Params& params, int& outOffsetX,
                         int& outOffsetY, int& outFrontHeight);

    /// renders one variant tile into \p tile (w x h px, transparent
    /// background); \p offsetX/offsetY/frontHeight from geometry(),
    /// \p mirror extrudes up-left instead of up-right
    static void renderTile(sf::Image& tile, const Params& params,
                           int variant, int offsetX, int offsetY,
                           int frontHeight, bool mirror);

    /// renders the whole 2x7 tileset image from \p params
    static sf::Image renderTileset(const Params& params);

    /// renders the tileset image and writes it + its json sidecar into
    /// assets/scenes/tilesets/<tilesetId>.{png,json}, then registers or
    /// refreshes the tileset in \p registry; false when writing or
    /// loading the png fails
    static bool generate(const Params& params, SceneTextureRegistry& registry);
};

} // namespace RyuSuite
