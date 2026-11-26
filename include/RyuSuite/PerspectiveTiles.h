/**
 * Procedural perspective plate kit for the level editor (F3).
 *
 * Builds Prince-of-Persia-style platforms out of ONE row of tile
 * cells. The plate is a slab seen slightly from above/behind, sheared
 * horizontally (the perspective): the light TOP part recedes and the
 * darker FRONT part (which defines the plate thickness) stays at the
 * front. The ends carry a diagonal divide whose slope depends on the
 * perspective angle AND the plate thickness; depending on the
 * perspective direction the divide area is transparent (the top ends
 * before the front => the front's end piece protrudes) or shaded
 * (the top overhangs the front => its shadow).
 *
 * Kit layout (1 row x 7 columns, cell = tile size):
 * - col 0 LeftEndR  Tile 1, perspective sheared RIGHT: the front's
 *                   end piece protrudes at the left (front colour),
 *                   transparent notch above the divide
 * - col 1 Top       Tile 2: fully filled light top part of the plate
 * - col 2 Front     Tile 3: the visible front part (3rd colour); its
 *                   height param = the plate THICKNESS
 * - col 3 RightEndR Tile 4, perspective sheared RIGHT: the top
 *                   overhangs => shadow on the front part
 * - col 4 Plate     grid extra: top + front combined, to paint whole
 *                   interior cells with ONE brush stroke
 * - col 5 LeftEndL  Tile 1, perspective sheared LEFT (mirror of
 *                   RightEndR): shadow on the front part at the left
 * - col 6 RightEndL Tile 4, perspective sheared LEFT (mirror of
 *                   LeftEndR): protruding front end piece at the right
 *
 * Parameters: tile size, plate thickness (front part px), perspective
 * angle (diagonal slope), colours (top light, front, shadow).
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
        /// pixel size of one tile (= paint grid cell)
        int tileWidthPx = 96;
        int tileHeightPx = 32;
        /// plate thickness in px = the height of the visible front
        /// part (Tile 3); the top part fills the rest of the cell
        float thicknessPx = 12.f;
        /// perspective angle in degrees (5..85): slope of the end
        /// divides; also controls how much of the protruding/shadow
        /// area the end tiles show
        float angleDeg = 45.f;
        /// colours: top light (Tile 2), front (Tile 3), shadow
        sf::Color topColor{ 132, 149, 149 };
        sf::Color frontColor{ 89, 109, 115 };
        sf::Color shadowColor{ 8, 53, 66 };
        /// tileset id (file stem in assets/scenes/tilesets/)
        std::string tilesetId = "perspective_plate";
    };

    /// tileset column indices (see class comment)
    enum Variant {
        LeftEndR = 0,
        Top = 1,
        Front = 2,
        RightEndR = 3,
        Plate = 4,
        LeftEndL = 5,
        RightEndL = 6,
        VariantCount = 7
    };

    /// geometry values of one parameter set: cell size, front part
    /// height (thickness) and the diagonal run of the perspective
    /// shear across the cell height (all clamped to the cell)
    struct Geometry
    {
        int width = 0;
        int height = 0;
        /// lower edge of the top part = height - thickness
        int topEdge = 0;
        /// height of the front part (the plate thickness)
        int thickness = 0;
        /// horizontal run of the perspective diagonal across the cell
        int shear = 0;
    };

    static Geometry computeGeometry(const Params& params);

    /// renders one variant tile into \\p tile (transparent background)
    static void renderTile(sf::Image& tile, const Params& params,
                           int variant);

    /// renders the whole 1x7 kit image from \\p params
    static sf::Image renderTileset(const Params& params);

    /// renders the kit and writes it + its json sidecar into
    /// assets/scenes/tilesets/<tilesetId>.{png,json}, then registers
    /// or refreshes the tileset in \\p registry; false when writing
    /// or loading the png fails
    static bool generate(const Params& params, SceneTextureRegistry& registry);
};

} // namespace RyuSuite
