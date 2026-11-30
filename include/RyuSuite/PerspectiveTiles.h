/**
 * Procedural perspective plate kit for the level editor (F3).
 *
 * Implements the reference example image: a Prince-of-Persia plate
 * is an oblique-projection box on TWO grid rows - the light TOP band
 * (the box top face) above the FRONT band (the box front face, its
 * row height = the plate thickness). The top face is sheared
 * horizontally by S = cell height / tan(angle) (26.57 deg -> S = 2*H,
 * 45 deg -> S = H); the SIDE face shows as dark triangles at the
 * near end of both bands plus thin diagonal seams on the top face at
 * each cell boundary. All diagonals run parallel, from (W-S,0) down
 * to (W,H) inside a cell. Backgrounds are transparent.
 *
 * Kit layout (1 row x 9 columns, cell = tile size):
 * - col 0 TopStart: near end of the top band: transparent left of
 *           x=W-S, dark side triangle left of the end diagonal,
 *           light top right of it
 * - col 1 TopFull: fully light top cell with a dark seam strip along
 *           the next cell-boundary diagonal
 * - col 2 TopEnd: far end of the top band: light left of the end
 *           diagonal, dark sliver, transparent beyond
 * - col 3 FrontStart: near end of the front band: dark side triangle
 *           right of the end diagonal, transparent left of it
 * - col 4 FrontFull: fully filled front cell (direction neutral)
 * - col 5-8: horizontally mirrored 0/1/2/3 for the flipped
 *           perspective direction
 *
 * Plate assembly (perspective sheared LEFT, as in the example):
 *   top row:   [0][1][1]...[2]
 *   front row: [3][4][4]...[4]   (same columns)
 * Sheared RIGHT: top [7][6]...[5], front [4]...[4][8].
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
        /// pixel size of one grid cell (= both bands' row height; the
        /// front band's height is the plate THICKNESS)
        int tileWidthPx = 50;
        int tileHeightPx = 10;
        /// perspective angle in degrees (5..85); the top-face shear
        /// is S = cell height / tan(angle) (26.57 deg -> S = 2*H,
        /// 45 deg -> S = H)
        float angleDeg = 26.57f;
        /// colours: light top surface, front face, dark side face
        sf::Color topColor{ 212, 190, 205 };
        sf::Color frontColor{ 215, 123, 186 };
        sf::Color sideColor{ 150, 88, 132 };
        /// tileset id (file stem in assets/scenes/tilesets/)
        std::string tilesetId = "perspective_plate";
    };

    /// tileset column indices (see class comment)
    enum Variant {
        TopStart = 0,
        TopFull = 1,
        TopEnd = 2,
        FrontStart = 3,
        FrontFull = 4,
        TopStartM = 5,
        TopFullM = 6,
        TopEndM = 7,
        FrontStartM = 8,
        VariantCount = 9
    };

    /// geometry of one parameter set: cell size + diagonal shear
    struct Geometry
    {
        int width = 0;
        int height = 0;
        /// horizontal run of the perspective diagonals across one
        /// cell height (clamped to the cell width)
        int shear = 0;
        /// width of the dark seam strips on the top face
        int seamWidth = 1;
    };

    static Geometry computeGeometry(const Params& params);

    /// renders one variant tile into \p tile (transparent background)
    static void renderTile(sf::Image& tile, const Params& params,
                           int variant);

    /// renders the whole 1x9 kit image from \p params
    static sf::Image renderTileset(const Params& params);

    /// renders the kit and writes it + its json sidecar into
    /// assets/scenes/tilesets/<tilesetId>.{png,json}, then registers
    /// or refreshes the tileset in \p registry
    static bool generate(const Params& params, SceneTextureRegistry& registry);
};

} // namespace RyuSuite
