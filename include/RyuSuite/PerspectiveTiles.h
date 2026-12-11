/**
 * Procedural perspective kit for the level editor (F3).
 *
 * ONE kit holds everything a Prince-of-Persia style level is built
 * from - plates (floors), walls and pillars - so all three always
 * share the same cell size, the same ANGLE and the same DEPTH (they
 * are rendered from one parameter set in one image).
 *
 * Every structure is drawn on the grid: a piece covers WHOLE cells
 * and its faces fill their cells completely, so plates, walls and
 * pillars ABUT with no gap and no overlap - a floor can be laid in
 * front of a wall, a pillar can stand on a floor, and their front
 * faces line up.
 *
 * A piece is built from two parts:
 *   TOP BAND   - the receding top face: k rows of cell height
 *                (k = depth / cell height, rounded), light top
 *                colour, sheared horizontally by
 *                S = cell height / tan(angle) per row (26.57 deg ->
 *                2*H, 45 deg -> H), so the whole band recedes by
 *                depth / tan(angle). Thin dark seams mark the cell
 *                boundaries of each band row.
 *   FRONT      - plain cell-filling rectangles below the band (the
 *                box front face): 1 row for a plate (its
 *                thickness), any number of rows for a wall or a
 *                pillar. They loop seamlessly in both directions
 *                (PoP 1989 style).
 * The band's FAR end is cut by the receding diagonal (the background
 * shows through above it), the NEAR end is cut vertically and marked
 * with a dark edge - both cuts sit exactly on the cell border, which
 * is what makes the pieces fit on the grid.
 *
 * The visible SIDE face of a box (the dark diagonal at its near end)
 * needs room LEFT of the box - it is drawn in a cell of its own, one
 * column outside the piece (see Assembly::sideFace). That keeps the
 * piece itself on whole cells while the perspective still reads.
 *
 * Kit layout (6k+5 columns x kitRowCount rows, cell = tile size,
 * r = top band row counted from the band BOTTOM, r=0 adjacent to the
 * front rows):
 *   row 0, cols 3r+0/3r+1/3r+2 = TopSide/TopFull/TopEnd of band row r
 *                                (TopSide = the side face cell of that
 *                                band row: a FULL cell split by the
 *                                perspective diagonal - dark on the
 *                                piece's side, top colour on the other)
 *   row 0, col  3k             = FrontSideBottom (side face of a
 *                                piece's BOTTOM front row)
 *   row 0, col  3k+1           = FrontSideFull   (side face of the
 *                                front rows above it)
 *   row 0, col  3k+2           = FrontFull (plate / pillar front,
 *                                plain, loops)
 *   row 0, cols 3k+3+3r+kind   = mirrored top band tiles
 *   row 0, col  6k+3           = FrontSideBottomM
 *   row 0, col  6k+4           = FrontSideFullM
 *   row 1, col  3k+2           = WallFrontFull (plain wall face, loops)
 * Every other row 1 cell stays transparent: a wall's SIDE face is the
 * shared row 0 side cell (the band row's TopSide = full cell, dark on
 * the piece's side of the diagonal and top colour on the other, the
 * bottom front row's FrontSideBottom = the dark triangle with the far
 * side filled, the rows between = FrontSideFull strip), so a wall is
 * assembled exactly like a plate or a pillar and only its front colour
 * differs.
 * Every other row 1 cell stays transparent (no collision). Row 1 only
 * exists when Params::wallTiles is set.
 *
 * Assemblies (sheared LEFT, as in the example):
 *   plate   = band rows + ONE front row
 *   wall    = band rows + the requested number of WallFront rows
 *   pillar  = band rows + the requested number of Front rows (the
 *             SAME front face as a plate, so a pillar is a closed
 *             perspective quader, never a rounded column)
 * Plates and pillars add the side-face column outside their near end;
 * a wall does not (it is a flat background surface, not a box).
 * Sheared RIGHT: the mirrored kit columns are used. Walls use their
 * OWN colour (Params::wallColor), so a wall reads as the darker
 * background surface behind the lighter floors and pillars.
 *
 * @author: Simon Nguyen
 * @date: 04/25/2025
 */

#pragma once

#include <SFML/Graphics/Color.hpp>
#include <SFML/Graphics/Image.hpp>

#include <algorithm>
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
        /// colours: light top surface, plate + pillar front face,
        /// the flat WALL surface behind them and the dark seams /
        /// end edges. wallColor is deliberately darker than
        /// frontColor, so walls read as the background surface
        sf::Color topColor{ 212, 190, 205 };
        sf::Color frontColor{ 215, 123, 186 };
        sf::Color wallColor{ 118, 66, 102 };
        sf::Color sideColor{ 150, 88, 132 };
        /// tileset id (file stem in assets/scenes/tilesets/)
        std::string tilesetId = "perspective_plate";
        /// collision defaults written into the sidecar: true = only a
        /// thin walkable strip on the band row adjacent to the front
        /// face is solid (the plate's walkable front edge, classic
        /// PoP floor feel), the deeper band rows and the front faces
        /// are decoration; false = full-cell collision everywhere
        bool thinWalkCollision = true;
        /// render the WALL surface tiles into kit ROW 1 of the same
        /// image (same angle and depth as the plate top band);
        /// false = the single-row plate + pillar kit
        bool wallTiles = true;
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
        /// kit image rows: 1 = plates + pillars, 2 = also wall surface
        int rows = 1;
    };

    static Geometry computeGeometry(const Params& params);

    /// kit column count of one parameter set (6*topRows + 3)
    static int kitColumnCount(const Params& params);

    /// kit image rows: 1 = plates + pillars, 2 = also wall surface
    static int kitRowCount(const Params& params);

    /// kit row holding the wall surface tiles (1 when they are
    /// enabled, -1 when the kit has no wall row)
    static int wallRowIndex(const Params& params);

    /// kit column indices (see class comment)
    static int topSideIndex(const Params& params, int rowFromBottom);
    static int topFullIndex(const Params& params, int rowFromBottom);
    static int topEndIndex(const Params& params, int rowFromBottom);
    static int frontSideBottomIndex(const Params& params);
    static int frontSideFullIndex(const Params& params);
    static int frontFullIndex(const Params& params);
    static int topSideMIndex(const Params& params, int rowFromBottom);
    static int topFullMIndex(const Params& params, int rowFromBottom);
    static int topEndMIndex(const Params& params, int rowFromBottom);
    static int frontSideBottomMIndex(const Params& params);
    static int frontSideFullMIndex(const Params& params);

    /// kit row wallRowIndex() holds the wall's own FACE only: a plain
    /// cell-filling rectangle of Params::wallColor. The side face, the
    /// top band and the bottom edge of a wall come from the shared row
    /// 0 tiles (TopSide / FrontSideFull / FrontSideBottom), so a wall
    /// is built from exactly the same side cells a plate or a pillar
    /// uses - it is just a different front colour
    static int wallFrontFullIndex(const Params& params);

    /// true when \p variant is that wall face column (drawn + solid)
    static bool isWallFaceColumn(const Params& params, int variant);

    /// one kit cell: image column and image row of a tile
    struct KitCell
    {
        int column = -1;
        int row = -1;
    };

    /// how ONE piece (plate, wall or pillar) of an assembly covers the
    /// grid: the cells it occupies and which kit tiles each of them is
    /// built from
    struct Assembly
    {
        /// cell columns covered by the piece (colFrom <= colTo)
        int colFrom = 0;
        int colTo = 0;
        /// structure row of the band's TOP row: the band spans
        /// topRow .. topRow + topRows - 1, the front rows follow below
        int topRow = 0;
        /// front rows below the band (1 = a plate's thickness)
        int frontRows = 1;
        /// visual shear direction of the piece: true = sheared right
        bool rightLean = false;
        /// use the kit's MIRRORED columns (cols 3k+2..): true when the
        /// wanted lean differs from the kit's baked one
        bool mirroredColumns = false;
        /// take the front faces from the wall surface row (kit row 1)
        /// instead of the plate / pillar front (kit row 0)
        bool wallFace = false;
        /// paint the piece's visible SIDE face into the cell outside
        /// its near end (plates and pillars are boxes, a wall is a
        /// flat surface and has none)
        bool sideFace = false;

        /// row of the piece's bottom front row
        int frontBottom(int topRows) const
        {
            return topRow + topRows + std::max(frontRows, 1) - 1;
        }
        /// last structure row covered by the piece (\p topRows band
        /// rows plus the front rows)
        int lastRow(int topRows) const { return frontBottom(topRows); }
        /// first cell column this piece paints (the side-face column
        /// lies outside the piece: left of it for a left lean)
        int firstCol() const
        {
            if (not sideFace) { return colFrom; }
            return rightLean ? colFrom : colFrom - 1;
        }
        /// last cell column this piece paints
        int lastCol() const
        {
            if (not sideFace) { return colTo; }
            return rightLean ? colTo + 1 : colTo;
        }
    };

    /// kit cell the structure cell (\p col, \p row) of \p assembly is
    /// built from: the near end of the piece gets the dark-edged tiles,
    /// the far end the tapered ones, everything between the plain
    /// loopable ones. {-1, -1} for a cell outside the piece.
    static KitCell assemblyCell(const Params& params,
                                const Assembly& assembly, int col, int row);

    /// renders one variant tile into \p tile (transparent
    /// background); \p variant indexes the kit columns
    static void renderTile(sf::Image& tile, const Params& params,
                           int variant);

    /// renders one wall surface tile of kit row 1 into \p tile
    /// (transparent background); \p variant indexes the kit columns,
    /// non-wall-front columns stay fully transparent
    static void renderWallTile(sf::Image& tile, const Params& params,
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
