/**
 * Procedural perspective blockout tiles for the level editor (F3).
 *
 * Generates a tileset of cabinet-projection cube tiles out of tweakable
 * parameters (tile size, extrusion depth, extrusion angle, solid face
 * colours: bright front, shaded top + side) and writes it as a normal
 * png + json-sidecar tileset into assets/scenes/tilesets/, so it is
 * picked up by the texture registry, the texture picker and the tile
 * paint tools like any hand-drawn tileset.
 *
 * Tileset layout (2 rows x 4 columns of square tiles):
 * - column 0: full cube (front + top + side)
 * - column 1: front + top (floor / wall runs)
 * - column 2: front + side
 * - column 3: front only (plain blockout fill)
 * - row 0 extrudes up-right, row 1 is the mirrored up-left variant
 *
 * The front face of each tile fills the lower part of the tile cell;
 * the depth extrusion (top + side faces) fills the upper/right part, so
 * neighbouring painted tiles read like the stepped Prince-of-Persia
 * style perspective with shaded side/top faces.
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
        /// square pixel size of one generated tile (= paint grid cell)
        int tileSizePx = 32;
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
        FullCube = 0,
        FrontTop = 1,
        FrontSide = 2,
        FrontOnly = 3,
        VariantCount = 4
    };

    /// extrusion depth split into horizontal/vertical pixel offsets,
    /// clamped so the front face keeps at least half of the tile
    static void depthOffsets(const Params& params, int& outOffsetX,
                             int& outOffsetY);

    /// renders one variant tile into a copy of \p tile (tile-sized,
    /// transparent background); \p offsetX/offsetY from depthOffsets(),
    /// \p mirror extrudes up-left instead of up-right
    static void renderTile(sf::Image& tile, const Params& params,
                           int variant, int offsetX, int offsetY,
                           bool mirror);

    /// renders the whole 2x4 tileset image from \p params
    static sf::Image renderTileset(const Params& params);

    /// renders the tileset image and writes it + its json sidecar into
    /// assets/scenes/tilesets/<tilesetId>.{png,json}, then registers or
    /// refreshes the tileset in \p registry; false when writing or
    /// loading the png fails
    static bool generate(const Params& params, SceneTextureRegistry& registry);
};

} // namespace RyuSuite
