/**
 * Procedural perspective plate kit for the level editor (F3).
 *
 * Implements the annotated reference drawing: a Prince-of-Persia
 * plate occupies TWO grid rows - the light TOP band and the FRONT
 * band below (its height = the plate thickness). The plate's left
 * edge is a straight vertical line on a grid line; its ends are cut
 * by perspective diagonals rising bottom-left -> top-right whose
 * slope is the perspective angle (shear = height / tan(angle)).
 *
 * Kit layout (1 row x 9 columns, cell = tile size):
 * - col 0 TopLeftEndShadow: top band start cell: light top right of
 *           the shadow divide diagonal, the top-left triangle left
 *           of it in shadow colour
 * - col 1 TopFull: fully filled light top band cell
 * - col 2 TopEnd: top band end cell: light triangle left of the end
 *           diagonal, transparent beyond (the top recedes first)
 * - col 3 FrontFull: fully filled front band cell
 * - col 4 FrontEnd: front band end cell: front triangle left of the
 *           end diagonal (the front sticks out past the top's end)
 * - col 5 TopLeftEndFront: like col 0 but the triangle left of the
 *           divide shows the front's END PIECE (front colour)
 * - col 6/7/8: horizontally mirrored 0/2/4 for the flipped
 *           perspective direction
 *
 * Plate assembly (perspective as drawn):
 *   top row:   [0][1][1]...[2]
 *   front row: [3][3][3]...[4]   (same columns)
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
        int tileWidthPx = 96;
        int tileHeightPx = 32;
        /// perspective angle in degrees (5..85): the end/shadow
        /// diagonals rise bottom-left -> top-right with
        /// shear = cell height / tan(angle)
        float angleDeg = 36.f;
        /// colours: top surface (light), front part, shadow
        sf::Color topColor{ 132, 149, 149 };
        sf::Color frontColor{ 89, 109, 115 };
        sf::Color shadowColor{ 8, 53, 66 };
        /// tileset id (file stem in assets/scenes/tilesets/)
        std::string tilesetId = "perspective_plate";
    };

    /// tileset column indices (see class comment)
    enum Variant {
        TopLeftEndShadow = 0,
        TopFull = 1,
        TopEnd = 2,
        FrontFull = 3,
        FrontEnd = 4,
        TopLeftEndFront = 5,
        TopLeftEndShadowM = 6,
        TopEndM = 7,
        FrontEndM = 8,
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
