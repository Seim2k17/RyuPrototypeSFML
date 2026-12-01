/**
 * Procedural perspective plate kit for the level editor (F3).
 *
 * Implements the reference example image: a Prince-of-Persia plate
 * is an oblique-projection box on TWO grid bands - the light TOP
 * band (the box top face, its height = the plate DEPTH, a separate
 * pixel parameter that is rounded to whole grid rows: depth = k
 * rows) above the FRONT band (the box front face, 1 row = the plate
 * thickness). The top face is sheared horizontally by
 * S = cell height / tan(angle) PER ROW (26.57 deg -> 2*H per row,
 * 45 deg -> H), so across the whole k-row band the total shear is
 * depth / tan(angle). The SIDE face shows as dark regions at the
 * near end of both bands plus thin diagonal seams on the top face
 * at each cell boundary; all diagonals are parallel and rise at
 * the perspective angle. Backgrounds are transparent.
 *
 * Kit layout (1 row of 6k+3 columns, cell = tile size, k = top
 * band rows): with r = top band row counted from the band BOTTOM
 * (r=0 adjacent to the front band):
 *   cols 3r+0/3r+1/3r+2 = Start/Full/End tile of band row r
 *   col  3k     = FrontStart (dark side triangle at the near end)
 *   col  3k+1   = FrontFull
 *   cols 3k+2 + 3r + kind = mirrored top tiles (flipped direction)
 *   col  6k+2   = FrontStartM
 * FrontFull is direction neutral.
 *
 * Plate assembly (perspective sheared LEFT, as in the example):
 *   top band rows (topmost first): [End_{k-1}][Full_{k-1}] ...
 *     [Start_0 ... End_0]
 *   front band row:                 [FrontStart][FrontFull]...
 * Sheared RIGHT: mirrored kit (start/end swapped, FrontStartM at
 * the far end). The editor's plate paint mode places these
 * automatically.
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
        /// pixel size of one grid cell (= the front band's row
        /// height = the plate THICKNESS)
        int tileWidthPx = 50;
        int tileHeightPx = 10;
        /// plate DEPTH in px (the top band's total height): rounded
        /// to whole grid rows, so the top band spans
        /// k = depth / tileHeight rows (1..k); the effective depth
        /// is k * tileHeight
        int depthPx = 10;
        /// perspective angle in degrees (5..175): < 90 shears left,
        /// exactly 90 = flat block facade (no shear), > 90 shears
        /// RIGHT (mirrored content); the shear is
        /// S = cell height / tan(angle) per row (26.57 deg -> 2*H,
        /// 45 deg -> H)
        float angleDeg = 26.57f;
        /// colours: light top surface, front face, dark side face
        sf::Color topColor{ 212, 190, 205 };
        sf::Color frontColor{ 215, 123, 186 };
        sf::Color sideColor{ 150, 88, 132 };
        /// tileset id (file stem in assets/scenes/tilesets/)
        std::string tilesetId = "perspective_plate";
        /// collision defaults written into the sidecar: true = only a
        /// thin walkable strip at the top face's top edge is solid
        /// (classic PoP floor feel), the rest of the plate is
        /// decoration; false = full-cell collision everywhere
        bool thinWalkCollision = true;
    };

    /// geometry of one parameter set: cell size, shear, band rows
    struct Geometry
    {
        int width = 0;
        int height = 0;
        /// horizontal run of the perspective diagonals across ONE
        /// cell height (clamped to the cell width)
        int shear = 0;
        /// width of the dark seam strips on the top face
        int seamWidth = 1;
        /// top band rows (effective depth / tile height)
        int topRows = 1;
        /// effective plate depth in px (topRows * height)
        int depth = 0;
    };

    static Geometry computeGeometry(const Params& params);

    /// kit column count of one parameter set (6*topRows + 3)
    static int kitColumnCount(const Params& params);

    /// kit column indices (see class comment)
    static int topStartIndex(const Params& params, int rowFromBottom);
    static int topFullIndex(const Params& params, int rowFromBottom);
    static int topEndIndex(const Params& params, int rowFromBottom);
    static int frontStartIndex(const Params& params);
    static int frontFullIndex(const Params& params);
    static int topStartMIndex(const Params& params, int rowFromBottom);
    static int topFullMIndex(const Params& params, int rowFromBottom);
    static int topEndMIndex(const Params& params, int rowFromBottom);
    static int frontStartMIndex(const Params& params);

    /// renders one variant tile into \p tile (transparent
    /// background); \p variant indexes the kit columns
    static void renderTile(sf::Image& tile, const Params& params,
                           int variant);

    /// renders the whole kit image from \p params
    static sf::Image renderTileset(const Params& params);

    /// renders the kit and writes it + its json sidecar into
    /// assets/scenes/tilesets/<tilesetId>.{png,json}, then registers
    /// or refreshes the tileset in \p registry
    static bool generate(const Params& params, SceneTextureRegistry& registry);

    /// deterministic id for a PARAMETER-BAKED copy of the kit
    /// ("<tilesetId>_<params hash>"): same params always map to the
    /// same id/file, so tiles painted onto a baked copy never
    /// re-skin when the working parameters change later
    static std::string bakedTilesetId(const Params& params);
};

} // namespace RyuSuite
