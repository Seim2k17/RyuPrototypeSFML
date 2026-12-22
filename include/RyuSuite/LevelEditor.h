/**
 * ImGui level editor (open with F3).
 *
 * Creates and edits the level data: physics boxes (Box2D) are no longer
 * hardcoded in Physics.h but stored as generic per-level JSON files
 * (assets/levels/levelN.json, see LevelData.h) and created/edited live
 * through the incremental Physics API.
 *
 * Transform modes (mouse in the game view, while this editor is open):
 * - hovering an object highlights it (orange transparent + red outline)
 * - clicking an object selects it and shows 8 resize handles
 *   (corners + edge midpoints); dragging a handle resizes the object live
 * - clicking inside the selected object and dragging moves it live;
 *   releasing fixes the position and leaves the selection mode
 * - left-clicking anywhere else in the game view exits the selection mode
 * Rotate mode (Rotate tool):
 * - the selected object shows 4 rounded-arrow markers at its corners and
 *   its pivot point (circle + crosshair); dragging a corner marker rotates
 *   the object live around the pivot point
 * - dragging the pivot marker moves the pivot, clamped to the object borders
 * While a transform mode is active a red "<mode> active" text is shown at
 * the bottom right of the game view.
 *
 * NOTE: rotation is a live transform on the physics body; it is not (yet)
 * persisted in the level JSON files.
 *
 * @author: Simon Nguyen
 * @date: 02/02/2025
 */

#pragma once

#include <Ryu/Scene/SceneEnums.h>
#include <Ryu/Physics/Physics.h>
#include <Ryu/Scene/LevelData.h>
#include <RyuSuite/PerspectiveTiles.h>

#include <box2d/box2d.h>
#include <SFML/Graphics/Texture.hpp>
#include <SFML/System/Vector2.hpp>
#include <SFML/Window/Event.hpp>

#include <imgui.h>
#include <Thirdparty/imgui-filebrowser/imfilebrowser.h>

#include <algorithm>
#include <deque>
#include <functional>
#include <set>
#include <string>

namespace sf {
class Event;
}

class World;

namespace RyuLevel
{

class Editor
{
  public:
    /// tools of the level editor (sidebar); Resize/Rotate = transform modes
    enum class Tool {
        None,        /// no tool: plain game view, no selection interactions
        Move,        /// move mode: drag the selected objects around
        Resize,      /// resize mode: hover/click/drag objects in the game view
        Rotate,      /// rotate mode: rotate objects around a movable pivot point
        TilePlacer,  /// paint grid cells with the selected tileset tile
        TileRemover, /// erase tile-sized objects from grid cells
        /// invisible colliders: draw Box2D-only polygons over the tiles
        /// directly in the scene view (nodes draggable, extendable)
        ColliderPlacer,
        /// ruler: LMB drag in the game view measures a distance in world
        /// pixels + the angle from the ground (like the reference-image
        /// ruler); the measurement stays until the next drag
        Ruler
    };

    Editor();

    /** The editor needs access to the world (physics + renderer); called
        after Game was fully constructed. */
    void setWorld(World* world) { mWorld = world; }

    void createEditorWidgets(bool* p_open);

    /// forwards game-view mouse events (world pixel position included);
    /// called from Game::processEvents while the editor is open
    void handleMouseEvent(const sf::Event& event,
                          const sf::Vector2f& mouseWorldPosPixels);

    /// arrow-key navigation through the object list + undo/redo shortcuts
    /// (Ctrl+Z undo, Ctrl+Shift+Z / Ctrl+Y redo); called from
    /// Game::processEvents while the editor is open
    void handleKey(const sf::Event::KeyPressed& key);

    /// undoes the last recorded object edit (Ctrl+Z)
    void undo();
    /// redoes the last undone object edit (Ctrl+Shift+Z / Ctrl+Y)
    void redo();
    /// Tab: cycles the tool None -> Resize -> Rotate -> None
    void cycleTool();

    bool showLevelEditor = false;

    /// zoom factor of the scene region in the enlarged editor window
    /// (1x = native 640x360 pixels; higher values make the scene bigger
    /// for precise edits on large monitors); the game window layout uses
    /// this, so changing it re-arranges view and editor panels
    float sceneZoom() const { return mSceneZoom; }
    /// restores a persisted zoom factor (clamped to >= 1x)
    void setSceneZoom(float zoom) { mSceneZoom = std::max(zoom, 1.f); }

    /// play-in-editor test: while active the game runs with player
    /// control inside the fullscreen editor window; ESC stops it and the
    /// editor stays open (tools must not fight the running game)
    bool testPlayingActive() const { return mTestPlaying; }

    /// reference-image window (level-building aid): a loaded image is
    /// shown in its own resizable window with zoom/fit and scroll-pan;
    /// path, zoom, opacity and window-open state persist in the editor
    /// settings json
    void setReferenceImageVisible(bool visible)
    {
        mShowReferenceImage = visible;
    }
    void setTestPlaying(bool active);

    /// zoom actually used to render: the chosen factor adapted to the
    /// given window so the scene (with its panel margins) always fits;
    /// never modifies the persisted value
    float sceneZoomForWindow(float windowWidthPx, float windowHeightPx) const
    {
        const float maxZoomX = (windowWidthPx - 380.f) / 640.f;
        const float maxZoomY = (windowHeightPx - 260.f) / 360.f;
        return std::min(mSceneZoom,
                        std::max(1.f, std::min(maxZoomX, maxZoomY)));
    }

    /// hook the Game uses to persist the whole editor layout (play
    /// window, zoom, ImGui window positions via imgui.ini); invoked by
    /// the settings window's 'Save as default' button
    void setLayoutSaveHook(std::function<void()> hook)
    {
        mLayoutSaveHook = std::move(hook);
    }

    /// transform mode = the Resize or Rotate tool is turned on (physics is
    /// paused while it is active so dragged bodies don't fall between updates)
    bool tileToolActive() const
    {
        return mActiveTool == Tool::TilePlacer || mActiveTool == Tool::TileRemover;
    }
    bool transformToolActive() const
    {
        return mActiveTool == Tool::Resize || mActiveTool == Tool::Rotate;
    }
    /// collider tool: draws/edits invisible (textureless) collision
    /// polygons directly in the scene view
    bool colliderToolActive() const
    {
        return mActiveTool == Tool::ColliderPlacer;
    }
    /// true while any editor tool interacts with the game view (physics is
    /// paused during that so painted/dragged bodies don't move between updates)
    bool transformModeActive() const
    {
        return mActiveTool == Tool::Resize || mActiveTool == Tool::Rotate
            || mActiveTool == Tool::Move || tileToolActive()
            || colliderToolActive();
    }

  private:
    enum class DragMode { None, Move, Resize, Rotate, MovePivot };

    /// scene zoom chosen in the tool sidebar (see sceneZoom()); the editor
    /// window layout scales the native canvas region by this factor
    float mSceneZoom{2.f};

    /// true while the level is being played back inside the editor
    /// (see setTestPlaying)
    bool mTestPlaying{false};

    /// editor-was-open tracking: the createEditorWidgets close-branch
    /// (visual cleanup) must run once when the editor closes, NOT every
    /// frame while it stays closed (it would reset e.g. the physics
    /// debug overlay in play mode)
    bool mEditorWasOpen{false};

    /// grid state before the play test: the grid overlay is hidden while
    /// the level is played (editing aid) and restored afterwards
    bool mGridShownBeforeTest{false};

    /// reference-image preview: texture loaded from the chosen file plus
    /// its display settings (persisted via the editor-settings json)
    bool mShowReferenceImage{false};
    /// true while the reference image is being dragged around (pan mode)
    bool mReferencePanning{false};
    sf::Texture mReferenceTexture;
    bool mReferenceLoaded{false};
    std::string mReferencePath;
    float mReferenceZoom{1.f};
    float mReferenceOpacity{1.f};
    std::unique_ptr<ImGui::FileBrowser> mReferenceFileBrowser;
    /// baked-object json browser (load saved baked objects into the level)
    std::unique_ptr<ImGui::FileBrowser> mObjectFileBrowser;
    /// player-screen grid overlay drawn on top of the reference image:
    /// cells keep the 640x360 (16:9) aspect ratio, so each cell shows
    /// what would fit on a player's screen
    bool mReferenceGridEnabled{false};
    /// grid cell size in reference-image pixels; in aspect-ratio mode
    /// only the width is editable and the height derives from
    /// mReferenceGridAspect, in free-size mode both are editable
    float mReferenceGridCellWidth{640.f};
    float mReferenceGridCellHeight{360.f};
    /// true = aspect-ratio mode (height follows the width), false = free
    /// size mode (width and height editable independently)
    bool mReferenceGridLockAspect{true};
    /// cell aspect ratio as an editable X:Y pair (e.g. 16:9 = the
    /// 640x360 player screen); editable in aspect-ratio mode, derived
    /// from the current cell size when the lock is turned on
    float mReferenceGridAspectX{16.f};
    float mReferenceGridAspectY{9.f};
    /// grid line colour (alpha comes from mReferenceGridAlpha)
    ImVec4 mReferenceGridColor{0.2f, 1.f, 0.2f, 1.f};
    /// grid line thickness in screen pixels
    float mReferenceGridThickness{1.f};
    /// grid line opacity (separate from the image opacity)
    float mReferenceGridAlpha{0.75f};
    /// grid origin offset in image pixels: Alt-drag on the image shifts
    /// the whole grid, for reference backgrounds that do not start at the
    /// game's origin
    ImVec2 mReferenceGridOffset{0.f, 0.f};
    /// true while the grid is being Alt-dragged around
    bool mReferenceGridDragging{false};
    /// ruler tool: while enabled, a click-drag on the image draws a
    /// measurement line with its pixel length and the pixel angle from
    /// the ground (horizontal); the measurement stays visible until the
    /// next click starts a new one
    bool mReferenceRulerEnabled{false};
    /// true while the ruler line is being dragged out
    bool mReferenceRulerDragging{false};
    /// true once a measurement exists (kept until the next drag starts)
    bool mReferenceRulerValid{false};
    /// ruler endpoints in reference-image pixels
    ImVec2 mReferenceRulerStart{0.f, 0.f};
    ImVec2 mReferenceRulerEnd{0.f, 0.f};

    /// loads the reference image from a file path (logs on failure)
    void loadReferenceImage(const std::string& path);
    /// draws the reference-image window (called while the editor is open)
    void drawReferenceImageWindow();

    /// perspective-tile blockout generator: parameter window that renders
    /// the solid-colour cabinet-projection tileset into
    /// assets/scenes/tilesets/ and registers it as a normal tileset
    /// (paint it with the tile tools; params persist in the settings json)
    void drawPerspectiveTilesWindow();
    /// live kit + assembled plate + assembled wall/pillar previews
    /// with orange hover marking (shared by the Perspective tiles
    /// window and the tile collision editor when a perspective
    /// kit is selected there); \p markKitCol/\p markKitRow mark that
    /// kit tile in the previews even when the mouse is elsewhere
    /// (e.g. the tile hovered in the collision editor's tile grid).
    /// Renders nothing for a non-kit tileset.
    void drawPerspectiveKitPreviews(const std::string& tilesetId,
                                    int markKitCol = -1,
                                    int markKitRow = 0);
    /// writes the current perspective-tile params into the tileset png +
    /// sidecar, refreshes it in the registry and hands it to the brush
    void generatePerspectiveTileset();
    bool mShowPerspectiveTiles{false};
    bool mPerspectiveAutoGenerate{false};
    RyuSuite::PerspectiveTileGenerator::Params mPerspectiveParams;
    /// id of the last saved permanent snapshot (frozen tileset copy)
    std::string mPerspectiveSnapshotId;

    /// perspective paint mode: a TilePlacer drag paints a WHOLE
    /// perspective structure - the tool picks the correct kit tile
    /// for every cell of the dragged region (near/far end of the top
    /// band, seams, front faces). Plates, walls and pillars come from
    /// the SAME kit, cover whole cells and therefore share its angle
    /// and depth AND abut on the grid
    bool mPlatePaintActive{false};
    /// what a perspective drag paints: a plate (top band + one
    /// thickness row), a wall (top band + a stack of loopable 2D wall
    /// surface rects) or a pillar (top band + the plate front face as
    /// a shaft, i.e. a closed quader)
    enum class PerspectivePaint { Plate, Wall, Pillar };
    PerspectivePaint mPerspectivePaint{PerspectivePaint::Plate};
    /// wall/pillar paint: front rows below the top band; a drag past
    /// them extends the face further down (whichever is larger wins)
    int mWallPaintRows{3};
    /// pillar paint: shaft width in grid cells (1 = the narrowest
    /// column)
    int mPillarWidthCells{2};
    /// object-list group name of the current perspective paint mode
    const char* perspectiveGroupName() const;
    /// perspective direction of plate painting: sheared right uses
    /// the kit's MIRRORED columns, sheared left the base ones
    bool mPlatePaintRightLean{false};
    /// plate paint: width of the painted plate in grid cells; the
    /// clicked cell is its top-left cell and a drag extends it
    int mPlatePaintWidthCells{1};
    /// grid cell the plate stroke started in (top band anchor)
    sf::Vector2i mPlateStrokeAnchorCell{0, 0};
    /// repaints the perspective structure of the current stroke
    /// (anchor cell .. \p currentCell) with the correct kit tiles - a
    /// plate, a wall or a pillar, see mPerspectivePaint; erases the
    /// tiles the stroke placed so far first, so it follows the drag
    /// live
    void paintPerspectiveStroke(const sf::Vector2i& currentCell);
    /// id of the PARAMETER-BAKED copy of the current perspective kit
    /// (deterministic id from the params); generates the png+sidecar
    /// on first use. ALL painting happens on the baked copy so
    /// already-painted tiles never re-skin when the working
    /// parameters change later. Empty string on failure.
    std::string ensureBakedPerspectiveTileset();

    /// optional persistence hook (see setLayoutSaveHook)
    std::function<void()> mLayoutSaveHook;

    /// zoom the editor panels dock against: the effective (window-adapted)
    /// scene zoom, so panels dock to the scene edge that is really shown
    float dockZoom() const;

    /// undo/redo record: state of one scene object before/after an edit,
    /// addressed by level + index into the level's sceneObjects vector;
    /// kind == Delete/Add entries use the states to re-insert or remove
    /// the object itself (STRG+Z also restores deleted objects)
    struct UndoEntry
    {
        enum class Kind { Edit, Delete, Add, StrokeAdd, StrokeDelete };
        ELevel level;
        int index;
        Kind kind;
        SceneObjectPhysicsParameters before;
        SceneObjectPhysicsParameters after;
        /// tile strokes: one entry per drag, n objects;
        /// StrokeAdd: indices ascending = stroke base + k (tail objects);
        /// StrokeDelete: indices/params in ORIGINAL removal order (descending
        /// indices, so each index is valid in the list state of its time)
        std::vector<int> strokeIndices;
        std::vector<SceneObjectPhysicsParameters> strokeParams;
        /// replace-mode strokes also remove objects (recorded in their
        /// original removal order, like StrokeDelete)
        std::vector<int> strokeRemovedIndices;
        std::vector<SceneObjectPhysicsParameters> strokeRemovedParams;
    };

    /// one object removed during a tile-erase stroke (its removal-time index
    /// + its complete state, needed to re-insert it on undo)
    struct StrokeRemoved
    {
        int index;
        SceneObjectPhysicsParameters params;
    };

    void switchLevel(ELevel level);
    void addObject();
    void deleteObject();
    /// deletes the multi-selection (DEL key), falling back to the single
    /// selected object; one undo entry per removed object
    void deleteSelectedObjects();
    /// applies the texture edit buffers (id + tile) to \p index of the
    /// selected level; one undoable Edit entry, recreates the body
    void applyTextureEditTo(int index);
    /// shifts one object of the multi-selection by the position fields'
    /// delta (undoable, one entry per object - like applyTextureEditTo)
    void applyPositionShiftTo(int index, const sf::Vector2f& deltaPx);
    /// applies the group-transform fields to every object of the
    /// multi-selection (position offset + size multiplicators), one
    /// undoable entry per object, then resets the fields
    void applyGroupTransform();
    /// pushes the multi-selection's body ids into the renderer highlight
    void syncMultiSelectionHighlight();
    /// per-tile collision of a (semantic-resolved) tile -> hull parts
    /// (meters, body-local); empty = the default full-cell box.\n    /// \p hasPhysics is set false for collision kind None
    std::vector<std::vector<b2Vec2>> collisionPartsFor(
        const std::string& textureId, int tileCol, int tileRow,
        const sf::Vector2f& objectSizePx, bool& hasPhysics) const;
    /// tile collision editor window: per-tile collision overrides stored
    /// in the tileset sidecar json (full box, no collision, sub-rect or\n    /// convex parts for edge tiles like ground->wall transitions)
    void drawTileCollisionEditor();
    void applyEdits();
    void saveLevel();
    /// edit-buffers from the MAIN CHARACTER physics body (list pseudo-entry)
    void syncCharEditBuffers();
    
    // snapping helpers
    void applySnapping(sf::Vector2f& positionPx, const sf::Vector2f& sizePx) const;
    void setSnapDirectionVertical(bool up);
    void setSnapDirectionHorizontal(bool left);

    /// selection-mode (see class comment)
    int resizeHandleAt(const sf::Vector2f& mouseWorldPosPx) const;
    /// rotate-mode: index of the rotation marker under the cursor, -1 = none
    int rotateMarkerAt(const sf::Vector2f& mouseWorldPosPx) const;
    /// rotate-mode: true if the cursor is on the pivot point marker
    bool pivotMarkerAt(const sf::Vector2f& mouseWorldPosPx) const;
    bool insideSelectedObject(const sf::Vector2f& mouseWorldPosPx) const;
    /// world-space position of the pivot of the selected object
    sf::Vector2f selectedPivotWorldPx() const;
    /// pushes the pivot marker (world px) to the renderer
    void updatePivotMarker();
    void beginDrag(DragMode mode, int handle,
                   const sf::Vector2f& mouseWorldPosPx);
    void updateDrag(const sf::Vector2f& mouseWorldPosPx);
    void endDrag();
    void exitSelectionMode();
    void syncEditBuffersFromSelection();
    /// undo/redo internals
    void pushUndoEntry(const UndoEntry& entry);
    /// restores an entry's before/after state and recreates the body;
    /// returns false when the entry no longer matches the level data
    bool applyUndoState(const UndoEntry& entry, bool redoState);
    /// removes the object at \p index (structural undo step); keeps the
    /// remaining undo entries aligned via adjustUndoIndicesForRemoval
    bool removeSceneObjectAtIndex(ELevel level, int index);
    /// re-inserts \p params at \p index (undo of a delete / redo of an add)
    bool reinsertSceneObject(ELevel level, int index,
                             const SceneObjectPhysicsParameters& params);
    /// object at \p index is gone: older entries shift up, entries of the
    /// removed object die with it (its pre-delete state is kept in the
    /// Delete entry itself)
    void adjustUndoIndicesForRemoval(ELevel level, int index);
    /// an object was re-inserted at \p index: entries at/above it shift down
    void adjustUndoIndicesForInsertion(ELevel level, int index);
    /// true when the two states differ in any editable field
    bool objectStatesDiffer(const SceneObjectPhysicsParameters& lhs,
                            const SceneObjectPhysicsParameters& rhs) const;
    /// opens the rename window for the object list row \p index
    void beginRename(int index);
    /// small modal window: rename the object (double-click in the list)
    void drawRenameWindow();
    /// creates a new object group with a unique name derived from
    /// \p baseName and returns its id
    std::string createObjectGroup(const std::string& baseName);
    /// removes the group from the level's group list; member objects fall
    /// back to ungrouped (their group id is cleared)
    void deleteObjectGroup(const std::string& groupId);
    /// moves the dragged row (and, when the row is part of it, the whole
    /// multi-selection) into \p groupId ("" = ungrouped)
    void moveRowsToGroup(int draggedIndex, const std::string& groupId);
    /// small modal window: rename an object group
    void drawGroupRenameWindow();
    /// opens the rename window for the group \p groupId
    void beginGroupRename(const std::string& groupId);
    /// indices of the level's objects that belong to \p groupId
    std::vector<int> groupMemberIndices(const std::string& groupId) const;
    /// axis-aligned bounding box (world px) over the given object rows
    sf::FloatRect groupBBox(const std::vector<int>& indices) const;
    /// gathers the rows the current selection acts on: the members of
    /// every selected group, else the row multi-selection, else the
    /// single selected row (ascending, unique)
    std::vector<int> selectionActionIndices() const;
    /// bakes the current selection (selected groups, else the row
    /// multi-selection, else the selected row) into ONE object with ONE
    /// new texture: the members' sprites are rendered into a new png
    /// (assets/scenes/objects/), the members are deleted and replaced by
    /// a single collision-free object; a reuse json is written to
    /// assets/objects/ so the baked object can be loaded again. \p name
    /// becomes the object name AND the png/json file name (empty = the
    /// default name, see defaultBakeName); a name dialog asks for it
    /// (see drawBakeNameWindow)
    void bakeSelectionToObject(const std::string& name = "");
    /// pre-filled name suggestion for the bake dialog: the primary
    /// selected group's display name, else "baked" (sanitized)
    std::string defaultBakeName() const;
    /// small modal window asking for the baked object's name (Enter/OK
    /// starts the bake, ESC/Cancel aborts); opened by every bake action
    void drawBakeNameWindow();
    /// loads a baked-object json (see bakeSelectionToObject) back into
    /// the level as a new collision-free object
    void loadBakedObject(const std::string& jsonPath);
    /// removes the tile colliders (hasPhysics + collision parts) of the
    /// current selection; the bodies are recreated collision-free, the
    /// sprites stay untouched; one undoable Edit entry per object
    void removeCollidersOfSelection();
    /// duplicates the current selection (selected groups, else the row
    /// multi-selection, else the selected row): each object is copied,
    /// shifted by one grid cell, renamed "<name>_copy" and appended to
    /// the level (one undoable Add entry per duplicate); the duplicates
    /// become the new selection
    void duplicateSelection();
    /// selects ("" = deselects) a group in the object list: all members
    /// get the multi-selection highlight and scene presses transform the
    /// whole group at once
    void selectGroup(const std::string& groupId);
    /// ctrl-click on a group header: adds/removes the group to/from the
    /// multi-group selection (transform/delete act on every selected
    /// group's members at once)
    void toggleGroupSelection(const std::string& groupId);
    /// drops the whole (multi-)group selection
    void clearGroupSelection();
    /// true when \p groupId is part of the multi-group selection
    bool isGroupSelected(const std::string& groupId) const;
    /// union of the member rows of ALL selected groups (ascending, unique)
    std::vector<int> selectedGroupsMemberIndices() const;
    /// group transforms: press/move/release applying move, resize and
    /// rotate to every member of the selected group in one drag
    void beginGroupDrag(DragMode mode, int handle,
                        const sf::Vector2f& mouseWorldPosPx);
    void updateGroupDrag(const sf::Vector2f& mouseWorldPosPx);
    void endGroupDrag();
    /// scene overlay of a selected group: bbox outline + resize handles
    /// (resize tool) / pivot marker (rotate tool)
    void drawGroupSelectionOverlay();
    /// create-level window: name input, creates an empty level (floor only,
    /// character centered) in the next free level slot
    void drawCreateLevelWindow();
    /// creates level \p name in the next free slot; returns false when no
    /// slot is free or the name is empty
    bool createLevelFromName(const std::string& name);
    /// editor-settings window (undo steps, settings file)
    void drawEditorSettings();
    /// tileset cleanup: collects the concrete tileset ids every level
    /// json references (semantic ids resolved to their mapping) - the
    /// keep-set of the cleanup
    std::set<std::string> usedTilesetIds() const;
    /// scans assets/scenes/tilesets for pngs no level uses (png + json
    /// sidecar) and opens the confirm window
    void beginCleanupTilesets();
    /// confirm window: lists the unused files, Delete removes them and
    /// reloads the texture registry
    void drawCleanupTilesetsWindow();
    /// scene summary window: object counts of the selected level
    /// (static/dynamic, physics/decorative, per group) and the used
    /// tilesets/whole images with per-texture object + tile usage -
    /// the overview for later refinements
    void drawSummaryWindow();
    bool mShowSummary{ false };
    /// texture whose summary row was clicked (row highlight); the click
    /// itself multi-selects the objects using it
    std::string mSummaryMarkedTexture;
    /// editor-only state of the cleanup window: unused files to delete
    bool mShowCleanupTilesets{ false };
    std::vector<std::string> mCleanupUnusedFiles;
    void saveEditorSettings();
    void loadEditorSettings();
    void drawSelectionModeHud();
    void drawToolSidebar();
    void drawGridControls();
    /// per-layer parallax sliders + camera preview pan (level data is
    /// persisted in the level JSON root "parallax" key on save)
    void drawParallaxControls();
    void switchTool(Tool tool);
    /// plain click in the game view without a transform tool: selects the
    /// object under the cursor (list row + edit buffers + fill highlight)
    void selectObjectAt(const sf::Vector2f& mouseWorldPosPx);
    /// indices of the level's objects whose (rotated) world AABB
    /// intersects \p rect (px); used by the rubber-band selection
    std::vector<int> objectsIntersectingRect(const sf::FloatRect& rect) const;
    /// right click in the game view opens the tools menu at the cursor
    void openToolContextMenu(const sf::Vector2i& screenPosPx);
    /// the tools context window (resize/rotate/undo/redo)
    void drawToolContextMenu();
    void drawObjectDetails(SceneObjectPhysicsParameters *object);

    // tile placement tools (TilePlacer/TileRemover): the active tile brush is
    // the current texture edit buffer (tileset id + tile coordinates)

    /// world-pixel cell index under the cursor (grid cell coordinates)
    sf::Vector2i tileCellAt(const sf::Vector2f& posPx) const;
    /// world-pixel center of a grid cell
    sf::Vector2f tileCellCenterPx(const sf::Vector2i& cell) const;
    /// syncs the grid overlay cell size to the current brush tile + shows it
    void syncTileGridToBrush();
    /// the cell size the grid OVERLAY shows: always the painting grid
    /// the strokes snap to (mGridCell*, kept in sync with the brush
    /// tile by syncTileGridToBrush, also in perspective paint mode)
    sf::Vector2f gridOverlayCellSize() const;
    /// begins a paint/erase stroke (left/right button resp.)
    void beginTileStroke(bool erase, const sf::Vector2f& posPx);
    /// paints/erases every grid cell on the line posPx..prevPx (drag)
    void updateTileStroke(const sf::Vector2f& posPx);
    /// commits the stroke as ONE undo entry (paint = n appended objects,
    /// erase = n removed objects; n == 0 pushes nothing)
    void endTileStroke();
    /// places one tile object into the cell under \p posPx
    void placeTileAt(const sf::Vector2f& cellCenterPx);
    /// erases the tile-sized objects of the cell under \p posPx
    void eraseTileAt(const sf::Vector2f& cellCenterPx);
    /// texture picker window: registry thumbnails (whole images + tilesets)
    /// with a magnified hover preview; picking applies the edit directly
    void drawTexturePicker();
    /// thumbnail of the current texture edit buffer (picker button face)
    void drawTexturePreview(const sf::Vector2f& size);

    // scene collider tool (ColliderPlacer): invisible collision polygons
    // drawn directly into the game view; the polygon-net interaction
    // (pick/drag/draw/extend) is shared with the tile collision editor

    /// per-frame overlay + HUD of the collider tool (net via the ImGui
    /// foreground draw list, actions in a small window)
    void drawSceneColliderTool();
    /// scene overlay of EVERY collider while the collider tool is
    /// active: the self-drawn invisible colliders (red) AND the tile/
    /// object colliders (cyan: authored polygon parts or the default
    /// box), so their location is visible at a glance
    void drawColliderOverlay();
    /// game-view mouse input of the collider tool (press = pick
    /// node/select collider/start a new collider, drag = move node,
    /// release = save/commit the new collider)
    void handleColliderToolMouse(const sf::Event& event,
                                 const sf::Vector2f& mouseWorldPosPx);
    /// writes the working net back into its scene object (re-centered on
    /// the net's bounding box) and recreates the physics body
    void saveColliderToolParts();
    /// selects the invisible collider under \p posPx (hit-test on the
    /// body rects); false = none there
    bool selectColliderAt(const sf::Vector2f& posPx);
    /// loads the scene object \p index into the working net (world px)
    void loadColliderEdit(int index);
    /// drops the tool selection (working net + drag state)
    void exitColliderEdit();
    /// creates a new invisible collider covering the dragged rect
    void createColliderBetween(const sf::Vector2f& aPx,
                               const sf::Vector2f& bPx);

    World* mWorld;
    ELevel mSelectedLevel;
    /// index into the selected level's sceneObjects vector, -1 = none
    int mSelectedIndex;
    /// selection-change detection so edit buffers are only re-synced on switch
    int mLastSelectedIndex;
    /// shift-click rows of the object list (Indices ascending); empty = none,
    /// a plain click clears it again
    std::vector<int> mMultiSelectedIndices;
    /// group-transform edit fields (relative, shown with an active
    /// multi-selection): offset shifts every selected object, the
    /// factors scale its size; they reset after every application
    float mGroupOffsetX{ 0.f };
    float mGroupOffsetY{ 0.f };
    float mGroupScaleX{ 1.f };
    float mGroupScaleY{ 1.f };
    /// anchor row of shift-click range selections (the last plain
    /// click); shift-click selects anchor..clicked row
    int mMultiSelectAnchorIndex{ -1 };
    /// scrolls the object list to the selected row on the next list pass
    /// (set when the selection was changed from the scene view / arrows)
    bool mScrollListToSelection;
    /// ruler tool overlay: the measured line + its label, drawn into the
    /// ImGui foreground draw list while the ruler tool is active
    void drawRulerOverlay();
    /// ruler tool state (world px): LMB drag opens the measurement, it
    /// stays visible until the next drag starts a new one
    sf::Vector2f mRulerStartPx{ 0.f, 0.f };
    sf::Vector2f mRulerEndPx{ 0.f, 0.f };
    bool mRulerDragging{ false };
    bool mRulerValid{ false };
    /// rubber-band selection in the game view (no transform tool): a
    /// left drag on empty space opens a selection rectangle (same
    /// drag-open as the collider tool); on release every intersecting
    /// object joins the row multi-selection (CTRL adds to an existing
    /// selection instead of replacing it)
    bool mRubberBandActive{ false };
    sf::Vector2f mRubberBandStartPx{ 0.f, 0.f };

    // edit buffers of the currently selected object
    std::string mEditName;
    bool mEditIsDynamic;
    bool mEditHasPhysics;
    /// scene-texture registry id of the object (empty = none)
    std::string mEditTextureId;
    /// tile of a tileset texture (-1/-1 = whole image)
    int mEditTileCol;
    int mEditTileRow;
    int mEditEntityType;
    int mEditLayer;
    float mEditPositionX;
    float mEditPositionY;
    float mEditWidth;
    float mEditHeight;
    float mEditAngle; /// degrees, editor-facing (radians in the physics world)
    /// visual-only sprite offset (px; meters in the physics world)
    float mEditVisualOffsetX;
    float mEditVisualOffsetY;

    // drag state; the Select tool gates all selection interactions
    DragMode mDragMode;
    Tool mActiveTool;
    int mDragHandle;
    /// object center px at drag start (position + size for the resize math)
    sf::Vector2f mDragStartCenterPx;
    sf::Vector2f mDragStartSizePx;
    /// object rotation (rad) at drag start; resize math runs in the local
    /// (unrotated) object frame and re-rotates the result with it
    float mDragStartRotation;
    /// handle center at drag start (needed for live resize math)
    sf::Vector2f mDragHandleStartPx;
    /// final geometry of the running resize drag (committed on release)
    sf::Vector2f mLastPreviewCenterPx;
    sf::Vector2f mLastPreviewSizePx;
    // rotate-mode state: pivot offset in the unrotated object frame (px,
    // relative to the object center; 0 = center), the world-space pivot
    // captured at drag start and the angles a rotate-drag started with
    sf::Vector2f mPivotOffsetPx;
    sf::Vector2f mRotateStartPivotPx;
    float mRotateStartMouseAngle;
    float mRotateStartObjectAngle;
    b2BodyId mSelectedBodyId;
    b2BodyId mHoveredBodyId;

    // grid-mode overlay (for later tile/tileset creation); pushed to the
    // renderer on every change so the grid updates live
    bool mShowGrid;
    int mGridCellWidth;
    int mGridCellHeight;
    int mGridColorIndex;

    // snapping settings: only one per dimension can be active
    bool mSnapUp;
    bool mSnapDown;
    bool mSnapLeft;
    bool mSnapRight;

    /// the "MainCharacter" pseudo-entry of the object list is selected
    /// (moves the character body; mutually exclusive with the object rows)
    bool mMainCharRowSelected;

    // undo/redo: at most mMaxUndoSteps recorded edits; every new edit
    // invalidates the redo stack
    std::deque<UndoEntry> mUndoStack;
    std::deque<UndoEntry> mRedoStack;
    int mMaxUndoSteps;
    /// object state captured at drag start (pushed on endDrag into the
    /// undo stack when the drag actually changed the object)
    SceneObjectPhysicsParameters mDragUndoSnapshot;
    int mDragUndoIndex;
    bool mDragUndoValid;

    // rename window (double-click on an object list row)
    char mRenameBuffer[64];
    // bake-name window: asks for the name of the object about to be
    // baked (object name + png/json file name)
    bool mShowBakeNameWindow{ false };
    char mBakeNameBuffer[64];
    int mRenameIndex;
    bool mRenameActive;

    // editor-only object groups of the selected level (id, display name):
    // pure list organization, no scene/physics representation; loaded per
    // level in switchLevel, written to the level JSON in saveLevel
    RyuLevel::ObjectGroups mObjectGroups;
    // group rename window state (empty id = window closed)
    std::string mGroupRenameId;
    char mGroupRenameBuffer[64];
    // group of the CURRENT tile paint stroke: a new group is created per
    // stroke (press .. release) and every placed tile joins it
    std::string mPaintStrokeGroupId;
    // group selected in the object list ("" = none): scene drags then
    // transform every member of the group at once
    std::string mSelectedGroupId;
    // ctrl-click multi-selection of groups (mSelectedGroupId is the last
    // clicked / primary one): transforms and the delete/bake/collider
    // actions act on the members of ALL selected groups at once
    std::vector<std::string> mSelectedGroupIds;
    // group the (single) "group actions" popup acts on (right-click on a
    // group header stores it before the popup opens)
    std::string mGroupActionId;
    // group drag state: per-member snapshots (undo + live math), member
    // row indices and body ids at drag start
    std::vector<SceneObjectPhysicsParameters> mGroupDragStarts;
    std::vector<int> mGroupDragIndices;
    std::vector<b2BodyId> mGroupDragBodyIds;
    /// drag start in world px (move delta) + group bbox at drag start
    sf::Vector2f mGroupDragStartMousePx;
    sf::FloatRect mGroupDragStartBBox;
    /// rotate: fixed pivot (bbox center) + mouse angle at drag start
    sf::Vector2f mGroupRotatePivotPx;
    float mGroupRotateStartMouseAngle{0.f};
    /// resize: live scale factor per axis (committed in endGroupDrag)
    sf::Vector2f mGroupDragScale{ 1.f, 1.f };

    // texture picker window (open from the object details)
    bool mShowTexturePicker;

    // create-level window (level combo's '+ create' button)
    bool mShowCreateLevel;
    char mNewLevelName[64];

    // tile stroke state (TilePlacer left=paint/right=erase, TileRemover erase)
    bool mTileStrokeActive;
    bool mTileStrokeErase;
    sf::Vector2f mTileStrokePrevPosPx;
    bool mTileStrokePrevValid;
    std::vector<int> mTileStrokeIndices;
    std::vector<SceneObjectPhysicsParameters> mTileStrokePlacedParams;
    std::vector<StrokeRemoved> mTileStrokeRemoved;
    /// brush-cell preview in the game view (orange overlay, updateTileStroke)
    bool mShowTileBrushPreview;
    /// when on, place strokes first replace the tile-sized objects of
    /// the painted cell; tiles are always placed, also over objects on
    /// other layers (big geometry is never replaced)
    bool mReplaceTiles;

    // tile collision editor state (window + working buffers)
    bool mShowTileCollisionEditor;
    std::string mCollisionTilesetId;
    int mCollisionCol;
    int mCollisionRow;
    /// working hull parts of the edited tile (tile-local px)
    std::vector<std::vector<sf::Vector2f>> mCollisionPartsWorking;
    /// which tile the working parts belong to ("id/col/row"); a mismatch
    /// reloads them from the sidecar override
    std::string mCollisionEditKey;
    /// a tile of the grid is clicked (selected): its collision shows and
    /// is editable; the editor window pins itself while this is true
    bool mCollisionTileSelected;
    /// vertex drag state of the magnified preview: part/vertex (-1 = none)
    int mTileDragPart;
    int mTileDragVertex;
    /// part of the last hovered/dragged node ("+ node" extends it)
    int mTileLastPart;
    /// zoom multiplier of the magnified tile preview (1x = fit into the
    /// preview area), driven by the slider in the collision editor
    float mCollisionPreviewZoom{1.f};
    /// scene collider tool state: index of the edited invisible collider
    /// (-1 = none selected)
    int mColliderObjectIndex{ -1 };
    /// working net of the edited collider (world px, absolute)
    std::vector<std::vector<sf::Vector2f>> mColliderPartsWorking;
    /// LMB drag-open of a new collider: drag start in world px
    bool mColliderCreating{ false };
    sf::Vector2f mColliderCreateStartPx;
    /// node drag state of the scene collider net (separate from the tile
    /// collision editor's so both never mix up their drags)
    int mColliderDragPart{ -1 };
    int mColliderDragVertex{ -1 };
    /// part of the last touched node ("+ node" extends it)
    int mColliderLastPart{ 0 };
    /// object selection ("textureId/col/row") the collision editor last
    /// adopted its tileset/tile from; a change re-syncs the editor to the
    /// tile of the object selected in the level editor list
    std::string mCollisionSyncKey;

    // parallax factors of the selected level (Background, Ground1,
    // Foreground) + camera preview offset (parallax pan preview)
    float mParallax[3];
    sf::Vector2f mCameraPreviewOffsetPx;
    /// parallax buffers must re-sync from the renderer when the editor
    /// (re-)opens (the level may have been changed/saved in between)
    bool mParallaxSyncNeeded;

    // editor settings window + persistent settings file
    bool mShowEditorSettings;
    char mSettingsPath[128];

    // tools context menu (right click in the game view): screen-space
    // position + window rect (to keep clicks off the menu from closing it)
    bool mShowToolContextMenu;
    int mContextMenuPosX;
    int mContextMenuPosY;
    float mContextMenuLeft;
    float mContextMenuTop;
    float mContextMenuWidth;
    float mContextMenuHeight;
};

} // namespace RyuLevel
