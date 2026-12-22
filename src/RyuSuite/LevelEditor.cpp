#include <RyuSuite/LevelEditor.h>

#include <Ryu/Core/World.h>
#include <Ryu/Physics/Physics.h>
#include <Ryu/Core/AssetIdentifiers.h>
#include <Ryu/Scene/LevelData.h>
#include <Ryu/Core/Utilities.h>
#include <Ryu/Core/Renderer.h>

#include <imgui.h>
#include <imgui-SFML.h>
#include <fmt/core.h>
#include <cstdio>
#include <nlohmann/json.hpp>

#include <SFML/Graphics/RectangleShape.hpp>
#include <SFML/Graphics/RenderTexture.hpp>
#include <SFML/Graphics/Sprite.hpp>
#include <SFML/Window/Event.hpp>
#include <SFML/Window/Mouse.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <map>
#include <numeric>
#include <regex>
#include <filesystem>
#include <optional>
#include <deque>
#include <fstream>
#include <string>
#include <vector>

namespace RyuLevel
{

namespace
{

constexpr int kNumBodyTypes = 2;
const char *kBodyTypeNames[kNumBodyTypes] = { "Static", "Dynamic" };

/// editor layout: the scene occupies this native-resolution region in the
/// top-left corner of the enlarged editor window (matches
/// Game::applyLetterboxView); the editor widgets live in the margins around it
constexpr float kCanvasWidth = 640.f;
constexpr float kCanvasHeight = 360.f;

/// width of the tools panels (sidebar + right-click menu): widens them so
/// the whole tool text stays readable
constexpr float kToolsPanelWidth = 230.f;

/// free space the layout keeps around the zoomed scene so the main editor
/// window (right) and the tool sidebar / HUD (below) stay on screen
constexpr float kMinPanelMarginX = 380.f;
constexpr float kMinPanelMarginY = 260.f;

constexpr int kNumEntityTypes = 2;
const char *kEntityTypeNames[kNumEntityTypes] = { "None", "Climbable" };

/// bakes a name that may contain arbitrary characters into a safe
/// texture/file id: lower-case letters/digits stay, everything else
/// becomes '_'; empty result falls back to "baked"
std::string sanitizeBakedName(const std::string& name)
{
    std::string sanitized;
    for (const char c : name)
    {
        sanitized += std::isalnum(static_cast<unsigned char>(c))
            ? static_cast<char>(std::tolower(static_cast<unsigned char>(c)))
            : '_';
    }
    return sanitized.empty() ? std::string("baked") : sanitized;
}

/// resize handles: 4 corners + 4 edge midpoints; masks apply per axis
struct ResizeHandle
{
    sf::Vector2f relativePos; /// -1/0/1 per axis, relative to center/half-size
    int maskX; /// resize direction on the x axis
    int maskY;
};

constexpr int kNumHandles = 8;
constexpr float kHandleSize = 4.f;      /// px, visual size of one handle
constexpr float kHandleHitRadius = 6.f; /// px, click tolerance
constexpr float kMinObjectSize = 4.f;   /// px
/// group transform: press tolerance around the group bbox (world px)
constexpr float kGroupPressTolerance = 6.f;

constexpr ResizeHandle kHandles[kNumHandles] = {
    {{-1.f, -1.f}, -1, -1}, {{0.f, -1.f}, 0, -1}, {{1.f, -1.f}, 1, -1},
    {{-1.f, 0.f}, -1, 0}, {{1.f, 0.f}, 1, 0},
    {{-1.f, 1.f}, -1, 1}, {{0.f, 1.f}, 0, 1}, {{1.f, 1.f}, 1, 1},
};

/// minimum side length so corner + midpoint markers fit next to each
/// other (must match the renderer's kMarkerFootprint)
constexpr float kMarkerFootprint = 12.f;
/// rotate-mode: 4 corner markers (arcs around the corners), hit tolerance
constexpr float kRotateMarkerHitRadius = 8.f;
/// rotate-mode: hit tolerance of the pivot-point marker
constexpr float kPivotHitRadius = 7.f;

/// rotates a local offset (unrotated object frame) by \p angleRad (world px)
sf::Vector2f
rotateOffset(const sf::Vector2f& localPx, float angleRad)
{
    const float c = std::cos(angleRad);
    const float s = std::sin(angleRad);
    return { localPx.x * c - localPx.y * s, localPx.x * s + localPx.y * c };
}

/// angle (radians) of a 2d vector, used for the rotate-drag math
float
vectorAngle(const sf::Vector2f& v)
{
    return std::atan2(v.y, v.x);
}

/// mouseover tooltip of the last ImGui item (call right after the widget):
/// texture id + rendered size in pixels (tile size + full image size
/// when \p col/\p row address a tile of a tileset)
void
textureSizeTooltip(const SceneTextureRegistry& registry,
                   const std::string& id, int col, int row)
{
    if (not ImGui::IsItemHovered()) { return; }
    const sf::Texture* texture = registry.texture(id);
    if (texture == nullptr)
    {
        ImGui::SetTooltip("%s\n(not found)", id.c_str());
        return;
    }
    const sf::Vector2u image = texture->getSize();
    const sf::IntRect rect = registry.textureRect(id, col, row);
    const auto* info = registry.tileset(id);
    if (col >= 0 and info != nullptr)
    {
        // collision state of this tile from the sidecar overrides
        // (hover only - the collision editor is the place to author them)
        const auto* collision = registry.tileCollision(id, col, row);
        std::string collisionText = "no collider (default)";
        if (collision != nullptr)
        {
            if (collision->kind
                == SceneTextureRegistry::TileCollision::Kind::None)
            {
                collisionText = "no collider";
            }
            else if (collision->kind
                     == SceneTextureRegistry::TileCollision::Kind::Rect)
            {
                collisionText = "1 rect collider";
            }
            else
            {
                collisionText = fmt::format("{} polygonal colliders",
                                            collision->polygons.size());
            }
        }
        ImGui::SetTooltip(
            "%s [%d,%d]\ntile: %dx%d px (grid %dx%d)\nimage: %ux%u px\n%s",
            id.c_str(), col, row, rect.size.x, rect.size.y,
            info->columns, info->rows, image.x, image.y,
            collisionText.c_str());
    }
    else
    {
        ImGui::SetTooltip("%s\n%dx%d px",
                         id.c_str(), rect.size.x, rect.size.y);
    }
}

/// convexity check across hull parts (shared by the tile collision editor
/// and the scene collider tool): returns the index of the first concave or
/// degenerate part, -1 when every part is a valid convex polygon (Box2D
/// only accepts convex hulls, a concave net would silently become its
/// convex hull)
int
concavePartIndex(const std::vector<std::vector<sf::Vector2f>>& parts)
{
    for (std::size_t p = 0; p < parts.size(); ++p)
    {
        const auto& part = parts.at(p);
        if (part.size() < 3) { return static_cast<int>(p); }
        int sign = 0;
        for (std::size_t k = 0; k < part.size(); ++k)
        {
            const sf::Vector2f& a = part.at(k);
            const sf::Vector2f& b = part.at((k + 1) % part.size());
            const sf::Vector2f& c = part.at((k + 2) % part.size());
            const float cross = (b.x - a.x) * (c.y - b.y)
                - (b.y - a.y) * (c.x - b.x);
            if (std::abs(cross) < 0.001f) { continue; }
            const int crossSign = cross > 0.f ? 1 : -1;
            if (sign == 0) { sign = crossSign; }
            else if (sign != crossSign) { return static_cast<int>(p); }
        }
    }
    return -1;
}

/// inserts a node at the midpoint of the longest edge (shared node-add of
/// both net editors); no-op at the 8-node limit of Box2D polygons
void
insertNodeOnLongestEdge(std::vector<sf::Vector2f>& part)
{
    if (part.size() >= 8) { return; }
    std::size_t bestEdge = 0;
    float bestLength = -1.f;
    for (std::size_t k = 0; k < part.size(); ++k)
    {
        const sf::Vector2f& a = part.at(k);
        const sf::Vector2f& b = part.at((k + 1) % part.size());
        const float length = (b.x - a.x) * (b.x - a.x)
            + (b.y - a.y) * (b.y - a.y);
        if (length > bestLength)
        {
            bestLength = length;
            bestEdge = k;
        }
    }
    const sf::Vector2f& a = part.at(bestEdge);
    const sf::Vector2f& b = part.at((bestEdge + 1) % part.size());
    part.insert(part.begin() + static_cast<long>(bestEdge) + 1,
                { std::round((a.x + b.x) / 2.f),
                  std::round((a.y + b.y) / 2.f) });
}

/// shared pick of the net node nearest to \p posLocalPx (the local space
/// of the net): nodes within \p radiusScreenPx (screen px, scaled into
/// local space) qualify, the closest wins; -1/-1 when none does
void
pickNetNode(const std::vector<std::vector<sf::Vector2f>>& parts,
            const sf::Vector2f& posLocalPx, float scale,
            float radiusScreenPx, int& partOut, int& vertexOut)
{
    partOut = -1;
    vertexOut = -1;
    float best = radiusScreenPx * radiusScreenPx;
    for (std::size_t p = 0; p < parts.size(); ++p)
    {
        const auto& part = parts.at(p);
        for (std::size_t v = 0; v < part.size(); ++v)
        {
            const sf::Vector2f& node = part.at(v);
            const float dx = (posLocalPx.x - node.x) * scale;
            const float dy = (posLocalPx.y - node.y) * scale;
            if (dx * dx + dy * dy <= best)
            {
                best = dx * dx + dy * dy;
                partOut = static_cast<int>(p);
                vertexOut = static_cast<int>(v);
            }
        }
    }
}

/// shared drag of a net node: moves it to \p posLocalPx (snapped to whole
/// local units, clamped to \p clampMin/\p clampMax); \p movedOut tells
/// whether the vertex actually changed (so the caller can save)
void
moveNetNode(std::vector<std::vector<sf::Vector2f>>& parts, int part,
            int vertex, const sf::Vector2f& posLocalPx,
            const sf::Vector2f& clampMin, const sf::Vector2f& clampMax,
            bool& movedOut)
{
    movedOut = false;
    if (part < 0 or vertex < 0 or part >= static_cast<int>(parts.size()))
    {
        return;
    }
    auto& node = parts.at(static_cast<std::size_t>(part))
                     .at(static_cast<std::size_t>(vertex));
    sf::Vector2f pos{ std::round(posLocalPx.x), std::round(posLocalPx.y) };
    pos.x = std::clamp(pos.x, clampMin.x, clampMax.x);
    pos.y = std::clamp(pos.y, clampMin.y, clampMax.y);
    if (node != pos)
    {
        node = pos;
        movedOut = true;
    }
}

/// shared draw of an editable collision net: green polygon outlines with
/// yellow node handles; the hovered node gets a halo ring and grows, the
/// dragged one stays enlarged. \p originPx/\p scale map net-local px to
/// the coordinate space of \p drawList (window px or screen px)
void
drawNet(ImDrawList* drawList, const ImVec2& originPx, float scale,
        const std::vector<std::vector<sf::Vector2f>>& parts,
        int dragPart, int dragVertex, int hoverPart, int hoverVertex)
{
    auto screenOf = [&](const sf::Vector2f& v)
    {
        return ImVec2{ originPx.x + v.x * scale, originPx.y + v.y * scale };
    };
    for (const auto& part : parts)
    {
        if (part.size() < 2) { continue; }
        for (std::size_t k = 0; k < part.size(); ++k)
        {
            const sf::Vector2f a = part.at(k);
            const sf::Vector2f b = part.at((k + 1) % part.size());
            drawList->AddLine(screenOf(a), screenOf(b),
                              IM_COL32(0, 255, 0, 220), 2.f);
        }
    }
    for (std::size_t p = 0; p < parts.size(); ++p)
    {
        const auto& part = parts.at(p);
        for (std::size_t v = 0; v < part.size(); ++v)
        {
            const ImVec2 handle = screenOf(part.at(v));
            const bool hot = dragPart == static_cast<int>(p)
                and dragVertex == static_cast<int>(v);
            const bool hovered = hoverPart == static_cast<int>(p)
                and hoverVertex == static_cast<int>(v);
            if (hovered and not hot)
            {
                drawList->AddCircle(handle, 10.f,
                                    IM_COL32(255, 160, 0, 200), 12, 2.f);
            }
            drawList->AddCircleFilled(
                handle, hot ? 8.f : hovered ? 6.5f : 5.f,
                hot ? IM_COL32(255, 160, 0, 255)
                    : hovered ? IM_COL32(255, 200, 80, 255)
                              : IM_COL32(255, 255, 0, 255));
        }
    }
}

} // anonymous namespace

namespace
{

bool
bodyIdsEqual(const b2BodyId& lhs, const b2BodyId& rhs)
{
    return lhs.index1 == rhs.index1 && lhs.generation == rhs.generation
           && lhs.world0 == rhs.world0;
}

} // anonymous namespace (body ids)

Editor::Editor()
    : mWorld(nullptr)
    , mSelectedLevel(ELevel::Level2)
    , mSelectedIndex(-1)
    , mLastSelectedIndex(-1)
    , mEditName("new_object")
    , mEditIsDynamic(false)
    , mEditHasPhysics(true)
    , mEditTextureId("Grass")
    , mEditTileCol(-1)
    , mEditTileRow(-1)
    , mEditEntityType(0)
    , mEditLayer(1)
    , mEditPositionX(320.f)
    , mEditPositionY(180.f)
    , mEditWidth(64.f)
    , mEditHeight(16.f)
    , mEditAngle(0.f)
    , mEditVisualOffsetX(0.f)
    , mEditVisualOffsetY(0.f)
    , mDragMode(DragMode::None)
    , mDragHandle(-1)
    , mDragStartCenterPx({})
    , mDragStartSizePx({})
    , mDragStartRotation(0.f)
    , mDragHandleStartPx({})
    , mLastPreviewCenterPx({})
    , mLastPreviewSizePx({})
    , mPivotOffsetPx({})
    , mRotateStartPivotPx({})
    , mRotateStartMouseAngle(0.f)
    , mRotateStartObjectAngle(0.f)
    , mActiveTool(Tool::None)
    , mSelectedBodyId(b2_nullBodyId)
    , mHoveredBodyId(b2_nullBodyId)
    , mShowGrid(false)
    , mGridCellWidth(32)
    , mGridCellHeight(32)
    , mGridColorIndex(0)
    , mMainCharRowSelected(false)
    , mSnapUp(false)
    , mSnapDown(false)
    , mSnapLeft(false)
    , mSnapRight(false)
    , mMaxUndoSteps(30)
    , mDragUndoSnapshot()
    , mDragUndoIndex(-1)
    , mDragUndoValid(false)
    , mRenameBuffer{}
    , mRenameIndex(-1)
    , mRenameActive(false)
    , mShowTexturePicker(false)
    , mShowCreateLevel(false)
    , mNewLevelName{}
    , mShowEditorSettings(false)
    , mShowToolContextMenu(false)
    , mContextMenuPosX(0)
    , mContextMenuPosY(0)
    , mContextMenuLeft(0.f)
    , mContextMenuTop(0.f)
    , mContextMenuWidth(0.f)
    , mContextMenuHeight(0.f)
    , mTileStrokeActive(false)
    , mTileStrokeErase(false)
    , mTileStrokePrevPosPx()
    , mTileStrokePrevValid(false)
    , mTileStrokeIndices()
    , mTileStrokePlacedParams()
    , mTileStrokeRemoved()
    , mShowTileBrushPreview(false)
    , mReplaceTiles(false)
    , mShowTileCollisionEditor(false)
    , mCollisionCol(0)
    , mCollisionRow(0)
    , mTileDragPart(-1)
    , mTileDragVertex(-1)
    , mTileLastPart(-1)
    , mCollisionTileSelected(false)
    , mParallax{ 0.5f, 1.f, 1.2f }
    , mCameraPreviewOffsetPx()
    , mParallaxSyncNeeded(true)
{
    std::snprintf(mSettingsPath, sizeof(mSettingsPath),
                  "%s", "assets/levelEditorSettings.json");
    loadEditorSettings();
}

void
Editor::switchLevel(ELevel level)
{
    exitSelectionMode();
    // the level data is reloaded: undo entries (level + object index) no
    // longer match the rebuilding scene-object vectors
    mUndoStack.clear();
    mRedoStack.clear();
    mSelectedLevel = level;
    mSelectedIndex = -1;
    mMainCharRowSelected = false;
    // the multi-selection belongs to the old level's row indices
    mMultiSelectedIndices.clear();
    if (mWorld)
    {
        mWorld->setCharacterSelection({}, {}, false);
        mWorld->reloadSceneObjects(level);
        // the level file owns the group list: reload it with the objects
        const auto allGroups = RyuLevel::loadObjectGroups();
        mObjectGroups = allGroups.count(level) > 0
            ? allGroups.at(level) : RyuLevel::ObjectGroups{};
        mGroupRenameId.clear();
        mGroupActionId.clear();
        selectGroup("");
        mPaintStrokeGroupId.clear();
        syncMultiSelectionHighlight();
        syncEditBuffersFromSelection();
        for (std::size_t i = 0; i < 3; ++i)
        {
            mParallax[i] = mWorld->getLayerParallax(i);
        }
        fmt::print("LevelEditor: switched to level {}.\n", level._to_string());
    }
}

void
Editor::addObject()
{
    if (not mWorld) { return; }
    auto& registry = mWorld->getTextureRegistry();
    const std::string semanticId
        = registry.semanticIdFor(mEditTextureId, mEditTileCol, mEditTileRow);
    const std::string& storedId = semanticId.empty() ? mEditTextureId
                                                      : semanticId;
    SceneObjectPhysicsParameters object{
        { mEditPositionX, mEditPositionY },
        { mEditWidth, mEditHeight },
        mEditName,
        mEditIsDynamic ? b2_dynamicBody : b2_staticBody,
        storedId,
        mEditEntityType == 1 ? EntityType::Climbable : EntityType::None,
        mEditLayer,
        0.f, // rotation: radians in the physics world
        mEditHasPhysics,
        mEditTileCol,
        mEditTileRow
    };
    // a tile texture also carries the sidecar's per-tile collision with it
    bool hasPhysics = mEditHasPhysics;
    object.mCollisionParts = collisionPartsFor(
        storedId, mEditTileCol, mEditTileRow, { mEditWidth, mEditHeight },
        hasPhysics);
    object.mHasPhysics = hasPhysics;
    auto& objectsBefore = mWorld->getSceneObjects().at(mSelectedLevel);
    auto& added = mWorld->addSceneObject(mSelectedLevel, std::move(object));
    mSelectedIndex = static_cast<int>(objectsBefore.size()) - 1;
    mLastSelectedIndex = -1; // refresh edit buffers from the new object
    // record the add so STRG+Z removes the object again
    pushUndoEntry({ mSelectedLevel, mSelectedIndex, UndoEntry::Kind::Add,
                    {}, added });
    syncEditBuffersFromSelection();
    fmt::print("LevelEditor: added object '{}'.\n", added.mName);
}

void
Editor::deleteObject()
{
    if (not mWorld || mSelectedIndex < 0) { return; }
    auto& objects = mWorld->getSceneObjects().at(mSelectedLevel);
    if (mSelectedIndex >= static_cast<int>(objects.size())) { return; }
    // record the delete so STRG+Z restores the object at its old position;
    // the pre-removal state (geometry, name, ...) is kept in the entry
    UndoEntry entry{ mSelectedLevel, mSelectedIndex, UndoEntry::Kind::Delete,
                     objects.at(mSelectedIndex), {} };
    exitSelectionMode();
    mWorld->removeSceneObject(objects.at(entry.index).mPhysicsBodyId);
    // rows after the removed one shift up: keep the remaining undo entries
    // pointing at their objects; older entries on the removed slot die
    // with the object (the Delete entry restores its pre-delete state)
    adjustUndoIndicesForRemoval(entry.level, entry.index);
    pushUndoEntry(entry);
    if (mSelectedIndex >= static_cast<int>(objects.size()))
    {
        mSelectedIndex = static_cast<int>(objects.size()) - 1;
    }
}

void
Editor::deleteSelectedObjects()
{
    if (not mWorld) { return; }
    // DEL/Delete objects removes the members of every SELECTED GROUP
    // first, then the shift/ctrl-click row selection, then the single
    // selected row; one undo (Delete) entry per removed object
    std::vector<int> indices = selectedGroupsMemberIndices();
    for (const int index : mMultiSelectedIndices)
    {
        indices.push_back(index);
    }
    std::sort(indices.begin(), indices.end());
    indices.erase(std::unique(indices.begin(), indices.end()),
                  indices.end());
    if (indices.empty())
    {
        if (mSelectedIndex < 0) { return; }
        indices.push_back(mSelectedIndex);
    }

    exitSelectionMode();
    const ELevel level = mWorld->getActiveLevel();
    for (int k = static_cast<int>(indices.size()) - 1; k >= 0; --k)
    {
        const int index = indices.at(k);
        auto& objects = mWorld->getSceneObjects().at(level);
        if (index < 0 or index >= static_cast<int>(objects.size()))
        {
            continue;
        }
        UndoEntry entry{ level, index, UndoEntry::Kind::Delete,
                         objects.at(index), {} };
        mWorld->removeSceneObject(objects.at(index).mPhysicsBodyId);
        adjustUndoIndicesForRemoval(entry.level, index);
        pushUndoEntry(entry);
    }
    mMultiSelectedIndices.clear();
    mMultiSelectAnchorIndex = -1;
    // rows shifted around by the removals: drop the focus instead of
    // pointing edit buffers at a different object than before
    mSelectedIndex = -1;
    mLastSelectedIndex = -1;
    mSelectedBodyId = b2_nullBodyId;
    mWorld->setSelectedHighlight(b2_nullBodyId);
    syncMultiSelectionHighlight();
    fmt::print("LevelEditor: deleted {} object(s).\n", indices.size());
}

void
Editor::removeCollidersOfSelection()
{
    if (mWorld == nullptr) { return; }
    const std::vector<int> indices = selectionActionIndices();
    if (indices.empty()) { return; }
    auto& objects = mWorld->getSceneObjects().at(mSelectedLevel);
    const ELevel level = mWorld->getActiveLevel();
    int removed = 0;
    for (const int index : indices)
    {
        if (index < 0 or index >= static_cast<int>(objects.size()))
        {
            continue;
        }
        auto& object = objects.at(static_cast<std::size_t>(index));
        if (not object.mHasPhysics and object.mCollisionParts.empty())
        {
            continue;
        }
        UndoEntry entry{ level, index, UndoEntry::Kind::Edit, object, object };
        // collider removed: the body is recreated collision-free, the
        // rendered sprite stays exactly as it is
        object.mHasPhysics = false;
        object.mCollisionParts.clear();
        mWorld->updateSceneObject(object.mPhysicsBodyId);
        entry.after = object;
        if (index == mSelectedIndex)
        {
            // the body was recreated: keep the scene selection on it
            mSelectedBodyId = object.mPhysicsBodyId;
            mWorld->setSelectedHighlight(mSelectedBodyId);
        }
        pushUndoEntry(entry);
        ++removed;
    }
    if (removed == 0) { return; }
    // the bodies were recreated: the multi-selection highlight must point
    // at the new body ids, and the edit buffers re-sync (HasPhysics etc.)
    syncMultiSelectionHighlight();
    mLastSelectedIndex = -1;
    if (mSelectedIndex >= 0) { syncEditBuffersFromSelection(); }
    fmt::print("LevelEditor: removed the collider(s) of {} object(s).\n",
               removed);
}

void
Editor::duplicateSelection()
{
    if (mWorld == nullptr) { return; }
    const std::vector<int> indices = selectionActionIndices();
    if (indices.empty()) { return; }
    auto& objects = mWorld->getSceneObjects().at(mSelectedLevel);
    const ELevel level = mWorld->getActiveLevel();
    // shift the duplicates by one grid cell so they are grabbable next
    // to their originals (same offset for every object keeps a group's
    // or stroke's relative layout intact)
    const float offsetMx = Converter::pixelsToMeters(
        static_cast<float>(mGridCellWidth));
    const float offsetMy = Converter::pixelsToMeters(
        static_cast<float>(mGridCellHeight));

    auto nameUsed = [&objects](const std::string& candidate)
    {
        for (const auto& object : objects)
        {
            if (object.mName == candidate) { return true; }
        }
        return false;
    };

    std::vector<int> duplicateIndices;
    for (const int index : indices)
    {
        if (index < 0 or index >= static_cast<int>(objects.size()))
        {
            continue;
        }
        SceneObjectPhysicsParameters copy = objects.at(
            static_cast<std::size_t>(index));
        // unique name: <name>_copy, <name>_copy2, <name>_copy3, ...
        std::string name = fmt::format("{}_copy", copy.mName);
        for (int suffix = 2; nameUsed(name); ++suffix)
        {
            name = fmt::format("{}_copy{}", copy.mName, suffix);
        }
        copy.mName = name;
        copy.mPosition.x += offsetMx;
        copy.mPosition.y += offsetMy;
        copy.mPhysicsBodyId = b2_nullBodyId;
        auto& added = mWorld->addSceneObject(level, std::move(copy));
        const int newIndex = static_cast<int>(objects.size()) - 1;
        pushUndoEntry({ level, newIndex, UndoEntry::Kind::Add, {}, added });
        duplicateIndices.push_back(newIndex);
    }
    // the duplicates become the new selection (multi-selection highlight
    // + rows; a single duplicate also fills the edit buffers)
    clearGroupSelection();
    mMultiSelectedIndices = duplicateIndices;
    mMultiSelectAnchorIndex = -1;
    mSelectedIndex = duplicateIndices.size() == 1
        ? duplicateIndices.front() : -1;
    mLastSelectedIndex = -1;
    mScrollListToSelection = not duplicateIndices.empty();
    if (mSelectedIndex >= 0) { syncEditBuffersFromSelection(); }
    syncMultiSelectionHighlight();
    fmt::print("LevelEditor: duplicated {} object(s).\n",
               duplicateIndices.size());
}

std::string
Editor::defaultBakeName() const
{
    // the primary selected group's display name seeds the bake dialog,
    // "baked" for row selections
    if (not mSelectedGroupId.empty())
    {
        for (const auto& [gid, gname] : mObjectGroups)
        {
            if (gid == mSelectedGroupId)
            {
                return sanitizeBakedName(gname);
            }
        }
    }
    return "baked";
}

void
Editor::bakeSelectionToObject(const std::string& name)
{
    if (mWorld == nullptr) { return; }
    const std::vector<int> indices = selectionActionIndices();
    if (indices.empty())
    {
        fmt::print("LevelEditor: bake needs a selection (a group, rows or "
                   "an object).\n");
        return;
    }
    auto& objects = mWorld->getSceneObjects().at(mSelectedLevel);
    const ELevel level = mWorld->getActiveLevel();
    for (const int index : indices)
    {
        if (index < 0 or index >= static_cast<int>(objects.size()))
        {
            return;
        }
    }
    const sf::FloatRect bbox = groupBBox(indices);
    if (bbox.size.x <= 0.f or bbox.size.y <= 0.f)
    {
        fmt::print("LevelEditor: bake: the selection has no extent.\n");
        return;
    }
    SceneTextureRegistry& registry = mWorld->getTextureRegistry();

    // render every member's sprite into one texture, exactly like the
    // renderer draws it (texture rect, scale, rotation, visual + semantic
    // offset), through a view that maps the bbox 1:1 onto the texture
    const sf::Vector2u textureSize{
        static_cast<unsigned>(std::max(1, static_cast<int>(
            std::round(bbox.size.x)))),
        static_cast<unsigned>(std::max(1, static_cast<int>(
            std::round(bbox.size.y)))) };
    sf::RenderTexture renderTexture(textureSize);
    renderTexture.setView(sf::View(bbox));
    renderTexture.clear(sf::Color::Transparent);
    int layer = 1;
    bool first = true;
    for (const int index : indices)
    {
        const auto& object = objects.at(static_cast<std::size_t>(index));
        if (first)
        {
            layer = object.mLayer;
            first = false;
        }
        const sf::Texture* texture = registry.texture(object.mTextureId);
        if (texture == nullptr) { continue; }
        const sf::IntRect rect = registry.textureRect(
            object.mTextureId, object.mTileCol, object.mTileRow);
        const sf::Vector2f rectSize{ static_cast<float>(rect.size.x),
                                    static_cast<float>(rect.size.y) };
        sf::Sprite sprite(*texture, rect);
        sprite.setScale(
            sf::Vector2f{
                Converter::metersToPixels(object.mSize.x) / rectSize.x,
                Converter::metersToPixels(object.mSize.y) / rectSize.y });
        sprite.setOrigin(rectSize / 2.f);
        sprite.setPosition(sf::Vector2f{
            Converter::metersToPixels(object.mPosition.x)
                + Converter::metersToPixels(object.mVisualOffset.x)
                + registry.semanticOffsetPx(object.mTextureId).x,
            Converter::metersToPixels(object.mPosition.y)
                + Converter::metersToPixels(object.mVisualOffset.y)
                + registry.semanticOffsetPx(object.mTextureId).y });
        sprite.setRotation(sf::radians(object.mRotation));
        renderTexture.draw(sprite);
    }
    renderTexture.display();

    // the entered name becomes the object name AND the file name of
    // the png + reuse json (already-occupied names get a _2, _3, ...
    // suffix so existing bakes are never overwritten)
    const std::string base = name.empty() ? defaultBakeName()
                                         : sanitizeBakedName(name);
    std::string id = base;
    std::error_code ec;
    std::filesystem::create_directories("assets/scenes/objects", ec);
    std::filesystem::create_directories("assets/objects", ec);
    for (int suffix = 2; std::filesystem::exists(
             fmt::format("assets/scenes/objects/{}.png", id)); ++suffix)
    {
        id = fmt::format("{}_{}", base, suffix);
    }
    const std::string pngPath = fmt::format(
        "assets/scenes/objects/{}.png", id);
    if (not renderTexture.getTexture().copyToImage().saveToFile(pngPath))
    {
        fmt::print("LevelEditor: bake: could not write {}.\n", pngPath);
        return;
    }
    if (not registry.registerImage(id, pngPath))
    {
        fmt::print("LevelEditor: bake: could not register '{}'.\n", id);
        return;
    }

    // the members are replaced by the baked object: delete them (with
    // undo entries, exactly like Delete objects), then add the new
    // collision-free single object on top
    exitSelectionMode();
    for (int k = static_cast<int>(indices.size()) - 1; k >= 0; --k)
    {
        const int index = indices.at(static_cast<std::size_t>(k));
        if (index >= static_cast<int>(objects.size())) { continue; }
        UndoEntry entry{ level, index, UndoEntry::Kind::Delete,
                         objects.at(static_cast<std::size_t>(index)), {} };
        mWorld->removeSceneObject(
            objects.at(static_cast<std::size_t>(index)).mPhysicsBodyId);
        adjustUndoIndicesForRemoval(entry.level, index);
        pushUndoEntry(entry);
    }
    // NOTE: the ctor takes PIXELS and converts px -> meters itself
    // (level-data convention), so the raw bbox values go in here - a
    // manual pixelsToMeters would double-convert and shrink the baked
    // object to 1/32 of its size at the wrong position
    SceneObjectPhysicsParameters baked{
        { bbox.position.x + bbox.size.x / 2.f,
          bbox.position.y + bbox.size.y / 2.f },
        { bbox.size.x, bbox.size.y },
        id,
        b2BodyType::b2_staticBody,
        id,
        EntityType::None,
        layer,
        0.f,
        false, // baked objects are decoration: no collision
        -1, -1,
        { 0.f, 0.f } };
    auto& added = mWorld->addSceneObject(level, std::move(baked));
    mSelectedIndex = static_cast<int>(objects.size()) - 1;
    mLastSelectedIndex = -1;
    mScrollListToSelection = true;
    pushUndoEntry({ level, mSelectedIndex, UndoEntry::Kind::Add, {}, added });
    syncEditBuffersFromSelection();

    // reuse json next to the png's sibling folder: the object can be
    // loaded back into any level with 'Load object'
    const nlohmann::json data = {
        { "name", id },
        { "texture", pngPath },
        { "width", bbox.size.x },
        { "height", bbox.size.y },
        { "position", std::vector<float>{
              bbox.position.x + bbox.size.x / 2.f,
              bbox.position.y + bbox.size.y / 2.f } },
        { "layer", layer } };
    const std::string jsonPath = fmt::format("assets/objects/{}.json", id);
    std::ofstream out(jsonPath);
    out << data.dump(2) << std::endl;
    fmt::print("LevelEditor: baked {} object(s) into '{}' ({}x{} px), "
               "saved as {}.\n",
               indices.size(), id, textureSize.x, textureSize.y, jsonPath);
}

void
Editor::loadBakedObject(const std::string& jsonPath)
{
    if (mWorld == nullptr) { return; }
    try
    {
        std::ifstream in(jsonPath);
        if (not in.is_open())
        {
            fmt::print("LevelEditor: could not open {}.\n", jsonPath);
            return;
        }
        const nlohmann::json data = nlohmann::json::parse(in);
        const std::string name = data.value("name", std::string("object"));
        const std::string texturePath
            = data.value("texture", std::string());
        if (texturePath.empty())
        {
            fmt::print("LevelEditor: {}: missing 'texture'.\n", jsonPath);
            return;
        }
        std::error_code ec;
        if (not std::filesystem::exists(texturePath, ec))
        {
            fmt::print("LevelEditor: baked texture {} is missing.\n",
                       texturePath);
            return;
        }
        // registry id = png file stem (same rule the bake step uses)
        const std::string id = std::filesystem::path(texturePath)
                                   .stem().string();
        SceneTextureRegistry& registry = mWorld->getTextureRegistry();
        if (registry.texture(id) == nullptr)
        {
            if (not registry.registerImage(id, texturePath))
            {
                return;
            }
        }
        const float width = data.value("width", 32.f);
        const float height = data.value("height", 32.f);
        const std::vector<float> position
            = data.value("position", std::vector<float>{ 320.f, 100.f });
        const int layer = data.value("layer", 1);
        const ELevel level = mWorld->getActiveLevel();
        // NOTE: ctor takes PIXELS (converts px -> meters itself)
        SceneObjectPhysicsParameters object{
            { position.at(0), position.at(1) },
            { width, height },
            name,
            b2BodyType::b2_staticBody,
            id,
            EntityType::None,
            layer,
            0.f,
            false, // baked objects are decoration: no collision
            -1, -1,
            { 0.f, 0.f } };
        auto& objects = mWorld->getSceneObjects().at(level);
        auto& added = mWorld->addSceneObject(level, std::move(object));
        clearGroupSelection();
        mSelectedIndex = static_cast<int>(objects.size()) - 1;
        mLastSelectedIndex = -1;
        mScrollListToSelection = true;
        pushUndoEntry({ level, mSelectedIndex, UndoEntry::Kind::Add, {},
                        added });
        syncEditBuffersFromSelection();
        fmt::print("LevelEditor: loaded baked object '{}' from {}.\n",
                   name, jsonPath);
    }
    catch (const std::exception& e)
    {
        fmt::print("LevelEditor: failed to load {}: {}.\n", jsonPath,
                   e.what());
    }
}

void
Editor::applyTextureEditTo(int index)
{
    if (not mWorld) { return; }
    auto& objects = mWorld->getSceneObjects().at(mSelectedLevel);
    if (index < 0 or index >= static_cast<int>(objects.size())) { return; }
    auto& object = objects.at(index);
    const UndoEntry undoEntry{ mSelectedLevel, index, UndoEntry::Kind::Edit,
                               object, object };
    object.mTextureId = mEditTextureId;
    object.mTileCol = mEditTileCol;
    object.mTileRow = mEditTileRow;
    const b2BodyId bodyId = mWorld->updateSceneObject(object.mPhysicsBodyId);
    if (index == mSelectedIndex)
    {
        mSelectedBodyId = bodyId;
        mWorld->setSelectedHighlight(bodyId);
    }
    UndoEntry entry = undoEntry;
    entry.after = object;
    if (objectStatesDiffer(entry.before, entry.after))
    {
        pushUndoEntry(entry);
    }
}

void
Editor::applyPositionShiftTo(int index, const sf::Vector2f& deltaPx)
{
    if (not mWorld) { return; }
    auto& objects = mWorld->getSceneObjects().at(mSelectedLevel);
    if (index < 0 or index >= static_cast<int>(objects.size())) { return; }
    auto& object = objects.at(index);
    const UndoEntry undoEntry{ mSelectedLevel, index, UndoEntry::Kind::Edit,
                               object, object };
    object.mPosition.x += Converter::pixelsToMeters(deltaPx.x);
    object.mPosition.y += Converter::pixelsToMeters(deltaPx.y);
    mWorld->updateSceneObject(object.mPhysicsBodyId);
    UndoEntry entry = undoEntry;
    entry.after = object;
    if (objectStatesDiffer(entry.before, entry.after))
    {
        pushUndoEntry(entry);
    }
}

void
Editor::applyGroupTransform()
{
    if (not mWorld or mMultiSelectedIndices.empty()) { return; }
    const bool hasOffset = mGroupOffsetX != 0.f or mGroupOffsetY != 0.f;
    const bool hasScale = mGroupScaleX != 1.f or mGroupScaleY != 1.f;
    if (not hasOffset and not hasScale) { return; }
    auto& objects = mWorld->getSceneObjects().at(mSelectedLevel);
    int transformed = 0;
    for (const int index : mMultiSelectedIndices)
    {
        if (index < 0 or index >= static_cast<int>(objects.size()))
        {
            continue;
        }
        auto& object = objects.at(index);
        const UndoEntry undoEntry{ mSelectedLevel, index,
                                   UndoEntry::Kind::Edit, object, object };
        if (hasOffset)
        {
            object.mPosition.x += Converter::pixelsToMeters(mGroupOffsetX);
            object.mPosition.y += Converter::pixelsToMeters(mGroupOffsetY);
        }
        if (hasScale)
        {
            object.mSize.x *= mGroupScaleX;
            object.mSize.y *= mGroupScaleY;
        }
        mWorld->updateSceneObject(object.mPhysicsBodyId);
        UndoEntry entry = undoEntry;
        entry.after = object;
        if (objectStatesDiffer(entry.before, entry.after))
        {
            pushUndoEntry(entry);
        }
        ++transformed;
    }
    // the fields are RELATIVE: they reset after every application so
    // the next Enter starts from the group's new state
    mGroupOffsetX = 0.f;
    mGroupOffsetY = 0.f;
    mGroupScaleX = 1.f;
    mGroupScaleY = 1.f;
    syncMultiSelectionHighlight();
    fmt::print("LevelEditor: group transform applied to {} object(s).\n",
               transformed);
}

std::vector<std::vector<b2Vec2>>
Editor::collisionPartsFor(const std::string& textureId, int tileCol, int tileRow,
                           const sf::Vector2f& objectSizePx,
                           bool& hasPhysics) const
{
    std::vector<std::vector<b2Vec2>> parts;
    if (mWorld == nullptr) { return parts; }
    const SceneTextureRegistry& registry = mWorld->getTextureRegistry();
    const auto* collision = registry.tileCollision(textureId, tileCol,
                                                    tileRow);
    if (collision == nullptr)
    {
        // tiles NO LONGER get a default collider: walking/running over
        // tile-generated boxes easily gets the character stuck (edges the
        // tile art implies but the level doesn't want). Colliders are
        // authored explicitly now - either as a sidecar override (full
        // box/rect/polygons via the tile collision editor) or as an
        // invisible collider laid over the tiles with the collider tool
        if (tileCol >= 0 and tileRow >= 0) { hasPhysics = false; }
        return parts;
    }
    if (collision->kind == SceneTextureRegistry::TileCollision::Kind::Full)
    {
        return parts;
    }
    if (collision->kind == SceneTextureRegistry::TileCollision::Kind::None)
    {
        hasPhysics = false;
        return parts;
    }
    const sf::IntRect rect = registry.textureRect(textureId, tileCol,
                                                   tileRow);
    const sf::Vector2f tileSizePx{ static_cast<float>(rect.size.x),
                                   static_cast<float>(rect.size.y) };
    const sf::Vector2f scale{ objectSizePx.x / std::max(1.f, tileSizePx.x),
                              objectSizePx.y / std::max(1.f, tileSizePx.y) };
    auto toLocalMeters = [&](const sf::Vector2f& vertex)
    {
        return b2Vec2{
            Converter::pixelsToMeters(
                (vertex.x - tileSizePx.x / 2.f) * scale.x),
            Converter::pixelsToMeters(
                (vertex.y - tileSizePx.y / 2.f) * scale.y) };
    };
    if (collision->kind == SceneTextureRegistry::TileCollision::Kind::Rect)
    {
        const sf::IntRect& r = collision->rect;
        parts.push_back({
            toLocalMeters({ static_cast<float>(r.position.x),
                            static_cast<float>(r.position.y) }),
            toLocalMeters({ static_cast<float>(r.position.x + r.size.x),
                            static_cast<float>(r.position.y) }),
            toLocalMeters({ static_cast<float>(r.position.x + r.size.x),
                            static_cast<float>(r.position.y + r.size.y) }),
            toLocalMeters({ static_cast<float>(r.position.x),
                            static_cast<float>(r.position.y + r.size.y) }) });
        return parts;
    }
    for (const auto& polygon : collision->polygons)
    {
        std::vector<b2Vec2> vertices;
        for (const auto& vertex : polygon)
        {
            vertices.push_back(toLocalMeters(vertex));
        }
        parts.push_back(std::move(vertices));
    }
    return parts;
}

void
Editor::syncMultiSelectionHighlight()
{
    if (not mWorld) { return; }
    std::vector<b2BodyId> bodyIds;
    auto& objects = mWorld->getSceneObjects().at(mSelectedLevel);
    for (const int index : mMultiSelectedIndices)
    {
        if (index < 0 or index >= static_cast<int>(objects.size()))
        {
            continue;
        }
        const b2BodyId bodyId = objects.at(index).mPhysicsBodyId;
        if (not B2_IS_NULL(bodyId)) { bodyIds.push_back(bodyId); }
    }
    mWorld->setMultiSelectionHighlight(bodyIds);
}

void
Editor::applyEdits()
{
    if (not mWorld) { return; }
    if (mMainCharRowSelected)
    {
        // the character body shape is animation-driven: position-only edits
        const sf::Vector2f position{ mEditPositionX, mEditPositionY };
        mWorld->moveMainCharacterToPx(position);
        mWorld->setCharacterSelection(position, { mEditWidth, mEditHeight }, true);
        syncCharEditBuffers();
        return;
    }
    auto& objects = mWorld->getSceneObjects().at(mSelectedLevel);

    // multi-selection (shift-click rows): the picked texture/tile goes to
    // EVERY selected row at once, one undoable Edit entry per object; the
    // position fields move the WHOLE selection at once: the entered
    // position (relative from 0,0) shifts every selected object by the
    // same delta, so the selection's internal layout stays intact; the
    // other edit fields keep editing the singly selected object below
    if (not mMultiSelectedIndices.empty())
    {
        std::optional<sf::Vector2f> groupDeltaPx;
        if (mSelectedIndex >= 0
            and mSelectedIndex < static_cast<int>(objects.size()))
        {
            const auto& anchor = objects.at(mSelectedIndex);
            groupDeltaPx = sf::Vector2f(
                mEditPositionX - Converter::metersToPixels(anchor.mPosition.x),
                mEditPositionY - Converter::metersToPixels(anchor.mPosition.y));
        }
        int texturized = 0;
        for (const int index : mMultiSelectedIndices)
        {
            if (index == mSelectedIndex) { continue; }
            if (index < 0 or index >= static_cast<int>(objects.size()))
            {
                continue;
            }
            applyTextureEditTo(index);
            if (groupDeltaPx.has_value()
                and (groupDeltaPx->x != 0.f or groupDeltaPx->y != 0.f))
            {
                applyPositionShiftTo(index, *groupDeltaPx);
            }
            ++texturized;
        }
        syncMultiSelectionHighlight();
        fmt::print("LevelEditor: applied texture and position to {} "
                   "selected object(s).\n",
                   texturized);
        if (mSelectedIndex < 0
            or mSelectedIndex >= static_cast<int>(objects.size()))
        {
            return;
        }
    }
    else if (mSelectedIndex < 0) { return; }

    if (mSelectedIndex >= static_cast<int>(objects.size())) { return; }

    auto& object = objects.at(mSelectedIndex);
    const UndoEntry undoEntry{ mSelectedLevel, mSelectedIndex,
                               UndoEntry::Kind::Edit, object, object };
    object.mName = mEditName;
    object.mType = mEditIsDynamic ? b2_dynamicBody : b2_staticBody;
    object.mHasPhysics = mEditHasPhysics;
    object.mTextureId = mEditTextureId;
    object.mTileCol = mEditTileCol;
    object.mTileRow = mEditTileRow;
    object.mEntityType = mEditEntityType == 1 ? EntityType::Climbable
                                              : EntityType::None;
    object.mLayer = mEditLayer;
    object.mRotation = Converter::degToRad(mEditAngle);
    object.mPosition = { Converter::pixelsToMeters(mEditPositionX),
                         Converter::pixelsToMeters(mEditPositionY) };
    object.mVisualOffset = { Converter::pixelsToMeters(mEditVisualOffsetX),
                             Converter::pixelsToMeters(mEditVisualOffsetY) };
    object.mSize = { Converter::pixelsToMeters(mEditWidth),
                     Converter::pixelsToMeters(mEditHeight) };

    // recreate and keep the in-level selection highlight on the new body
    mSelectedBodyId = mWorld->updateSceneObject(object.mPhysicsBodyId);
    mWorld->setSelectedHighlight(mSelectedBodyId);
    syncMultiSelectionHighlight();

    UndoEntry entry = undoEntry;
    entry.after = object;
    if (objectStatesDiffer(entry.before, entry.after))
    {
        pushUndoEntry(entry);
    }
}

void
Editor::saveLevel()
{
    if (not mWorld) { return; }
    const RyuLevel::ParallaxFactors parallax{ mParallax[0], mParallax[1],
                                                mParallax[2] };
    RyuLevel::saveLevelData(mSelectedLevel,
                            mWorld->getSceneObjects().at(mSelectedLevel),
                            "assets/levels", &parallax, nullptr,
                            &mObjectGroups);
}

/// ---- selection mode ----------------------------------------------------

int
Editor::resizeHandleAt(const sf::Vector2f &mouseWorldPosPx) const
{
    SceneObjectPhysicsParameters* object
        = mWorld ? mWorld->findSceneObject(mSelectedBodyId) : nullptr;
    if (object == nullptr || mDragMode != DragMode::None) { return -1; }

    const sf::Vector2f centerPx{
        Converter::metersToPixels(object->mPosition.x),
        Converter::metersToPixels(object->mPosition.y)};
    const sf::Vector2f halfPx{
        Converter::metersToPixels(object->mSize.x) / 2.f,
        Converter::metersToPixels(object->mSize.y) / 2.f};
    const float angleRad = mWorld->getSceneObjectRotation(mSelectedBodyId);

    // edge-midpoint handles are dropped on small objects (same rule as the
    // renderer draws them), so hit-testing matches the visible markers
    const bool hasHorizontalMid = 2.f * halfPx.x >= 3.f * kMarkerFootprint;
    const bool hasVerticalMid = 2.f * halfPx.y >= 3.f * kMarkerFootprint;

    int nearestHandle = -1;
    float bestDistanceSq = kHandleHitRadius * kHandleHitRadius;
    for (int i = 0; i < kNumHandles; ++i)
    {
        if (kHandles[i].relativePos.x == 0.f && not hasHorizontalMid) { continue; }
        if (kHandles[i].relativePos.y == 0.f && not hasVerticalMid) { continue; }
        const sf::Vector2f handleCenterPx = centerPx
            + rotateOffset({ halfPx.x * kHandles[i].relativePos.x,
                             halfPx.y * kHandles[i].relativePos.y }, angleRad);
        const sf::Vector2f distance = mouseWorldPosPx - handleCenterPx;
        const float distanceSq = distance.x * distance.x + distance.y * distance.y;
        if (distanceSq <= bestDistanceSq)
        {
            // pick the NEAREST handle: corners and edge midpoints sit close
            // together on thin objects, first-match would prefer corners and
            // activate a second resize axis
            nearestHandle = i;
            bestDistanceSq = distanceSq;
        }
    }
    return nearestHandle;
}

int
Editor::rotateMarkerAt(const sf::Vector2f &mouseWorldPosPx) const
{
    SceneObjectPhysicsParameters* object
        = mWorld ? mWorld->findSceneObject(mSelectedBodyId) : nullptr;
    if (object == nullptr || mDragMode != DragMode::None) { return -1; }

    const sf::Vector2f centerPx{
        Converter::metersToPixels(object->mPosition.x),
        Converter::metersToPixels(object->mPosition.y)};
    const sf::Vector2f halfPx{
        Converter::metersToPixels(object->mSize.x) / 2.f,
        Converter::metersToPixels(object->mSize.y) / 2.f};
    const float angleRad = mWorld->getSceneObjectRotation(mSelectedBodyId);

    int nearestMarker = -1;
    float bestDistanceSq = kRotateMarkerHitRadius * kRotateMarkerHitRadius;
    for (int i = 0; i < 4; ++i)
    {
        const float signX = (i % 2 == 0) ? -1.f : 1.f;
        const float signY = (i < 2) ? -1.f : 1.f;
        const sf::Vector2f markerPx = centerPx
            + rotateOffset({ signX * halfPx.x, signY * halfPx.y }, angleRad);
        const sf::Vector2f distance = mouseWorldPosPx - markerPx;
        const float distanceSq = distance.x * distance.x + distance.y * distance.y;
        if (distanceSq <= bestDistanceSq)
        {
            nearestMarker = i;
            bestDistanceSq = distanceSq;
        }
    }
    return nearestMarker;
}

bool
Editor::pivotMarkerAt(const sf::Vector2f &mouseWorldPosPx) const
{
    if (mWorld == nullptr || B2_IS_NULL(mSelectedBodyId)) { return false; }
    const sf::Vector2f distance = mouseWorldPosPx - selectedPivotWorldPx();
    return distance.x * distance.x + distance.y * distance.y
           <= kPivotHitRadius * kPivotHitRadius;
}

sf::Vector2f
Editor::selectedPivotWorldPx() const
{
    SceneObjectPhysicsParameters* object
        = mWorld ? mWorld->findSceneObject(mSelectedBodyId) : nullptr;
    if (object == nullptr) { return {}; }
    const sf::Vector2f centerPx{
        Converter::metersToPixels(object->mPosition.x),
        Converter::metersToPixels(object->mPosition.y)};
    const float angleRad = mWorld->getSceneObjectRotation(mSelectedBodyId);
    return centerPx + rotateOffset(mPivotOffsetPx, angleRad);
}

void
Editor::updatePivotMarker()
{
    if (mWorld == nullptr) { return; }
    if (mActiveTool == Tool::Rotate && not B2_IS_NULL(mSelectedBodyId)
        && mWorld->findSceneObject(mSelectedBodyId) != nullptr)
    {
        mWorld->setPivotMarker(selectedPivotWorldPx(), true);
    }
    else
    {
        mWorld->setPivotMarker({}, false);
    }
}

bool
Editor::insideSelectedObject(const sf::Vector2f &mouseWorldPosPx) const
{
    SceneObjectPhysicsParameters* object
        = mWorld ? mWorld->findSceneObject(mSelectedBodyId) : nullptr;
    if (object == nullptr) { return false; }

    const sf::Vector2f centerPx{
        Converter::metersToPixels(object->mPosition.x),
        Converter::metersToPixels(object->mPosition.y)};
    const sf::Vector2f halfPx{
        Converter::metersToPixels(object->mSize.x) / 2.f,
        Converter::metersToPixels(object->mSize.y) / 2.f};
    const float angleRad = mWorld->getSceneObjectRotation(mSelectedBodyId);
    // hit test in the unrotated object frame (rotation-aware)
    const sf::Vector2f localPx
        = rotateOffset(mouseWorldPosPx - centerPx, -angleRad);
    return std::abs(localPx.x) <= halfPx.x && std::abs(localPx.y) <= halfPx.y;
}

void
Editor::beginDrag(DragMode mode, int handle, const sf::Vector2f &mouseWorldPosPx)
{
    SceneObjectPhysicsParameters* object = nullptr;
    if (mMainCharRowSelected)
    {
        // the character body: geometry from the live physics rect, no
        // physics-object recreation involved in its drags
        const Physics::CharacterPhysicsRect rect = mWorld->getCharacterRect();
        mDragStartSizePx = rect.sizePx;
        mDragStartCenterPx = { Converter::metersToPixels(rect.centerM.x),
                               Converter::metersToPixels(rect.centerM.y) };
    }
    else
    {
        object = mWorld->findSceneObject(mSelectedBodyId);
        if (object == nullptr) { return; }
        mDragStartCenterPx = { Converter::metersToPixels(object->mPosition.x),
                               Converter::metersToPixels(object->mPosition.y) };
        mDragStartSizePx = { Converter::metersToPixels(object->mSize.x),
                             Converter::metersToPixels(object->mSize.y) };
    }

    // undo record: capture the object state at drag start (indices of the
    // level's object vector stay stable during a drag); committed to the
    // undo stack in endDrag when the drag actually changed the object
    mDragUndoIndex = -1;
    mDragUndoValid = false;
    if (object != nullptr)
    {
        mDragUndoSnapshot = *object;
        auto& objects = mWorld->getSceneObjects().at(mSelectedLevel);
        for (int i = 0; i < static_cast<int>(objects.size()); ++i)
        {
            if (&objects.at(i) == object) { mDragUndoIndex = i; break; }
        }
        mDragUndoValid = mDragUndoIndex >= 0;
    }

    mDragMode = mode;
    mDragHandle = handle;
    mDragStartRotation = mWorld->getSceneObjectRotation(mSelectedBodyId);
    if (mode == DragMode::Resize)
    {
        // handle position in the rotated world (the drag math itself runs in
        // the unrotated object frame, see updateDrag)
        mDragHandleStartPx = mDragStartCenterPx
            + rotateOffset({ kHandles[handle].relativePos.x
                                * mDragStartSizePx.x / 2.f,
                             kHandles[handle].relativePos.y
                                * mDragStartSizePx.y / 2.f },
                           mDragStartRotation);
        // commit fallback for a press+release without any mouse movement
        mLastPreviewCenterPx = mDragStartCenterPx;
        mLastPreviewSizePx = mDragStartSizePx;
    }
    else if (mode == DragMode::Rotate)
    {
        // rotation happens around the world-space pivot captured here; the
        // mouse angle relative to it drives the live rotation delta
        mRotateStartPivotPx = selectedPivotWorldPx();
        mRotateStartMouseAngle
            = vectorAngle(mouseWorldPosPx - mRotateStartPivotPx);
        mRotateStartObjectAngle
            = mWorld->getSceneObjectRotation(mSelectedBodyId);
        updatePivotMarker();
    }
    else if (mode == DragMode::MovePivot)
    {
        // pivot drags follow the cursor directly (clamped to the object
        // borders in updateDrag); no additional start state needed
    }
    else
    {
        // keep the grab offset between cursor and object center; otherwise
        // moving snaps the center under the cursor
        mDragHandleStartPx = mouseWorldPosPx;
    }
}

void
Editor::updateDrag(const sf::Vector2f &mouseWorldPosPx)
{
    if (mMainCharRowSelected && mDragMode == DragMode::Move)
    {
        // live character movement (transform only, no body recreation)
        const sf::Vector2f grabOffset = mDragHandleStartPx - mDragStartCenterPx;
        sf::Vector2f newCenter = mouseWorldPosPx - grabOffset;
        
        // Apply snapping if any snap direction is active
        if (mSnapUp || mSnapDown || mSnapLeft || mSnapRight)
        {
            applySnapping(newCenter, mDragStartSizePx);
        }
        
        mWorld->moveMainCharacterToPx(newCenter);
        mWorld->setCharacterSelection(newCenter, mDragStartSizePx, true);
        mEditPositionX = newCenter.x;
        mEditPositionY = newCenter.y;
        return;
    }

    SceneObjectPhysicsParameters* object = mWorld->findSceneObject(mSelectedBodyId);
    if (object == nullptr) { return; }

    if (mDragMode == DragMode::Move)
    {
        const sf::Vector2f grabOffset = mDragHandleStartPx - mDragStartCenterPx;
        sf::Vector2f newCenter = mouseWorldPosPx - grabOffset;
        
        // Apply snapping if any snap direction is active
        if (mSnapUp || mSnapDown || mSnapLeft || mSnapRight)
        {
            applySnapping(newCenter, mDragStartSizePx);
        }
        
        b2Vec2 position{ Converter::pixelsToMeters<float>(newCenter.x),
                         Converter::pixelsToMeters<float>(newCenter.y) };
        // live movement without body recreation
        mWorld->moveSceneObject(mSelectedBodyId, position);
        // keep the edit fields in sync with the live drag
        mEditPositionX = newCenter.x;
        mEditPositionY = newCenter.y;
    }
    else if (mDragMode == DragMode::Resize)
    {
        const int maskX = kHandles[mDragHandle].maskX;
        const int maskY = kHandles[mDragHandle].maskY;
        const sf::Vector2f halfStart = mDragStartSizePx / 2.f;

        // resize math in the object's LOCAL (unrotated) frame so rotated
        // objects grow along their own edges: the cursor is rotated into
        // local space, the dragged edge follows it there and the opposite
        // (anchored) edge stays put in the world
        const sf::Vector2f localMouse = rotateOffset(
            mouseWorldPosPx - mDragStartCenterPx, -mDragStartRotation);

        // per-axis helper: mask=+1 drags the right/bottom edge, -1 the
        // left/top one, 0 keeps the axis; minimum size enforced
        auto applyAxis = [](int mask, float mouseLocalAxis, float startHalfAxis,
                            float &sizeAxis, float &centerLocalAxis)
        {
            if (mask == 0)
            {
                sizeAxis = 2.f * startHalfAxis;
                centerLocalAxis = 0.f;
                return;
            }
            const float anchoredEdge = -static_cast<float>(mask) * startHalfAxis;
            const float newSize = std::max(
                static_cast<float>(mask) * (mouseLocalAxis - anchoredEdge),
                kMinObjectSize);
            sizeAxis = newSize;
            // center offset (local) from the drag-start center
            centerLocalAxis = static_cast<float>(mask)
                * (newSize / 2.f - startHalfAxis);
        };

        sf::Vector2f newSize = mDragStartSizePx;
        sf::Vector2f centerLocal{};
        applyAxis(maskX, localMouse.x, halfStart.x, newSize.x, centerLocal.x);
        applyAxis(maskY, localMouse.y, halfStart.y, newSize.y, centerLocal.y);
        const sf::Vector2f newCenter
            = mDragStartCenterPx + rotateOffset(centerLocal, mDragStartRotation);

        mLastPreviewCenterPx = newCenter;
        mLastPreviewSizePx = newSize;
        // keep the edit fields in sync with the live drag
        mEditPositionX = newCenter.x;
        mEditPositionY = newCenter.y;
        mEditWidth = newSize.x;
        mEditHeight = newSize.y;
        // live preview overlay in the game view (drawn at the object's
        // rotation); the body is recreated with the final size when the
        // drag ends
        mWorld->setResizePreview(newCenter, newSize, true, mDragStartRotation);
    }
    else if (mDragMode == DragMode::Rotate)
    {
        // rotate the object live around the pivot captured at drag start;
        // the body center travels on an arc, the sprite follows via the
        // per-frame physics-updated events
        const float mouseAngle
            = vectorAngle(mouseWorldPosPx - mRotateStartPivotPx);
        const float newAngle = mRotateStartObjectAngle
            + (mouseAngle - mRotateStartMouseAngle);
        const b2Vec2 pivotM{
            Converter::pixelsToMeters(mRotateStartPivotPx.x),
            Converter::pixelsToMeters(mRotateStartPivotPx.y)};
        mWorld->rotateSceneObject(mSelectedBodyId, newAngle, pivotM);

        // keep the edit fields in sync with the live drag (angle in degrees)
        mEditAngle = static_cast<float>(Converter::radToDeg(newAngle));
        SceneObjectPhysicsParameters* object
            = mWorld->findSceneObject(mSelectedBodyId);
        if (object != nullptr)
        {
            mEditPositionX = Converter::metersToPixels(object->mPosition.x);
            mEditPositionY = Converter::metersToPixels(object->mPosition.y);
        }
    }
    else if (mDragMode == DragMode::MovePivot)
    {
        // move the pivot inside the object borders: the cursor position is
        // transformed into the unrotated object frame and clamped
        SceneObjectPhysicsParameters* object
            = mWorld->findSceneObject(mSelectedBodyId);
        if (object == nullptr) { return; }
        const sf::Vector2f centerPx{
            Converter::metersToPixels(object->mPosition.x),
            Converter::metersToPixels(object->mPosition.y)};
        const sf::Vector2f halfPx{
            Converter::metersToPixels(object->mSize.x) / 2.f,
            Converter::metersToPixels(object->mSize.y) / 2.f};
        const float angleRad
            = mWorld->getSceneObjectRotation(mSelectedBodyId);
        const sf::Vector2f localPx
            = rotateOffset(mouseWorldPosPx - centerPx, -angleRad);
        mPivotOffsetPx = { std::clamp(localPx.x, -halfPx.x, halfPx.x),
                           std::clamp(localPx.y, -halfPx.y, halfPx.y) };
        updatePivotMarker();
    }
}

void
Editor::endDrag()
{
    if (not mWorld) { return; }

    if (mDragMode == DragMode::Resize)
    {
        // commit the previewed geometry: write it into the object and
        // recreate the body once with the final size
        SceneObjectPhysicsParameters* object
            = mWorld->findSceneObject(mSelectedBodyId);
        if (object != nullptr)
        {
            object->mPosition = { Converter::pixelsToMeters(mLastPreviewCenterPx.x),
                                  Converter::pixelsToMeters(mLastPreviewCenterPx.y) };
            object->mSize = { Converter::pixelsToMeters(mLastPreviewSizePx.x),
                              Converter::pixelsToMeters(mLastPreviewSizePx.y) };
            mSelectedBodyId = mWorld->updateSceneObject(mSelectedBodyId);
            mWorld->setSelectedHighlight(mSelectedBodyId);
        }
    }
    else if (mDragMode == DragMode::Move)
    {
        if (mMainCharRowSelected)
        {
            // the character body moved with plain transforms: nothing to
            // commit, the selection overlay already follows the body
        }
        else
        {
            // fix the position: recreate the body (type/size stay). The body id
            // changes on recreation, so capture the fresh one, otherwise the
            // selection outline would die with the old body and the selection
            // mode would look deactivated after releasing the mouse button.
            mSelectedBodyId = mWorld->updateSceneObject(mSelectedBodyId);
            mWorld->setSelectedHighlight(mSelectedBodyId);
        }
    }
    else if (mDragMode == DragMode::Rotate)
    {
        // the rotation was applied live as a body transform; nothing to
        // recreate. Re-express the (world-fixed) pivot in the object's new
        // local frame so the pivot marker follows the rotated object.
        SceneObjectPhysicsParameters* object
            = mWorld->findSceneObject(mSelectedBodyId);
        if (object != nullptr)
        {
            const sf::Vector2f centerPx{
                Converter::metersToPixels(object->mPosition.x),
                Converter::metersToPixels(object->mPosition.y)};
            const float angleRad
                = mWorld->getSceneObjectRotation(mSelectedBodyId);
            mPivotOffsetPx = rotateOffset(mRotateStartPivotPx - centerPx,
                                          -angleRad);
        }
        updatePivotMarker();
    }
    else if (mDragMode == DragMode::MovePivot)
    {
        // the pivot marker is already up to date (moved live)
    }

    // the drag is over: the preview overlay must go away, otherwise a stale
    // orange outline would stay at the last previewed geometry
    mWorld->setResizePreview({}, {}, false);

    // commit the drag to the undo stack when it changed the object (a
    // click without movement produces no entry); pivot drags only move the
    // rotate-mode marker and are not undoable object edits
    if (mDragUndoValid && mDragMode != DragMode::MovePivot && mWorld != nullptr)
    {
        auto& objects = mWorld->getSceneObjects().at(mSelectedLevel);
        if (mDragUndoIndex >= 0
            && mDragUndoIndex < static_cast<int>(objects.size()))
        {
            const auto& after = objects.at(mDragUndoIndex);
            if (objectStatesDiffer(mDragUndoSnapshot, after))
            {
                pushUndoEntry({ mSelectedLevel, mDragUndoIndex,
                                UndoEntry::Kind::Edit, mDragUndoSnapshot,
                                after });
            }
        }
        mDragUndoValid = false;
    }

    // refresh the edit fields from the committed object (fresh body id)
    if (mMainCharRowSelected)
    {
        syncCharEditBuffers();
    }
    else
    {
        SceneObjectPhysicsParameters* committed
            = mWorld->findSceneObject(mSelectedBodyId);
        if (committed != nullptr)
        {
            mEditPositionX = Converter::metersToPixels(committed->mPosition.x);
            mEditPositionY = Converter::metersToPixels(committed->mPosition.y);
            mEditWidth = Converter::metersToPixels(committed->mSize.x);
            mEditHeight = Converter::metersToPixels(committed->mSize.y);
            mEditAngle
                = static_cast<float>(Converter::radToDeg(committed->mRotation));
        }
    }

    mDragMode = DragMode::None;
    mDragHandle = -1;
}

void
Editor::exitSelectionMode()
{
    // a selected group leaves the scene with the selection mode
    clearGroupSelection();
    if (not mWorld) { return; }
    mSelectedBodyId = b2_nullBodyId;
    mDragMode = DragMode::None;
    mDragHandle = -1;
    mHoveredBodyId = b2_nullBodyId;
    mWorld->setSelectedHighlight(b2_nullBodyId);
    // withOutline=false also resets the renderer's outline-on-hover state
    mWorld->setHoverHighlight(b2_nullBodyId, false);
    mWorld->setResizePreview({}, {}, false);
    mWorld->setPivotMarker({}, false);
    mWorld->setSelectionStyle(Renderer::SelectionStyle::ResizeHandles);
    mPivotOffsetPx = {};
    mRotateStartMouseAngle = 0.f;
    mRotateStartObjectAngle = 0.f;
    // leaving selection overlays (tool switch, play-in-editor): the scene
    // markers go away everywhere; the list keeps its shift-click rows
    mWorld->setMultiSelectionHighlight({});
}

void
Editor::syncEditBuffersFromSelection()
{
    if (not mWorld || mSelectedIndex < 0) { return; }
    auto& objects = mWorld->getSceneObjects().at(mSelectedLevel);
    if (mSelectedIndex >= static_cast<int>(objects.size()))
    {
        mSelectedIndex = static_cast<int>(objects.size()) - 1;
        if (mSelectedIndex < 0) { return; }
    }
    auto& object = objects.at(mSelectedIndex);
    mEditName = object.mName;
    mEditIsDynamic = object.mType == b2_dynamicBody;
    mEditHasPhysics = object.mHasPhysics;
    mEditTextureId = object.mTextureId;
    mEditTileCol = object.mTileCol;
    mEditTileRow = object.mTileRow;
    mEditEntityType = object.mEntityType == EntityType::Climbable ? 1 : 0;
    mEditLayer = object.mLayer;
    mEditPositionX = Converter::metersToPixels(object.mPosition.x);
    mEditPositionY = Converter::metersToPixels(object.mPosition.y);
    mEditWidth = Converter::metersToPixels(object.mSize.x);
    mEditHeight = Converter::metersToPixels(object.mSize.y);
    mEditAngle = static_cast<float>(Converter::radToDeg(object.mRotation));
    mEditVisualOffsetX = Converter::metersToPixels(object.mVisualOffset.x);
    mEditVisualOffsetY = Converter::metersToPixels(object.mVisualOffset.y);
}

void
Editor::syncCharEditBuffers()
{
    if (not mWorld) { return; }
    const Physics::CharacterPhysicsRect rect = mWorld->getCharacterRect();
    mEditPositionX = Converter::metersToPixels(rect.centerM.x);
    mEditPositionY = Converter::metersToPixels(rect.centerM.y);
    mEditWidth = rect.sizePx.x;
    mEditHeight = rect.sizePx.y;
    mEditAngle = 0.f; // the character body has no rotation
    mEditVisualOffsetX = 0.f;
    mEditVisualOffsetY = 0.f;
}

/// select + highlight the MAIN CHARACTER pseudo-entry (list/arrow keys)
static void
showMainCharSelection(World *world)
{
    const Physics::CharacterPhysicsRect rect = world->getCharacterRect();
    const sf::Vector2f centerPx{ Converter::metersToPixels(rect.centerM.x),
                                 Converter::metersToPixels(rect.centerM.y) };
    world->setCharacterSelection(centerPx, rect.sizePx, true);
}

void
Editor::handleKey(const sf::Event::KeyPressed& key)
{
    if (not mWorld) { return; }

    // undo/redo shortcuts: Ctrl+Z = undo, Ctrl+Shift+Z / Ctrl+Y = redo;
    // only ignored while a text input is actually active (WantTextInput) -
    // WantCaptureKeyboard would stay on after ANY ImGui interaction (e.g.
    // clicking 'Apply edits') and swallow the shortcuts forever.
    // NOTE: the letter keys are matched via key.code (layout-localized
    // virtual key), NOT via scancode: scancodes are physical positions
    // labeled after US-QWERTY, so on a German QWERTZ keyboard the 'Z' key
    // reports scancode Y - matching scancodes made STRG+Z trigger redo
    // Tab cycles through the tools: None -> Resize -> Rotate -> None
    if (key.code == sf::Keyboard::Key::Tab
        && not key.control && not key.alt
        && not ImGui::GetIO().WantTextInput)
    {
        cycleTool();
        return;
    }

    if (key.control && not ImGui::GetIO().WantTextInput)
    {
        if (key.code == sf::Keyboard::Key::Z)
        {
            if (key.shift) { redo(); } else { undo(); }
            return;
        }
        if (key.code == sf::Keyboard::Key::Y)
        {
            redo();
            return;
        }
    }

    // DEL/ENTF deletes the multi-selection, else the single selected object
    // (one undoable Delete entry per object); ignored while a text input is
    // active, e.g. renaming an object
    if (key.code == sf::Keyboard::Key::Delete
        && not ImGui::GetIO().WantTextInput)
    {
        deleteSelectedObjects();
        return;
    }

    const sf::Keyboard::Scancode scancode = key.scancode;
    int step = 0;
    if (scancode == sf::Keyboard::Scancode::Up) { step = -1; }
    else if (scancode == sf::Keyboard::Scancode::Down) { step = 1; }
    else if (scancode == sf::Keyboard::Scancode::Left) { step = -1; }
    else if (scancode == sf::Keyboard::Scancode::Right) { step = 1; }
    else { return; }

    auto& objects = mWorld->getSceneObjects().at(mSelectedLevel);
    if (objects.empty()) { return; }

    mSelectedIndex += step;
    // wrap around both ends; -1 = the MainCharacter pseudo-entry
    const int maxIndex = static_cast<int>(objects.size()) - 1;
    if (mSelectedIndex < -1)
    {
        mSelectedIndex = maxIndex;
    }
    else if (mSelectedIndex > maxIndex)
    {
        mSelectedIndex = -1;
    }

    mMainCharRowSelected = mSelectedIndex == -1;
    mLastSelectedIndex = -1;
    if (mMainCharRowSelected)
    {
        // main character: no physics-body id in the scene-objects list; the
        // selection overlay is drawn from the live character rect instead
        mSelectedBodyId = b2_nullBodyId;
        mWorld->setSelectedHighlight(b2_nullBodyId);
        syncCharEditBuffers();
        showMainCharSelection(mWorld);
        return;
    }

    syncEditBuffersFromSelection();
    // arrow navigation moves the focus: follow it in the object list
    mScrollListToSelection = true;
    // also mark the object inside the running level
    mSelectedBodyId
        = objects.at(mSelectedIndex).mPhysicsBodyId;
    mPivotOffsetPx = {};
    mWorld->setSelectedHighlight(mSelectedBodyId);
    if (mActiveTool == Tool::Rotate)
    {
        mWorld->setSelectionStyle(Renderer::SelectionStyle::RotateMarkers);
    }
    updatePivotMarker();
    mWorld->setCharacterSelection({}, {}, false);
}

/// ---- undo / redo -------------------------------------------------------

bool
Editor::objectStatesDiffer(const SceneObjectPhysicsParameters& lhs,
                           const SceneObjectPhysicsParameters& rhs) const
{
    return lhs.mPosition.x != rhs.mPosition.x
        || lhs.mPosition.y != rhs.mPosition.y
        || lhs.mSize.x != rhs.mSize.x
        || lhs.mSize.y != rhs.mSize.y
        || lhs.mRotation != rhs.mRotation
        || lhs.mName != rhs.mName
        || lhs.mType != rhs.mType
        || lhs.mTextureId != rhs.mTextureId
        || lhs.mEntityType != rhs.mEntityType
        || lhs.mLayer != rhs.mLayer
        || lhs.mHasPhysics != rhs.mHasPhysics
        || lhs.mTextureId != rhs.mTextureId
        || lhs.mTileCol != rhs.mTileCol
        || lhs.mTileRow != rhs.mTileRow
        || lhs.mVisualOffset.x != rhs.mVisualOffset.x
        || lhs.mVisualOffset.y != rhs.mVisualOffset.y;
}

void
Editor::pushUndoEntry(const UndoEntry& entry)
{
    mUndoStack.push_back(entry);
    while (mMaxUndoSteps > 0
           && static_cast<int>(mUndoStack.size()) > mMaxUndoSteps)
    {
        mUndoStack.pop_front();
    }
    mRedoStack.clear();
}

bool
Editor::applyUndoState(const UndoEntry& entry, bool redoState)
{
    if (mWorld == nullptr) { return false; }

    // structural steps: undo of a delete re-inserts the object, undo of an
    // add removes it again (redo inverts each)
    if (entry.kind == UndoEntry::Kind::Delete)
    {
        if (redoState) { return removeSceneObjectAtIndex(entry.level, entry.index); }
        return reinsertSceneObject(entry.level, entry.index, entry.before);
    }
    if (entry.kind == UndoEntry::Kind::Add)
    {
        if (redoState)
        {
            return reinsertSceneObject(entry.level, entry.index, entry.after);
        }
        return removeSceneObjectAtIndex(entry.level, entry.index);
    }

    // tile strokes: one entry for the whole drag (place n objects / erase
    // n objects); playback keeps the indices valid in each direction
    if (entry.kind == UndoEntry::Kind::StrokeAdd)
    {
        // replace-mode strokes are mixed: the placed objects go away and
        // the replaced (removed) ones come back; the placed tiles carry
        // unique names (tileset + tile coords), so undo finds them by
        // name + position instead of by (stale) row indices
        if (not redoState)
        {
            auto& objects = mWorld->getSceneObjects().at(entry.level);
            for (int k = static_cast<int>(entry.strokeParams.size()) - 1;
                 k >= 0; --k)
            {
                const auto& params = entry.strokeParams.at(k);
                for (int i = static_cast<int>(objects.size()) - 1; i >= 0;
                     --i)
                {
                    const auto& object = objects.at(i);
                    const float ox =
                        Converter::metersToPixels(object.mPosition.x);
                    const float oy =
                        Converter::metersToPixels(object.mPosition.y);
                    const float px =
                        Converter::metersToPixels(params.mPosition.x);
                    const float py =
                        Converter::metersToPixels(params.mPosition.y);
                    if (object.mName == params.mName
                        and std::abs(ox - px) < 0.1f
                        and std::abs(oy - py) < 0.1f)
                    {
                        removeSceneObjectAtIndex(entry.level, i);
                        break;
                    }
                }
            }
            // the replaced objects return in reverse removal order (each
            // recorded index is valid again in the state of its time)
            for (int k = static_cast<int>(entry.strokeRemovedIndices.size())
                     - 1;
                 k >= 0; --k)
            {
                reinsertSceneObject(entry.level,
                                    entry.strokeRemovedIndices.at(k),
                                    entry.strokeRemovedParams.at(k));
            }
            return true;
        }
        // redo: replay the original removal order (its indices are valid
        // step by step, the list is back in its pre-stroke order), then
        // re-append the placed tiles at the end in stroke order
        for (std::size_t k = 0;
             k < entry.strokeRemovedIndices.size(); ++k)
        {
            removeSceneObjectAtIndex(entry.level,
                                     entry.strokeRemovedIndices.at(k));
        }
        auto& objects = mWorld->getSceneObjects().at(entry.level);
        for (std::size_t k = 0; k < entry.strokeParams.size(); ++k)
        {
            reinsertSceneObject(entry.level,
                                static_cast<int>(objects.size()),
                                entry.strokeParams.at(k));
        }
        return true;
    }
    if (entry.kind == UndoEntry::Kind::StrokeDelete)
    {
        if (redoState)
        {
            // redo: replay the original removal order (its indices match
            // the list state of their time step by step)
            for (std::size_t k = 0; k < entry.strokeIndices.size(); ++k)
            {
                removeSceneObjectAtIndex(entry.level,
                                         entry.strokeIndices.at(k));
            }
            return true;
        }
        // undo: re-insert in reverse removal order (each index is valid
        // again in the list state it was recorded in)
        for (int k = static_cast<int>(entry.strokeIndices.size()) - 1;
             k >= 0; --k)
        {
            reinsertSceneObject(entry.level, entry.strokeIndices.at(k),
                                entry.strokeParams.at(k));
        }
        return true;
    }

    auto& objects = mWorld->getSceneObjects().at(entry.level);
    if (entry.index < 0 || entry.index >= static_cast<int>(objects.size()))
    {
        fmt::print("LevelEditor: undo entry no longer matches the level data.\n");
        return false;
    }
    auto& object = objects.at(entry.index);
    const SceneObjectPhysicsParameters& state
        = redoState ? entry.after : entry.before;
    object.mPosition = state.mPosition;
    object.mSize = state.mSize;
    object.mRotation = state.mRotation;
    object.mName = state.mName;
    object.mType = state.mType;
    object.mTextureId = state.mTextureId;
    object.mEntityType = state.mEntityType;
    object.mLayer = state.mLayer;

    // body recreation keeps physics (and the renderer) in sync; updateSceneObject
    // writes the fresh body id back into the object
    const b2BodyId newBodyId = mWorld->updateSceneObject(object.mPhysicsBodyId);
    if (bodyIdsEqual(mSelectedBodyId, object.mPhysicsBodyId))
    {
        mSelectedBodyId = newBodyId;
        mWorld->setSelectedHighlight(newBodyId);
        updatePivotMarker();
    }
    if (mSelectedLevel == entry.level && mSelectedIndex == entry.index
        && not mMainCharRowSelected)
    {
        syncEditBuffersFromSelection();
    }
    return true;
}

bool
Editor::removeSceneObjectAtIndex(ELevel level, int index)
{
    if (mWorld == nullptr) { return false; }
    auto& objects = mWorld->getSceneObjects().at(level);
    if (index < 0 || index >= static_cast<int>(objects.size()))
    {
        fmt::print("LevelEditor: no object at index {} to remove.\n", index);
        return false;
    }
    const b2BodyId bodyId = objects.at(index).mPhysicsBodyId;
    if (bodyIdsEqual(mSelectedBodyId, bodyId))
    {
        mSelectedBodyId = b2_nullBodyId;
        mWorld->setSelectedHighlight(b2_nullBodyId);
        updatePivotMarker();
    }
    if (mSelectedLevel == level && mSelectedIndex == index
        && not mMainCharRowSelected)
    {
        mSelectedIndex = static_cast<int>(objects.size()) - 2;
        mLastSelectedIndex = -1;
        syncEditBuffersFromSelection();
    }
    mWorld->removeSceneObject(bodyId);
    adjustUndoIndicesForRemoval(level, index);
    return true;
}

bool
Editor::reinsertSceneObject(ELevel level, int index,
                            const SceneObjectPhysicsParameters& params)
{
    if (mWorld == nullptr) { return false; }
    auto& objects = mWorld->getSceneObjects().at(level);
    if (index < 0 || index > static_cast<int>(objects.size()))
    {
        fmt::print("LevelEditor: invalid insert index {}.\n", index);
        return false;
    }
    // addSceneObject appends + creates the physics body; afterwards the
    // row is moved back to its original position in the list
    SceneObjectPhysicsParameters restored{ params };
    restored.mPhysicsBodyId = b2_nullBodyId;
    mWorld->addSceneObject(level, std::move(restored));
    const int appendedIndex = static_cast<int>(objects.size()) - 1;
    std::rotate(objects.begin() + index,
                objects.begin() + appendedIndex, objects.end());
    adjustUndoIndicesForInsertion(level, index);
    if (mSelectedLevel == level && mSelectedIndex == index
        && not mMainCharRowSelected)
    {
        mSelectedBodyId = objects.at(index).mPhysicsBodyId;
        mWorld->setSelectedHighlight(mSelectedBodyId);
        updatePivotMarker();
        syncEditBuffersFromSelection();
    }
    return true;
}

void
Editor::adjustUndoIndicesForRemoval(ELevel level, int index)
{
    for (auto* stack : { &mUndoStack, &mRedoStack })
    {
        std::deque<UndoEntry> kept;
        for (auto& entry : *stack)
        {
            if (entry.level != level)
            {
                kept.push_back(std::move(entry));
                continue;
            }
            // entries of the removed object die with it: after a later
            // re-insert they would restore fields onto the wrong object
            if (entry.index == index) { continue; }
            if (entry.index > index) { --entry.index; }
            kept.push_back(std::move(entry));
        }
        stack->swap(kept);
    }
}

void
Editor::adjustUndoIndicesForInsertion(ELevel level, int index)
{
    for (auto* stack : { &mUndoStack, &mRedoStack })
    {
        for (auto& entry : *stack)
        {
            if (entry.level == level && entry.index >= index) { ++entry.index; }
        }
    }
}

void
Editor::undo()
{
    if (mUndoStack.empty())
    {
        fmt::print("LevelEditor: nothing to undo.\n");
        return;
    }
    UndoEntry entry = mUndoStack.back();
    mUndoStack.pop_back();
    if (applyUndoState(entry, false))
    {
        mRedoStack.push_back(entry);
        fmt::print("LevelEditor: undo ({} steps left).\n",
                   mUndoStack.size());
    }
}

void
Editor::redo()
{
    if (mRedoStack.empty())
    {
        fmt::print("LevelEditor: nothing to redo.\n");
        return;
    }
    UndoEntry entry = mRedoStack.back();
    mRedoStack.pop_back();
    if (applyUndoState(entry, true))
    {
        mUndoStack.push_back(entry);
        fmt::print("LevelEditor: redo ({} steps left).\n",
                   mRedoStack.size());
    }
}

/// ---- rename window / editor settings ------------------------------------

void
Editor::beginRename(int index)
{
    if (not mWorld || index < 0) { return; }
    auto& objects = mWorld->getSceneObjects().at(mSelectedLevel);
    if (index >= static_cast<int>(objects.size())) { return; }
    mRenameIndex = index;
    std::snprintf(mRenameBuffer, sizeof(mRenameBuffer), "%s",
                  objects.at(index).mName.c_str());
    mRenameActive = true;
}

void
Editor::drawCreateLevelWindow()
{
    if (not mShowCreateLevel) { return; }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(360.f, 0.f), ImGuiCond_Appearing);
    if (ImGui::Begin("Create level", &mShowCreateLevel,
                     ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse))
    {
        bool create = ImGui::InputText("Name##newlevel", mNewLevelName,
                                       sizeof(mNewLevelName),
                                       ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        if (ImGui::Button("Create")) { create = true; }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) { mShowCreateLevel = false; }
        ImGui::TextWrapped("Creates levelN.json in the next free slot: an "
                           "empty level with one floor (full width, bottom) "
                           "and the character in the middle of the screen.");

        if (create && mWorld != nullptr)
        {
            if (createLevelFromName(mNewLevelName))
            {
                mShowCreateLevel = false;
                mNewLevelName[0] = '\0';
            }
        }
    }
    ImGui::End();
}

bool
Editor::createLevelFromName(const std::string& name)
{
    if (mWorld == nullptr or name.empty())
    {
        fmt::print("LevelEditor: create level needs a name.\n");
        return false;
    }

    // first free slot: no level data loaded for this ELevel
    ELevel target = ELevel::None;
    for (auto level : ELevel::_values())
    {
        if (level == +ELevel::None) { continue; }
        if (not mWorld->getSceneObjects().contains(level))
        {
            target = level;
            break;
        }
    }
    if (target == +ELevel::None)
    {
        fmt::print("LevelEditor: no free level slot (all slots used).\n");
        return false;
    }

    // floor like level2's: full canvas width, at the bottom
    SceneObjectPhysicsParameters floor{
        { 320.f, 360.f },
        { 640.f, 9.f },
        "floor",
        b2BodyType::b2_staticBody,
        "Grass",
        EntityType::None,
        1,
        0.f,
        true,
        -1,
        -1
    };
    mWorld->addSceneObject(target, std::move(floor));
    mWorld->getLevelNames()[target] = name;

    // character to the middle of the screen
    mWorld->moveMainCharacterToPx({ 320.f, 180.f });

    // persist the new level right away (name + current parallax values;
    // a fresh level has no object groups yet)
    const RyuLevel::ParallaxFactors parallax{ mParallax[0], mParallax[1],
                                              mParallax[2] };
    const RyuLevel::ObjectGroups noGroups;
    RyuLevel::saveLevelData(target, mWorld->getSceneObjects().at(target),
                            "assets/levels", &parallax, &name, &noGroups);

    // rebuild the level (physics + renderer) and select it
    switchLevel(target);
    fmt::print("LevelEditor: created level '{}' as {}.\n", name,
               target._to_string());
    return true;
}

void
Editor::drawRenameWindow()
{
    if (not mRenameActive) { return; }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(320.f, 0.f), ImGuiCond_Appearing);
    if (ImGui::Begin("Rename object", &mRenameActive,
                     ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse))
    {
        bool apply = ImGui::InputText("Name##rename", mRenameBuffer,
                                      sizeof(mRenameBuffer),
                                      ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        if (ImGui::Button("Apply")) { apply = true; }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) { mRenameActive = false; }
        ImGui::TextWrapped("Double-click on an object in the list to rename "
                           "it; Enter or Apply commits the change.");

        if (apply && mWorld != nullptr)
        {
            auto& objects = mWorld->getSceneObjects().at(mSelectedLevel);
            if (mRenameIndex >= 0
                && mRenameIndex < static_cast<int>(objects.size()))
            {
                auto& object = objects.at(mRenameIndex);
                UndoEntry entry{ mSelectedLevel, mRenameIndex,
                                 UndoEntry::Kind::Edit, object, object };
                object.mName = mRenameBuffer;
                entry.after = object;
                if (mSelectedIndex == mRenameIndex)
                {
                    mEditName = mRenameBuffer;
                    mLastSelectedIndex = -1; // refresh remaining edit buffers
                }
                pushUndoEntry(entry);
            }
            mRenameActive = false;
        }
    }
    ImGui::End();
}

std::string
Editor::createObjectGroup(const std::string& baseName)
{
    // unique id: grp_1, grp_2, ... (ids never collide with renames)
    int maxId = 0;
    for (const auto& [id, name] : mObjectGroups)
    {
        if (not id.starts_with("grp_")) { continue; }
        const std::string suffix = id.substr(4);
        if (suffix.empty()
            or not std::all_of(suffix.begin(), suffix.end(), ::isdigit))
        {
            continue;
        }
        maxId = std::max(maxId, std::stoi(suffix));
    }
    // unique display name: baseName, baseName 2, baseName 3, ...
    auto nameUsed = [this](const std::string& candidate)
    {
        for (const auto& [id, name] : mObjectGroups)
        {
            if (name == candidate) { return true; }
        }
        return false;
    };
    std::string name = baseName;
    int nameSuffix = 1;
    while (nameUsed(name))
    {
        name = fmt::format("{} {}", baseName, ++nameSuffix);
    }
    const std::string id = fmt::format("grp_{}", maxId + 1);
    mObjectGroups.emplace_back(id, name);
    fmt::print("LevelEditor: created object group '{}' ({}).\n", name, id);
    return id;
}

void
Editor::deleteObjectGroup(const std::string& groupId)
{
    if (mWorld == nullptr or groupId.empty()) { return; }
    mObjectGroups.erase(
        std::remove_if(mObjectGroups.begin(), mObjectGroups.end(),
                       [&](const auto& group) { return group.first == groupId; }),
        mObjectGroups.end());
    // members fall back to ungrouped
    auto& objects = mWorld->getSceneObjects().at(mSelectedLevel);
    for (auto& object : objects)
    {
        if (object.mGroupId == groupId) { object.mGroupId.clear(); }
    }
    fmt::print("LevelEditor: deleted object group {}.\n", groupId);
}

void
Editor::moveRowsToGroup(int draggedIndex, const std::string& groupId)
{
    if (mWorld == nullptr) { return; }
    auto& objects = mWorld->getSceneObjects().at(mSelectedLevel);
    // dragging one row of a multi-selection moves the whole selection
    std::vector<int> indices;
    if (std::find(mMultiSelectedIndices.begin(), mMultiSelectedIndices.end(),
                  draggedIndex) != mMultiSelectedIndices.end())
    {
        indices = mMultiSelectedIndices;
    }
    else
    {
        indices.push_back(draggedIndex);
    }
    for (const int index : indices)
    {
        if (index < 0 or index >= static_cast<int>(objects.size()))
        {
            continue;
        }
        objects.at(static_cast<std::size_t>(index)).mGroupId = groupId;
    }
    fmt::print("LevelEditor: moved {} object(s) into group {}.\n",
               indices.size(),
               groupId.empty() ? std::string("(none)") : groupId);
}

void
Editor::beginGroupRename(const std::string& groupId)
{
    for (const auto& [gid, name] : mObjectGroups)
    {
        if (gid == groupId)
        {
            std::snprintf(mGroupRenameBuffer, sizeof(mGroupRenameBuffer),
                          "%s", name.c_str());
            mGroupRenameId = gid;
            break;
        }
    }
}

std::vector<int>
Editor::groupMemberIndices(const std::string& groupId) const
{
    std::vector<int> indices;
    if (mWorld == nullptr or groupId.empty()) { return indices; }
    const auto& objects = mWorld->getSceneObjects().at(mSelectedLevel);
    for (int i = 0; i < static_cast<int>(objects.size()); ++i)
    {
        if (objects.at(static_cast<std::size_t>(i)).mGroupId == groupId)
        {
            indices.push_back(i);
        }
    }
    return indices;
}

sf::FloatRect
Editor::groupBBox(const std::vector<int>& indices) const
{
    // axis-aligned bounding box (world px) over the members' rotated AABBs
    sf::FloatRect bbox{};
    if (mWorld == nullptr) { return bbox; }
    const auto& objects = mWorld->getSceneObjects().at(mSelectedLevel);
    bool first = true;
    for (const int index : indices)
    {
        if (index < 0 or index >= static_cast<int>(objects.size()))
        {
            continue;
        }
        const auto& object = objects.at(static_cast<std::size_t>(index));
        const float cx = Converter::metersToPixels(object.mPosition.x);
        const float cy = Converter::metersToPixels(object.mPosition.y);
        const float hw = Converter::metersToPixels(object.mSize.x) / 2.f;
        const float hh = Converter::metersToPixels(object.mSize.y) / 2.f;
        const float c = std::abs(std::cos(object.mRotation));
        const float s = std::abs(std::sin(object.mRotation));
        const float ex = c * hw + s * hh;
        const float ey = s * hw + c * hh;
        const float left = cx - ex;
        const float top = cy - ey;
        const float right = cx + ex;
        const float bottom = cy + ey;
        if (first)
        {
            bbox = sf::FloatRect({ left, top },
                                  { right - left, bottom - top });
            first = false;
        }
        else
        {
            const float l = std::min(bbox.position.x, left);
            const float t = std::min(bbox.position.y, top);
            const float r = std::max(bbox.position.x + bbox.size.x, right);
            const float b = std::max(bbox.position.y + bbox.size.y, bottom);
            bbox = sf::FloatRect({ l, t }, { r - l, b - t });
        }
    }
    return bbox;
}

void
Editor::selectGroup(const std::string& groupId)
{
    if (mWorld == nullptr) { return; }
    mSelectedGroupId = groupId;
    // a group selection is a single-group selection: ctrl-click toggles
    // further groups on top (toggleGroupSelection)
    mSelectedGroupIds.clear();
    if (not groupId.empty()) { mSelectedGroupIds.push_back(groupId); }
    // a group selection replaces the single-object and character selection;
    // the edit buffers fall back to their defaults (no single object)
    mSelectedIndex = -1;
    mMainCharRowSelected = false;
    mSelectedBodyId = b2_nullBodyId;
    mWorld->setCharacterSelection({}, {}, false);
    mWorld->setSelectedHighlight(b2_nullBodyId);
    updatePivotMarker();
    // every member gets the outline, exactly like a row multi-selection
    mMultiSelectedIndices = groupMemberIndices(groupId);
    mMultiSelectAnchorIndex = -1;
    syncMultiSelectionHighlight();
    fmt::print("LevelEditor: group selection {}: {} member(s).\n",
               groupId.empty() ? std::string("(none)") : groupId,
               mMultiSelectedIndices.size());
}

void
Editor::toggleGroupSelection(const std::string& groupId)
{
    if (mWorld == nullptr or groupId.empty()) { return; }
    const auto it = std::find(mSelectedGroupIds.begin(),
                              mSelectedGroupIds.end(), groupId);
    if (it != mSelectedGroupIds.end())
    {
        mSelectedGroupIds.erase(it);
    }
    else
    {
        mSelectedGroupIds.push_back(groupId);
    }
    if (mSelectedGroupIds.empty())
    {
        selectGroup("");
        return;
    }
    // the last clicked group is the primary one (kept in mSelectedGroupId
    // for the single-group code paths)
    mSelectedGroupId = mSelectedGroupIds.back();
    mSelectedIndex = -1;
    mMainCharRowSelected = false;
    mSelectedBodyId = b2_nullBodyId;
    mWorld->setCharacterSelection({}, {}, false);
    mWorld->setSelectedHighlight(b2_nullBodyId);
    updatePivotMarker();
    mMultiSelectedIndices = selectedGroupsMemberIndices();
    mMultiSelectAnchorIndex = -1;
    syncMultiSelectionHighlight();
    fmt::print("LevelEditor: group selection: {} group(s), {} member(s).\n",
               mSelectedGroupIds.size(), mMultiSelectedIndices.size());
}

void
Editor::clearGroupSelection()
{
    if (mSelectedGroupId.empty() and mSelectedGroupIds.empty()) { return; }
    mSelectedGroupId.clear();
    mSelectedGroupIds.clear();
    mMultiSelectedIndices.clear();
    syncMultiSelectionHighlight();
}

bool
Editor::isGroupSelected(const std::string& groupId) const
{
    return std::find(mSelectedGroupIds.begin(), mSelectedGroupIds.end(),
                     groupId) != mSelectedGroupIds.end();
}

std::vector<int>
Editor::selectedGroupsMemberIndices() const
{
    std::vector<int> indices;
    for (const auto& groupId : mSelectedGroupIds)
    {
        for (const int index : groupMemberIndices(groupId))
        {
            indices.push_back(index);
        }
    }
    std::sort(indices.begin(), indices.end());
    indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
    return indices;
}

std::vector<int>
Editor::selectionActionIndices() const
{
    // selected groups win (their members ARE the multi-selection then);
    // without a group selection the row multi-selection applies, and a
    // single selected row is the fallback
    std::vector<int> indices = selectedGroupsMemberIndices();
    if (indices.empty()) { indices = mMultiSelectedIndices; }
    if (indices.empty() and mSelectedIndex >= 0)
    {
        indices.push_back(mSelectedIndex);
    }
    std::sort(indices.begin(), indices.end());
    indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
    return indices;
}

void
Editor::beginGroupDrag(DragMode mode, int handle,
                        const sf::Vector2f& mouseWorldPosPx)
{
    if (mWorld == nullptr) { return; }
    // the drag acts on the whole current selection: group members, the
    // row multi-selection (move tool) or the single selected object
    const auto members = selectionActionIndices();
    if (members.empty()) { return; }
    const auto& objects = mWorld->getSceneObjects().at(mSelectedLevel);
    mGroupDragIndices = members;
    mGroupDragStarts.clear();
    mGroupDragBodyIds.clear();
    for (const int index : members)
    {
        mGroupDragStarts.push_back(
            objects.at(static_cast<std::size_t>(index)));
        mGroupDragBodyIds.push_back(
            objects.at(static_cast<std::size_t>(index)).mPhysicsBodyId);
    }
    mGroupDragStartBBox = groupBBox(members);
    mGroupDragStartMousePx = mouseWorldPosPx;
    mGroupDragScale = { 1.f, 1.f };
    mDragMode = mode;
    mDragHandle = handle;
    if (mode == DragMode::Rotate)
    {
        // the group rotates around its bounding-box center
        mGroupRotatePivotPx = { mGroupDragStartBBox.position.x
                                    + mGroupDragStartBBox.size.x / 2.f,
                                mGroupDragStartBBox.position.y
                                    + mGroupDragStartBBox.size.y / 2.f };
        mGroupRotateStartMouseAngle
            = vectorAngle(mouseWorldPosPx - mGroupRotatePivotPx);
    }
    // commit fallback for a press+release without any movement
    mLastPreviewCenterPx = { mGroupDragStartBBox.position.x
                                  + mGroupDragStartBBox.size.x / 2.f,
                              mGroupDragStartBBox.position.y
                                  + mGroupDragStartBBox.size.y / 2.f };
    mLastPreviewSizePx = { mGroupDragStartBBox.size.x,
                           mGroupDragStartBBox.size.y };
}

void
Editor::updateGroupDrag(const sf::Vector2f& mouseWorldPosPx)
{
    if (mWorld == nullptr or mGroupDragIndices.empty()) { return; }

    if (mDragMode == DragMode::Move)
    {
        // translate every member by the mouse delta: live body moves, the
        // params are updated by the physics API, nothing is recreated
        const sf::Vector2f delta = mouseWorldPosPx - mGroupDragStartMousePx;
        for (std::size_t k = 0; k < mGroupDragIndices.size(); ++k)
        {
            const auto& start = mGroupDragStarts.at(k);
            const b2Vec2 newCenter{
                Converter::pixelsToMeters(
                    Converter::metersToPixels(start.mPosition.x) + delta.x),
                Converter::pixelsToMeters(
                    Converter::metersToPixels(start.mPosition.y) + delta.y) };
            mWorld->moveSceneObject(mGroupDragBodyIds.at(k), newCenter);
        }
    }
    else if (mDragMode == DragMode::Resize)
    {
        // scale the group's bounding box around the anchored edge: member
        // positions and sizes scale by the same factor per axis
        const int maskX = kHandles[mDragHandle].maskX;
        const int maskY = kHandles[mDragHandle].maskY;
        const sf::FloatRect& b = mGroupDragStartBBox;
        float scaleX = 1.f;
        float anchorX = b.position.x;
        if (maskX != 0)
        {
            const float newSize = std::max(
                maskX > 0 ? mouseWorldPosPx.x - b.position.x
                          : b.position.x + b.size.x - mouseWorldPosPx.x,
                kMinObjectSize);
            scaleX = newSize / std::max(1.f, b.size.x);
            anchorX = maskX > 0 ? b.position.x : b.position.x + b.size.x;
        }
        float scaleY = 1.f;
        float anchorY = b.position.y;
        if (maskY != 0)
        {
            const float newSize = std::max(
                maskY > 0 ? mouseWorldPosPx.y - b.position.y
                          : b.position.y + b.size.y - mouseWorldPosPx.y,
                kMinObjectSize);
            scaleY = newSize / std::max(1.f, b.size.y);
            anchorY = maskY > 0 ? b.position.y : b.position.y + b.size.y;
        }
        mGroupDragScale = { scaleX, scaleY };
        // live preview: the group's scaled bounding box (the bodies are
        // recreated with the final geometry on release)
        sf::FloatRect preview{ b };
        if (maskX > 0) { preview.size.x = b.size.x * scaleX; }
        if (maskX < 0)
        {
            preview.position.x = b.position.x + b.size.x - b.size.x * scaleX;
            preview.size.x = b.size.x * scaleX;
        }
        if (maskY > 0) { preview.size.y = b.size.y * scaleY; }
        if (maskY < 0)
        {
            preview.position.y = b.position.y + b.size.y - b.size.y * scaleY;
            preview.size.y = b.size.y * scaleY;
        }
        mLastPreviewCenterPx = { preview.position.x + preview.size.x / 2.f,
                                  preview.position.y + preview.size.y / 2.f };
        mLastPreviewSizePx = { preview.size.x, preview.size.y };
        mWorld->setResizePreview(mLastPreviewCenterPx, mLastPreviewSizePx,
                                 true);
    }
    else if (mDragMode == DragMode::Rotate)
    {
        // every member rotates by the same delta around the shared pivot;
        // rotateSceneObject pivots the incremental delta around the
        // (fixed) group pivot and stores the absolute angle + center
        const float delta
            = vectorAngle(mouseWorldPosPx - mGroupRotatePivotPx)
              - mGroupRotateStartMouseAngle;
        const b2Vec2 pivotM{
            Converter::pixelsToMeters(mGroupRotatePivotPx.x),
            Converter::pixelsToMeters(mGroupRotatePivotPx.y) };
        for (std::size_t k = 0; k < mGroupDragIndices.size(); ++k)
        {
            mWorld->rotateSceneObject(
                mGroupDragBodyIds.at(k),
                mGroupDragStarts.at(k).mRotation + delta, pivotM);
        }
    }
}

void
Editor::endGroupDrag()
{
    if (mWorld == nullptr or mGroupDragIndices.empty()) { return; }
    auto& objects = mWorld->getSceneObjects().at(mSelectedLevel);

    if (mDragMode == DragMode::Resize)
    {
        // commit the previewed scaling into every member and recreate its
        // body once (the body ids change, so the member outlines re-sync)
        const sf::FloatRect& b = mGroupDragStartBBox;
        const int maskX = kHandles[mDragHandle].maskX;
        const int maskY = kHandles[mDragHandle].maskY;
        const float anchorX
            = maskX > 0 ? b.position.x : b.position.x + b.size.x;
        const float anchorY
            = maskY > 0 ? b.position.y : b.position.y + b.size.y;
        for (std::size_t k = 0; k < mGroupDragIndices.size(); ++k)
        {
            const int index = mGroupDragIndices.at(k);
            const auto& start = mGroupDragStarts.at(k);
            auto& object = objects.at(static_cast<std::size_t>(index));
            const float startCx
                = Converter::metersToPixels(start.mPosition.x);
            const float startCy
                = Converter::metersToPixels(start.mPosition.y);
            const float startW = Converter::metersToPixels(start.mSize.x);
            const float startH = Converter::metersToPixels(start.mSize.y);
            const float newW = std::max(startW * mGroupDragScale.x,
                                        kMinObjectSize);
            const float newH = std::max(startH * mGroupDragScale.y,
                                        kMinObjectSize);
            const float newCx
                = anchorX + (startCx - anchorX) * mGroupDragScale.x;
            const float newCy
                = anchorY + (startCy - anchorY) * mGroupDragScale.y;
            object.mPosition = { Converter::pixelsToMeters(newCx),
                                 Converter::pixelsToMeters(newCy) };
            object.mSize = { Converter::pixelsToMeters(newW),
                            Converter::pixelsToMeters(newH) };
            mGroupDragBodyIds.at(k)
                = mWorld->updateSceneObject(mGroupDragBodyIds.at(k));
        }
        syncMultiSelectionHighlight();
    }
    // Move/Rotate were applied live through the physics API: the bodies
    // already carry the final transform (params included), nothing to commit

    // one undo entry per CHANGED member (undo steps back member by member)
    for (std::size_t k = 0; k < mGroupDragIndices.size(); ++k)
    {
        const int index = mGroupDragIndices.at(k);
        if (index < 0 or index >= static_cast<int>(objects.size()))
        {
            continue;
        }
        const auto& after = objects.at(static_cast<std::size_t>(index));
        if (objectStatesDiffer(mGroupDragStarts.at(k), after))
        {
            UndoEntry entry{ mSelectedLevel, index, UndoEntry::Kind::Edit,
                             mGroupDragStarts.at(k), mGroupDragStarts.at(k) };
            entry.after = after;
            pushUndoEntry(entry);
        }
    }

    mWorld->setResizePreview({}, {}, false);
    mGroupDragIndices.clear();
    mGroupDragStarts.clear();
    mGroupDragBodyIds.clear();
    mDragMode = DragMode::None;
    mDragHandle = -1;
}

void
Editor::drawRulerOverlay()
{
    if (mActiveTool != Tool::Ruler or not mRulerValid) { return; }
    // world px -> screen px, same factor the panels and the collider
    // net use; the measurement itself is in WORLD px so it stays
    // correct at every scene zoom
    const float scale = dockZoom();
    auto* drawList = ImGui::GetForegroundDrawList();
    const ImVec2 pStart{ mRulerStartPx.x * scale, mRulerStartPx.y * scale };
    const ImVec2 pEnd{ mRulerEndPx.x * scale, mRulerEndPx.y * scale };
    const auto rulerCol = IM_COL32(60, 255, 60, 210);
    // faint horizontal ground guide through the start point visualizes
    // where the angle is measured from (same look as the reference ruler)
    const auto guideCol = IM_COL32(60, 255, 60, 80);
    drawList->AddLine(ImVec2(pStart.x, pStart.y), ImVec2(pEnd.x, pStart.y),
                      guideCol, 1.f);
    drawList->AddLine(pStart, pEnd, rulerCol, 2.f);
    drawList->AddCircleFilled(pStart, 3.f, rulerCol);
    drawList->AddCircleFilled(pEnd, 3.f, rulerCol);
    // length + angle from the ground (horizontal), positive upwards
    const float dx = mRulerEndPx.x - mRulerStartPx.x;
    const float dy = mRulerEndPx.y - mRulerStartPx.y;
    const float lengthPx = std::sqrt(dx * dx + dy * dy);
    const float angleDeg = std::atan2(-dy, dx) * 180.f / 3.14159265359f;
    char label[64];
    std::snprintf(label, sizeof(label), "%.1f px | %.1f deg", lengthPx,
                  angleDeg);
    drawList->AddText(ImVec2(pEnd.x + 8.f, pEnd.y - 8.f),
                      IM_COL32(255, 255, 255, 220), label);
}

void
Editor::drawGroupSelectionOverlay()
{
    if (mWorld == nullptr or mSelectedGroupIds.empty()) { return; }
    const auto members = selectedGroupsMemberIndices();
    if (members.empty()) { return; }
    const sf::FloatRect bbox = groupBBox(members);
    // world px -> screen px, same factor the panel positions use
    const float scale = dockZoom();
    auto* drawList = ImGui::GetForegroundDrawList();
    const ImVec2 min{ bbox.position.x * scale, bbox.position.y * scale };
    const ImVec2 max{ (bbox.position.x + bbox.size.x) * scale,
                      (bbox.position.y + bbox.size.y) * scale };
    drawList->AddRect(min, max, IM_COL32(90, 220, 120, 255), 0.f, 0, 2.f);
    if (mActiveTool == Tool::Resize)
    {
        // 8 resize handles on the bounding box, same layout as the
        // single-object handles
        for (const auto& handle : kHandles)
        {
            const ImVec2 center{
                (min.x + max.x) / 2.f
                    + handle.relativePos.x * (max.x - min.x) / 2.f,
                (min.y + max.y) / 2.f
                    + handle.relativePos.y * (max.y - min.y) / 2.f };
            drawList->AddCircleFilled(center, 4.f,
                                       IM_COL32(255, 200, 60, 255));
        }
    }
    else if (mActiveTool == Tool::Rotate)
    {
        // pivot marker at the bounding-box center
        const ImVec2 center{ (min.x + max.x) / 2.f, (min.y + max.y) / 2.f };
        drawList->AddCircleFilled(center, 5.f, IM_COL32(255, 200, 60, 255));
        drawList->AddLine({ center.x - 9.f, center.y },
                          { center.x + 9.f, center.y },
                          IM_COL32(255, 200, 60, 255), 2.f);
        drawList->AddLine({ center.x, center.y - 9.f },
                          { center.x, center.y + 9.f },
                          IM_COL32(255, 200, 60, 255), 2.f);
    }
}

void
Editor::drawBakeNameWindow()
{
    if (not mShowBakeNameWindow) { return; }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(360.f, 0.f), ImGuiCond_Appearing);
    if (ImGui::Begin("Bake object", &mShowBakeNameWindow,
                     ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse))
    {
        ImGui::TextWrapped("Name of the baked object - it becomes the "
                           "object name and the file name of the texture "
                           "png and the reuse json.");
        const bool apply = ImGui::InputText(
            "Name##bakeObject", mBakeNameBuffer, sizeof(mBakeNameBuffer),
            ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        if (ImGui::Button("Bake"))
        {
            const std::string name = mBakeNameBuffer;
            mShowBakeNameWindow = false;
            bakeSelectionToObject(name);
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) { mShowBakeNameWindow = false; }
        if (apply)
        {
            const std::string name = mBakeNameBuffer;
            mShowBakeNameWindow = false;
            bakeSelectionToObject(name);
        }
        ImGui::TextDisabled("suggestion: %s", defaultBakeName().c_str());
    }
    ImGui::End();
}

void
Editor::drawGroupRenameWindow()
{
    if (mGroupRenameId.empty()) { return; }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(320.f, 0.f), ImGuiCond_Appearing);
    if (ImGui::Begin("Rename group", nullptr,
                     ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse))
    {
        bool apply = ImGui::InputText("Name##renameGroup", mGroupRenameBuffer,
                                      sizeof(mGroupRenameBuffer),
                                      ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        if (ImGui::Button("Apply")) { apply = true; }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) { mGroupRenameId.clear(); }
        ImGui::TextWrapped("Groups only organize the object list; they have "
                           "no scene representation.");
        if (apply)
        {
            for (auto& [id, name] : mObjectGroups)
            {
                if (id == mGroupRenameId)
                {
                    name = mGroupRenameBuffer;
                    fmt::print("LevelEditor: group {} renamed to '{}'.\n",
                               id, name);
                    break;
                }
            }
            mGroupRenameId.clear();
        }
    }
    ImGui::End();
}

void
Editor::saveEditorSettings()
{
    std::ofstream oSet(mSettingsPath);
    if (not oSet.is_open())
    {
        fmt::print("LevelEditor: could not open {} for writing.\n",
                   mSettingsPath);
        return;
    }
    nlohmann::json settings = { {"undoSteps", mMaxUndoSteps},
        {"referenceImage",
         {{"path", mReferencePath},
          {"zoom", mReferenceZoom},
          {"opacity", mReferenceOpacity},
          {"visible", mShowReferenceImage},
          {"gridEnabled", mReferenceGridEnabled},
          {"gridCellWidth", mReferenceGridCellWidth},
          {"gridCellHeight", mReferenceGridCellHeight},
          {"gridLockAspect", mReferenceGridLockAspect},
          {"gridAspectX", mReferenceGridAspectX},
          {"gridAspectY", mReferenceGridAspectY},
          {"gridThickness", mReferenceGridThickness},
          {"gridAlpha", mReferenceGridAlpha},
          {"gridOffsetX", mReferenceGridOffset.x},
          {"gridOffsetY", mReferenceGridOffset.y},
          {"gridColor", nlohmann::json::array(
            { mReferenceGridColor.x, mReferenceGridColor.y,
              mReferenceGridColor.z })}}} };
    settings["perspectiveTiles"] = {
        {"id", mPerspectiveParams.tilesetId},
        {"tileWidth", mPerspectiveParams.tileWidthPx},
        {"tileHeight", mPerspectiveParams.tileHeightPx},
        {"depth", mPerspectiveParams.depthPx},
        {"angle", mPerspectiveParams.angleDeg},
        {"autoGenerate", mPerspectiveAutoGenerate},
        {"top", nlohmann::json::array(
            { mPerspectiveParams.topColor.r, mPerspectiveParams.topColor.g,
              mPerspectiveParams.topColor.b })},
        {"front", nlohmann::json::array(
            { mPerspectiveParams.frontColor.r, mPerspectiveParams.frontColor.g,
              mPerspectiveParams.frontColor.b })},
        {"wall", nlohmann::json::array(
            { mPerspectiveParams.wallColor.r, mPerspectiveParams.wallColor.g,
              mPerspectiveParams.wallColor.b })},
        {"side", nlohmann::json::array(
            { mPerspectiveParams.sideColor.r,
              mPerspectiveParams.sideColor.g,
              mPerspectiveParams.sideColor.b })},
        {"thinWalkCollision", mPerspectiveParams.thinWalkCollision},
        {"wallTiles", mPerspectiveParams.wallTiles}};
    oSet << settings.dump(2) << "\n";
    fmt::print("LevelEditor: saved editor-settings to {}\n",
               mSettingsPath);
}

void
Editor::loadEditorSettings()
{
    std::ifstream iSet(mSettingsPath);
    if (not iSet.is_open()) { return; }
    try
    {
        nlohmann::json settings = nlohmann::json::parse(iSet);
        if (settings.contains("undoSteps"))
        {
            mMaxUndoSteps = std::clamp(settings["undoSteps"].get<int>(), 1, 500);
        }
        if (settings.contains("referenceImage"))
        {
            const auto& reference = settings["referenceImage"];
            // the chosen settings persist; the texture load can still fail
            // (e.g. the file no longer exists), which only logs
            mReferenceZoom =
                std::clamp(reference.value("zoom", 1.f), 0.05f, 8.f);
            mReferenceOpacity =
                std::clamp(reference.value("opacity", 1.f), 0.1f, 1.f);
            mShowReferenceImage = reference.value("visible", false);
            mReferenceGridEnabled = reference.value("gridEnabled", false);
            mReferenceGridCellWidth = std::clamp(
                reference.value("gridCellWidth", 640.f), 32.f, 2560.f);
            mReferenceGridCellHeight = std::clamp(
                reference.value("gridCellHeight", 360.f), 18.f, 1440.f);
            mReferenceGridLockAspect =
                reference.value("gridLockAspect", true);
            mReferenceGridAspectX = std::clamp(
                reference.value("gridAspectX", 16.f), 1.f, 4096.f);
            mReferenceGridAspectY = std::clamp(
                reference.value("gridAspectY", 9.f), 1.f, 4096.f);
            if (mReferenceGridLockAspect)
            {
                // keep the stored ratio authoritative over a stale height
                mReferenceGridCellHeight = std::clamp(
                    mReferenceGridCellWidth * mReferenceGridAspectY
                        / mReferenceGridAspectX, 18.f, 1440.f);
            }

            mReferenceGridThickness = std::clamp(
                reference.value("gridThickness", 1.f), 0.5f, 8.f);
            mReferenceGridAlpha = std::clamp(
                reference.value("gridAlpha", 0.75f), 0.f, 1.f);
            mReferenceGridOffset = ImVec2(
                reference.value("gridOffsetX", 0.f),
                reference.value("gridOffsetY", 0.f));
            if (reference.contains("gridColor")
                && reference["gridColor"].is_array()
                && reference["gridColor"].size() == 3)
            {
                const auto& gridColor = reference["gridColor"];
                mReferenceGridColor = ImVec4(
                    std::clamp(gridColor[0].get<float>(), 0.f, 1.f),
                    std::clamp(gridColor[1].get<float>(), 0.f, 1.f),
                    std::clamp(gridColor[2].get<float>(), 0.f, 1.f), 1.f);
            }
            const std::string path = reference.value("path", "");
            if (not path.empty())
            {
                loadReferenceImage(path);
            }
        }
        if (settings.contains("perspectiveTiles"))
        {
            const auto& perspective = settings["perspectiveTiles"];
            mPerspectiveParams.tilesetId
                = perspective.value("id", "perspective_plate");
            mPerspectiveParams.tileWidthPx = std::clamp(
                perspective.value("tileWidth", 50), 8, 512);
            mPerspectiveParams.tileHeightPx = std::clamp(
                perspective.value("tileHeight", 10), 2, 512);
            mPerspectiveParams.depthPx = std::clamp(
                perspective.value("depth", 10), 1, 4096);
            mPerspectiveParams.angleDeg = std::clamp(
                perspective.value("angle", 26.57f), 5.f, 175.f);
            mPerspectiveParams.thinWalkCollision
                = perspective.value("thinWalkCollision", true);
            mPerspectiveParams.wallTiles
                = perspective.value("wallTiles", true);
            mPerspectiveAutoGenerate
                = perspective.value("autoGenerate", false);
            const auto loadColor = [](const nlohmann::json& json,
                                     sf::Color fallback) -> sf::Color
            {
                if (not json.is_array() or json.size() < 3)
                {
                    return fallback;
                }
                return { static_cast<std::uint8_t>(json.at(0).get<int>()),
                         static_cast<std::uint8_t>(json.at(1).get<int>()),
                         static_cast<std::uint8_t>(json.at(2).get<int>()) };
            };
            mPerspectiveParams.topColor = loadColor(
                perspective.contains("top") ? perspective["top"]
                                            : nlohmann::json(),
                sf::Color(212, 190, 205));
            mPerspectiveParams.frontColor = loadColor(
                perspective.contains("front") ? perspective["front"]
                                              : nlohmann::json(),
                sf::Color(215, 123, 186));
            mPerspectiveParams.wallColor = loadColor(
                perspective.contains("wall") ? perspective["wall"]
                                             : nlohmann::json(),
                sf::Color(118, 66, 102));
            mPerspectiveParams.sideColor = loadColor(
                perspective.contains("side") ? perspective["side"]
                    : (perspective.contains("shadow")
                           ? perspective["shadow"]
                           : nlohmann::json()),
                sf::Color(150, 88, 132));
        }
        fmt::print("LevelEditor: loaded editor-settings from {}\n",
                   mSettingsPath);
    }
    catch (const std::exception& e)
    {
        fmt::print("LevelEditor: could not read editor-settings {}: {}\n",
                   mSettingsPath, e.what());
    }
}

void
Editor::drawEditorSettings()
{
    if (not mShowEditorSettings) { return; }
    ImGui::SetNextWindowPos(
        ImVec2(kCanvasWidth * dockZoom() + 12.f, 120.f),
        ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(340.f, 0.f), ImGuiCond_Appearing);
    if (ImGui::Begin("Level Editor Settings", &mShowEditorSettings,
                     ImGuiWindowFlags_NoCollapse))
    {
        // how many edits are kept on the undo stack; applied live
        if (ImGui::InputInt("Undo steps", &mMaxUndoSteps, 1, 10))
        {
            mMaxUndoSteps = std::clamp(mMaxUndoSteps, 1, 500);
            while (static_cast<int>(mUndoStack.size()) > mMaxUndoSteps)
            {
                mUndoStack.pop_front();
            }
            while (static_cast<int>(mRedoStack.size()) > mMaxUndoSteps)
            {
                mRedoStack.pop_front();
            }
        }
        ImGui::TextWrapped("STRG+Z undoes the last object edit, "
                           "STRG+SHIFT+Z (or STRG+Y) redoes it; TAB cycles "
                           "the tools. Up to 'Undo steps' edits are "
                           "remembered.");
        ImGui::Separator();
        ImGui::SetNextItemWidth(215);
        ImGui::InputText("Settings file", mSettingsPath,
                         IM_ARRAYSIZE(mSettingsPath));
        ImGui::SameLine();
        if (ImGui::Button("Save as default"))
        {
            saveEditorSettings();
            // persist the whole editor layout as well: play window,
            // scene zoom, all ImGui window positions (imgui.ini)
            if (mLayoutSaveHook) { mLayoutSaveHook(); }
        }

        ImGui::Separator();
        ImGui::TextWrapped("Tileset cleanup: deletes every png (+ its json "
                           "sidecar) in assets/scenes/tilesets that no "
                           "level json references - generated perspective "
                           "kits accumulate there over time.");
        if (ImGui::Button("Cleanup tilesets...")) { beginCleanupTilesets(); }
    }
    ImGui::End();

    drawCleanupTilesetsWindow();
}

/// ---- tile placement tools (TilePlacer / TileRemover) -------------------

sf::Vector2i
Editor::tileCellAt(const sf::Vector2f& posPx) const
{
    const float cellW = static_cast<float>(std::max(mGridCellWidth, 1));
    const float cellH = static_cast<float>(std::max(mGridCellHeight, 1));
    return { static_cast<int>(std::floor(posPx.x / cellW)),
             static_cast<int>(std::floor(posPx.y / cellH)) };
}

sf::Vector2f
Editor::tileCellCenterPx(const sf::Vector2i& cell) const
{
    const float cellW = static_cast<float>(std::max(mGridCellWidth, 1));
    const float cellH = static_cast<float>(std::max(mGridCellHeight, 1));
    return { (static_cast<float>(cell.x) + 0.5f) * cellW,
             (static_cast<float>(cell.y) + 0.5f) * cellH };
}

sf::Vector2f
Editor::gridOverlayCellSize() const
{
    // the overlay previews the grid the paint strokes snap to: the
    // brush tile size (syncTileGridToBrush keeps mGridCell* in sync,
    // also for perspective plate painting)
    return { static_cast<float>(std::max(mGridCellWidth, 4)),
             static_cast<float>(std::max(mGridCellHeight, 4)) };
}

void
Editor::syncTileGridToBrush()
{
    if (mWorld == nullptr or mEditTileCol < 0 or mEditTextureId.empty())
    {
        return;
    }
    // the brush tile dictates the grid: painting snaps to the tile size
    auto& registry = mWorld->getTextureRegistry();
    if (registry.tileset(mEditTextureId) == nullptr) { return; }
    const sf::IntRect rect = registry.textureRect(mEditTextureId,
                                                 mEditTileCol, mEditTileRow);
    if (rect.size.x <= 0 or rect.size.y <= 0) { return; }
    mGridCellWidth = rect.size.x;
    mGridCellHeight = rect.size.y;
    mShowGrid = true;
    // same overlay update as the grid controls (cell size + color + show)
    const sf::Color color = mGridColorIndex == 1 ? sf::Color(0, 255, 0, 90)
                                                 : sf::Color(255, 0, 0, 90);
    // plate paint mode: the grid preview shows whole PLATES (2 cells
    // wide, k+1 cells tall), not single tiles - the painting itself
    // still snaps to the tile size (mGridCell* stays the tile size)
    mWorld->setGridOverlay(true, gridOverlayCellSize(), color);
}

void
Editor::beginTileStroke(bool erase, const sf::Vector2f& posPx)
{
    if (mWorld == nullptr) { return; }
    if (mActiveTool == Tool::TileRemover) { erase = true; }
    if (not erase)
    {
        // painting requires a loaded tileset tile as the brush
        auto& registry = mWorld->getTextureRegistry();
        if (mEditTileCol < 0 or registry.texture(mEditTextureId) == nullptr
            or registry.tileset(mEditTextureId) == nullptr)
        {
            fmt::print("LevelEditor: tile placer needs a picked tileset tile "
                       "as the brush (texture picker).\n");
            return;
        }
        // the procedural working tileset must never be painted with
        // in a plain tile stroke: redirect the brush to the
        // parameter-baked copy so painted tiles stay stable when the
        // params change later. Plate paint mode is exempt: it
        // resolves the kit itself and the picked brush kit wins
        // (also the working one, e.g. after customizing its sidecar
        // collision in the tile collision editor).
        if (mEditTextureId == mPerspectiveParams.tilesetId
            and not mPlatePaintActive)
        {
            const std::string bakedId = ensureBakedPerspectiveTileset();
            if (not bakedId.empty())
            {
                mEditTextureId = bakedId;
                if (tileToolActive()) { syncTileGridToBrush(); }
            }
        }
        syncTileGridToBrush();
        // every paint stroke gets its own list group: all tiles placed
        // until the mouse is released end up together in the object
        // list; it is created lazily with the FIRST tile actually
        // placed (see placeTileAt), so a stroke that ends up painting
        // nothing never leaves a phantom group behind (erase strokes
        // never create a group)
    }
    mTileStrokeActive = true;
    mTileStrokeErase = erase;
    mTileStrokePrevPosPx = posPx;
    mTileStrokePrevValid = false;
    mTileStrokeIndices.clear();
    mTileStrokePlacedParams.clear();
    mTileStrokeRemoved.clear();
    if (mPlatePaintActive and not erase)
    {
        // perspective paint: the drag spans whole columns and paints
        // the whole structure (plate, wall or pillar) with the correct
        // kit tiles; no per-cell painting
        mPlateStrokeAnchorCell = tileCellAt(posPx);
        paintPerspectiveStroke(mPlateStrokeAnchorCell);
        return;
    }
    updateTileStroke(posPx);
}

void
Editor::updateTileStroke(const sf::Vector2f& posPx)
{
    if (not mTileStrokeActive) { return; }
    if (mPlatePaintActive and not mTileStrokeErase)
    {
        paintPerspectiveStroke(tileCellAt(posPx));
        return;
    }
    const auto paint = [this](const sf::Vector2f& pos)
    {
        const sf::Vector2f center = tileCellCenterPx(tileCellAt(pos));
        if (mTileStrokeErase) { eraseTileAt(center); }
        else { placeTileAt(center); }
    };
    if (not mTileStrokePrevValid)
    {
        paint(posPx);
    }
    else
    {
        // interpolate: a fast drag must not leave gaps between the
        // sampled positions; walk the line in half-cell steps
        const sf::Vector2f delta = posPx - mTileStrokePrevPosPx;
        const float dist = std::sqrt(delta.x * delta.x + delta.y * delta.y);
        const float step = std::min(
            static_cast<float>(std::max(mGridCellWidth, 1)),
            static_cast<float>(std::max(mGridCellHeight, 1))) / 2.f;
        const int steps = dist > step ? static_cast<int>(dist / step) : 1;
        for (int k = 1; k <= steps; ++k)
        {
            paint(mTileStrokePrevPosPx
                  + delta * (static_cast<float>(k) / steps));
        }
    }
    mTileStrokePrevPosPx = posPx;
    mTileStrokePrevValid = true;
}

void
Editor::placeTileAt(const sf::Vector2f& cellCenterPx)
{
    if (mWorld == nullptr) { return; }
    // painting always places the tile, even over occupied cells: cosmetic
    // tiles can cover physics objects and objects on other layers; the
    // replace option only clears tile-sized objects of the cell first so
    // the cell is not doubled up (big manually built geometry always stays)
    if (mReplaceTiles) { eraseTileAt(cellCenterPx); }
    auto& registry = mWorld->getTextureRegistry();
    const sf::IntRect rect = registry.textureRect(mEditTextureId,
                                                 mEditTileCol, mEditTileRow);

    // store the semantic id when the picked tile is mapped in
    // semantic.json: the object then re-skins with the mapping, not with
    // the concrete texture it was painted with
    const std::string semanticId
        = registry.semanticIdFor(mEditTextureId, mEditTileCol, mEditTileRow);
    const std::string& storedId = semanticId.empty() ? mEditTextureId
                                                      : semanticId;

    // unique, equally wide names: the next free counter suffix of all
    // tile-placed objects of this level (_0000, _0001, ...); tiles painted
    // in an earlier session keep counting on from their stored suffixes
    int maxCounter = -1;
    const ELevel level = mWorld->getActiveLevel();
    for (const auto& existing
         : mWorld->getSceneObjects().at(level))
    {
        const std::string& name = existing.mName;
        const auto lastUnderscore = name.rfind('_');
        if (lastUnderscore == std::string::npos
            or name.size() - lastUnderscore - 1 != 4)
        {
            continue;
        }
        const std::string suffix = name.substr(lastUnderscore + 1);
        if (not std::all_of(suffix.begin(), suffix.end(), ::isdigit))
        {
            continue;
        }
        maxCounter = std::max(maxCounter, std::stoi(suffix));
    }

    SceneObjectPhysicsParameters object{
        { cellCenterPx.x, cellCenterPx.y },
        { static_cast<float>(rect.size.x), static_cast<float>(rect.size.y) },
        fmt::format("tile_{}_{}_{}_{:04d}", storedId, mEditTileCol,
                    mEditTileRow, maxCounter + 1),
        b2BodyType::b2_staticBody,
        storedId,
        EntityType::None,
        mEditLayer,
        0.f,
        mEditHasPhysics,
        mEditTileCol,
        mEditTileRow,
        // visual offset is taken from the edit buffers so tiles can be
        // painted pre-offset (set OffsetX/OffsetY before the stroke)
        { mEditVisualOffsetX, mEditVisualOffsetY }
    };
    // per-tile collision of the tileset sidecar (partial tiles, edge
    // tiles): overrides the full-cell box and may drop physics (kind None)
    bool hasPhysics = mEditHasPhysics;
    object.mCollisionParts = collisionPartsFor(
        storedId, mEditTileCol, mEditTileRow,
        { static_cast<float>(rect.size.x), static_cast<float>(rect.size.y) },
        hasPhysics);
    object.mHasPhysics = hasPhysics;
    // stroke tiles join the stroke's auto-created list group; it is
    // created with the first tile actually placed - an empty stroke
    // (e.g. a plate drag outside the level bounds) never leaves a
    // phantom group in the objects list
    if (mTileStrokeActive and not mTileStrokeErase
        and mPaintStrokeGroupId.empty())
    {
        mPaintStrokeGroupId = createObjectGroup(
            mPlatePaintActive ? perspectiveGroupName() : "tiles");
    }
    object.mGroupId = mPaintStrokeGroupId;
    auto& added = mWorld->addSceneObject(level, std::move(object));
    auto& objects = mWorld->getSceneObjects().at(level);
    mTileStrokePlacedParams.push_back(added);
    mTileStrokeIndices.push_back(static_cast<int>(objects.size()) - 1);
}

std::string
Editor::ensureBakedPerspectiveTileset()
{
    if (mWorld == nullptr) { return {}; }
    const std::string bakedId
        = RyuSuite::PerspectiveTileGenerator::bakedTilesetId(
            mPerspectiveParams);
    auto& registry = mWorld->getTextureRegistry();
    if (registry.tileset(bakedId) == nullptr
        or not std::filesystem::exists(fmt::format(
            "assets/scenes/tilesets/{}.png", bakedId)))
    {
        auto baked = mPerspectiveParams;
        baked.tilesetId = bakedId;
        if (not RyuSuite::PerspectiveTileGenerator::generate(
                baked, registry))
        {
            return {};
        }
        fmt::print("LevelEditor: baked perspective tileset '{}' for "
                   "painting.\n",
                   bakedId);
    }
    return bakedId;
}

const char*
Editor::perspectiveGroupName() const
{
    switch (mPerspectivePaint)
    {
    case PerspectivePaint::Wall:
        return "wall";
    case PerspectivePaint::Pillar:
        return "pillar";
    case PerspectivePaint::Plate:
    default:
        return "plate";
    }
}

void
Editor::paintPerspectiveStroke(const sf::Vector2i& currentCell)
{
    if (mWorld == nullptr) { return; }
    auto& registry = mWorld->getTextureRegistry();

    // a perspective KIT TILESET picked as the brush wins (e.g. a
    // baked copy whose collision was customized in the tile
    // collision editor): its own kit layout is used, so plates, walls
    // and pillars can be painted from any kit, not just the current
    // parameters'
    const auto kitRowsOf = [&](const std::string& id) -> int
    {
        const auto* info = registry.tileset(id);
        const auto* texture = registry.texture(id);
        if (info == nullptr or texture == nullptr) { return 0; }
        if (info->tileWidth <= 0 or info->tileHeight <= 0) { return 0; }
        const int cols = static_cast<int>(texture->getSize().x)
            / info->tileWidth;
        // perspective kit layout: 6k+5 columns
        if (cols < 11 or (cols - 5) % 6 != 0) { return 0; }
        return (cols - 5) / 6;
    };
    std::string tilesetId;
    int k = 0;
    if (not mEditTextureId.empty() and kitRowsOf(mEditTextureId) >= 1)
    {
        // the picked brush kit wins - ANY kit, including the working
        // tileset (whose sidecar collision may have been customized)
        tilesetId = mEditTextureId;
        k = kitRowsOf(mEditTextureId);
    }
    // else: paint with the parameter-baked copy of the current kit
    if (tilesetId.empty())
    {
        tilesetId = ensureBakedPerspectiveTileset();
        if (tilesetId.empty()) { return; }
        k = kitRowsOf(tilesetId);
    }

    // geometry of the BRUSH KIT, not of the working parameters: every
    // index formula (mirrored columns, front columns, wall row) is
    // derived from the kit's own band rows and cell size, so a plate,
    // wall or pillar painted from a stored kit keeps that kit's angle
    // and depth
    using PTG = RyuSuite::PerspectiveTileGenerator;
    PTG::Params kit = mPerspectiveParams;
    int kitRasterRows = 1;
    if (const auto* info = registry.tileset(tilesetId); info != nullptr)
    {
        kit.tileWidthPx = info->tileWidth;
        kit.tileHeightPx = info->tileHeight;
        kitRasterRows = info->rows;
    }
    if (k < 1) { k = 1; }
    kit.depthPx = k * std::max(kit.tileHeightPx, 1);
    kit.wallTiles = kitRasterRows > 1;
    const PTG::Geometry geom = PTG::computeGeometry(kit);
    const bool hasWallRow = geom.rows > 1;
    if (mPerspectivePaint == PerspectivePaint::Wall and not hasWallRow)
    {
        fmt::print("LevelEditor: kit '{}' has no wall surface row - enable "
                   "'Wall surface tiles' and regenerate it.\n",
                   tilesetId);
        return;
    }
    fmt::print("LevelEditor: {} painted from kit '{}' ({} band rows, {} "
               "kit rows, brush '{}').\n",
               perspectiveGroupName(), tilesetId, k, geom.rows,
               mEditTextureId);

    // drop the tiles this stroke placed so far (descending keeps the
    // earlier recorded indices valid); the structure follows the drag
    // live
    const ELevel level = mWorld->getActiveLevel();
    auto& indices = mTileStrokeIndices;
    for (auto it = indices.rbegin(); it != indices.rend(); ++it)
    {
        removeSceneObjectAtIndex(level, *it);
    }
    indices.clear();
    mTileStrokePlacedParams.clear();

    // direction: the radio button, and (only for the CURRENT
    // parameters' baked kit) an angle > 90 deg ALSO shears right;
    // the flipped tile content then inverts which kit columns
    // render which direction. A foreign brush kit has fixed tiles,
    // so there the radio button alone decides.
    const bool flip = tilesetId == PTG::bakedTilesetId(mPerspectiveParams)
        and geom.shear < 0;
    const bool visRight = mPlatePaintRightLean or flip;
    const bool baseCols = (visRight == flip);

    // columns and the top band's top row, per paint mode. Every piece
    // covers whole cells: its front faces fill their cells and its top
    // band sits on the k rows above them, so pieces abut on the grid
    // whatever their width. The clicked cell is the piece's TOP-LEFT
    // cell. A drag extends it: horizontally for the plates (and for
    // the wall width) and vertically for the wall / pillar height.
    int colFrom = mPlateStrokeAnchorCell.x;
    int colTo = mPlateStrokeAnchorCell.x;
    int topRow = std::max(mPlateStrokeAnchorCell.y, 0);
    int frontRows = 1;
    if (mPerspectivePaint == PerspectivePaint::Plate)
    {
        // a plate is ONE front row (its thickness) below the k band
        // rows; it is `Plate width cells` cells wide and the drag
        // extends it to the right
        colFrom = mPlateStrokeAnchorCell.x;
        colTo = colFrom + std::clamp(mPlatePaintWidthCells, 1, 64) - 1;
        colTo = std::max(colTo, currentCell.x);
        // vertically the clicked cell is the plate's centre
        const int plateHeight = k + 1;
        topRow = std::max(
            0, std::min(mPlateStrokeAnchorCell.y, currentCell.y)
                   - (plateHeight - 1) / 2);
    }
    else
    {
        const int draggedRows = currentCell.y - (topRow + k) + 1;
        frontRows = std::clamp(
            std::max({ 1, mWallPaintRows, draggedRows }), 1, 64);
        if (mPerspectivePaint == PerspectivePaint::Wall)
        {
            // the wall spans the dragged columns (at least the clicked
            // one); its loopable surface rows hang below the band and
            // the drag height extends them
            colFrom = std::min(mPlateStrokeAnchorCell.x, currentCell.x);
            colTo = std::max(mPlateStrokeAnchorCell.x, currentCell.x);
        }
        else
        {
            // a pillar is a closed quader of the same construction: the
            // width comes from the slider (1 cell = the narrowest
            // column), the shaft rows from the slider / the drag
            colTo = colFrom + std::clamp(mPillarWidthCells, 1, 16) - 1;
        }
    }
    colFrom = std::max(colFrom, 0);
    colTo = std::max(colTo, colFrom);

    // the piece the stroke paints: the generator resolves which kit
    // tile every covered cell is built from, so painting and the
    // assembled previews can never drift apart
    PTG::Assembly piece;
    piece.colFrom = colFrom;
    piece.colTo = colTo;
    piece.topRow = topRow;
    piece.frontRows = frontRows;
    piece.rightLean = visRight;
    piece.mirroredColumns = not baseCols;
    // plates and pillars take their front face from kit row 0 (the
    // light plate / pillar front), a wall from its own row 1 surface;
    // they are BOXES, so they add the visible side face in the cell
    // outside their near end (a wall is a flat background surface)
    piece.wallFace = mPerspectivePaint == PerspectivePaint::Wall;
    // all three are boxes: each paints its visible side face into the
    // cell outside its near end (a wall's is a plain strip, a plate's /
    // pillar's tapers at the top and bottom)
    piece.sideFace = true;

    // place the band rows and the front rows; placeTileAt reads the
    // brush buffer, so route each cell through its own kit tile
    const int savedCol = mEditTileCol;
    const int savedRow = mEditTileRow;
    const std::string savedTexture = mEditTextureId;
    mEditTextureId = tilesetId;
    for (int col = std::max(piece.firstCol(), 0); col <= piece.lastCol();
         ++col)
    {
        for (int row = topRow; row <= piece.lastRow(k); ++row)
        {
            const PTG::KitCell cell = PTG::assemblyCell(kit, piece, col, row);
            if (cell.column < 0) { continue; }
            mEditTileCol = cell.column;
            mEditTileRow = cell.row;
            placeTileAt(tileCellCenterPx({ col, row }));
        }
    }
    mEditTextureId = savedTexture;
    mEditTileCol = savedCol;
    mEditTileRow = savedRow;
}

void
Editor::eraseTileAt(const sf::Vector2f& cellCenterPx)
{
    if (mWorld == nullptr) { return; }
    const ELevel level = mWorld->getActiveLevel();
    auto& objects = mWorld->getSceneObjects().at(level);
    const float cellW = static_cast<float>(std::max(mGridCellWidth, 1));
    const float cellH = static_cast<float>(std::max(mGridCellHeight, 1));
    std::vector<int> candidates;
    // the target cell's rect: everything the new tile would cover
    const float cellMinX = cellCenterPx.x - cellW / 2.f;
    const float cellMaxX = cellCenterPx.x + cellW / 2.f;
    const float cellMinY = cellCenterPx.y - cellH / 2.f;
    const float cellMaxY = cellCenterPx.y + cellH / 2.f;
    for (int i = 0; i < static_cast<int>(objects.size()); ++i)
    {
        const auto& object = objects.at(i);
        const float ox = Converter::metersToPixels(object.mPosition.x);
        const float oy = Converter::metersToPixels(object.mPosition.y);
        const float ow = Converter::metersToPixels(object.mSize.x);
        const float oh = Converter::metersToPixels(object.mSize.y);
        // erasable: objects placed by the tile tools - recognizable by
        // their auto-generated "tile_" name (plain strokes AND plate
        // paint) - that OVERLAP the target cell, whatever tile size
        // they were painted with: painting over a plate with a brush
        // of another cell size must still clear the plate's tiles.
        // Big manually built geometry (floors, walls) keeps its own
        // name and always survives; tiles only touching the cell's
        // border do not overlap it and stay
        const bool paintedTile = object.mName.starts_with("tile_");
        const bool overlapsCell = ox + ow / 2.f > cellMinX
            and ox - ow / 2.f < cellMaxX
            and oy + oh / 2.f > cellMinY
            and oy - oh / 2.f < cellMaxY;
        if (paintedTile and overlapsCell) { candidates.push_back(i); }
    }
    // remove descending: earlier recorded indices stay valid
    for (int k = static_cast<int>(candidates.size()) - 1; k >= 0; --k)
    {
        const int index = candidates.at(k);
        mTileStrokeRemoved.push_back({ index, objects.at(index) });
        removeSceneObjectAtIndex(level, index);
    }
}

void
Editor::endTileStroke()
{
    if (not mTileStrokeActive) { return; }
    mTileStrokeActive = false;
    mTileStrokePrevValid = false;
    mPaintStrokeGroupId.clear();
    if (mWorld == nullptr)
    {
        mTileStrokeIndices.clear();
        mTileStrokePlacedParams.clear();
        mTileStrokeRemoved.clear();
        return;
    }

    UndoEntry entry{ mWorld->getActiveLevel(), -1,
                     UndoEntry::Kind::StrokeAdd, {}, {} };
    if (mTileStrokeErase)
    {
        if (mTileStrokeRemoved.empty()) { return; }
        entry.kind = UndoEntry::Kind::StrokeDelete;
        entry.strokeIndices.reserve(mTileStrokeRemoved.size());
        entry.strokeParams.reserve(mTileStrokeRemoved.size());
        for (const auto& removed : mTileStrokeRemoved)
        {
            entry.strokeIndices.push_back(removed.index);
            entry.strokeParams.push_back(removed.params);
        }
    }
    else
    {
        if (mTileStrokePlacedParams.empty()) { return; }
        entry.strokeIndices = mTileStrokeIndices;
        entry.strokeParams = mTileStrokePlacedParams;
        // replace-mode strokes may have removed objects on the way
        for (const auto& removed : mTileStrokeRemoved)
        {
            entry.strokeRemovedIndices.push_back(removed.index);
            entry.strokeRemovedParams.push_back(removed.params);
        }
    }
    // one entry per stroke: a whole drag is undone with a single Ctrl+Z
    pushUndoEntry(entry);
    fmt::print("LevelEditor: tile stroke: {} objects {}.\n",
               entry.strokeIndices.size(),
               mTileStrokeErase ? "erased" : "placed");
}

void
Editor::loadReferenceImage(const std::string& path)
{
    if (not mReferenceTexture.loadFromFile(path))
    {
        mReferenceLoaded = false;
        fmt::print("LevelEditor: could not load reference image {}.\n",
                   path);
        return;
    }
    mReferenceLoaded = true;
    mReferencePath = path;
    fmt::print("LevelEditor: loaded reference image {} ({}x{} px).\n",
               path,
               mReferenceTexture.getSize().x,
               mReferenceTexture.getSize().y);
}

void
Editor::drawReferenceImageWindow()
{
    if (not mShowReferenceImage) { return; }

    // like the other editor panels: docked only on the very first use,
    // movable and freely resizable afterwards (imguiLayout.ini persists
    // the window's size and position)
    ImGui::SetNextWindowPos(
        ImVec2(kCanvasWidth * dockZoom() + 480.f, 0.f),
        ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(480.f, 320.f), ImGuiCond_FirstUseEver);
    // ImGui moves windows by dragging anywhere on them by default; the
    // invisible button laid over the image (below) gives the image an
    // item id, and ImGui never starts a window-move from a click on an
    // item - so drags on the image pan (or measure) the image without
    // dragging the panel along, while the panel itself stays movable
    // at all times, including right after a finished image drag
    if (ImGui::Begin("Reference Image", &mShowReferenceImage,
                     ImGuiWindowFlags_None))
    {
        if (ImGui::Button("Load image..."))
        {
            if (not mReferenceFileBrowser)
            {
                mReferenceFileBrowser = std::make_unique<ImGui::FileBrowser>();
                mReferenceFileBrowser->SetTypeFilters({ ".png", ".jpg",
                                                        ".jpeg", ".bmp",
                                                        ".tga" });
            }
            mReferenceFileBrowser->Open();
        }
        // the file browser is an ImGui popup: display it inside the
        // frame (same as the animator's file browser)
        if (mReferenceFileBrowser)
        {
            mReferenceFileBrowser->Display();
            if (mReferenceFileBrowser->HasSelected())
            {
                loadReferenceImage(
                    mReferenceFileBrowser->GetSelected().string());
                mReferenceFileBrowser->ClearSelected();
            }
        }

        if (not mReferenceLoaded)
        {
            ImGui::TextDisabled("(no image loaded)");
            ImGui::End();
            return;
        }

        ImGui::SameLine();
        ImGui::TextDisabled("%s", mReferencePath.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("%dx%d", mReferenceTexture.getSize().x,
                            mReferenceTexture.getSize().y);

        // zoom + fit + opacity controls
        ImGui::SliderFloat("Zoom##reference", &mReferenceZoom, 0.05f, 8.f,
                           "%.2fx");
        ImGui::SameLine();
        if (ImGui::Button("Fit##reference"))
        {
            // scale the image so it fits the window's free area while
            // keeping its aspect ratio (the next widgets take a few
            // pixels, so a small bottom reserve is subtracted)
            const ImVec2 avail = ImGui::GetContentRegionAvail();
            const auto tex = mReferenceTexture.getSize();
            const float fitX = avail.x / static_cast<float>(tex.x);
            const float fitY = (avail.y - 20.f) / static_cast<float>(tex.y);
            mReferenceZoom = std::clamp(std::min(fitX, fitY), 0.05f, 8.f);
        }
        ImGui::SliderFloat("Opacity##reference", &mReferenceOpacity, 0.1f,
                           1.f);

        // player-screen grid overlay: cells of 640x360 aspect ratio on
        // top of the image show what would fit on a player's screen
        ImGui::Checkbox("Grid##reference", &mReferenceGridEnabled);
        if (mReferenceGridEnabled)
        {
            // grid-size mode: aspect-ratio (only the width is editable,
            // the height follows) or free size (width and height editable
            // independently); the ratio is read-only in both modes
            if (ImGui::RadioButton("Aspect ratio##reference",
                                   mReferenceGridLockAspect))
            {
                mReferenceGridLockAspect = true;
                // capture the current cell size's ratio, reduced to the
                // smallest whole-number pair (e.g. 640x360 -> 16:9)
                const int ratioW = std::max(1, static_cast<int>(
                    std::lround(mReferenceGridCellWidth)));
                const int ratioH = std::max(1, static_cast<int>(
                    std::lround(mReferenceGridCellHeight)));
                const int ratioGcd = std::gcd(ratioW, ratioH);
                mReferenceGridAspectX = static_cast<float>(ratioW / ratioGcd);
                mReferenceGridAspectY = static_cast<float>(ratioH / ratioGcd);
            }
            ImGui::SameLine();
            if (ImGui::RadioButton("Free size##reference",
                                   not mReferenceGridLockAspect))
            {
                mReferenceGridLockAspect = false;
            }
            // every value is typed in as a number; the inputs clamp to
            // the same ranges the sliders used
            const ImGuiInputTextFlags numberFlags =
                ImGuiInputTextFlags_CharsDecimal;
            ImGui::InputFloat("Cell width##reference",
                &mReferenceGridCellWidth, 1.f, 16.f, "%.0f px", numberFlags);
            mReferenceGridCellWidth = std::clamp(mReferenceGridCellWidth,
                                                 32.f, 2560.f);
            // in aspect-ratio mode the height derives from the width and
            // ratio: the input is shown greyed-out as a read-only preview
            ImGui::BeginDisabled(mReferenceGridLockAspect);
            ImGui::InputFloat("Cell height##reference",
                &mReferenceGridCellHeight, 1.f, 16.f, "%.0f px", numberFlags);
            ImGui::EndDisabled();
            mReferenceGridCellHeight = std::clamp(mReferenceGridCellHeight,
                                                  18.f, 1440.f);
            // in aspect-ratio mode the ratio is editable and drives the
            // height; in free-size mode it is derived from the current
            // cell size and greyed out
            if (not mReferenceGridLockAspect)
            {
                const int ratioW = std::max(1, static_cast<int>(
                    std::lround(mReferenceGridCellWidth)));
                const int ratioH = std::max(1, static_cast<int>(
                    std::lround(mReferenceGridCellHeight)));
                const int ratioGcd = std::gcd(ratioW, ratioH);
                mReferenceGridAspectX = static_cast<float>(ratioW / ratioGcd);
                mReferenceGridAspectY = static_cast<float>(ratioH / ratioGcd);
            }
            ImGui::BeginDisabled(not mReferenceGridLockAspect);
            ImGui::InputFloat("Ratio X##reference", &mReferenceGridAspectX,
                1.f, 16.f, "%.0f", numberFlags);
            ImGui::InputFloat("Ratio Y##reference", &mReferenceGridAspectY,
                1.f, 16.f, "%.0f", numberFlags);
            ImGui::EndDisabled();
            mReferenceGridAspectX = std::clamp(mReferenceGridAspectX, 1.f,
                                               4096.f);
            mReferenceGridAspectY = std::clamp(mReferenceGridAspectY, 1.f,
                                               4096.f);
            if (mReferenceGridLockAspect)
            {
                // the locked height always follows the width and ratio,
                // whether the width or the ratio was edited
                mReferenceGridCellHeight = std::clamp(
                    mReferenceGridCellWidth * mReferenceGridAspectY
                        / mReferenceGridAspectX, 18.f, 1440.f);
            }
            // the effective ratio is informative in both modes
            ImGui::TextDisabled("Aspect ratio: %.3f : 1",
                mReferenceGridCellWidth / mReferenceGridCellHeight);
            ImGui::TextDisabled("Alt-drag the image to move the grid");
            ImGui::SameLine();
            if (ImGui::Button("Reset offset##reference"))
            {
                mReferenceGridOffset = ImVec2(0.f, 0.f);
            }
            ImGui::ColorEdit3("Grid color##reference", &mReferenceGridColor.x);
            ImGui::SliderFloat("Line thickness##reference",
                               &mReferenceGridThickness, 0.5f, 8.f, "%.1f px");
            ImGui::SliderFloat("Grid alpha##reference", &mReferenceGridAlpha,
                               0.f, 1.f);
        }
        // ruler tool: click-drag on the image to measure a distance in
        // image pixels including its angle from the ground (horizontal)
        ImGui::Checkbox("Ruler##reference", &mReferenceRulerEnabled);
        if (mReferenceRulerEnabled)
        {
            ImGui::TextDisabled("click-drag on the image to measure");
        }

        // the image itself: child region = the window's free area, so
        // resizing the window resizes the view; scrollbars pan the
        // image - and the image can also be grabbed and dragged around
        // (especially useful in the zoomed mode)
        if (ImGui::BeginChild("##referenceScroll", ImVec2(0.f, 0.f)))
        {
            const auto sizePx = mReferenceTexture.getSize();
            const sf::Color tint(255, 255, 255,
                static_cast<std::uint8_t>(mReferenceOpacity * 255.f));
            ImGui::Image(mReferenceTexture,
                ImVec2(static_cast<float>(sizePx.x) * mReferenceZoom,
                       static_cast<float>(sizePx.y) * mReferenceZoom),
                tint);

            // an invisible button covering the image's rect grabs the
            // mouse on the image itself: left-drag pans (or rules, or
            // alt-drags the grid) instead of moving the window; all
            // mouse buttons are captured so no drag over the image can
            // ever move the panel - the panel is moved by dragging its
            // title bar or any other part of the window
            const ImVec2 imageMin = ImGui::GetItemRectMin();
            const ImVec2 imageMax = ImGui::GetItemRectMax();
            ImGui::SetCursorScreenPos(imageMin);
            ImGui::InvisibleButton("##referenceImage",
                ImVec2(imageMax.x - imageMin.x, imageMax.y - imageMin.y),
                ImGuiButtonFlags_MouseButtonLeft
                    | ImGuiButtonFlags_MouseButtonMiddle
                    | ImGuiButtonFlags_MouseButtonRight);

            // the grid is drawn straight into the image item's rect, so it
            // zooms and pans together with the image
            if (mReferenceGridEnabled)
            {
                const ImVec2 rectMin = ImGui::GetItemRectMin();
                const ImVec2 rectMax = ImGui::GetItemRectMax();
                // cell size on screen: both dimensions scale with the zoom
                const float cellW = mReferenceGridCellWidth * mReferenceZoom;
                const float cellH = mReferenceGridCellHeight * mReferenceZoom;
                // Alt-drag shifts the whole grid origin, for reference
                // backgrounds that do not start at the game's origin
                const bool altHeld = ImGui::IsKeyDown(ImGuiKey_LeftAlt)
                    || ImGui::IsKeyDown(ImGuiKey_RightAlt);
                if (mReferenceGridDragging)
                {
                    const ImVec2 drag = ImGui::GetIO().MouseDelta;
                    mReferenceGridOffset.x += drag.x / mReferenceZoom;
                    mReferenceGridOffset.y += drag.y / mReferenceZoom;
                    if (not ImGui::IsMouseDown(ImGuiMouseButton_Left)
                        || not altHeld)
                    {
                        mReferenceGridDragging = false;
                    }
                }
                else if (altHeld && ImGui::IsItemHovered()
                    && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                {
                    mReferenceGridDragging = true;
                }
                if (cellW >= 1.f && cellH >= 1.f)
                {
                    // the offset is periodic with the cell size: only its
                    // wrapped remainder places the first grid line
                    const float offX = std::fmod(
                        mReferenceGridOffset.x * mReferenceZoom, cellW);
                    const float offY = std::fmod(
                        mReferenceGridOffset.y * mReferenceZoom, cellH);
                    const auto col = IM_COL32(
                        static_cast<int>(mReferenceGridColor.x * 255.f),
                        static_cast<int>(mReferenceGridColor.y * 255.f),
                        static_cast<int>(mReferenceGridColor.z * 255.f),
                        static_cast<int>(mReferenceGridAlpha * 255.f));
                    ImDrawList* drawList = ImGui::GetWindowDrawList();
                    for (float x = rectMin.x + offX; x < rectMax.x; x += cellW)
                    {
                        drawList->AddLine(ImVec2(x, rectMin.y),
                            ImVec2(x, rectMax.y), col, mReferenceGridThickness);
                    }
                    for (float y = rectMin.y + offY; y < rectMax.y; y += cellH)
                    {
                        drawList->AddLine(ImVec2(rectMin.x, y),
                            ImVec2(rectMax.x, y), col, mReferenceGridThickness);
                    }
                }
            }

            // ruler tool: the line is measured in image pixels, so it
            // stays correct at every zoom level; while the ruler is
            // active the click-drag no longer pans the image
            if (mReferenceRulerEnabled)
            {
                const ImVec2 rectMin = ImGui::GetItemRectMin();
                const ImVec2 mouse = ImGui::GetMousePos();
                // image-pixel position under the cursor, clamped to the
                // image so releasing the mouse outside still measures
                ImVec2 rel{
                    (mouse.x - rectMin.x) / mReferenceZoom,
                    (mouse.y - rectMin.y) / mReferenceZoom};
                rel.x = std::clamp(rel.x, 0.f,
                    static_cast<float>(sizePx.x));
                rel.y = std::clamp(rel.y, 0.f,
                    static_cast<float>(sizePx.y));
                if (ImGui::IsItemHovered()
                    && not (ImGui::IsKeyDown(ImGuiKey_LeftAlt)
                        || ImGui::IsKeyDown(ImGuiKey_RightAlt)))
                {
                    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                    {
                        mReferenceRulerDragging = true;
                        mReferenceRulerValid = true;
                        mReferenceRulerStart = rel;
                        mReferenceRulerEnd = rel;
                    }
                }
                if (mReferenceRulerDragging)
                {
                    mReferenceRulerEnd = rel;
                    if (not ImGui::IsMouseDown(ImGuiMouseButton_Left))
                    {
                        mReferenceRulerDragging = false;
                    }
                }
                if (mReferenceRulerValid)
                {
                    const ImVec2 pStart(rectMin.x
                        + mReferenceRulerStart.x * mReferenceZoom,
                        rectMin.y + mReferenceRulerStart.y * mReferenceZoom);
                    const ImVec2 pEnd(rectMin.x
                        + mReferenceRulerEnd.x * mReferenceZoom,
                        rectMin.y + mReferenceRulerEnd.y * mReferenceZoom);
                    const auto rulerCol = IM_COL32(
                        static_cast<int>(mReferenceGridColor.x * 255.f),
                        static_cast<int>(mReferenceGridColor.y * 255.f),
                        static_cast<int>(mReferenceGridColor.z * 255.f),
                        static_cast<int>(mReferenceGridAlpha * 255.f));
                    ImDrawList* drawList = ImGui::GetWindowDrawList();
                    // faint horizontal ground guide through the start
                    // point visualizes where the angle is measured from
                    const auto guideCol = IM_COL32(
                        static_cast<int>(mReferenceGridColor.x * 255.f),
                        static_cast<int>(mReferenceGridColor.y * 255.f),
                        static_cast<int>(mReferenceGridColor.z * 255.f),
                        static_cast<int>(mReferenceGridAlpha * 255.f * 0.4f));
                    drawList->AddLine(ImVec2(pStart.x, pStart.y),
                        ImVec2(pEnd.x, pStart.y), guideCol, 1.f);
                    drawList->AddLine(pStart, pEnd, rulerCol,
                        mReferenceGridThickness + 1.f);
                    drawList->AddCircleFilled(pStart, 3.f, rulerCol);
                    drawList->AddCircleFilled(pEnd, 3.f, rulerCol);
                    // length and angle in image pixels: the angle is
                    // measured from the ground (horizontal), positive
                    // upwards because the image y-axis points down
                    const float dx = mReferenceRulerEnd.x
                        - mReferenceRulerStart.x;
                    const float dy = mReferenceRulerEnd.y
                        - mReferenceRulerStart.y;
                    const float lengthPx = std::sqrt(dx * dx + dy * dy);
                    const float angleDeg
                        = std::atan2(-dy, dx) * 180.f / 3.14159265359f;
                    char label[64];
                    std::snprintf(label, sizeof(label),
                        "%.1f px | %.1f deg", lengthPx, angleDeg);
                    drawList->AddText(ImVec2(pEnd.x + 8.f, pEnd.y - 8.f),
                        IM_COL32(255, 255, 255,
                            static_cast<int>(mReferenceGridAlpha * 255.f)),
                        label);
                }
            }
            if ((ImGui::IsItemHovered() || mReferencePanning)
                && not mReferenceRulerEnabled)
            {
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)
                    && not (ImGui::IsKeyDown(ImGuiKey_LeftAlt)
                        || ImGui::IsKeyDown(ImGuiKey_RightAlt)))
                {
                    mReferencePanning = true;
                    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
                }
                if (mReferencePanning && ImGui::IsMouseDown(ImGuiMouseButton_Left))
                {
                    const ImVec2 drag = ImGui::GetIO().MouseDelta;
                    ImGui::SetScrollX(ImGui::GetScrollX() - drag.x);
                    ImGui::SetScrollY(ImGui::GetScrollY() - drag.y);
                }
                if (ImGui::IsMouseReleased(ImGuiMouseButton_Left))
                {
                    mReferencePanning = false;
                }
            }
        }
        ImGui::EndChild();
    }
    ImGui::End();
}

void
Editor::setTestPlaying(bool active)
{
    if (mTestPlaying == active) { return; }
    mTestPlaying = active;
    if (active)
    {
        // tools would fight the running game: leave any transform or tile
        // mode (also clears selection highlights)
        switchTool(Tool::None);
        // unconditionally drop every editor overlay state that would be
        // painted over the running level: with no tool active the
        // switchTool above early-returns, and a selected/hovered object
        // (fill + outline) would cover the level during the whole test —
        // this is the programmatic equivalent of the manual click that
        // cleared the overlays before and made the test look right
        exitSelectionMode();
        mShowTileBrushPreview = false;
        mMainCharRowSelected = false;
        if (mWorld != nullptr)
        {
            mWorld->setCharacterSelection({}, {}, false);
            // a leftover hover from the object list would paint an editor
            // overlay over the running level the whole test long
            mWorld->setHoverHighlight(b2_nullBodyId, false);
        }
        mHoveredBodyId = b2_nullBodyId;
        // the grid is an editing aid: hide it for the test so the level
        // is judged like the real game, remember it for afterwards
        mGridShownBeforeTest = mShowGrid;
        if (mShowGrid && mWorld != nullptr)
        {
            mShowGrid = false;
            mWorld->setGridOverlay(false, {32.f, 32.f}, sf::Color::Red);
        }
        fmt::print("LevelEditor: play-in-editor started (ESC stops).\n");
    }
    else
    {
        // back in editing: the grid comes back exactly as it was
        mShowGrid = mGridShownBeforeTest;
        if (mShowGrid && mWorld != nullptr)
        {
            const sf::Color color = mGridColorIndex == 1
                                        ? sf::Color(0, 255, 0, 90)
                                        : sf::Color(255, 0, 0, 90);
            mWorld->setGridOverlay(true, gridOverlayCellSize(), color);
        }
        fmt::print("LevelEditor: play-in-editor stopped.\n");
    }
}

float
Editor::dockZoom() const
{
    const ImGuiViewport *viewport = ImGui::GetMainViewport();
    return sceneZoomForWindow(viewport->WorkSize.x, viewport->WorkSize.y);
}

void
Editor::drawToolSidebar()
{
    // tools-sidebar (photoshop-style); in the editor window layout it
    // sits below the (zoomed) scene so it never covers the level
    const ImGuiViewport *viewport = ImGui::GetMainViewport();
    // docked only on the very first use; afterwards the sidebar remembers
    // where the user dragged it (imgui.ini)
    ImGui::SetNextWindowPos(
        ImVec2(viewport->Pos.x,
               viewport->Pos.y + kCanvasHeight * dockZoom() + 12.f),
        ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(kToolsPanelWidth, 0.f),
                             ImGuiCond_FirstUseEver);

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration
                             | ImGuiWindowFlags_AlwaysAutoResize;
    ImGui::Begin("##levelEditorTools", nullptr, flags);

    ImGui::Text("Tools");

    auto toolButton = [this](const char *label, Tool tool)
    {
        const bool active = mActiveTool == tool;
        if (active)
        {
            ImGui::PushStyleColor(ImGuiCol_Button,
                                  ImVec4(1.f, 0.55f, 0.f, 0.85f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.f, 0.f, 0.f, 1.f));
        }
        if (ImGui::Button(label, ImVec2(-FLT_MIN, 0.f)))
        {
            switchTool(active ? Tool::None : tool);
        }
        if (active) { ImGui::PopStyleColor(2); }
    };

    toolButton("Move", Tool::Move);
    toolButton("Resize", Tool::Resize);
    toolButton("Rotate", Tool::Rotate);
    toolButton("Tile paint", Tool::TilePlacer);
    toolButton("Tile erase", Tool::TileRemover);
    toolButton("Collider", Tool::ColliderPlacer);
    // ruler: measures distances in the game view like the reference-image
    // ruler (LMB drag; the measurement stays until the next drag)
    toolButton("Ruler", Tool::Ruler);
    ImGui::Separator();
    if (ImGui::Button("Perspective tiles...", ImVec2(-FLT_MIN, 0.f)))
    {
        mShowPerspectiveTiles = true;
    }
    ImGui::Separator();

    ImGui::Text("Scene zoom");
    // seamless slider; the upper bound adapts to the window so the zoomed
    // scene never grows past the editor panels (or off the screen): keep
    // the fixed panel margins free next to the zoomed canvas region
    const float maxZoomX =
        (ImGui::GetMainViewport()->WorkSize.x - kMinPanelMarginX)
        / kCanvasWidth;
    const float maxZoomY =
        (ImGui::GetMainViewport()->WorkSize.y - kMinPanelMarginY)
        / kCanvasHeight;
    const float maxZoom = std::max(1.f, std::min(maxZoomX, maxZoomY));
    // the persisted zoom is never clobbered here: a window smaller than
    // the zoomed scene (e.g. right after a mode switch) only limits the
    // slider/render momentarily, the chosen factor stays intact
    float sliderZoom = std::min(mSceneZoom, maxZoom);
    ImGui::PushItemWidth(-FLT_MIN);
    if (ImGui::SliderFloat("##sceneZoom", &sliderZoom, 1.f, maxZoom,
                           "%.2fx"))
    {
        mSceneZoom = sliderZoom;
    }
    // persisting right when the slider is released keeps the zoom even
    // if the game is closed without saving (alt-F4, crash, ...)
    if (ImGui::IsItemDeactivatedAfterEdit())
    {
        if (mLayoutSaveHook) { mLayoutSaveHook(); }
    }
    ImGui::PopItemWidth();

    ImGui::Separator();
    // play the level right inside the editor window: the player gets the
    // control while the editor stays open; ESC ends the test
    if (mTestPlaying)
    {
        if (ImGui::Button("Stop test (ESC)", ImVec2(-FLT_MIN, 0.f)))
        {
            setTestPlaying(false);
        }
    }
    else if (ImGui::Button("Play test", ImVec2(-FLT_MIN, 0.f)))
    {
        setTestPlaying(true);
    }

    if (ImGui::Button(mShowReferenceImage
                          ? "Hide reference image"
                          : "Show reference image",
                      ImVec2(-FLT_MIN, 0.f)))
    {
        mShowReferenceImage = not mShowReferenceImage;
    }

    ImGui::End();
}

/// ---- perspective-tile generator window ----------------------------------

void
Editor::generatePerspectiveTileset()
{
    if (mWorld == nullptr) { return; }
    // only ids that survive as file stems / object texture ids
    std::string id;
    for (const char c : mPerspectiveParams.tilesetId)
    {
        id += (std::isalnum(static_cast<unsigned char>(c)) or c == '_') ? c
                                                                       : '_';
    }
    if (id.empty()) { id = "perspective_tiles"; }
    mPerspectiveParams.tilesetId = id;
    if (not RyuSuite::PerspectiveTileGenerator::generate(
            mPerspectiveParams, mWorld->getTextureRegistry()))
    {
        return;
    }
    // hand the brush the PARAMETER-BAKED copy (stable look): tiles
    // painted with it never re-skin when the params change later;
    // the working tileset stays a live preview in this window.
    // Other variants are picked through the texture picker.
    const std::string bakedId = ensureBakedPerspectiveTileset();
    if (not bakedId.empty())
    {
        mEditTextureId = bakedId;
        mEditTileCol = 0;
        mEditTileRow = 0;
        if (tileToolActive()) { syncTileGridToBrush(); }
    }
}

void
Editor::drawPerspectiveKitPreviews(const std::string& tilesetId,
                                  int markKitCol, int markKitRow)
{
    // live previews of a perspective kit tileset, scaled up (blockout
    // tiles are small): the RAW KIT first - hovering it marks the kit
    // tile under the mouse in the editor's orange marker colour and
    // names it; a click picks that tile as the brush. Below it
    // ASSEMBLED previews show how the paint modes compose the kit
    // tiles: the plate train, a wall and a pillar - hovering a cell
    // marks it and names the kit tile it is built from (a mapping aid
    // for replacing blockout with real art later). Works for ANY kit
    // (working kit, baked copy, saved snapshot) - a non-kit tileset
    // renders nothing.
    if (mWorld == nullptr or tilesetId.empty()) { return; }
    const sf::Texture* texture
        = mWorld->getTextureRegistry().texture(tilesetId);
    if (texture == nullptr) { return; }
    const sf::Vector2u size = texture->getSize();
    if (size.x == 0 or size.y == 0) { return; }

    using PTG = RyuSuite::PerspectiveTileGenerator;
    // params matching THIS kit so the variant indices line up even for
    // a baked/snapshot copy with another depth
    PTG::Params P = mPerspectiveParams;
    P.tilesetId = tilesetId;
    if (const auto* info = mWorld->getTextureRegistry().tileset(tilesetId);
        info != nullptr and info->tileWidth > 0 and info->tileHeight > 0)
    {
        P.tileWidthPx = info->tileWidth;
        P.tileHeightPx = info->tileHeight;
    }
    const int tw = std::max(P.tileWidthPx, 1);
    const int th = std::max(P.tileHeightPx, 1);
    const int cols = static_cast<int>(size.x) / tw;
    // perspective kit layout: 6k+5 columns - anything else is not a
    // kit: render no previews
    if (cols < 11 or (cols - 5) % 6 != 0) { return; }
    const int k = (cols - 5) / 6;
    // kit rows: 1 = plates + pillars, 2 = also the wall surface row
    const int kitRows = std::max(1, static_cast<int>(size.y) / th);
    P.depthPx = k * th;
    P.wallTiles = kitRows > 1;
    const PTG::Geometry geom = PTG::computeGeometry(P);
    const bool wallRow = PTG::wallRowIndex(P) >= 0;
    // descriptive name of one kit tile (kit row 0 = band + plate/pillar
    // front, row 1 = wall surface; see PerspectiveTiles.h)
    const auto kitTileName = [&](int c, int r) -> std::string
    {
        if (r > 0)
        {
            if (c == PTG::wallFrontFullIndex(P))
            {
                return std::string(
                    "wall face: full (loops; side face comes from row 1)");
            }
            return std::string("empty");
        }
        static constexpr const char* kind[3] = {
            "side face cell", "full", "far end (tapered)"
        };
        if (c < 3 * k)
        {
            return fmt::format("top band row {} (from bottom): {}", c / 3,
                               kind[c % 3]);
        }
        if (c == 3 * k)
        {
            return std::string("side face: bottom front row (triangle)");
        }
        if (c == 3 * k + 1)
        {
            return std::string("side face: front rows above it (strip)");
        }
        if (c == 3 * k + 2)
        {
            return std::string("plate/pillar front: full (loops)");
        }
        if (c < 6 * k + 3)
        {
            const int m = c - (3 * k + 3);
            return fmt::format(
                "mirrored top band row {} (from bottom): {}", m / 3,
                kind[m % 3]);
        }
        if (c == 6 * k + 3)
        {
            return std::string("side face: bottom front row mirrored");
        }
        return std::string("side face: front rows mirrored");
    };
    sf::Sprite sprite(*texture);
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    // the editor's tool/marker orange
    const ImU32 marker = ImGui::GetColorU32(
        ImVec4(1.f, 0.55f, 0.f, 0.40f));

    // raw kit preview, scaled up; hover marks the kit tile, click
    // picks it as the brush
    const float scale = std::min(360.f / size.x, 128.f / size.y);
    const ImVec2 kitSize{ size.x * scale, size.y * scale };
    ImGui::Image(sprite, kitSize);
    const ImVec2 kitMin = ImGui::GetItemRectMin();
    const ImVec2 kitMax = ImGui::GetItemRectMax();
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    int hoverKitCol = -1;
    int hoverKitRow = -1;
    if (mouse.x >= kitMin.x and mouse.x < kitMax.x and mouse.y >= kitMin.y
        and mouse.y < kitMax.y)
    {
        hoverKitCol = std::clamp(
            static_cast<int>((mouse.x - kitMin.x) / (tw * scale)), 0,
            std::max(cols - 1, 0));
        hoverKitRow = std::clamp(
            static_cast<int>((mouse.y - kitMin.y) / (th * scale)), 0,
            std::max(kitRows - 1, 0));
    }
    // the kit tile hovered in the tile grid of the tile collision
    // editor is marked here as well (in addition to the mouse
    // hovering the preview itself)
    const int markedKitCol = hoverKitCol >= 0 ? hoverKitCol : markKitCol;
    const int markedKitRow = hoverKitCol >= 0 ? hoverKitRow
                                             : std::max(markKitRow, 0);
    if (markedKitCol >= 0 and markedKitCol < cols
        and markedKitRow >= 0 and markedKitRow < kitRows)
    {
        drawList->AddRectFilled(
            { kitMin.x + markedKitCol * tw * scale,
              kitMin.y + markedKitRow * th * scale },
            { kitMin.x + (markedKitCol + 1) * tw * scale,
              kitMin.y + (markedKitRow + 1) * th * scale },
            marker);
    }
    if (ImGui::IsItemHovered())
    {
        if (hoverKitCol >= 0)
        {
            ImGui::SetTooltip("kit col %d row %d: %s - click to pick as "
                              "brush",
                              hoverKitCol, hoverKitRow,
                              kitTileName(hoverKitCol, hoverKitRow).c_str());
        }
        if (hoverKitCol >= 0 and ImGui::IsItemClicked())
        {
            mEditTextureId = tilesetId;
            mEditTileCol = hoverKitCol;
            mEditTileRow = hoverKitRow;
            if (tileToolActive()) { syncTileGridToBrush(); }
        }
    }

    // assembled previews: exactly the tiles the paint modes place, so
    // the composition of the kit is visible at a glance
    const bool flip = geom.shear < 0;
    const bool visRight = mPlatePaintRightLean or flip;
    const bool baseCols = (visRight == flip);
    const auto drawAssembly = [&](const char* label, int widthCells,
                                  int frontRowsV, bool wallFace)
    {
        ImGui::Spacing();
        ImGui::TextDisabled("%s - hover a cell:", label);
        // exactly the piece the paint mode would place: same assembly,
        // same kit cells (PTG::assemblyCell resolves them), including
        // the side-face column outside the piece
        PTG::Assembly piece;
        piece.colFrom = 1;
        piece.colTo = std::max(widthCells, 1);
        piece.topRow = 0;
        piece.frontRows = frontRowsV;
        piece.rightLean = visRight;
        piece.mirroredColumns = not baseCols;
        piece.wallFace = wallFace;
        piece.sideFace = true;
        const int firstCol = std::max(piece.firstCol(), 0);
        const int lastCol = piece.lastCol();
        const float cellScale = std::min(
            360.f / static_cast<float>((lastCol - firstCol + 1) * tw),
            160.f / static_cast<float>((k + frontRowsV) * th));
        const ImVec2 cellSize{ tw * cellScale, th * cellScale };
        for (int row = 0; row <= piece.lastRow(k); ++row)
        {
            for (int col = firstCol; col <= lastCol; ++col)
            {
                const PTG::KitCell cell = PTG::assemblyCell(P, piece, col, row);
                const int kitCol = std::max(cell.column, 0);
                const int kitRow = std::max(cell.row, 0);
                sprite.setTextureRect(
                    sf::IntRect({ kitCol * tw, kitRow * th }, { tw, th }));
                ImGui::Image(sprite, cellSize);
                // the hovered cell is marked; cells built from the kit
                // tile hovered in the collision editor's tile grid are
                // marked as well
                const bool cellHovered = ImGui::IsItemHovered();
                if (cellHovered
                    or (kitCol == markKitCol
                        and kitRow == std::max(markKitRow, 0)))
                {
                    const ImVec2 cellMin = ImGui::GetItemRectMin();
                    const ImVec2 cellMax = ImGui::GetItemRectMax();
                    drawList->AddRectFilled(cellMin, cellMax, marker);
                }
                if (cellHovered)
                {
                    ImGui::SetTooltip("%s cell (%d, %d): %s", label, col, row,
                                      kitTileName(kitCol, kitRow).c_str());
                }
                if (col < lastCol) { ImGui::SameLine(); }
            }
        }
    };

    drawAssembly("assembled plate (4 cells + side face, 1 front row)", 4, 1,
                 false);
    if (wallRow)
    {
        drawAssembly("assembled wall (3 cells + side face, 2 surface rows)",
                     3, 2, true);
    }
    drawAssembly("assembled pillar (2 cells + side face, 3 shaft rows)", 2, 3,
                 false);
}

void
Editor::drawPerspectiveTilesWindow()
{
    if (not mShowPerspectiveTiles) { return; }
    ImGui::SetNextWindowSize({ 400.f, 0.f }, ImGuiCond_Appearing);
    if (not ImGui::Begin("Perspective tiles", &mShowPerspectiveTiles))
    {
        ImGui::End();
        return;
    }
    ImGui::TextWrapped(
        "Perspective kit: plates, walls and pillars come from ONE "
        "tileset, so they always share the same angle, depth and grid. "
        "Every piece is its light top band (the depth, k rows) plus "
        "cell-filling front rectangles below it (the thickness), so "
        "pieces ABUT: a floor lies in front of a wall, a pillar stands "
        "on a floor. Plates and pillars are BOXES, so they paint their "
        "visible dark side face into the cell just outside their near "
        "end (the perspective needs that room) while their own cells "
        "stay on the grid. Plates and pillars use the light front "
        "face, walls the darker wall colour, so walls read as the "
        "background surface (PoP style). Written to "
        "assets/scenes/tilesets/ - paint it with the tile tools.");

    bool changed = false;

    char idBuf[64] = {};
    std::strncpy(idBuf, mPerspectiveParams.tilesetId.c_str(),
                 sizeof(idBuf) - 1);
    if (ImGui::InputText("Tileset id", idBuf, sizeof(idBuf)))
    {
        mPerspectiveParams.tilesetId = idBuf;
    }

    if (ImGui::InputInt("Tile width px", &mPerspectiveParams.tileWidthPx, 8))
    {
        mPerspectiveParams.tileWidthPx
            = std::clamp(mPerspectiveParams.tileWidthPx, 8, 512);
        changed = true;
    }
    if (ImGui::InputInt("Tile height px", &mPerspectiveParams.tileHeightPx, 2))
    {
        mPerspectiveParams.tileHeightPx
            = std::clamp(mPerspectiveParams.tileHeightPx, 2, 256);
        changed = true;
    }
    if (ImGui::InputInt("Depth px (top band)", &mPerspectiveParams.depthPx, 2))
    {
        mPerspectiveParams.depthPx
            = std::clamp(mPerspectiveParams.depthPx, 1, 4096);
        changed = true;
    }
    {
        const auto g = RyuSuite::PerspectiveTileGenerator::computeGeometry(
            mPerspectiveParams);
        ImGui::TextDisabled("effective depth: %d px = %d grid rows",
                            g.depth, g.topRows);
    }
    if (ImGui::SliderFloat("Angle (diagonal slope)", &mPerspectiveParams.angleDeg, 5.f,
                           175.f, "%.0f deg"))
    {
        changed = true;
    }
    ImGui::TextDisabled("90 deg = flat facade; > 90 deg shears right");

    auto colorEdit = [](const char* label, sf::Color& color) -> bool
    {
        std::array<float, 3> rgb{ color.r / 255.f, color.g / 255.f,
                                  color.b / 255.f };
        if (not ImGui::ColorEdit3(label, rgb.data())) { return false; }
        color = sf::Color(static_cast<std::uint8_t>(rgb.at(0) * 255.f),
                          static_cast<std::uint8_t>(rgb.at(1) * 255.f),
                          static_cast<std::uint8_t>(rgb.at(2) * 255.f));
        return true;
    };
    changed |= colorEdit("Top (light)", mPerspectiveParams.topColor);
    changed |= colorEdit("Front (plate/pillar)", mPerspectiveParams.frontColor);
    changed |= colorEdit("Wall surface (background)", mPerspectiveParams.wallColor);
    changed |= colorEdit("Side (dark edges)", mPerspectiveParams.sideColor);

    if (ImGui::Checkbox("Wall surface tiles (kit row 2)",
                       &mPerspectiveParams.wallTiles))
    {
        changed = true;
    }
    ImGui::TextDisabled(
        "plates, walls and pillars share this angle + depth and fill\n"
        "whole cells, so they abut; every piece adds its side face in\n"
        "the cell outside its near end (dark wedge on the band row, a\n"
        "strip between, a dark triangle on the bottom row); the front\n"
        "rectangles loop, so a face of any height is one tile stack");

    if (ImGui::Checkbox("Auto-generate on change", &mPerspectiveAutoGenerate))
    {
        if (mPerspectiveAutoGenerate) { changed = true; }
    }

    if (changed and mPerspectiveAutoGenerate)
    {
        generatePerspectiveTileset();
    }
    if (ImGui::Button("Generate / update tileset",
                      ImVec2(-FLT_MIN, 0.f)))
    {
        generatePerspectiveTileset();
    }

    if (ImGui::Checkbox("Thin walkable collision (top strip)",
                       &mPerspectiveParams.thinWalkCollision))
    {
        changed = true;
    }
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::TextDisabled("Perspective paint: a CLICK paints a whole");
    ImGui::TextDisabled("plate, wall or pillar from this ONE kit, so");
    ImGui::TextDisabled("they always match in angle, depth and grid;");
    ImGui::TextDisabled("a DRAG extends the width, and for walls and");
    ImGui::TextDisabled("pillars also the height of the face.");
    const bool plateAvailable
        = mWorld != nullptr
        and mWorld->getTextureRegistry().tileset(
              mPerspectiveParams.tilesetId) != nullptr;
    if (not plateAvailable)
    {
        ImGui::BeginDisabled(true);
    }
    if (ImGui::Checkbox("Perspective paint mode", &mPlatePaintActive))
    {
        if (mPlatePaintActive)
        {
            if (not plateAvailable)
            {
                // generate first so the brush has a tileset to paint
                generatePerspectiveTileset();
            }
            // paint with this kit: brush = the BAKED copy (stable
            // look), tileset col 0, tool = placer
            const std::string bakedId = ensureBakedPerspectiveTileset();
            if (bakedId.empty()) { mPlatePaintActive = false; }
            else
            {
                mEditTextureId = bakedId;
                mEditTileCol = 0;
                mEditTileRow = 0;
                switchTool(Tool::TilePlacer);
                syncTileGridToBrush();
            }
        }
        else
        {
            // leaving plate paint: the grid preview returns to the
            // tile size
            syncTileGridToBrush();
        }
    }
    // what a click paints: all three modes compose the SAME kit, so
    // a plate, a wall and a pillar share the angle and depth
    if (ImGui::RadioButton("Plates##paintmode",
                           mPerspectivePaint == PerspectivePaint::Plate))
    {
        mPerspectivePaint = PerspectivePaint::Plate;
    }
    ImGui::SameLine();
    if (ImGui::RadioButton("Walls##paintmode",
                           mPerspectivePaint == PerspectivePaint::Wall))
    {
        mPerspectivePaint = PerspectivePaint::Wall;
    }
    ImGui::SameLine();
    if (ImGui::RadioButton("Pillars##paintmode",
                           mPerspectivePaint == PerspectivePaint::Pillar))
    {
        mPerspectivePaint = PerspectivePaint::Pillar;
    }
    if (ImGui::RadioButton("Sheared left##plate",
                           not mPlatePaintRightLean))
    {
        mPlatePaintRightLean = false;
    }
    ImGui::SameLine();
    if (ImGui::RadioButton("Sheared right##plate",
                           mPlatePaintRightLean))
    {
        mPlatePaintRightLean = true;
    }
    ImGui::SetNextItemWidth(120.f);
    switch (mPerspectivePaint)
    {
    case PerspectivePaint::Plate:
        // how many plates a click paints (each plate is 2 cells: the
        // small start piece + the body); N plates span N+1 cell
        // columns as one continuous train starting one cell left of
        // the click
        ImGui::SliderInt("Plate width cells", &mPlatePaintWidthCells, 1, 16,
                         "%d");
        break;
    case PerspectivePaint::Wall:
        // surface rows below the top band: the wall face is a stack of
        // the same loopable 2D wall rectangle per column
        ImGui::SliderInt("Wall height rows", &mWallPaintRows, 1, 32, "%d");
        break;
    case PerspectivePaint::Pillar:
        ImGui::SliderInt("Pillar height rows", &mWallPaintRows, 1, 32,
                         "%d");
        ImGui::SetNextItemWidth(120.f);
        ImGui::SliderInt("Pillar width cells", &mPillarWidthCells, 1, 16,
                         "%d");
        break;
    }
    if (not plateAvailable)
    {
        ImGui::EndDisabled();
        ImGui::TextDisabled("generate the tileset to enable plate paint");
    }

    ImGui::Spacing();
    if (ImGui::Button("Save permanent copy of this tileset",
                      ImVec2(-FLT_MIN, 0.f)))
    {
        // the working tileset is procedural: painted tiles that
        // reference it re-skin whenever the parameters change. A
        // snapshot freezes the current look under a NEW id in
        // assets/scenes/tilesets/ - painted tiles that reference the
        // snapshot never change again
        auto& registry = mWorld->getTextureRegistry();
        int n = 1;
        std::string copyId;
        do
        {
            copyId = fmt::format("{}_{:03d}",
                                 mPerspectiveParams.tilesetId, n++);
        } while (registry.tileset(copyId) != nullptr
                 or std::filesystem::exists(fmt::format(
                     "assets/scenes/tilesets/{}.png", copyId)));
        auto copy = mPerspectiveParams;
        copy.tilesetId = copyId;
        if (RyuSuite::PerspectiveTileGenerator::generate(copy, registry))
        {
            mPerspectiveSnapshotId = copyId;
            // continue painting with the frozen copy
            mEditTextureId = copyId;
            mEditTileCol = 0;
            mEditTileRow = 0;
            if (tileToolActive()) { syncTileGridToBrush(); }
            fmt::print("LevelEditor: perspective tileset snapshot '{}' "
                       "saved.\n",
                       copyId);
        }
    }

    drawPerspectiveKitPreviews(mPerspectiveParams.tilesetId);

    ImGui::Spacing();
    ImGui::TextDisabled("kit (6k+3 tiles, k = depth rows): cols");
    ImGui::TextDisabled("3r/3r+1/3r+2 = band row r start/full/end;");
    ImGui::TextDisabled("then frontStart, frontFull, mirrored top");
    ImGui::TextDisabled("tiles, frontStartM. Kit row 2 holds the wall");
    ImGui::TextDisabled("front rectangles (start/full/startM). The");
    ImGui::TextDisabled("paint modes place all of them per drag.");
    if (not mPerspectiveSnapshotId.empty())
    {
        ImGui::TextDisabled("last snapshot: %s",
                            mPerspectiveSnapshotId.c_str());
    }

    ImGui::End();
}

void
Editor::drawGridControls()
{
    ImGui::Separator();
    if (ImGui::CollapsingHeader("Grid Mode"))
    {
        // every change pushes the complete overlay state to the renderer so
        // the grid updates live (cell size, color, on/off)
        auto updateGrid = [&]()
        {
            if (mWorld == nullptr) { return; }
            const sf::Color color = mGridColorIndex == 1
                                        ? sf::Color(0, 255, 0, 90)
                                        : sf::Color(255, 0, 0, 90);
            mWorld->setGridOverlay(mShowGrid, gridOverlayCellSize(), color);
        };

        if (ImGui::Checkbox("Enable grid", &mShowGrid)) { updateGrid(); }
        if (ImGui::InputInt("Cell width##grid", &mGridCellWidth, 4))
        {
            mGridCellWidth = std::max(mGridCellWidth, 4);
            updateGrid();
        }
        if (ImGui::InputInt("Cell height##grid", &mGridCellHeight, 4))
        {
            mGridCellHeight = std::max(mGridCellHeight, 4);
            updateGrid();
        }
        const char *gridColorNames[2] = { "Red", "Green" };
        if (ImGui::Combo("Grid color", &mGridColorIndex,
                         gridColorNames, 2))
        {
            updateGrid();
        }
        ImGui::TextWrapped("Later used to create tiles/tilesets for "
                           "texturizing the sceneobjects.");
        
        // Snapping controls
        ImGui::Separator();
        ImGui::Text("Snapping");
        
        // Vertical snapping (mutually exclusive: Up or Down or None)
        ImGui::Text("Vertical:");
        ImGui::SameLine();
        if (ImGui::RadioButton("Up##snapV", mSnapUp && !mSnapDown))
        {
            setSnapDirectionVertical(true);
        }
        ImGui::SameLine();
        if (ImGui::RadioButton("Down##snapV", mSnapDown && !mSnapUp))
        {
            setSnapDirectionVertical(false);
        }
        ImGui::SameLine();
        if (ImGui::RadioButton("None##snapV", !mSnapUp && !mSnapDown))
        {
            mSnapUp = false;
            mSnapDown = false;
        }
        
        // Horizontal snapping (mutually exclusive: Left or Right or None)
        ImGui::Text("Horizontal:");
        ImGui::SameLine();
        if (ImGui::RadioButton("Left##snapH", mSnapLeft && !mSnapRight))
        {
            setSnapDirectionHorizontal(true);
        }
        ImGui::SameLine();
        if (ImGui::RadioButton("Right##snapH", mSnapRight && !mSnapLeft))
        {
            setSnapDirectionHorizontal(false);
        }
        ImGui::SameLine();
        if (ImGui::RadioButton("None##snapH", !mSnapLeft && !mSnapRight))
        {
            mSnapLeft = false;
            mSnapRight = false;
        }
        
        ImGui::TextWrapped("When active and moving objects in selection mode, "
                           "objects will snap to the nearest grid line based on the selected direction.");
    }
}


void
Editor::drawParallaxControls()
{
    ImGui::Separator();
    if (not ImGui::CollapsingHeader("Parallax (per layer)")) { return; }
    if (mWorld == nullptr) { return; }

    // buffers are synced in switchLevel; sliders write the live values to
    // the renderer, save writes them into the level JSON root
    static const char* layerNames[3] = { "Background", "Ground1 (walk plane)",
                                         "Foreground" };
    for (int i = 0; i < 3; ++i)
    {
        if (ImGui::DragFloat(layerNames[i], &mParallax[i], 0.005f, 0.f, 2.f,
                             "%.2f"))
        {
            mWorld->setLayerParallax(static_cast<std::size_t>(i),
                                     mParallax[i]);
        }
    }
    if (ImGui::Button("Reset defaults##parallax"))
    {
        for (std::size_t i = 0; i < 3; ++i)
        {
            mParallax[i] = RyuLevel::kParallaxDefaults.at(i);
            mWorld->setLayerParallax(i, mParallax[i]);
        }
    }
    ImGui::SameLine();
    ImGui::TextDisabled("1.00 = glued to the world");

    // the levels fit the fixed canvas so the camera normally never moves;
    // this preview pan shifts the view so the layers visibly separate
    if (ImGui::DragFloat2("Camera preview offset", &mCameraPreviewOffsetPx.x,
                         1.f, -320.f, 320.f, "%.0f"))
    {
        mWorld->setWorldViewCenterPx({ 320.f + mCameraPreviewOffsetPx.x,
                                       180.f + mCameraPreviewOffsetPx.y });
    }
    ImGui::TextWrapped("Pan the camera preview to see the layers separate; "
                       "the pan resets when the editor closes. 'Save level' "
                       "writes the factors into the level JSON.");
}


void
Editor::setSnapDirectionVertical(bool up)
{
    mSnapUp = up;
    mSnapDown = !up;
}

void
Editor::setSnapDirectionHorizontal(bool left)
{
    mSnapLeft = left;
    mSnapRight = !left;
}

/// Snap the position to the nearest grid line based on active snap directions
/// @param positionPx the center position in pixels (in/out)
/// @param sizePx the object size in pixels
void
Editor::applySnapping(sf::Vector2f& positionPx, const sf::Vector2f& sizePx) const
{
    if (!mSnapUp && !mSnapDown && !mSnapLeft && !mSnapRight)
    {
        return; // No snapping direction active
    }

    const float cellW = static_cast<float>(std::max(mGridCellWidth, 1));
    const float cellH = static_cast<float>(std::max(mGridCellHeight, 1));

    // Calculate object edges in pixel coordinates
    const sf::Vector2f halfSize = sizePx / 2.f;
    const float leftEdge = positionPx.x - halfSize.x;
    const float rightEdge = positionPx.x + halfSize.x;
    const float topEdge = positionPx.y - halfSize.y;
    const float bottomEdge = positionPx.y + halfSize.y;

    // Snap horizontal (Left/Right)
    if (mSnapLeft)
    {
        // Snap left edge to nearest grid line
        const float snapX = std::round(leftEdge / cellW) * cellW;
        positionPx.x = snapX + halfSize.x;
    }
    else if (mSnapRight)
    {
        // Snap right edge to nearest grid line
        const float snapX = std::round(rightEdge / cellW) * cellW;
        positionPx.x = snapX - halfSize.x;
    }

    // Snap vertical (Up/Down)
    if (mSnapUp)
    {
        // Snap top edge to nearest grid line
        const float snapY = std::round(topEdge / cellH) * cellH;
        positionPx.y = snapY + halfSize.y;
    }
    else if (mSnapDown)
    {
        // Snap bottom edge to nearest grid line
        const float snapY = std::round(bottomEdge / cellH) * cellH;
        positionPx.y = snapY - halfSize.y;
    }
}

void
Editor::cycleTool()
{
    // Tab cycles the tools; switchTool keeps the selection/highlight state
    // consistent (selecting the list's object when entering a mode)
    switch (mActiveTool)
    {
    case Tool::None: switchTool(Tool::Resize); break;
    case Tool::Resize: switchTool(Tool::Rotate); break;
    case Tool::Rotate: switchTool(Tool::TilePlacer); break;
    case Tool::TilePlacer: switchTool(Tool::TileRemover); break;
    case Tool::TileRemover: switchTool(Tool::ColliderPlacer); break;
    case Tool::ColliderPlacer: switchTool(Tool::None); break;
    default: switchTool(Tool::None); break;
    }
}

std::vector<int>
Editor::objectsIntersectingRect(const sf::FloatRect& rect) const
{
    std::vector<int> indices;
    if (mWorld == nullptr) { return indices; }
    const auto& objects = mWorld->getSceneObjects().at(mSelectedLevel);
    for (int i = 0; i < static_cast<int>(objects.size()); ++i)
    {
        // rotation-aware world AABB of the object (same math as
        // groupBBox, so the band hits what the group overlay shows)
        const auto& object = objects.at(static_cast<std::size_t>(i));
        const float cx = Converter::metersToPixels(object.mPosition.x);
        const float cy = Converter::metersToPixels(object.mPosition.y);
        const float hw = Converter::metersToPixels(object.mSize.x) / 2.f;
        const float hh = Converter::metersToPixels(object.mSize.y) / 2.f;
        const float c = std::abs(std::cos(object.mRotation));
        const float sn = std::abs(std::sin(object.mRotation));
        const float ex = c * hw + sn * hh;
        const float ey = sn * hw + c * hh;
        if (cx - ex <= rect.position.x + rect.size.x
            and cx + ex >= rect.position.x
            and cy - ey <= rect.position.y + rect.size.y
            and cy + ey >= rect.position.y)
        {
            indices.push_back(i);
        }
    }
    return indices;
}

void
Editor::selectObjectAt(const sf::Vector2f& mouseWorldPosPx)
{
    const ELevel activeLevel = mWorld->getActiveLevel();
    // getSceneObjectAt hit-tests the object rects in PIXELS
    const b2Vec2 positionPx{ mouseWorldPosPx.x, mouseWorldPosPx.y };
    const b2BodyId hit = mWorld->getSceneObjectAt(activeLevel, positionPx);

    mMainCharRowSelected = false;
    mWorld->setCharacterSelection({}, {}, false);

    if (B2_IS_NULL(hit))
    {
        // click on empty space clears the selection
        mSelectedIndex = -1;
        mLastSelectedIndex = -1;
        mSelectedBodyId = b2_nullBodyId;
        mWorld->setSelectedHighlight(b2_nullBodyId);
        return;
    }

    // keep the object list and the edit buffers in sync with the click
    auto& objects = mWorld->getSceneObjects().at(activeLevel);
    mSelectedIndex = -1;
    for (int i = 0; i < static_cast<int>(objects.size()); ++i)
    {
        if (bodyIdsEqual(objects.at(i).mPhysicsBodyId, hit))
        {
            mSelectedIndex = i;
            break;
        }
    }
    mLastSelectedIndex = -1;
    mSelectedBodyId = hit;
    mMultiSelectedIndices.clear();
    syncMultiSelectionHighlight();
    // scene click: make it visible which list row belongs to the object
    mScrollListToSelection = true;
    mPivotOffsetPx = {};
    mWorld->setSelectedHighlight(hit);
    // no transform tool active: plain selection look (no handles/markers)
    mWorld->setSelectionStyle(Renderer::SelectionStyle::FillOnly);
    syncEditBuffersFromSelection();
}

void
Editor::openToolContextMenu(const sf::Vector2i& screenPosPx)
{
    mContextMenuPosX = screenPosPx.x;
    mContextMenuPosY = screenPosPx.y;
    mShowToolContextMenu = true;
}

void
Editor::drawToolContextMenu()
{
    if (not mShowToolContextMenu) { return; }

    ImGui::SetNextWindowPos(
        ImVec2(static_cast<float>(mContextMenuPosX),
               static_cast<float>(mContextMenuPosY)),
        ImGuiCond_Appearing);
    // matches the tool sidebar's width so the whole tool text stays
    // readable (height auto); slightly transparent so the scene behind
    // it stays visible
    ImGui::SetNextWindowSize(ImVec2(kToolsPanelWidth, 0.f),
                             ImGuiCond_Appearing);
    ImGui::SetNextWindowBgAlpha(0.75f);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar
                                   | ImGuiWindowFlags_NoResize
                                   | ImGuiWindowFlags_NoCollapse
                                   | ImGuiWindowFlags_NoMove
                                   | ImGuiWindowFlags_NoSavedSettings;

    // the menu has no close button: End() is paired unconditionally
    if (ImGui::Begin("##levelEditorToolMenu", nullptr, flags))
    {
        // selection actions: offered whenever objects are selected
        // (multi-selected rows, selected group(s) or a single row); they
        // act on exactly the rows the buttons in the object list act on
        const std::size_t selectionCount = selectionActionIndices().size();
        if (selectionCount > 0)
        {
            ImGui::Text("Selection (%d object(s))",
                        static_cast<int>(selectionCount));
            if (ImGui::Button("Bake to object", ImVec2(-FLT_MIN, 0.f)))
            {
                std::snprintf(mBakeNameBuffer, sizeof(mBakeNameBuffer),
                              "%s", defaultBakeName().c_str());
                mShowBakeNameWindow = true;
                mShowToolContextMenu = false;
            }
            if (ImGui::Button("Duplicate", ImVec2(-FLT_MIN, 0.f)))
            {
                duplicateSelection();
                mShowToolContextMenu = false;
            }
            if (ImGui::Button("Delete objects", ImVec2(-FLT_MIN, 0.f)))
            {
                deleteSelectedObjects();
                mShowToolContextMenu = false;
            }
            if (ImGui::Button("Remove colliders", ImVec2(-FLT_MIN, 0.f)))
            {
                removeCollidersOfSelection();
                mShowToolContextMenu = false;
            }
            ImGui::Separator();
        }
        ImGui::TextUnformatted("Tools");

        // mode entries share the look of the sidebar buttons; selecting a
        // mode switches to it and closes the menu
        auto modeButton = [this](const char* label, Tool tool)
        {
            const bool active = mActiveTool == tool;
            if (active)
            {
                ImGui::PushStyleColor(ImGuiCol_Button,
                                      ImVec4(1.f, 0.55f, 0.f, 0.85f));
                ImGui::PushStyleColor(ImGuiCol_Text,
                                      ImVec4(0.f, 0.f, 0.f, 1.f));
            }
            if (ImGui::Button(label, ImVec2(-FLT_MIN, 0.f)))
            {
                switchTool(tool);
                mShowToolContextMenu = false;
            }
            if (active) { ImGui::PopStyleColor(2); }
        };

        modeButton("Move", Tool::Move);
        modeButton("Resize", Tool::Resize);
        modeButton("Rotate", Tool::Rotate);
        modeButton("Ruler", Tool::Ruler);
        ImGui::Separator();
        modeButton("Tile paint (LMB place / RMB erase)", Tool::TilePlacer);
        modeButton("Tile erase", Tool::TileRemover);
        ImGui::Separator();
        modeButton("Deactivate tool", Tool::None);
        ImGui::Separator();

        ImGui::BeginDisabled(mUndoStack.empty());
        if (ImGui::Button("Undo (STRG+Z)", ImVec2(-FLT_MIN, 0.f)))
        {
            undo();
            mShowToolContextMenu = false;
        }
        ImGui::EndDisabled();
        ImGui::BeginDisabled(mRedoStack.empty());
        if (ImGui::Button("Redo (STRG+Y)", ImVec2(-FLT_MIN, 0.f)))
        {
            redo();
            mShowToolContextMenu = false;
        }
        ImGui::EndDisabled();
    }

    // remember where the menu lives so clicks off the menu close it while
    // clicks on it keep working
    const ImVec2 pos = ImGui::GetWindowPos();
    const ImVec2 size = ImGui::GetWindowSize();
    mContextMenuLeft = pos.x;
    mContextMenuTop = pos.y;
    mContextMenuWidth = size.x;
    mContextMenuHeight = size.y;
    ImGui::End();
}

void
Editor::switchTool(Tool tool)
{
    if (mActiveTool == tool) { return; }
    mActiveTool = tool;
    // the collider tool owns its own selection/net state; leaving it (or
    // deactivating every tool) drops the net + creation preview
    if (tool != Tool::ColliderPlacer)
    {
        exitColliderEdit();
        mColliderCreating = false;
        if (mWorld != nullptr) { mWorld->setResizePreview({}, {}, false); }
    }
    else
    {
        // entering the collider tool: colliders are edited free-standing,
        // no persistent object selection from the list
        exitSelectionMode();
    }
    if (tool == Tool::Move)
    {
        // move mode works on the current selection (group(s), rows or
        // the selected object) and needs no markers: keep everything
        // as it is, only a stale live-drag must never survive
        mDragMode = DragMode::None;
        mGroupDragIndices.clear();
        return;
    }
    if (tool == Tool::Ruler)
    {
        // fresh measurement surface; nothing is selected (the ruler
        // ignores the selection entirely)
        exitSelectionMode();
        mRulerDragging = false;
        mRulerValid = false;
        return;
    }
    if (mActiveTool == Tool::Ruler)
    {
        mRulerDragging = false;
        mRulerValid = false;
    }
    if (tool == Tool::Resize || tool == Tool::Rotate)
    {
        if (mWorld == nullptr) { return; }
        // entering a transform mode: the object currently chosen in the
        // object list is selected in the level right away (outline + markers)
        mWorld->setSelectionStyle(tool == Tool::Rotate
            ? Renderer::SelectionStyle::RotateMarkers
            : Renderer::SelectionStyle::ResizeHandles);
        if (mSelectedIndex >= 0)
        {
            auto& objects = mWorld->getSceneObjects().at(mSelectedLevel);
            if (mSelectedIndex < static_cast<int>(objects.size()))
            {
                mSelectedBodyId = objects.at(mSelectedIndex).mPhysicsBodyId;
                mPivotOffsetPx = {};
                mWorld->setSelectedHighlight(mSelectedBodyId);
            }
        }
        updatePivotMarker();
    }
    else if (tileToolActive())
    {
        // tiles are painted free-standing: no persistent object selection
        exitSelectionMode();
        mShowTileBrushPreview = false;
        if (mWorld == nullptr) { return; }
        mWorld->setResizePreview({}, {}, false);
        syncTileGridToBrush();
    }
    else
    {
        // leaving the transform mode: clear the selection highlights
        exitSelectionMode();
    }
}

void
Editor::handleMouseEvent(const sf::Event &event, const sf::Vector2f &mouseWorldPosPx)
{
    if (mWorld == nullptr) { return; }

    // clicks/motion over the editor widgets stay with ImGui; a click on any
    // ImGui window except an open tools context menu closes that menu
    if (ImGui::GetIO().WantCaptureMouse)
    {
        if (mShowToolContextMenu
            && event.is<sf::Event::MouseButtonPressed>())
        {
            const auto* pressed = event.getIf<sf::Event::MouseButtonPressed>();
            const sf::Vector2f pos{ pressed->position };
            const bool onMenu
                = pos.x >= mContextMenuLeft
                  && pos.x <= mContextMenuLeft + mContextMenuWidth
                  && pos.y >= mContextMenuTop
                  && pos.y <= mContextMenuTop + mContextMenuHeight;
            if (not onMenu) { mShowToolContextMenu = false; }
        }
        mWorld->setHoverHighlight(b2_nullBodyId);
        return;
    }

    // every click in the game view closes an open tools context menu
    // (a right click reopens it at the new cursor position)
    if (event.is<sf::Event::MouseButtonPressed>())
    {
        mShowToolContextMenu = false;
    }

    // collider tool: the whole game-view input belongs to the net editing
    // (create/select colliders, drag nodes)
    if (colliderToolActive())
    {
        handleColliderToolMouse(event, mouseWorldPosPx);
        return;
    }

    // tile tools: LMB paints/or erases, RMB erases (no context menu, no
    // object selection while a tile tool is active)
    if (tileToolActive())
    {
        if (const auto* pressed = event.getIf<sf::Event::MouseButtonPressed>())
        {
            if (pressed->button == sf::Mouse::Button::Left)
            {
                beginTileStroke(false, mouseWorldPosPx);
                return;
            }
            if (pressed->button == sf::Mouse::Button::Right)
            {
                beginTileStroke(true, mouseWorldPosPx);
                return;
            }
        }
        if (const auto* released = event.getIf<sf::Event::MouseButtonReleased>())
        {
            if (released->button == sf::Mouse::Button::Left
                or released->button == sf::Mouse::Button::Right)
            {
                endTileStroke();
                return;
            }
        }
        if (event.is<sf::Event::MouseMoved>())
        {
            if (mTileStrokeActive)
            {
                updateTileStroke(mouseWorldPosPx);
            }
            else
            {
                // idle brush preview: orange overlay on the hovered cell
                const sf::Vector2i cell = tileCellAt(mouseWorldPosPx);
                mWorld->setResizePreview(
                    tileCellCenterPx(cell),
                    { static_cast<float>(mGridCellWidth),
                      static_cast<float>(mGridCellHeight) },
                    true, 0.f);
            }
            return;
        }
        return;
    }

    // ruler tool: LMB drag measures in world px (the line + its length
    // and angle stay until the next drag); right clicks fall through so
    // the tool context menu still opens (the ruler uses the LMB only)
    if (mActiveTool == Tool::Ruler
        and not (event.is<sf::Event::MouseButtonPressed>()
                 and event.getIf<sf::Event::MouseButtonPressed>()->button
                         == sf::Mouse::Button::Right))
    {
        if (const auto* pressed = event.getIf<sf::Event::MouseButtonPressed>())
        {
            if (pressed->button == sf::Mouse::Button::Left)
            {
                mRulerDragging = true;
                mRulerValid = true;
                mRulerStartPx = mouseWorldPosPx;
                mRulerEndPx = mouseWorldPosPx;
            }
            return;
        }
        if (event.is<sf::Event::MouseMoved>())
        {
            if (mRulerDragging) { mRulerEndPx = mouseWorldPosPx; }
            return;
        }
        if (const auto* released
                = event.getIf<sf::Event::MouseButtonReleased>())
        {
            if (released->button == sf::Mouse::Button::Left
                and mRulerDragging)
            {
                mRulerEndPx = mouseWorldPosPx;
                mRulerDragging = false;
            }
            return;
        }
        return;
    }

    // right click: context menu with the editor tools at the cursor; an
    // object under the cursor is selected first when NOTHING is selected
    // yet, so the menu's selection actions (duplicate, delete, remove
    // colliders, bake) are available on a plain right click on it
    if (const auto* pressed = event.getIf<sf::Event::MouseButtonPressed>())
    {
        if (pressed->button == sf::Mouse::Button::Right)
        {
            if (mActiveTool != Tool::Resize && mActiveTool != Tool::Rotate
                and mMultiSelectedIndices.empty()
                and mSelectedGroupIds.empty() and mSelectedIndex < 0)
            {
                const ELevel activeLevel = mWorld->getActiveLevel();
                const b2Vec2 positionPx{ mouseWorldPosPx.x,
                                         mouseWorldPosPx.y };
                if (not B2_IS_NULL(mWorld->getSceneObjectAt(
                        activeLevel, positionPx)))
                {
                    selectObjectAt(mouseWorldPosPx);
                }
            }
            openToolContextMenu(pressed->position);
            return;
        }
    }

    if (mActiveTool != Tool::Resize && mActiveTool != Tool::Rotate
        && mActiveTool != Tool::Move)
    {
        // no transform tool: hover highlights the object, a left click
        // selects it (orange fill, no handles); a left drag on EMPTY
        // space opens a rubber-band selection rectangle (same drag-open
        // as the collider tool) that selects every object it intersects
        if (const auto* pressed = event.getIf<sf::Event::MouseButtonPressed>())
        {
            if (pressed->button == sf::Mouse::Button::Left)
            {
                const ELevel activeLevel = mWorld->getActiveLevel();
                const b2Vec2 positionPx{ mouseWorldPosPx.x, mouseWorldPosPx.y };
                if (B2_IS_NULL(mWorld->getSceneObjectAt(activeLevel,
                                                       positionPx)))
                {
                    // empty space: open the rubber band (CTRL keeps an
                    // existing selection and adds to it on release)
                    if (not ImGui::GetIO().KeyCtrl)
                    {
                        clearGroupSelection();
                        mMultiSelectedIndices.clear();
                        mMultiSelectAnchorIndex = -1;
                        syncMultiSelectionHighlight();
                    }
                    mRubberBandActive = true;
                    mRubberBandStartPx = mouseWorldPosPx;
                    mWorld->setResizePreview(mouseWorldPosPx, { 1.f, 1.f },
                                             true, 0.f);
                }
                else
                {
                    selectObjectAt(mouseWorldPosPx);
                }
            }
            return;
        }
        if (mRubberBandActive and event.is<sf::Event::MouseButtonReleased>())
        {
            const auto* released
                = event.getIf<sf::Event::MouseButtonReleased>();
            if (released->button == sf::Mouse::Button::Left)
            {
                // release commits the rubber band: every object whose
                // (rotated) AABB intersects the dragged rectangle joins
                // the row multi-selection (bake/delete/remove colliders
                // and the Delete objects button act on it)
                mRubberBandActive = false;
                mWorld->setResizePreview({}, {}, false);
                const sf::Vector2f size = mouseWorldPosPx
                    - mRubberBandStartPx;
                const bool tinyBand = std::abs(size.x) < 2.f
                    and std::abs(size.y) < 2.f;
                if (tinyBand)
                {
                    // a click without a drag: previous empty-click
                    // behaviour (deselect)
                    selectObjectAt(mouseWorldPosPx);
                    return;
                }
                const sf::FloatRect band{
                    { std::min(mRubberBandStartPx.x, mouseWorldPosPx.x),
                      std::min(mRubberBandStartPx.y, mouseWorldPosPx.y) },
                    { std::abs(size.x), std::abs(size.y) } };
                for (const int index : objectsIntersectingRect(band))
                {
                    mMultiSelectedIndices.push_back(index);
                }
                std::sort(mMultiSelectedIndices.begin(),
                          mMultiSelectedIndices.end());
                mMultiSelectedIndices.erase(
                    std::unique(mMultiSelectedIndices.begin(),
                                mMultiSelectedIndices.end()),
                    mMultiSelectedIndices.end());
                mMultiSelectAnchorIndex = -1;
                // a single hit stays a single selection (edit buffers,
                // object details); more than one shows the outlines
                mSelectedIndex = mMultiSelectedIndices.size() == 1
                    ? mMultiSelectedIndices.front() : -1;
                mLastSelectedIndex = -1;
                if (mSelectedIndex >= 0) { syncEditBuffersFromSelection(); }
                syncMultiSelectionHighlight();
                fmt::print("LevelEditor: rubber-band selected {} "
                           "object(s).\n",
                           mMultiSelectedIndices.size());
            }
            return;
        }
        if (event.is<sf::Event::MouseMoved>() && mDragMode == DragMode::None)
        {
            if (mRubberBandActive)
            {
                const sf::Vector2f size = mouseWorldPosPx
                    - mRubberBandStartPx;
                mWorld->setResizePreview(
                    mRubberBandStartPx + size / 2.f,
                    { std::abs(size.x), std::abs(size.y) }, true, 0.f);
                return;
            }
            const ELevel activeLevel = mWorld->getActiveLevel();
            // getSceneObjectAt hit-tests the object rects in PIXELS
            const b2Vec2 positionPx{ mouseWorldPosPx.x, mouseWorldPosPx.y };
            mWorld->setHoverHighlight(
                mWorld->getSceneObjectAt(activeLevel, positionPx));
        }
        return;
    }

    if (const auto* pressed = event.getIf<sf::Event::MouseButtonPressed>())
    {
        if (pressed->button != sf::Mouse::Button::Left) { return; }

        if (mMainCharRowSelected)
        {
            // the character body is animation-driven: no rotation support;
            // in rotate mode the press is simply ignored
            if (mActiveTool == Tool::Rotate) { return; }
            // press inside the character overlay: grab + move it like an
            // object; press elsewhere: deselect the character
            const Physics::CharacterPhysicsRect rect = mWorld->getCharacterRect();
            const sf::Vector2f centerPx{
                Converter::metersToPixels(rect.centerM.x),
                Converter::metersToPixels(rect.centerM.y)};
            const sf::Vector2f halfSize = rect.sizePx / 2.f;
            if (std::abs(mouseWorldPosPx.x - centerPx.x) <= halfSize.x
                && std::abs(mouseWorldPosPx.y - centerPx.y) <= halfSize.y)
            {
                beginDrag(DragMode::Move, -1, mouseWorldPosPx);
                return;
            }
            mMainCharRowSelected = false;
            mWorld->setCharacterSelection({}, {}, false);
            syncEditBuffersFromSelection();
            return;
        }

        if (mActiveTool == Tool::Move)
        {
            // move tool: a press inside the selection's bounding box
            // drags the whole selection (groups, ctrl/shift-clicked
            // rows or the single selected object); a press outside
            // replaces the selection with what is under the cursor
            // (empty space deselects, an object starts moving IT)
            std::vector<int> indices = selectionActionIndices();
            bool inside = false;
            if (not indices.empty())
            {
                const sf::FloatRect bbox = groupBBox(indices);
                inside = mouseWorldPosPx.x
                        >= bbox.position.x - kGroupPressTolerance
                    and mouseWorldPosPx.x
                           <= bbox.position.x + bbox.size.x
                                  + kGroupPressTolerance
                    and mouseWorldPosPx.y
                           >= bbox.position.y - kGroupPressTolerance
                    and mouseWorldPosPx.y
                           <= bbox.position.y + bbox.size.y
                                  + kGroupPressTolerance;
            }
            if (not inside)
            {
                clearGroupSelection();
                mMultiSelectedIndices.clear();
                mMultiSelectAnchorIndex = -1;
                mSelectedIndex = -1;
                mSelectedBodyId = b2_nullBodyId;
                syncMultiSelectionHighlight();
                selectObjectAt(mouseWorldPosPx);
                indices = selectionActionIndices();
            }
            if (not indices.empty())
            {
                beginGroupDrag(DragMode::Move, -1, mouseWorldPosPx);
            }
            return;
        }

        if (not mSelectedGroupIds.empty())
        {
            // group(s) are selected: scene presses transform EVERY member
            // of EVERY selected group at once (resize tool: move + resize
            // via the union bbox handles, rotate tool: rotate around the
            // union bbox center)
            if (transformToolActive())
            {
                const sf::FloatRect bbox = groupBBox(
                    selectedGroupsMemberIndices());
                const bool inside = mouseWorldPosPx.x
                        >= bbox.position.x - kGroupPressTolerance
                    and mouseWorldPosPx.x
                           <= bbox.position.x + bbox.size.x
                                  + kGroupPressTolerance
                    and mouseWorldPosPx.y
                           >= bbox.position.y - kGroupPressTolerance
                    and mouseWorldPosPx.y
                           <= bbox.position.y + bbox.size.y
                                  + kGroupPressTolerance;
                if (mActiveTool == Tool::Rotate)
                {
                    if (inside)
                    {
                        beginGroupDrag(DragMode::Rotate, -1, mouseWorldPosPx);
                        return;
                    }
                }
                else
                {
                    // resize handles sit on the group's bounding box; hit
                    // test in screen px (the handles are screen-space)
                    const float scale = dockZoom();
                    const sf::Vector2f mouseScreen{ mouseWorldPosPx.x * scale,
                                                   mouseWorldPosPx.y * scale };
                    const sf::Vector2f centerScreen{
                        (bbox.position.x + bbox.size.x / 2.f) * scale,
                        (bbox.position.y + bbox.size.y / 2.f) * scale };
                    const sf::Vector2f halfScreen{ bbox.size.x / 2.f * scale,
                                                  bbox.size.y / 2.f * scale };
                    for (int h = 0; h < kNumHandles; ++h)
                    {
                        const sf::Vector2f handleScreen{
                            centerScreen.x + kHandles[h].relativePos.x
                                * halfScreen.x,
                            centerScreen.y + kHandles[h].relativePos.y
                                * halfScreen.y };
                        if (std::abs(mouseScreen.x - handleScreen.x)
                                <= kHandleHitRadius
                            and std::abs(mouseScreen.y - handleScreen.y)
                                   <= kHandleHitRadius)
                        {
                            beginGroupDrag(DragMode::Resize, h,
                                           mouseWorldPosPx);
                            return;
                        }
                    }
                    if (inside)
                    {
                        beginGroupDrag(DragMode::Move, -1, mouseWorldPosPx);
                        return;
                    }
                }
            }
            // press outside the groups (or no transform tool): drop the
            // group selection and fall through to the single-object logic
            clearGroupSelection();
        }

        if (not B2_IS_NULL(mSelectedBodyId))
        {
            if (mActiveTool == Tool::Rotate)
            {
                // press on the pivot marker: move the pivot inside the object
                if (pivotMarkerAt(mouseWorldPosPx))
                {
                    beginDrag(DragMode::MovePivot, -1, mouseWorldPosPx);
                    return;
                }
                // press on a corner marker: rotate around the pivot
                const int marker = rotateMarkerAt(mouseWorldPosPx);
                if (marker >= 0)
                {
                    beginDrag(DragMode::Rotate, marker, mouseWorldPosPx);
                    return;
                }
                // press inside the object keeps the selection (moving is a
                // resize-mode feature); press on empty game view deselects
                if (insideSelectedObject(mouseWorldPosPx)) { return; }
                mSelectedBodyId = b2_nullBodyId;
                mWorld->setSelectedHighlight(b2_nullBodyId);
                updatePivotMarker();
                syncEditBuffersFromSelection();
                return;
            }

            const int handle = resizeHandleAt(mouseWorldPosPx);
            if (handle >= 0)
            {
                beginDrag(DragMode::Resize, handle, mouseWorldPosPx);
                return;
            }
            if (insideSelectedObject(mouseWorldPosPx))
            {
                beginDrag(DragMode::Move, -1, mouseWorldPosPx);
                return;
            }
            // click on empty game view: deselect the object (the tool
            // itself stays on)
            mSelectedBodyId = b2_nullBodyId;
            mWorld->setSelectedHighlight(b2_nullBodyId);
            syncEditBuffersFromSelection();
            return;
        }

        // no object selected yet: select the one under the cursor
        const ELevel activeLevel = mWorld->getActiveLevel();
        // getSceneObjectAt hit-tests the object rects in PIXELS
        const b2Vec2 positionPx{ mouseWorldPosPx.x, mouseWorldPosPx.y };
        const b2BodyId hit = mWorld->getSceneObjectAt(activeLevel, positionPx);
        if (B2_IS_NULL(hit)) { return; }

        mSelectedBodyId = hit;
        // keep the object list in sync with the viewport selection
        mMainCharRowSelected = false;
        mWorld->setCharacterSelection({}, {}, false);
        // viewport click: jump to the row in the object list
        mScrollListToSelection = true;
        auto& objects = mWorld->getSceneObjects().at(activeLevel);
        for (int i = 0; i < static_cast<int>(objects.size()); ++i)
        {
            if (bodyIdsEqual(objects.at(i).mPhysicsBodyId, hit))
            {
                mSelectedIndex = i;
                break;
            }
        }
        mLastSelectedIndex = -1;
        mSelectedBodyId = hit;
        mPivotOffsetPx = {};
        mWorld->setSelectedHighlight(hit);
        updatePivotMarker();
        syncEditBuffersFromSelection();
        return;
    }

    if (event.is<sf::Event::MouseButtonReleased>()
        && event.getIf<sf::Event::MouseButtonReleased>()->button
             == sf::Mouse::Button::Left)
    {
        if (mDragMode != DragMode::None)
        {
            // group drags have their own commit/undo bookkeeping
            if (not mGroupDragIndices.empty()) { endGroupDrag(); }
            else { endDrag(); }
        }
        return;
    }

    if (event.is<sf::Event::MouseMoved>())
    {
        if (mDragMode != DragMode::None)
        {
            if (not mGroupDragIndices.empty())
            {
                updateGroupDrag(mouseWorldPosPx);
            }
            else
            {
                updateDrag(mouseWorldPosPx);
            }
            return;
        }
        // hover highlight (only outside the selection mode); while the
        // main-character pseudo-entry is selected the overlay stays clean
        if (B2_IS_NULL(mSelectedBodyId) && not mMainCharRowSelected)
        {
            const ELevel activeLevel = mWorld->getActiveLevel();
            // getSceneObjectAt hit-tests the object rects in PIXELS
            const b2Vec2 positionPx{ mouseWorldPosPx.x, mouseWorldPosPx.y };
            const b2BodyId hit = mWorld->getSceneObjectAt(activeLevel,
                                                          positionPx);
            mWorld->setHoverHighlight(hit);
        }
        else
        {
            // keep the selection clean of hover states while it is active
            mWorld->setHoverHighlight(b2_nullBodyId);
        }
    }
}

void
Editor::drawSelectionModeHud()
{
    // the text belongs purely to the active tool state, not to an object
    if (mActiveTool != Tool::Resize && mActiveTool != Tool::Rotate
        && mActiveTool != Tool::Move && mActiveTool != Tool::Ruler
        && not tileToolActive()) { return; }

    // pinned to the bottom-right corner just below the (zoomed) scene so
    // the tool state stays readable without covering the level
    const ImVec2 pos{ kCanvasWidth * dockZoom() - 240.f,
                      kCanvasHeight * dockZoom() + 8.f };
    ImGui::SetNextWindowPos(pos, ImGuiCond_Always, {0.f, 0.f});
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration
                             | ImGuiWindowFlags_NoBackground
                             | ImGuiWindowFlags_NoMove
                             | ImGuiWindowFlags_NoBringToFrontOnFocus
                             | ImGuiWindowFlags_NoNav;
    ImGui::Begin("##selectionModeHud", nullptr, flags);
    ImGui::PushStyleColor(ImGuiCol_Text, {1.f, 0.f, 0.f, 1.f});
    const char* modeText = "tool active";
    if (mActiveTool == Tool::Rotate) { modeText = "rotate-mode active"; }
    else if (mActiveTool == Tool::Resize) { modeText = "resize-mode active"; }
    else if (mActiveTool == Tool::Move)
    {
        modeText = "move-mode active (drag the selection)";
    }
    else if (mActiveTool == Tool::Ruler)
    {
        modeText = "ruler active (drag to measure)";
    }
    else if (mActiveTool == Tool::TilePlacer)
    {
        modeText = "tile-placer active (LMB place, RMB erase)";
    }
    else if (mActiveTool == Tool::TileRemover)
    {
        modeText = "tile-remover active (LMB/RMB erase)";
    }
    ImGui::Text("%s", modeText);
    ImGui::PopStyleColor();
    ImGui::End();
}

void
Editor::drawObjectDetails(SceneObjectPhysicsParameters *object)
{
    // Enter in any edit field applies all pending edits at once
    // (like clicking 'Apply edits')
    bool applyOnEnter = false;
    const ImGuiInputTextFlags enterFlags = ImGuiInputTextFlags_EnterReturnsTrue;

    // ImGui core InputText needs a char*; keep the std::string as the model
    char nameBuf[64]{};
    std::copy_n(mEditName.c_str(), sizeof(nameBuf) - 1, nameBuf);
    if (ImGui::InputText("Name", nameBuf, sizeof(nameBuf), enterFlags))
    {
        applyOnEnter = true;
    }
    if (ImGui::IsItemEdited()) { mEditName = nameBuf; }
    int typeItem = mEditIsDynamic ? 1 : 0;
    if (ImGui::Combo("BodyType", &typeItem, kBodyTypeNames, kNumBodyTypes))
    {
        mEditIsDynamic = typeItem == 1;
    }
    // tiles carry the collision of the tileset sidecar (tile collision
    // editor): the checkbox is non-editable for them and only reflects it
    if (mEditTileCol >= 0 and mEditTileRow >= 0)
    {
        ImGui::BeginDisabled();
        ImGui::Checkbox("Collision active", &mEditHasPhysics);
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered())
        {
            ImGui::SetTooltip(
                "tiles take their collision from the tile collision editor");
        }
    }
    else if (ImGui::Checkbox("Collision active", &mEditHasPhysics))
    {
        applyEdits();
    }
    if (not mEditHasPhysics)
    {
        ImGui::SameLine();
        ImGui::TextDisabled("(decoration)");
    }
    ImGui::Combo("EntityType", &mEditEntityType, kEntityTypeNames, kNumEntityTypes);
    // texture: clickable preview (opens the registry picker with whole
    // images and tilesets) + button that opens the tile collision editor
    drawTexturePreview({ 48.f, 48.f });
    ImGui::SameLine();
    ImGui::BeginGroup();
    const std::string tileLabel =
        mEditTileCol >= 0
            ? fmt::format("tile [{},{}]", mEditTileCol, mEditTileRow)
            : std::string("whole image");
    if (ImGui::Button(fmt::format("Tile collision editor\n{} ({})",
                                  mEditTextureId, tileLabel).c_str(),
                      { 170.f, 0.f }))
    {
        mShowTileCollisionEditor = not mShowTileCollisionEditor;
    }
    ImGui::TextDisabled("click the preview to pick a texture/tile");
    ImGui::TextDisabled("drop pngs into assets/scenes/objects");
    if (mWorld)
    {
        auto& registry = mWorld->getTextureRegistry();
        if (const auto* mapping = registry.semantic(mEditTextureId))
        {
            ImGui::TextDisabled("semantic id -> '%s'",
                                mapping->textureId.c_str());
        }
    }
    ImGui::EndGroup();
    ImGui::Checkbox("Paint over tiles (replace)", &mReplaceTiles);
    if (mReplaceTiles)
    {
        ImGui::SameLine();
        ImGui::TextDisabled("(big geometry stays)");
    }
    if (ImGui::InputInt("Layer (0=BG,1=G1,2=FG)", &mEditLayer, 1, 100,
                        enterFlags))
    {
        applyOnEnter = true;
    }
    if (ImGui::DragFloat("PosX", &mEditPositionX, 0.5f, 0.f, 640.f,
                         "%.3f", enterFlags))
    {
        applyOnEnter = true;
    }
    if (ImGui::DragFloat("PosY", &mEditPositionY, 0.5f, 0.f, 360.f,
                         "%.3f", enterFlags))
    {
        applyOnEnter = true;
    }
    if (not mMultiSelectedIndices.empty())
    {
        // the entered position is relative from 0,0 and moves the whole
        // multi-selection at once (same delta for every object)
        ImGui::TextDisabled("Pos fields move all %d selected objects",
            static_cast<int>(mMultiSelectedIndices.size()));
        // group transform: RELATIVE fields for the whole selection -
        // the offsets shift every selected object, the factors scale
        // its size; Enter (or Apply edits) applies them at once and
        // the fields reset afterwards (so the next entry starts from
        // the group's new state)
        bool applyGroup = false;
        ImGui::Spacing();
        ImGui::TextDisabled("Group transform (%d objects):",
            static_cast<int>(mMultiSelectedIndices.size()));
        if (ImGui::DragFloat("Offset X##group", &mGroupOffsetX, 0.5f,
                             -4000.f, 4000.f, "%.1f px", enterFlags))
        {
            applyGroup = true;
        }
        if (ImGui::DragFloat("Offset Y##group", &mGroupOffsetY, 0.5f,
                             -4000.f, 4000.f, "%.1f px", enterFlags))
        {
            applyGroup = true;
        }
        if (ImGui::DragFloat("Scale X##group", &mGroupScaleX, 0.02f,
                             0.1f, 20.f, "%.2fx", enterFlags))
        {
            applyGroup = true;
        }
        if (ImGui::DragFloat("Scale Y##group", &mGroupScaleY, 0.02f,
                             0.1f, 20.f, "%.2fx", enterFlags))
        {
            applyGroup = true;
        }
        if (applyGroup) { applyGroupTransform(); }
    }
    if (ImGui::DragFloat("Angle", &mEditAngle, 1.f, -360.f, 360.f,
                         "%.3f", enterFlags))
    {
        applyOnEnter = true;
    }
    if (ImGui::DragFloat("Width", &mEditWidth, 0.5f, 1.f, 640.f,
                         "%.3f", enterFlags))
    {
        applyOnEnter = true;
    }
    if (ImGui::DragFloat("Height", &mEditHeight, 0.5f, 1.f, 360.f,
                         "%.3f", enterFlags))
    {
        applyOnEnter = true;
    }
    if (ImGui::DragFloat("OffsetX px", &mEditVisualOffsetX, 0.5f, -1000.f,
                         1000.f, "%.3f", enterFlags))
    {
        applyOnEnter = true;
    }
    if (ImGui::DragFloat("OffsetY px", &mEditVisualOffsetY, 0.5f, -1000.f,
                         1000.f, "%.3f", enterFlags))
    {
        applyOnEnter = true;
    }
    if (tileToolActive())
    {
        ImGui::TextDisabled("tile strokes paint with this offset");
    }

    if (applyOnEnter && object != nullptr)
    {
        mEditName = nameBuf;
        applyEdits();
    }

    if (ImGui::Button("Apply edits") && object != nullptr)
    {
        applyEdits();
        // the relative group fields ride along with the Apply button
        if (not mMultiSelectedIndices.empty()) { applyGroupTransform(); }
    }
    ImGui::SameLine();
    if (ImGui::Button("Add object")) { addObject(); }

    if (mShowTexturePicker) { drawTexturePicker(); }
    if (mShowTileCollisionEditor) { drawTileCollisionEditor(); }
}

void
Editor::drawTexturePreview(const sf::Vector2f& boxSize)
{
    if (not mWorld)
    {
        ImGui::Dummy({ boxSize.x, boxSize.y });
        return;
    }
    auto& registry = mWorld->getTextureRegistry();
    const sf::Texture* texture = registry.texture(mEditTextureId);
    const sf::Texture& shown =
        texture != nullptr ? *texture : registry.fallbackTexture();
    const sf::IntRect rect = registry.textureRect(mEditTextureId,
                                                  mEditTileCol, mEditTileRow);
    sf::Sprite sprite(shown, rect);
    // fit into the preview box, keeping the aspect ratio
    const float rectW = std::max(1.f, static_cast<float>(rect.size.x));
    const float rectH = std::max(1.f, static_cast<float>(rect.size.y));
    const float fit = std::min(boxSize.x / rectW, boxSize.y / rectH);
    const sf::Vector2f display{ rectW * fit, rectH * fit };
    // the preview itself is the texture-picker toggle
    if (ImGui::ImageButton("texture_preview", sprite, display))
    {
        mShowTexturePicker = not mShowTexturePicker;
    }
    textureSizeTooltip(registry, mEditTextureId, mEditTileCol, mEditTileRow);
    if (texture == nullptr)
    {
        ImGui::SameLine();
        ImGui::TextDisabled("not found");
    }
}

void
Editor::drawTexturePicker()
{
    if (not mWorld) { mShowTexturePicker = false; return; }
    auto& registry = mWorld->getTextureRegistry();

    ImGui::SetNextWindowSize({ 420.f, 400.f }, ImGuiCond_Appearing);
    if (not ImGui::Begin("Texture picker", &mShowTexturePicker))
    {
        ImGui::End();
        return;
    }

    // hovered tile of a tileset, magnified at the bottom of the window
    bool hasHover = false;
    std::optional<sf::Sprite> hoverTile;
    std::string hoverName;
    std::string hoverId;
    int hoverCol = -1;
    int hoverRow = -1;

    const float cell = 40.f;
    if (ImGui::CollapsingHeader("Whole images", ImGuiTreeNodeFlags_DefaultOpen))
    {
        for (const auto& id : registry.imageIds())
        {
            const sf::Texture* texture = registry.texture(id);
            const sf::Texture& shown =
                texture != nullptr ? *texture : registry.fallbackTexture();
            sf::Sprite sprite(shown,
                              registry.textureRect(id, -1, -1));
            ImGui::PushID(id.c_str());
            if (ImGui::ImageButton("whole_image", sprite, { cell, cell }))
            {
                mEditTextureId = id;
                mEditTileCol = -1;
                mEditTileRow = -1;
                mShowTexturePicker = false;
                applyEdits();
            }
            ImGui::PopID();
            textureSizeTooltip(registry, id, -1, -1);
            if (ImGui::IsItemHovered())
            {
                hasHover = true;
                hoverTile = sprite;
                hoverName = id;
                hoverId = id;
                hoverCol = -1;
                hoverRow = -1;
            }
            ImGui::SameLine();
            ImGui::TextUnformatted(id.c_str());
            if (mEditTextureId == id and mEditTileCol < 0)
            {
                ImGui::SameLine();
                ImGui::TextColored({ 1.f, 0.6f, 0.f, 1.f }, "(current)");
            }
        }
        ImGui::NewLine();
    }

    if (ImGui::CollapsingHeader("Tilesets", ImGuiTreeNodeFlags_DefaultOpen))
    {
        for (const auto& id : registry.tilesetIds())
        {
            const auto* info = registry.tileset(id);
            const sf::Texture* texture = registry.texture(id);
            if (info == nullptr || texture == nullptr
                || info->columns <= 0 || info->rows <= 0)
            {
                continue;
            }
            if (not ImGui::TreeNode(id.c_str()))
            {
                continue;
            }
            for (int row = 0; row < info->rows; ++row)
            {
                for (int col = 0; col < info->columns; ++col)
                {
                    sf::Sprite tile(*texture,
                                    registry.textureRect(id, col, row));
                    ImGui::PushID(row * info->columns + col);
                    if (ImGui::ImageButton("tile", tile, { cell, cell }))
                    {
                        mEditTextureId = id;
                        mEditTileCol = col;
                        mEditTileRow = row;
                        mShowTexturePicker = false;
                        applyEdits();
                    }
                    ImGui::PopID();
                    textureSizeTooltip(registry, id, col, row);
                    if (ImGui::IsItemHovered())
                    {
                        hasHover = true;
                        hoverTile = tile;
                        hoverName =
                            fmt::format("{} [{},{}]", id, col, row);
                        hoverId = id;
                        hoverCol = col;
                        hoverRow = row;
                    }
                    if (col < info->columns - 1)
                    {
                        ImGui::SameLine();
                    }
                }
            }
            ImGui::TreePop();
        }
    }

    // magnified hover preview (whole image or hovered tile)
    ImGui::Separator();
    if (not hasHover)
    {
        const sf::Texture* texture = registry.texture(mEditTextureId);
        const sf::Texture& shown =
            texture != nullptr ? *texture : registry.fallbackTexture();
        hoverTile = sf::Sprite(shown, registry.textureRect(mEditTextureId,
                                                          mEditTileCol,
                                                          mEditTileRow));
        hoverName = fmt::format("{} ({})", mEditTextureId,
                                mEditTileCol >= 0 ? "tile" : "whole image");
    }
    ImGui::TextUnformatted(hoverName.c_str());
    ImGui::Image(*hoverTile, { 96.f, 96.f });
    textureSizeTooltip(registry, hasHover ? hoverId : mEditTextureId,
                       hasHover ? hoverCol : mEditTileCol,
                       hasHover ? hoverRow : mEditTileRow);

    ImGui::End();
}

/// derives a placement hint of a tile from its collision geometry: which
/// tile edges the collider touches tells where the tile belongs in a scene
/// (top of the ground, right wall of it, a corner, a solid front block, ...);
/// tiles without any collider are pure decoration
static std::string
tileDirectionHint(const SceneTextureRegistry::TilesetInfo* info,
                  const SceneTextureRegistry::TileCollision* collision)
{
    using K = SceneTextureRegistry::TileCollision::Kind;
    const float w = static_cast<float>(info->tileWidth);
    const float h = static_cast<float>(info->tileHeight);
    if (collision != nullptr and collision->kind == K::None)
    {
        return "decoration (no collider)";
    }
    std::vector<sf::Vector2f> pts;
    if (collision == nullptr)
    {
        // no sidecar override: tiles default to NO collider (the authoring
        // net in the tile collision editor still starts as the full box)
        return "decoration (no collider - default)";
    }
    if (collision->kind == K::Full)
    {
        pts = { { 0.f, 0.f }, { w, 0.f }, { w, h }, { 0.f, h } };
    }
    else if (collision->kind == K::Rect)
    {
        const sf::IntRect& r = collision->rect;
        pts = { { static_cast<float>(r.position.x),
                  static_cast<float>(r.position.y) },
                { static_cast<float>(r.position.x + r.size.x),
                  static_cast<float>(r.position.y) },
                { static_cast<float>(r.position.x + r.size.x),
                  static_cast<float>(r.position.y + r.size.y) },
                { static_cast<float>(r.position.x),
                  static_cast<float>(r.position.y + r.size.y) } };
    }
    else
    {
        for (const auto& polygon : collision->polygons)
        {
            pts.insert(pts.end(), polygon.begin(), polygon.end());
        }
    }
    if (pts.empty()) { return "decoration (no collider)"; }
    float minX = w;
    float minY = h;
    float maxX = 0.f;
    float maxY = 0.f;
    for (const auto& p : pts)
    {
        minX = std::min(minX, p.x);
        minY = std::min(minY, p.y);
        maxX = std::max(maxX, p.x);
        maxY = std::max(maxY, p.y);
    }
    const float eps = std::max(1.f, std::min(w, h) * 0.05f);
    const bool top = minY <= eps;
    const bool bottom = maxY >= h - eps;
    const bool left = minX <= eps;
    const bool right = maxX >= w - eps;
    if (top and left and not bottom and not right) { return "top_left"; }
    if (top and right and not bottom and not left) { return "top_right"; }
    if (bottom and left and not top and not right) { return "bottom_left"; }
    if (bottom and right and not top and not left) { return "bottom_right"; }
    if (top and not bottom) { return "top"; }
    if (bottom and not top) { return "bottom"; }
    if (left and not right) { return "side_left"; }
    if (right and not left) { return "side_right"; }
    if (top and bottom and left and right) { return "front (solid block)"; }
    return "inner (platform/block middle)";
}

void
Editor::drawTileCollisionEditor()
{
    if (not mWorld)
    {
        mShowTileCollisionEditor = false;
        return;
    }
    auto& registry = mWorld->getTextureRegistry();

    // pinned while a tile is selected (collision editing active): moving
    // polygon nodes must not move the panel; without a selection the
    // window behaves normally (drag by title bar, resize at the borders)
    const ImGuiWindowFlags windowFlags = mCollisionTileSelected
        ? ImGuiWindowFlags_NoMove : ImGuiWindowFlags_None;
    ImGui::SetNextWindowSize({ 560.f, 600.f }, ImGuiCond_Appearing);
    if (not ImGui::Begin("Tile collision editor", &mShowTileCollisionEditor,
                        windowFlags))
    {
        ImGui::End();
        return;
    }

    if (registry.tilesetIds().empty())
    {
        ImGui::TextUnformatted(
            "no tilesets in the registry (drop pngs into "
            "assets/scenes/tilesets)");
        ImGui::End();
        return;
    }

    if (mCollisionTilesetId.empty()
        or registry.tileset(mCollisionTilesetId) == nullptr)
    {
        mCollisionTilesetId = registry.tilesetIds().front();
        mCollisionCol = 0;
        mCollisionRow = 0;
        mCollisionTileSelected = false;
        mCollisionPartsWorking.clear();
        mCollisionEditKey.clear();
    }
    if (registry.tileset(mCollisionTilesetId) == nullptr)
    {
        ImGui::TextUnformatted("tileset without usable metadata");
        ImGui::End();
        return;
    }

    // an object selected in the level editor list carries its tileset/tile
    // in the edit buffers: adopt them whenever the selection changed so the
    // collision editor starts at the tile that belongs to that object
    // (semantic ids like 'plateau' resolve to their concrete tileset tile;
    // objects without a tileset texture and manual picks here stay put
    // until another object gets selected)
    std::string objectTextureId = mEditTextureId;
    int objectTileCol = mEditTileCol;
    int objectTileRow = mEditTileRow;
    if (const auto* mapping = registry.semantic(objectTextureId))
    {
        objectTextureId = mapping->textureId;
        if (objectTileCol < 0 or objectTileRow < 0)
        {
            objectTileCol = mapping->tileCol;
            objectTileRow = mapping->tileRow;
        }
    }
    const std::string objectKey = fmt::format("{}/{}/{}", objectTextureId,
                                             objectTileCol, objectTileRow);
    if (objectKey != mCollisionSyncKey)
    {
        mCollisionSyncKey = objectKey;
        if (not objectTextureId.empty()
            and registry.tileset(objectTextureId) != nullptr)
        {
            const auto* objectInfo = registry.tileset(objectTextureId);
            mCollisionTilesetId = objectTextureId;
            mCollisionCol = std::clamp(objectTileCol, 0,
                std::max(0, objectInfo->columns - 1));
            mCollisionRow = std::clamp(objectTileRow, 0,
                std::max(0, objectInfo->rows - 1));
            mCollisionTileSelected = false;
            mCollisionPartsWorking.clear();
            mCollisionEditKey.clear();
            mTileDragPart = -1;
            mTileDragVertex = -1;
        }
    }

    if (ImGui::BeginCombo("Tileset", mCollisionTilesetId.c_str()))
    {
        for (const auto& id : registry.tilesetIds())
        {
            const bool selected = id == mCollisionTilesetId;
            if (ImGui::Selectable(id.c_str(), selected))
            {
                mCollisionTilesetId = id;
                mCollisionCol = 0;
                mCollisionRow = 0;
                mCollisionTileSelected = false;
                mCollisionPartsWorking.clear();
                mCollisionEditKey.clear();
                mTileDragPart = -1;
                mTileDragVertex = -1;
            }
            if (selected) { ImGui::SetItemDefaultFocus(); }
        }
        ImGui::EndCombo();
    }

    const auto* info = registry.tileset(mCollisionTilesetId);
    const sf::Texture* texture = registry.texture(mCollisionTilesetId);
    const float cell { 36.f };
    if (info->columns <= 0 or info->rows <= 0 or texture == nullptr)
    {
        ImGui::Text("tileset '%s' has no usable tiles.",
                    mCollisionTilesetId.c_str());
        ImGui::End();
        return;
    }
    mCollisionCol = std::clamp(mCollisionCol, 0, info->columns - 1);
    mCollisionRow = std::clamp(mCollisionRow, 0, info->rows - 1);

    // magnification of the big tile preview below (1x = fit into the
    // preview area); tiles can be as small as 8px, so the collision net
    // needs a zoom slider like the scene zoom in the play window
    const float baseZoom = std::min(160.f / info->tileWidth,
                                    160.f / info->tileHeight);
    ImGui::SetNextItemWidth(180.f);
    ImGui::SliderFloat("Preview zoom", &mCollisionPreviewZoom, 0.5f, 12.f,
                       "%.2fx");
    // like the scene zoom: a window too small for the zoomed preview only
    // limits the effective zoom, the slider value itself is kept
    const float maxPreviewZoom = std::max(
        baseZoom, ImGui::GetContentRegionAvail().x / info->tileWidth);
    const float previewZoom = std::min(baseZoom * mCollisionPreviewZoom,
                                       maxPreviewZoom);

    // ---------------- tile grid ----------------
    // click selects a tile (thin orange frame + editable collision below);
    // clicking the selected tile again unselects it; hover only marks the
    // tile for the big preview + a placement-hint tooltip, no collision
    // overlays in the grid. The tiles wrap into a rectangle that fits the
    // panel width instead of one endless row
    const float itemStep = cell + ImGui::GetStyle().ItemSpacing.x;
    const int tilesPerRow = std::max(
        1, static_cast<int>(ImGui::GetContentRegionAvail().x / itemStep));
    int hoverCol = -1;
    int hoverRow = -1;
    int tileIndex = 0;
    for (int row = 0; row < info->rows; ++row)
    {
        for (int col = 0; col < info->columns; ++col)
        {
            const sf::IntRect tileRect = registry.textureRect(
                mCollisionTilesetId, col, row);
            sf::Sprite sprite(*texture, tileRect);
            ImGui::PushID(row * info->columns + col);
            if (ImGui::ImageButton("tile", sprite, { cell, cell }))
            {
                if (mCollisionTileSelected and mCollisionCol == col
                    and mCollisionRow == row)
                {
                    // click again: unselect, collision view disappears
                    mCollisionTileSelected = false;
                    mCollisionPartsWorking.clear();
                    mCollisionEditKey.clear();
                    mTileDragPart = -1;
                    mTileDragVertex = -1;
                }
                else
                {
                    mCollisionCol = col;
                    mCollisionRow = row;
                    mCollisionTileSelected = true;
                    mCollisionPartsWorking.clear();
                    mCollisionEditKey.clear();
                    mTileDragPart = -1;
                    mTileDragVertex = -1;
                }
            }
            ImGui::PopID();
            if (ImGui::IsItemHovered())
            {
                hoverCol = col;
                hoverRow = row;
                // placement hint: which edges of the tile its collision
                // touches tells where it belongs (top/side/front/...)
                const auto* hoverCollision = registry.tileCollision(
                    mCollisionTilesetId, col, row);
                std::string tooltip = fmt::format(
                    "{} [{},{}]\nrole: {}", mCollisionTilesetId, col, row,
                    tileDirectionHint(info, hoverCollision));
                const std::string hoverSemantic = registry.semanticIdFor(
                    mCollisionTilesetId, col, row);
                if (not hoverSemantic.empty())
                {
                    tooltip += fmt::format("\nsemantic: {}", hoverSemantic);
                }
                ImGui::SetTooltip("%s", tooltip.c_str());
            }
            if (mCollisionTileSelected and mCollisionCol == col
                and mCollisionRow == row)
            {
                ImGui::GetWindowDrawList()->AddRect(
                    ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
                    IM_COL32(255, 160, 0, 255), 1.5f);
            }
            const bool lineBreak = (tileIndex % tilesPerRow)
                == tilesPerRow - 1;
            if (not lineBreak)
            {
                ImGui::SameLine();
            }
            ++tileIndex;
        }
    }
    if ((tileIndex - 1) % tilesPerRow != tilesPerRow - 1)
    {
        ImGui::NewLine();
    }

    // reload the working buffers when another tile gets selected: every
    // collision becomes editable polygon parts - a rect override loads
    // as its 4-node part, NO override (the default) loads as the full-tile
    // part (the full collider the physics world really uses), only an
    // explicit 'No collision' stays empty
    const std::string editKey = fmt::format("{}/{}/{}", mCollisionTilesetId,
                                            mCollisionCol, mCollisionRow);
    if (mCollisionTileSelected and editKey != mCollisionEditKey)
    {
        mCollisionEditKey = editKey;
        mCollisionPartsWorking.clear();
        const auto* selectedCollision = registry.tileCollision(
            mCollisionTilesetId, mCollisionCol, mCollisionRow);
        if (selectedCollision != nullptr)
        {
            if (selectedCollision->kind
                == SceneTextureRegistry::TileCollision::Kind::Polygons)
            {
                mCollisionPartsWorking = selectedCollision->polygons;
            }
            else if (selectedCollision->kind
                     == SceneTextureRegistry::TileCollision::Kind::Rect)
            {
                const sf::IntRect& r = selectedCollision->rect;
                mCollisionPartsWorking.push_back({
                    { static_cast<float>(r.position.x),
                      static_cast<float>(r.position.y) },
                    { static_cast<float>(r.position.x + r.size.x),
                      static_cast<float>(r.position.y) },
                    { static_cast<float>(r.position.x + r.size.x),
                      static_cast<float>(r.position.y + r.size.y) },
                    { static_cast<float>(r.position.x),
                      static_cast<float>(r.position.y + r.size.y) } });
            }
            else if (selectedCollision->kind
                     == SceneTextureRegistry::TileCollision::Kind::None)
            {
                mCollisionPartsWorking.clear();
            }
        }
        if (mCollisionPartsWorking.empty() and (selectedCollision == nullptr
            or selectedCollision->kind
                   == SceneTextureRegistry::TileCollision::Kind::Full))
        {
            const float w = static_cast<float>(info->tileWidth);
            const float h = static_cast<float>(info->tileHeight);
            mCollisionPartsWorking.push_back({ { 0.f, 0.f }, { w, 0.f },
                                                { w, h }, { 0.f, h } });
        }
    }

    if (not mCollisionTileSelected)
    {
        // nothing selected: hover shows ONLY the tile (big preview,
        // no collision); the editing section stays hidden
        ImGui::Separator();
        if (hoverCol >= 0 and hoverRow >= 0)
        {
            const sf::IntRect hoverRect = registry.textureRect(
                mCollisionTilesetId, hoverCol, hoverRow);
            sf::Sprite hoverSprite(*texture, hoverRect);
            ImGui::Text("tile [%d,%d] - click to edit its collision",
                        hoverCol, hoverRow);
            ImGui::Image(hoverSprite,
                         { info->tileWidth * previewZoom,
                           info->tileHeight * previewZoom });
        }
        else
        {
            ImGui::TextDisabled(
                "click a tile to view and edit its collision; "
                "click it again to unselect");
        }
        ImGui::End();
        return;
    }

    ImGui::Separator();
    ImGui::Text("tile [%d,%d] of %s (%dx%d px) - selected",
                mCollisionCol, mCollisionRow, mCollisionTilesetId.c_str(),
                info->tileWidth, info->tileHeight);
    ImGui::TextDisabled(
        "parts stay convex (3-8 nodes; L-shapes: add them decomposed)");
    ImGui::TextDisabled(
        "coordinates are tile-local pixels, origin = top-left");

    // ---- magnified editable preview ---------------------------------------
    // the tile scaled up, green polygon parts on top; every vertex is a
    // grab handle (click + drag, snapped to whole tile-local pixels); all
    // changes save to the sidecar instantly
    const sf::IntRect editedTileRect = registry.textureRect(
        mCollisionTilesetId, mCollisionCol, mCollisionRow);
    sf::Sprite editedTileSprite(*texture, editedTileRect);
    const float zoom = previewZoom;
    const ImVec2 previewOrigin = ImGui::GetCursorScreenPos();
    ImGui::Image(editedTileSprite, { info->tileWidth * zoom,
                                    info->tileHeight * zoom });
    const bool previewHovered = ImGui::IsItemHovered()
        or (mTileDragPart >= 0 and ImGui::IsMouseDown(0));
    ImDrawList* previewDrawList = ImGui::GetWindowDrawList();
    auto tileOfScreen = [&](const ImVec2& p)
    {
        return sf::Vector2f{ (p.x - previewOrigin.x) / zoom,
                             (p.y - previewOrigin.y) / zoom };
    };

    const ImVec2 mousePos = ImGui::GetIO().MousePos;
    const float snapRadius = 16.f;

    auto savePartCollision = [&]()
    {
        SceneTextureRegistry::TileCollision c;
        c.kind = SceneTextureRegistry::TileCollision::Kind::Polygons;
        c.polygons = mCollisionPartsWorking;
        registry.setTileCollision(mCollisionTilesetId, mCollisionCol,
                                  mCollisionRow, c);
        registry.saveTilesetMetadata(mCollisionTilesetId);
    };
    auto saveNoCollision = [&]()
    {
        SceneTextureRegistry::TileCollision c;
        c.kind = SceneTextureRegistry::TileCollision::Kind::None;
        registry.setTileCollision(mCollisionTilesetId, mCollisionCol,
                                  mCollisionRow, c);
        registry.saveTilesetMetadata(mCollisionTilesetId);
        mCollisionPartsWorking.clear();
    };

    // convexity check each frame (shared with the scene collider tool):
    // concave geometry blocks the autosave (Box2D would otherwise silently
    // use the convex hull of it)
    const int concavePart = concavePartIndex(mCollisionPartsWorking);
    const bool allPartsConvex = concavePart < 0;

    // vertex drag (mTileDragPart >= 0); every snapped move saves instantly
    if (mTileDragPart >= 0 and ImGui::IsMouseDown(0)
        and not mCollisionPartsWorking.empty())
    {
        bool moved = false;
        moveNetNode(mCollisionPartsWorking, mTileDragPart, mTileDragVertex,
                    tileOfScreen(mousePos), { 0.f, 0.f },
                    { static_cast<float>(info->tileWidth),
                      static_cast<float>(info->tileHeight) },
                    moved);
        if (moved and allPartsConvex) { savePartCollision(); }
    }
    else
    {
        mTileDragPart = -1;
        mTileDragVertex = -1;
        if (previewHovered and ImGui::IsMouseClicked(0)
            and not mCollisionPartsWorking.empty())
        {
            pickNetNode(mCollisionPartsWorking, tileOfScreen(mousePos), zoom,
                        snapRadius, mTileDragPart, mTileDragVertex);
            if (mTileDragPart != -1)
            {
                mTileLastPart = mTileDragPart;
            }
        }
    }

    // handle dots; the node under the cursor gets a halo ring + grows,
    // the dragged one stays enlarged (shared net draw)
    int hoverHandlePart = -1;
    int hoverHandleVertex = -1;
    if (mTileDragPart == -1 and previewHovered
        and not mCollisionPartsWorking.empty())
    {
        pickNetNode(mCollisionPartsWorking, tileOfScreen(mousePos), zoom,
                    snapRadius, hoverHandlePart, hoverHandleVertex);
        if (hoverHandlePart != -1)
        {
            mTileLastPart = hoverHandlePart;
        }
    }
    drawNet(previewDrawList, previewOrigin, zoom, mCollisionPartsWorking,
            mTileDragPart, mTileDragVertex, hoverHandlePart,
            hoverHandleVertex);
    if (not mCollisionPartsWorking.empty())
    {
        ImGui::TextDisabled("%d part(s) - drag the nodes to shape them",
                            static_cast<int>(mCollisionPartsWorking.size()));
    }
    else
    {
        ImGui::TextDisabled("no collision - 'Polygon +' adds one");
    }
    if (not allPartsConvex)
    {
        ImGui::TextColored({ 1.f, 0.2f, 0.2f, 1.f },
                           "part %d is concave - parts must stay convex; "
                           "decompose it (e.g. an L's ground slab + wall "
                           "slab). Changes save once it is convex again.",
                           concavePart);
    }

    // ---- actions ---------------------------------------------------------
    if (ImGui::Button("No collision"))
    {
        saveNoCollision();
    }
    ImGui::SameLine();
    if (ImGui::Button("Full collision"))
    {
        const float w = static_cast<float>(info->tileWidth);
        const float h = static_cast<float>(info->tileHeight);
        mCollisionPartsWorking.clear();
        mCollisionPartsWorking.push_back({ { 0.f, 0.f }, { w, 0.f },
                                            { w, h }, { 0.f, h } });
        savePartCollision();
    }
    if (ImGui::Button("Polygon +"))
    {
        const float w = static_cast<float>(info->tileWidth);
        const float h = static_cast<float>(info->tileHeight);
        mCollisionPartsWorking.push_back({ { w / 4.f, h / 4.f },
                                            { 3.f * w / 4.f, h / 4.f },
                                            { 3.f * w / 4.f, 3.f * h / 4.f },
                                            { w / 4.f, 3.f * h / 4.f } });
        savePartCollision();
    }
    ImGui::SameLine();
    if (ImGui::Button("+ node"))
    {
        if (mCollisionPartsWorking.empty())
        {
            // nothing to extend yet: spawn a part and save it
            const float w = static_cast<float>(info->tileWidth);
            const float h = static_cast<float>(info->tileHeight);
            mCollisionPartsWorking.push_back({ { w / 4.f, h / 4.f },
                                                { 3.f * w / 4.f, h / 4.f },
                                                { 3.f * w / 4.f, 3.f * h / 4.f },
                                                { w / 4.f, 3.f * h / 4.f } });
        }
        else
        {
            // extend the part the user last touched (hovered/dragged
            // node); the new node goes onto the LONGEST edge (same
            // outline, one extra handle to grab). Box2D caps convex
            // polygons at 8 vertices
            const int partIndex = std::clamp(
                mTileLastPart, 0,
                static_cast<int>(mCollisionPartsWorking.size()) - 1);
            auto& part = mCollisionPartsWorking.at(partIndex);
            if (part.size() >= 8)
            {
                ImGui::TextColored({ 1.f, 0.2f, 0.2f, 1.f },
                                   "part %d is at the 8-node limit "
                                   "(Box2D polygons)", partIndex);
            }
            else
            {
                insertNodeOnLongestEdge(part);
                mTileLastPart = partIndex;
            }
        }
        if (allPartsConvex) { savePartCollision(); }
    }
    ImGui::SameLine();
    if (ImGui::Button("- last part"))
    {
        if (not mCollisionPartsWorking.empty())
        {
            mCollisionPartsWorking.pop_back();
            if (mCollisionPartsWorking.empty()) { saveNoCollision(); }
            else { savePartCollision(); }
        }
    }

    ImGui::Separator();
    ImGui::TextDisabled("changes are saved to the .json sidecar and apply "
                        "to newly painted tiles");

    // the same live previews as in the Perspective tiles window: the
    // raw kit + the assembled plate train with orange hover marking.
    // Shown whenever the tileset edited here is ANY perspective kit
    // (working kit, baked copy or saved snapshot) - a plain tileset
    // renders no previews. The tile currently hovered in the tile
    // grid above is marked in both previews (kit column + every
    // plate train cell built from it)
    ImGui::Separator();
    drawPerspectiveKitPreviews(mCollisionTilesetId, hoverCol, hoverRow);

    ImGui::End();
}

void
Editor::drawColliderOverlay()
{
    if (not colliderToolActive() or mWorld == nullptr) { return; }
    const auto& objects = mWorld->getSceneObjects().at(mSelectedLevel);
    const float scale = dockZoom();
    auto* drawList = ImGui::GetForegroundDrawList();

    // red: self-drawn invisible colliders (textureless scene objects)
    // cyan: tile/object colliders (authored polygon parts or the
    // default box from the object size)
    const ImU32 fillInvisible = IM_COL32(255, 70, 70, 36);
    const ImU32 outlineInvisible = IM_COL32(255, 70, 70, 170);
    const ImU32 fillTile = IM_COL32(70, 210, 255, 30);
    const ImU32 outlineTile = IM_COL32(70, 210, 255, 150);

    for (int i = 0; i < static_cast<int>(objects.size()); ++i)
    {
        const auto& object = objects.at(static_cast<std::size_t>(i));
        // decorative objects (Remove colliders / kind None tiles) have
        // no collider at all - nothing to show for them
        if (not object.mHasPhysics) { continue; }
        const bool invisible = object.mTextureId.empty();
        const ImU32 fill = invisible ? fillInvisible : fillTile;
        const ImU32 outline = invisible ? outlineInvisible : outlineTile;

        const float cx = Converter::metersToPixels(object.mPosition.x);
        const float cy = Converter::metersToPixels(object.mPosition.y);
        // the hull vertices are body-local: the body transform carries
        // the rotation, so the overlay must rotate them too
        const float cosR = std::cos(object.mRotation);
        const float sinR = std::sin(object.mRotation);
        const auto toScreen = [&](float localPx, float localPy) -> ImVec2
        {
            return ImVec2{ (cx + cosR * localPx - sinR * localPy) * scale,
                           (cy + sinR * localPx + cosR * localPy) * scale };
        };

        if (object.mCollisionParts.empty())
        {
            // default box collider from mSize (full-cell tiles and
            // plain objects)
            const float hw = Converter::metersToPixels(object.mSize.x) / 2.f;
            const float hh = Converter::metersToPixels(object.mSize.y) / 2.f;
            const ImVec2 points[4] = { toScreen(-hw, -hh),
                                       toScreen(hw, -hh),
                                       toScreen(hw, hh),
                                       toScreen(-hw, hh) };
            drawList->AddConvexPolyFilled(points, 4, fill);
            drawList->AddPolyline(points, 4, outline, ImDrawFlags_Closed,
                                  1.5f);
        }
        else
        {
            // authored polygon parts (tile sidecar hulls, scene
            // colliders): same vertex cap + hull rule as Physics
            for (const auto& part : object.mCollisionParts)
            {
                if (part.size() < 3) { continue; }
                const std::size_t count
                    = std::min(part.size(), std::size_t{ 8 });
                ImVec2 points[8];
                for (std::size_t k = 0; k < count; ++k)
                {
                    points[k] = toScreen(
                        Converter::metersToPixels(part.at(k).x),
                        Converter::metersToPixels(part.at(k).y));
                }
                drawList->AddConvexPolyFilled(points,
                    static_cast<int>(count), fill);
                drawList->AddPolyline(points, static_cast<int>(count),
                                      outline, ImDrawFlags_Closed, 1.5f);
            }
        }
    }
}

void
Editor::drawSceneColliderTool()
{
    if (not colliderToolActive() or mWorld == nullptr) { return; }

    // show EVERY collider of the level while the tool is active (all
    // self-drawn invisible ones + all tile colliders) before the
    // edited net, so the working net with its nodes stays on top
    drawColliderOverlay();

    // the net is drawn over the scene with the ImGui foreground draw list:
    // its local space is world px and the editor letterbox scales the view
    // by the same factor dockZoom() bases the panel positions on
    const float scale = dockZoom();
    if (mColliderObjectIndex >= 0 and not mColliderPartsWorking.empty())
    {
        // hovered node (halo ring) for visual feedback; the drag itself
        // runs through the game-view mouse events
        int hoverPart = -1;
        int hoverVertex = -1;
        if (mColliderDragPart == -1 and not ImGui::GetIO().WantCaptureMouse)
        {
            const ImVec2 mouse = ImGui::GetIO().MousePos;
            pickNetNode(mColliderPartsWorking,
                        { mouse.x / scale, mouse.y / scale }, scale, 16.f,
                        hoverPart, hoverVertex);
            if (hoverPart != -1) { mColliderLastPart = hoverPart; }
        }
        drawNet(ImGui::GetForegroundDrawList(), ImVec2{ 0.f, 0.f }, scale,
                mColliderPartsWorking, mColliderDragPart, mColliderDragVertex,
                hoverPart, hoverVertex);
    }

    // small HUD with the net actions (same net semantics as the tile
    // collision editor); docked below the scene on first use only
    ImGui::SetNextWindowPos(
        ImVec2(kToolsPanelWidth + 12.f, kCanvasHeight * dockZoom() + 12.f),
        ImGuiCond_FirstUseEver);
    if (not ImGui::Begin("Collider tool", nullptr,
                         ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::End();
        return;
    }
    ImGui::TextColored({ 1.f, 0.27f, 0.27f, 1.f }, "red");
    ImGui::SameLine();
    ImGui::TextUnformatted("= invisible colliders, ");
    ImGui::SameLine();
    ImGui::TextColored({ 0.27f, 0.82f, 1.f, 1.f }, "cyan");
    ImGui::SameLine();
    ImGui::TextUnformatted("= tile colliders");
    if (mColliderObjectIndex < 0)
    {
        ImGui::TextUnformatted("drag with the LMB over the scene to create "
                               "an invisible collider; RMB deselects");
    }
    else
    {
        const int concavePart = concavePartIndex(mColliderPartsWorking);
        ImGui::Text("editing collider %d - %d part(s)",
                    mColliderObjectIndex,
                    static_cast<int>(mColliderPartsWorking.size()));
        ImGui::TextDisabled("drag the nodes; click a node to grab it");
        if (concavePart >= 0)
        {
            ImGui::TextColored({ 1.f, 0.2f, 0.2f, 1.f },
                               "part %d is concave - parts must stay convex; "
                               "decompose it (e.g. an L's ground slab + wall "
                               "slab)", concavePart);
        }
        if (ImGui::Button("+ node"))
        {
            if (not mColliderPartsWorking.empty())
            {
                const int partIndex = std::clamp(
                    mColliderLastPart, 0,
                    static_cast<int>(mColliderPartsWorking.size()) - 1);
                auto& part = mColliderPartsWorking.at(partIndex);
                if (part.size() >= 8)
                {
                    ImGui::TextColored({ 1.f, 0.2f, 0.2f, 1.f },
                                       "part %d is at the 8-node limit "
                                       "(Box2D polygons)", partIndex);
                }
                else
                {
                    insertNodeOnLongestEdge(part);
                    mColliderLastPart = partIndex;
                    saveColliderToolParts();
                }
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("- last part"))
        {
            if (not mColliderPartsWorking.empty())
            {
                mColliderPartsWorking.pop_back();
                saveColliderToolParts();
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Delete collider"))
        {
            auto& objects = mWorld->getSceneObjects().at(mSelectedLevel);
            if (mColliderObjectIndex >= 0
                and mColliderObjectIndex < static_cast<int>(objects.size()))
            {
                UndoEntry entry{ mSelectedLevel, mColliderObjectIndex,
                                 UndoEntry::Kind::Delete,
                                 objects.at(mColliderObjectIndex), {} };
                mWorld->removeSceneObject(
                    objects.at(mColliderObjectIndex).mPhysicsBodyId);
                adjustUndoIndicesForRemoval(mSelectedLevel,
                                            mColliderObjectIndex);
                pushUndoEntry(entry);
                fmt::print("LevelEditor: collider removed.\n");
            }
            exitColliderEdit();
        }
        ImGui::TextDisabled("an emptied net removes the collider (a box "
                            "would otherwise come back from the size)");
    }
    ImGui::End();
}

void
Editor::handleColliderToolMouse(const sf::Event& event,
                                const sf::Vector2f& mouseWorldPosPx)
{
    if (mWorld == nullptr) { return; }
    if (const auto* pressed = event.getIf<sf::Event::MouseButtonPressed>())
    {
        if (pressed->button == sf::Mouse::Button::Left)
        {
            // node of the selected collider under the cursor: grab it
            if (mColliderObjectIndex >= 0
                and not mColliderPartsWorking.empty())
            {
                pickNetNode(mColliderPartsWorking, mouseWorldPosPx,
                            dockZoom(), 16.f, mColliderDragPart,
                            mColliderDragVertex);
                if (mColliderDragPart != -1)
                {
                    mColliderLastPart = mColliderDragPart;
                    return;
                }
            }
            // an existing invisible collider under the cursor: edit it
            if (selectColliderAt(mouseWorldPosPx)) { return; }
            // empty space (also over drawn tiles): drag-open a new one
            exitColliderEdit();
            mColliderCreating = true;
            mColliderCreateStartPx = mouseWorldPosPx;
            mWorld->setResizePreview(mouseWorldPosPx, { 1.f, 1.f }, true,
                                     0.f);
            return;
        }
        if (pressed->button == sf::Mouse::Button::Right)
        {
            // right click drops the selection (and an accidental creation)
            mColliderCreating = false;
            mWorld->setResizePreview({}, {}, false);
            exitColliderEdit();
            return;
        }
        return;
    }
    if (const auto* released
            = event.getIf<sf::Event::MouseButtonReleased>())
    {
        if (released->button != sf::Mouse::Button::Left) { return; }
        if (mColliderDragPart >= 0)
        {
            // node drag done: persist the net once (recreating the physics
            // body per mouse move would drop contacts mid-edit)
            mColliderDragPart = -1;
            mColliderDragVertex = -1;
            saveColliderToolParts();
            return;
        }
        if (mColliderCreating)
        {
            mColliderCreating = false;
            mWorld->setResizePreview({}, {}, false);
            createColliderBetween(mColliderCreateStartPx, mouseWorldPosPx);
            return;
        }
        return;
    }
    if (event.is<sf::Event::MouseMoved>())
    {
        if (mColliderDragPart >= 0)
        {
            // free drag inside the level canvas (whole-px snapping)
            bool moved = false;
            moveNetNode(mColliderPartsWorking, mColliderDragPart,
                        mColliderDragVertex, mouseWorldPosPx,
                        { 0.f, 0.f }, { kCanvasWidth, kCanvasHeight },
                        moved);
            return;
        }
        if (mColliderCreating)
        {
            const sf::Vector2f size = mouseWorldPosPx
                - mColliderCreateStartPx;
            mWorld->setResizePreview(
                mColliderCreateStartPx + size / 2.f,
                { std::abs(size.x), std::abs(size.y) }, true, 0.f);
        }
        return;
    }
}

void
Editor::loadColliderEdit(int index)
{
    if (mWorld == nullptr) { exitColliderEdit(); return; }
    auto& objects = mWorld->getSceneObjects().at(mSelectedLevel);
    if (index < 0 or index >= static_cast<int>(objects.size()))
    {
        exitColliderEdit();
        return;
    }
    const auto& object = objects.at(static_cast<std::size_t>(index));
    const sf::Vector2f centerPx{ Converter::metersToPixels(object.mPosition.x),
                                  Converter::metersToPixels(object.mPosition.y) };
    const sf::Vector2f sizePx{ Converter::metersToPixels(object.mSize.x),
                                Converter::metersToPixels(object.mSize.y) };
    mColliderObjectIndex = index;
    mColliderPartsWorking.clear();
    if (object.mCollisionParts.empty())
    {
        // box collider without authored parts: seed the net with its rect
        const sf::Vector2f half = sizePx / 2.f;
        mColliderPartsWorking.push_back({
            centerPx - half,
            centerPx + sf::Vector2f{ half.x, -half.y },
            centerPx + half,
            centerPx + sf::Vector2f{ -half.x, half.y } });
    }
    else
    {
        // body-local meters -> absolute world px
        for (const auto& part : object.mCollisionParts)
        {
            std::vector<sf::Vector2f> vertices;
            for (const auto& vertex : part)
            {
                vertices.push_back({
                    centerPx.x + Converter::metersToPixels(vertex.x),
                    centerPx.y + Converter::metersToPixels(vertex.y) });
            }
            mColliderPartsWorking.push_back(std::move(vertices));
        }
    }
    mColliderDragPart = -1;
    mColliderDragVertex = -1;
    mColliderLastPart = std::clamp(
        mColliderLastPart, 0,
        std::max(0, static_cast<int>(mColliderPartsWorking.size()) - 1));
}

void
Editor::exitColliderEdit()
{
    mColliderObjectIndex = -1;
    mColliderPartsWorking.clear();
    mColliderDragPart = -1;
    mColliderDragVertex = -1;
}

bool
Editor::selectColliderAt(const sf::Vector2f& posPx)
{
    if (mWorld == nullptr) { return false; }
    auto& objects = mWorld->getSceneObjects().at(mSelectedLevel);
    for (int i = static_cast<int>(objects.size()) - 1; i >= 0; --i)
    {
        const auto& object = objects.at(static_cast<std::size_t>(i));
        // the tool only grabs its OWN invisible colliders; textured objects
        // (tiles, platforms, ...) stay with the standard tools
        if (not object.mTextureId.empty()) { continue; }
        const sf::Vector2f centerPx{
            Converter::metersToPixels(object.mPosition.x),
            Converter::metersToPixels(object.mPosition.y) };
        const sf::Vector2f halfPx{
            Converter::metersToPixels(object.mSize.x) / 2.f,
            Converter::metersToPixels(object.mSize.y) / 2.f };
        if (posPx.x >= centerPx.x - halfPx.x
            and posPx.x <= centerPx.x + halfPx.x
            and posPx.y >= centerPx.y - halfPx.y
            and posPx.y <= centerPx.y + halfPx.y)
        {
            loadColliderEdit(i);
            return true;
        }
    }
    return false;
}

void
Editor::saveColliderToolParts()
{
    if (mWorld == nullptr) { return; }
    auto& objects = mWorld->getSceneObjects().at(mSelectedLevel);
    if (mColliderObjectIndex < 0
        or mColliderObjectIndex >= static_cast<int>(objects.size()))
    {
        exitColliderEdit();
        return;
    }
    auto& object = objects.at(static_cast<std::size_t>(mColliderObjectIndex));
    const UndoEntry undoEntry{ mSelectedLevel, mColliderObjectIndex,
                               UndoEntry::Kind::Edit, object, object };
    if (not mColliderPartsWorking.empty())
    {
        // the body re-centers on the net's bounding box so position/size
        // keep meaning "the collider's extents"
        sf::Vector2f minPx{ kCanvasWidth, kCanvasHeight };
        sf::Vector2f maxPx{ 0.f, 0.f };
        for (const auto& part : mColliderPartsWorking)
        {
            for (const auto& vertex : part)
            {
                minPx = sf::Vector2f{ std::min(minPx.x, vertex.x),
                                      std::min(minPx.y, vertex.y) };
                maxPx = sf::Vector2f{ std::max(maxPx.x, vertex.x),
                                      std::max(maxPx.y, vertex.y) };
            }
        }
        const sf::Vector2f centerPx = (minPx + maxPx) / 2.f;
        const sf::Vector2f sizePx = maxPx - minPx;
        object.mPosition = { Converter::pixelsToMeters(centerPx.x),
                             Converter::pixelsToMeters(centerPx.y) };
        object.mSize = { Converter::pixelsToMeters(sizePx.x),
                         Converter::pixelsToMeters(sizePx.y) };
        object.mCollisionParts.clear();
        for (const auto& part : mColliderPartsWorking)
        {
            std::vector<b2Vec2> vertices;
            for (const auto& vertex : part)
            {
                vertices.push_back({
                    Converter::pixelsToMeters(vertex.x - centerPx.x),
                    Converter::pixelsToMeters(vertex.y - centerPx.y) });
            }
            object.mCollisionParts.push_back(std::move(vertices));
        }
        object.mHasPhysics = true;
    }
    else
    {
        // an emptied net = no collider at all (an empty mCollisionParts
        // would otherwise fall back to the size box)
        object.mCollisionParts.clear();
        object.mHasPhysics = false;
    }
    mWorld->updateSceneObject(object.mPhysicsBodyId);
    UndoEntry entry = undoEntry;
    entry.after = object;
    if (objectStatesDiffer(entry.before, entry.after))
    {
        pushUndoEntry(entry);
    }
    // keep the working net in sync with the re-centered body
    loadColliderEdit(mColliderObjectIndex);
}

void
Editor::createColliderBetween(const sf::Vector2f& aPx,
                              const sf::Vector2f& bPx)
{
    if (mWorld == nullptr) { return; }
    const sf::Vector2f minPx{ std::min(aPx.x, bPx.x), std::min(aPx.y, bPx.y) };
    const sf::Vector2f maxPx{ std::max(aPx.x, bPx.x), std::max(aPx.y, bPx.y) };
    if (maxPx.x - minPx.x < 8.f or maxPx.y - minPx.y < 8.f) { return; }
    auto& objects = mWorld->getSceneObjects().at(mSelectedLevel);
    // unique name: colliders are plain invisible scene objects
    int n = 1;
    std::string name;
    do
    {
        name = fmt::format("collider_{}", n++);
    }
    while (std::any_of(objects.begin(), objects.end(),
                       [&](const SceneObjectPhysicsParameters& object)
                       { return object.mName == name; }));
    const sf::Vector2f sizePx = maxPx - minPx;
    const sf::Vector2f halfPx = sizePx / 2.f;
    const sf::Vector2f centerPx = minPx + halfPx;
    SceneObjectPhysicsParameters object{
        { centerPx.x, centerPx.y }, { sizePx.x, sizePx.y }, name,
        b2_staticBody,
        "", // no texture: the collider is invisible (renders nothing)
        EntityType::None,
        1, // Ground1: the collider never renders, the layer is bookkeeping
        0.f,
        true,
        -1, -1, {} };
    object.mCollisionParts.push_back({
        { Converter::pixelsToMeters(-halfPx.x),
          Converter::pixelsToMeters(-halfPx.y) },
        { Converter::pixelsToMeters(halfPx.x),
          Converter::pixelsToMeters(-halfPx.y) },
        { Converter::pixelsToMeters(halfPx.x),
          Converter::pixelsToMeters(halfPx.y) },
        { Converter::pixelsToMeters(-halfPx.x),
          Converter::pixelsToMeters(halfPx.y) } });
    auto& added = mWorld->addSceneObject(mSelectedLevel, std::move(object));
    const int index = static_cast<int>(objects.size()) - 1;
    pushUndoEntry({ mSelectedLevel, index, UndoEntry::Kind::Add, {}, added });
    loadColliderEdit(index);
    fmt::print("LevelEditor: created invisible collider '{}' ({}x{} px).\n",
               added.mName, static_cast<int>(sizePx.x),
               static_cast<int>(sizePx.y));
}

void
Editor::createEditorWidgets(bool *p_open)
{

    if (*p_open == false)
    {
    // one-shot cleanup on the open->closed transition; createEditorWidgets
    // also runs every frame while the editor stays closed, and running
    // the cleanup per frame would reset state that the game itself
    // controls in play mode (e.g. the P-toggled physics-debug overlay)
    if (not mEditorWasOpen)
    {
        return;
    }
    mEditorWasOpen = false;
        // the editor is closed: never leave a dangling selection/tool/hover
        // behind; the level must return to its original playing state
        mActiveTool = Tool::None;
        exitSelectionMode();
        mMainCharRowSelected = false;
        if (mWorld != nullptr)
        {
            mWorld->setCharacterSelection({}, {}, false);
        }
        if (mShowGrid && mWorld != nullptr)
        {
            mShowGrid = false;
            mWorld->setGridOverlay(false, {32.f, 32.f}, sf::Color::Red);
        }
        if (mWorld != nullptr)
        {
            // leftover b2 debug overlays (solid shapes over the whole
            // screen, raycasts) made the game look broken after F3-off;
            // leaving the editor always restores the plain game visuals
            mWorld->setPhysicsDebugActive(false);
        }
        mParallaxSyncNeeded = true;
        if (mCameraPreviewOffsetPx != sf::Vector2f{} && mWorld != nullptr)
        {
            // restore the fixed-canvas camera when the editor closes
            mCameraPreviewOffsetPx = {};
            mWorld->setWorldViewCenterPx({ 320.f, 180.f });
        }
        mRenameActive = false;
        mShowEditorSettings = false;
        mShowToolContextMenu = false;
        mTestPlaying = false;
        mShowReferenceImage = false;
        return;
    }

    drawToolSidebar();
    drawSceneColliderTool();
    drawRulerOverlay();
    drawGroupSelectionOverlay();
    if (mParallaxSyncNeeded && mWorld != nullptr)
    {
        for (std::size_t i = 0; i < 3; ++i)
        {
            mParallax[i] = mWorld->getLayerParallax(i);
        }
        mParallaxSyncNeeded = false;
    }
    // grid/parallax debug controls get their own persistable window
    // (previously they were stray widgets collected by ImGui's implicit
    // Debug window, which ignores the editor layout and its position
    // reset on every restart); docked only on the very first use, the
    // user arrangement wins afterwards (via assets/imguiLayout.ini)
    ImGui::SetNextWindowPos(
        ImVec2(kCanvasWidth * dockZoom() + 12.f, 480.f),
        ImGuiCond_FirstUseEver);
    ImGui::Begin("Level Editor Debug");
    drawGridControls();
    drawParallaxControls();
    ImGui::End();
    drawReferenceImageWindow();

    // closed -> open transition: the level file owns the group list, so
    // it must be loaded for the initial level too (switchLevel only
    // covers explicit level switches); load once per opening
    if (not mEditorWasOpen && mWorld != nullptr)
    {
        const auto allGroups = RyuLevel::loadObjectGroups();
        mObjectGroups = allGroups.count(mSelectedLevel) > 0
            ? allGroups.at(mSelectedLevel) : RyuLevel::ObjectGroups{};
    }

    // docked only on the very first use; afterwards the user arrangement
    // wins (imgui.ini persists it, see saveEditorSettings)
    mEditorWasOpen = true;
    ImGui::SetNextWindowPos(
        ImVec2(kCanvasWidth * dockZoom() + 12.f, 0.f),
        ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Ryu Level Editor", p_open))
    {
        if (mWorld == nullptr)
        {
            ImGui::Text("No world attached to the editor.");
            ImGui::End();
            return;
        }

        // Level switching: every level slot, labeled with its custom name
        // when the level file carries one; missing (empty) slots exist only
        // for levels created with the '+ create level' button
        std::vector<std::string> levelLabels;
        for (auto level : ELevel::_values())
        {
            std::string label = level._to_string();
            if (const auto name = mWorld->getLevelNames().find(level);
                name != mWorld->getLevelNames().end()
                and not name->second.empty())
            {
                label = fmt::format("{} ({})", name->second,
                                    level._to_string());
            }
            levelLabels.push_back(std::move(label));
        }
        std::vector<const char*> levelItems;
        levelItems.reserve(levelLabels.size());
        for (const auto& label : levelLabels)
        {
            levelItems.push_back(label.c_str());
        }
        int levelItem = mSelectedLevel._to_integral();
        if (ImGui::Combo("Level", &levelItem, levelItems.data(),
                         static_cast<int>(levelItems.size())))
        {
            if (ELevel::_is_valid(levelItem))
            {
                const auto chosen = ELevel::_from_integral(levelItem);
                // only levels with data can be opened: empty slots are
                // filled through the create-level window
                if (chosen != mSelectedLevel
                    and mWorld->getSceneObjects().contains(chosen))
                {
                    switchLevel(chosen);
                }
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("+ create level")) { mShowCreateLevel = true; }

        // Object list
        auto& objects = mWorld->getSceneObjects().at(mSelectedLevel);
        // hovered/selected rows fill in a translucent orange
        ImGui::PushStyleColor(ImGuiCol_Header,
                              ImVec4(1.f, 0.55f, 0.f, 0.45f));
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered,
                              ImVec4(1.f, 0.55f, 0.f, 0.7f));
        ImGui::PushStyleColor(ImGuiCol_HeaderActive,
                              ImVec4(1.f, 0.55f, 0.f, 0.85f));
        // height resizable by dragging the bottom border (size persists in
// imgui.ini, 200 px is the first-use default)
if (ImGui::BeginChild("Objects", ImVec2(0, 200),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeY))
        {
            // MAIN CHARACTER pseudo-entry: selecting it moves the character
            // via the usual positioning/drag mechanisms
            if (ImGui::Selectable("MainCharacter [dynamic]",
                                  mMainCharRowSelected))
            {
                // click again on the selected pseudo-row unselects it
                if (mMainCharRowSelected && not ImGui::GetIO().KeyShift)
                {
                    mMainCharRowSelected = false;
                    mLastSelectedIndex = -1;
                    mWorld->setCharacterSelection({}, {}, false);
                }
                else
                {
                    mMainCharRowSelected = true;
                    clearGroupSelection();
                    mSelectedIndex = -1;
                    mLastSelectedIndex = -1;
                    mSelectedBodyId = b2_nullBodyId;
                    mWorld->setSelectedHighlight(b2_nullBodyId);
                    syncCharEditBuffers();
                    // during the play-in-editor test the selection rect
                    // must not cover the running character
                    if (not mTestPlaying)
                    {
                        showMainCharSelection(mWorld);
                    }
                }
                if (not ImGui::GetIO().KeyShift)
                {
                    mMultiSelectedIndices.clear();
                    syncMultiSelectionHighlight();
                }
            }
            // one row's widgets are shared by the ungrouped section and
            // the group dropdowns (same selection, rename and hover logic)
            const auto drawObjectRow = [this, &objects](int i)
            {
                const auto& object = objects.at(i);
                const std::string label = fmt::format(
                    "{}. {} [{}]", i, object.mName,
                    object.mType == b2_dynamicBody ? "dynamic" : "static");
                const bool inMultiSelection = std::find(
                    mMultiSelectedIndices.begin(),
                    mMultiSelectedIndices.end(), i)
                    != mMultiSelectedIndices.end();

                // scene selection (click/arrows): scroll this row into view
                if (mScrollListToSelection && mSelectedIndex == i)
                {
                    ImGui::SetScrollHereY(0.4f);
                    mScrollListToSelection = false;
                }

                if (ImGui::Selectable(label.c_str(),
                                       mSelectedIndex == i
                                           or inMultiSelection))
                {
                    if (ImGui::GetIO().KeyShift)
                    {
                        // shift-click selects the whole RANGE between the
                        // anchor row (the last plain click) and the clicked
                        // row; repeated shift-clicks move the range end
                        // while the anchor stays put (DEL removes every
                        // selected row)
                        if (mMultiSelectAnchorIndex < 0)
                        {
                            mMultiSelectAnchorIndex = i;
                        }
                        const int from = std::min(mMultiSelectAnchorIndex,
                                                  i);
                        const int to = std::max(mMultiSelectAnchorIndex, i);
                        mMultiSelectedIndices.clear();
                        for (int r = from; r <= to; ++r)
                        {
                            mMultiSelectedIndices.push_back(r);
                        }
                        syncMultiSelectionHighlight();
                    }
                    else if (ImGui::GetIO().KeyCtrl)
                    {
                        // ctrl-click toggles the single row in the
                        // multi-selection
                        if (inMultiSelection)
                        {
                            mMultiSelectedIndices.erase(
                                std::remove(mMultiSelectedIndices.begin(),
                                            mMultiSelectedIndices.end(), i),
                                mMultiSelectedIndices.end());
                        }
                        else
                        {
                            mMultiSelectedIndices.push_back(i);
                            std::sort(mMultiSelectedIndices.begin(),
                                      mMultiSelectedIndices.end());
                        }
                        syncMultiSelectionHighlight();
                    }
                    else if (mSelectedIndex == i and not inMultiSelection)
                    {
                        // plain click on the selected row: unselect it (and
                        // the multi-selection, like clicking empty space)
                        mSelectedIndex = -1;
                        mMainCharRowSelected = false;
                        mLastSelectedIndex = -1;
                        mSelectedBodyId = b2_nullBodyId;
                        mMultiSelectedIndices.clear();
                        mMultiSelectAnchorIndex = -1;
                        mWorld->setSelectedHighlight(b2_nullBodyId);
                        syncMultiSelectionHighlight();
                    }
                    else
                    {
                        // plain click on another row: single selection
                        // (and the new anchor for later shift-click ranges);
                        // a selected group loses its selection to the row
                        clearGroupSelection();
                        mMultiSelectedIndices.clear();
                        mMultiSelectAnchorIndex = i;
                        syncMultiSelectionHighlight();
                        mSelectedIndex = i;
                        mMainCharRowSelected = false;
                        mLastSelectedIndex = -1;
                        mWorld->setCharacterSelection({}, {}, false);
                        syncEditBuffersFromSelection();

                        // in a transform mode a list click selects the object
                        // in the level (persistent outline + markers); without
                        // such a tool the list click only fills the edit buffers
                        if (transformToolActive())
                        {
                            mSelectedBodyId = object.mPhysicsBodyId;
                            mPivotOffsetPx = {};
                            mWorld->setSelectedHighlight(mSelectedBodyId);
                            mWorld->setSelectionStyle(
                                mActiveTool == Tool::Rotate
                                    ? Renderer::SelectionStyle::RotateMarkers
                                    : Renderer::SelectionStyle::ResizeHandles);
                            updatePivotMarker();
                        }
                    }
                }

                // rows are drag sources: drop them onto a group header to
                // move them (dragging a multi-selected row moves the whole
                // selection)
                if (ImGui::BeginDragDropSource())
                {
                    ImGui::SetDragDropPayload("OBJECT_ROW", &i, sizeof(int));
                    ImGui::TextUnformatted(object.mName.c_str());
                    ImGui::EndDragDropSource();
                }

                // right-click menu: alternative to dragging - move the
                // row (or the whole multi-selection it belongs to) into a
                // group directly
                if (ImGui::IsItemHovered()
                    and ImGui::IsMouseClicked(ImGuiMouseButton_Right))
                {
                    ImGui::OpenPopup("row group menu");
                }
                ImGui::PushID(i);
                if (ImGui::BeginPopup("row group menu"))
                {
                    if (not mObjectGroups.empty()
                        and ImGui::BeginMenu("Move to group"))
                    {
                        for (const auto& [gid, gname] : mObjectGroups)
                        {
                            if (ImGui::Selectable(gname.c_str()))
                            {
                                moveRowsToGroup(i, gid);
                                ImGui::CloseCurrentPopup();
                            }
                        }
                        if (ImGui::Selectable("(no group)"))
                        {
                            moveRowsToGroup(i, "");
                            ImGui::CloseCurrentPopup();
                        }
                        ImGui::EndMenu();
                    }
                    ImGui::EndPopup();
                }
                ImGui::PopID();

                // double-click on a row renames the object (Enter/Apply
                // in the rename window commits the new name)
                if (ImGui::IsItemHovered()
                    && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                {
                    beginRename(i);
                }

                // IsItemHovered() refers to the LAST submitted item, so it
                // must be queried AFTER Selectable (otherwise the hover
                // highlight lands on the previous row)
                // in selection mode the hovered object also gets outline +
                // edge markers, otherwise only the orange fill.
                // DURING THE PLAY-IN-EDITOR TEST nothing is painted into the
                // scene: the test must look like the real game, editor
                // overlays (the scene would appear destroyed with solid
                // fills over the level) stay off until it ends
                if (ImGui::IsItemHovered() and not mTestPlaying)
                {
                    mHoveredBodyId = object.mPhysicsBodyId;
                    mWorld->setHoverHighlight(mHoveredBodyId,
                                              transformToolActive());
                }
            };

            // ---- editor-only groups: collapsible dropdowns that organize
            // the list; drag a row (or a whole multi-selection) onto a
            // header to move it into the group ----
            const auto knownGroup = [this](const std::string& id)
            {
                if (id.empty()) { return true; }
                for (const auto& [gid, name] : mObjectGroups)
                {
                    if (gid == id) { return true; }
                }
                return false;
            };
            const auto drawGroupSection =
                [&](const std::string& groupId, const std::string& title,
                    bool showActions)
            {
                const auto isMember = [&](const std::string& id)
                {
                    // the (no group) section holds ungrouped objects and
                    // ones whose group no longer exists (hand-edited JSON)
                    return groupId.empty()
                        ? (id.empty() or not knownGroup(id))
                        : id == groupId;
                };
                std::size_t memberCount = 0;
                for (const auto& object : objects)
                {
                    if (isMember(object.mGroupId)) { ++memberCount; }
                }
                // only REAL groups are selectable: the "(no group)"
                // section is not a group, an empty id never matches
                const bool groupSelected = not groupId.empty()
                    and isGroupSelected(groupId);
                const std::string label = fmt::format(
                    "{} ({})###group_{}", title, memberCount,
                    groupId.empty() ? "none" : groupId);
                // group headers are plain rows, not the pushed orange
                // selection style (that one is for the object rows only)
                ImGui::PushStyleColor(ImGuiCol_Header,
                                      ImVec4(0.16f, 0.16f, 0.16f, 1.f));
                ImGui::PushStyleColor(ImGuiCol_HeaderHovered,
                                      ImVec4(0.26f, 0.26f, 0.26f, 1.f));
                ImGui::PushStyleColor(ImGuiCol_HeaderActive,
                                      ImVec4(0.30f, 0.30f, 0.30f, 1.f));
                // OpenOnArrow: only the arrow toggles the collapse, the
                // rest of the header row is free for select/rename/drag
                const bool open = ImGui::CollapsingHeader(
                    label.c_str(),
                    ImGuiTreeNodeFlags_DefaultOpen
                        | ImGuiTreeNodeFlags_OpenOnArrow);
                ImGui::PopStyleColor(3);
                // ALL header queries FIRST: the following widgets (SameLine
                // text) would replace ImGui's "last item", so click, drag
                // and rename targets must be captured right after the
                // header itself
                const bool headerClicked = ImGui::IsItemHovered()
                    and ImGui::IsMouseClicked(ImGuiMouseButton_Left);
                if (showActions and headerClicked)
                {
                    // clicking a header selects the group (every member
                    // gets the outline) - a second click deselects it;
                    // CTRL-click adds/removes the group to/from the
                    // multi-group selection (transform/delete several
                    // groups at once); the collapse toggle happens through
                    // the arrow on the left
                    if (ImGui::GetIO().KeyCtrl)
                    {
                        toggleGroupSelection(groupId);
                    }
                    else
                    {
                        selectGroup(groupSelected ? "" : groupId);
                    }
                }
                if (ImGui::BeginDragDropTarget())
                {
                    if (const ImGuiPayload* payload =
                        ImGui::AcceptDragDropPayload("OBJECT_ROW"))
                    {
                        moveRowsToGroup(
                            *static_cast<const int*>(payload->Data),
                            groupId);
                    }
                    ImGui::EndDragDropTarget();
                }
                if (showActions and ImGui::IsItemHovered()
                    and ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                {
                    beginGroupRename(groupId);
                }
                // right-click stores WHICH group the popup acts on; the
                // popup itself is rendered once below the sections (one
                // instance for all headers, so the menu never doubles up)
                if (showActions and ImGui::IsItemHovered()
                    and ImGui::IsMouseClicked(ImGuiMouseButton_Right))
                {
                    mGroupActionId = groupId;
                    ImGui::OpenPopup("group actions");
                }
                // the selected group shows the hint (marked in orange)
                // next to the header
                if (groupSelected)
                {
                    ImGui::SameLine();
                    ImGui::TextColored({ 1.f, 0.6f, 0.f, 1.f },
                                      "(selected - transform it in the scene)");
                }
                if (open)
                {
                    for (int i = 0; i < static_cast<int>(objects.size()); ++i)
                    {
                        if (isMember(objects.at(i).mGroupId))
                        {
                            drawObjectRow(i);
                        }
                    }
                }
            };

            // "+ group" adds an empty group; rename it with a double-click
            // or the header's right-click menu
            if (ImGui::Button("+ group")) { createObjectGroup("group"); }
            ImGui::SameLine();
            ImGui::TextDisabled("drag rows onto a group header to move them");
            // bakes the selection (group(s), rows or the selected
            // object) into ONE collision-free object with ONE new
            // texture: a small dialog asks for its name first (object
            // name + png/json file name), the bake runs on OK/Enter
            if (ImGui::Button("Bake to object"))
            {
                if (selectionActionIndices().empty())
                {
                    fmt::print("LevelEditor: bake needs a selection (a "
                               "group, rows or an object).\n");
                }
                else
                {
                    std::snprintf(mBakeNameBuffer, sizeof(mBakeNameBuffer),
                                  "%s", defaultBakeName().c_str());
                    mShowBakeNameWindow = true;
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("Load object..."))
            {
                if (not mObjectFileBrowser)
                {
                    mObjectFileBrowser = std::make_unique<ImGui::FileBrowser>();
                    mObjectFileBrowser->SetTypeFilters({ ".json" });
                }
                mObjectFileBrowser->Open();
            }
            if (mObjectFileBrowser)
            {
                mObjectFileBrowser->Display();
                if (mObjectFileBrowser->HasSelected())
                {
                    loadBakedObject(
                        mObjectFileBrowser->GetSelected().string());
                    mObjectFileBrowser->ClearSelected();
                }
            }
            for (const auto& [id, name] : mObjectGroups)
            {
                drawGroupSection(id, name, true);
            }
            // ungrouped objects (also ones whose group no longer exists)
            drawGroupSection("", "(no group)", false);

            // ONE "group actions" menu for all headers: the right-click on a
            // header stores the target group in mGroupActionId first, so the
            // actions always apply to the group that was actually clicked
            if (ImGui::BeginPopup("group actions"))
            {
                ImGui::TextDisabled("group: %s", mGroupActionId.c_str());
                if (ImGui::Selectable("Rename group"))
                {
                    beginGroupRename(mGroupActionId);
                    ImGui::CloseCurrentPopup();
                }
                // right-clicking a group that is part of the multi-group
                // selection deletes EVERY selected group (their members
                // fall back to ungrouped, like a single delete does);
                // a right-click on an unselected group deletes only it
                const bool deleteWholeSelection
                    = isGroupSelected(mGroupActionId)
                    and mSelectedGroupIds.size() > 1;
                const std::string deleteLabel = deleteWholeSelection
                    ? fmt::format("Delete groups ({} selected)",
                                  mSelectedGroupIds.size())
                    : std::string("Delete group");
                if (ImGui::Selectable(deleteLabel.c_str()))
                {
                    if (deleteWholeSelection)
                    {
                        const std::vector<std::string> selected
                            = mSelectedGroupIds;
                        clearGroupSelection();
                        for (const auto& groupId : selected)
                        {
                            deleteObjectGroup(groupId);
                        }
                    }
                    else
                    {
                        if (isGroupSelected(mGroupActionId))
                        {
                            clearGroupSelection();
                        }
                        deleteObjectGroup(mGroupActionId);
                    }
                    ImGui::CloseCurrentPopup();
                }
                ImGui::EndPopup();
            }

            // transient hover marking resets as soon as the mouse leaves the
            // list (only an explicit left-click keeps an object selected)
            if (not ImGui::IsAnyItemHovered() && not B2_IS_NULL(mHoveredBodyId))
            {
                mHoveredBodyId = b2_nullBodyId;
                mWorld->setHoverHighlight(b2_nullBodyId, false);
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleColor(3);

        // Details of the selected object; the edit buffers are only synced
        // when the selection changes, otherwise the widgets would clobber
        // the user's in-progress edits every frame.
        SceneObjectPhysicsParameters* selected = nullptr;
        if (mSelectedIndex >= 0 && mSelectedIndex < static_cast<int>(objects.size()))
        {
            selected = &objects.at(mSelectedIndex);
            if (mSelectedIndex != mLastSelectedIndex)
            {
                syncEditBuffersFromSelection();
                mLastSelectedIndex = mSelectedIndex;
            }
        }
        drawObjectDetails(selected);

        // deletes the shift/ctrl-click multi-selection and, when group(s)
        // are selected, every member of every selected group; without a
        // multi-selection it deletes the single selected row (DEL key
        // does the same)
        const std::size_t actionCount = std::max(
            mMultiSelectedIndices.size(), selectedGroupsMemberIndices().size());
        if (ImGui::Button(actionCount > 1 ? "Delete objects"
                                          : "Delete object"))
        {
            deleteSelectedObjects();
        }
        ImGui::SameLine();
        // strips the tile colliders of the selection (group(s), rows or
        // the selected row): bodies are recreated collision-free, the
        // sprites stay as they are
        if (ImGui::Button("Remove colliders"))
        {
            removeCollidersOfSelection();
        }
        ImGui::SameLine();
        if (ImGui::Button("Reload level")) { switchLevel(mSelectedLevel); }
        ImGui::SameLine();
        if (ImGui::Button("Save level")) { saveLevel(); }
        ImGui::SameLine();
        if (ImGui::Button("Summary")) { mShowSummary = true; }
        ImGui::SameLine();
        if (ImGui::Button("Editor settings")) { mShowEditorSettings = true; }

        ImGui::Separator();
        ImGui::TextWrapped(
            "Edit the fields and hit 'Apply edits' - it recreates the "
            "physics body live. 'Save level' writes assets/levels/levelN.json "
            "(relative to the working directory).");
    }
    ImGui::End();

    drawSelectionModeHud();
    drawRenameWindow();
    drawSummaryWindow();
    drawBakeNameWindow();
    drawGroupRenameWindow();
    drawCreateLevelWindow();
    drawEditorSettings();
    drawPerspectiveTilesWindow();
    drawToolContextMenu();
}

std::set<std::string>
Editor::usedTilesetIds() const
{
    std::set<std::string> ids;
    // semantic mapping (semanticId -> concrete textureId): objects may
    // store the semantic id, the cleanup must keep the mapped tileset
    std::map<std::string, std::string> semanticToTexture;
    try
    {
        std::ifstream in("assets/scenes/semantic.json");
        if (in.is_open())
        {
            const nlohmann::json data = nlohmann::json::parse(in);
            for (auto it = data.begin(); it != data.end(); ++it)
            {
                semanticToTexture[it.key()]
                    = it->value("textureId", std::string());
            }
        }
    }
    catch (const std::exception&) { /* no semantic file = all concrete */ }
    const auto resolve = [&](std::string id)
    {
        const auto it = semanticToTexture.find(id);
        if (it != semanticToTexture.end()) { return it->second; }
        return id;
    };

    // every levelN.json's objects -> textureId
    const std::regex levelFileRe("^level(\\d+)\\.json$");
    std::error_code ec;
    if (std::filesystem::exists("assets/levels", ec))
    {
        for (const auto& entry :
             std::filesystem::directory_iterator{ "assets/levels" })
        {
            std::smatch match;
            const std::string filename
                = entry.path().filename().string();
            if (not std::regex_match(filename, match, levelFileRe))
            {
                continue;
            }
            try
            {
                std::ifstream in(entry.path());
                const nlohmann::json data = nlohmann::json::parse(in);
                for (const auto& object : data.at("objects"))
                {
                    ids.insert(resolve(
                        object.value("textureId", std::string())));
                }
            }
            catch (const std::exception& e)
            {
                fmt::print("LevelEditor: cleanup: could not parse {}: "
                            "{}.\n",
                            filename, e.what());
            }
        }
    }
    // editor-session keepers: the current brush, the perspective working
    // kit and its frozen snapshot (they regenerate when deleted, but
    // losing the brush mid-session is more confusing than freeing them)
    ids.insert(mEditTextureId);
    ids.insert(mPerspectiveParams.tilesetId);
    ids.insert(mPerspectiveSnapshotId);
    return ids;
}

void
Editor::beginCleanupTilesets()
{
    mCleanupUnusedFiles.clear();
    const std::set<std::string> used = usedTilesetIds();
    std::error_code ec;
    if (not std::filesystem::exists("assets/scenes/tilesets", ec))
    {
        return;
    }
    for (const auto& entry :
         std::filesystem::directory_iterator{ "assets/scenes/tilesets" })
    {
        if (entry.path().extension() != ".png") { continue; }
        if (used.contains(entry.path().stem().string())) { continue; }
        mCleanupUnusedFiles.push_back(entry.path().string());
        const auto sidecar = entry.path().parent_path()
            / (entry.path().stem().string() + ".json");
        if (std::filesystem::exists(sidecar, ec))
        {
            mCleanupUnusedFiles.push_back(sidecar.string());
        }
    }
    std::sort(mCleanupUnusedFiles.begin(), mCleanupUnusedFiles.end());
    mShowCleanupTilesets = true;
    fmt::print("LevelEditor: cleanup scan: {} unused file(s) in "
               "assets/scenes/tilesets.\n",
               mCleanupUnusedFiles.size());
}

void
Editor::drawSummaryWindow()
{
    if (not mShowSummary or mWorld == nullptr) { return; }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(460.f, 460.f), ImGuiCond_Appearing);
    if (not ImGui::Begin("Scene summary", &mShowSummary))
    {
        ImGui::End();
        return;
    }
    const auto& objects = mWorld->getSceneObjects().at(mSelectedLevel);
    ImGui::Text("Level: %s", mSelectedLevel._to_string());

    // ---- object counts ----
    int dynamic = 0;
    int withPhysics = 0;
    int textured = 0;
    for (const auto& object : objects)
    {
        if (object.mType == b2BodyType::b2_dynamicBody) { ++dynamic; }
        if (object.mHasPhysics) { ++withPhysics; }
        if (not object.mTextureId.empty()) { ++textured; }
    }
    ImGui::Text("Objects: %d  (static: %d, dynamic: %d)",
                static_cast<int>(objects.size()),
                static_cast<int>(objects.size()) - dynamic, dynamic);
    ImGui::Text("With collider: %d, decorative: %d", withPhysics,
                static_cast<int>(objects.size()) - withPhysics);
    ImGui::Text("Textured: %d, invisible colliders: %d", textured,
                static_cast<int>(objects.size()) - textured);

    // ---- per-group counts ----
    if (not mObjectGroups.empty())
    {
        ImGui::Separator();
        ImGui::TextUnformatted("Groups");
        for (const auto& [gid, gname] : mObjectGroups)
        {
            ImGui::BulletText("%s: %d member(s)", gname.c_str(),
                static_cast<int>(groupMemberIndices(gid).size()));
        }
        int ungrouped = 0;
        for (const auto& object : objects)
        {
            if (object.mGroupId.empty()) { ++ungrouped; }
        }
        ImGui::BulletText("(no group): %d member(s)", ungrouped);
    }

    // ---- used tilesets / whole images ----
    ImGui::Separator();
    ImGui::TextUnformatted("Used textures");
    if (ImGui::BeginTable("summaryTextures", 3,
                          ImGuiTableFlags_Borders
                              | ImGuiTableFlags_RowBg
                              | ImGuiTableFlags_ScrollY))
    {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Texture");
        ImGui::TableSetupColumn("Objects");
        ImGui::TableSetupColumn("Used tiles");
        ImGui::TableHeadersRow();
        // per-texture: object count + the used tile coordinates + the
        // member rows (clicking a row multi-selects its objects)
        struct TextureUsage
        {
            int count = 0;
            std::set<std::pair<int, int>> tiles;
            std::vector<int> indices;
        };
        std::map<std::string, TextureUsage> usage;
        for (int i = 0; i < static_cast<int>(objects.size()); ++i)
        {
            const auto& object = objects.at(static_cast<std::size_t>(i));
            if (object.mTextureId.empty()) { continue; }
            auto& entry = usage[object.mTextureId];
            ++entry.count;
            entry.indices.push_back(i);
            if (object.mTileCol >= 0 and object.mTileRow >= 0)
            {
                entry.tiles.insert({ object.mTileCol, object.mTileRow });
            }
        }
        for (const auto& [id, data] : usage)
        {
            ImGui::TableNextColumn();
            // clicking the texture selects EVERY object using it (the
            // multi-selection outlines + the object list rows); the
            // bake/delete/duplicate actions act on it directly
            if (ImGui::Selectable(id.c_str(),
                                  mSummaryMarkedTexture == id))
            {
                clearGroupSelection();
                mMultiSelectedIndices = data.indices;
                mMultiSelectAnchorIndex = -1;
                mSelectedIndex = -1;
                mLastSelectedIndex = -1;
                mSelectedBodyId = b2_nullBodyId;
                mWorld->setSelectedHighlight(b2_nullBodyId);
                syncMultiSelectionHighlight();
                mScrollListToSelection = true;
                mSummaryMarkedTexture = id;
            }
            ImGui::TableNextColumn();
            ImGui::Text("%d", data.count);
            ImGui::TableNextColumn();
            if (data.tiles.empty())
            {
                ImGui::TextDisabled("whole image");
            }
            else
            {
                std::string tiles;
                for (const auto& [col, row] : data.tiles)
                {
                    tiles += fmt::format("({},{}) ", col, row);
                }
                ImGui::TextUnformatted(tiles.c_str());
            }
        }
        ImGui::EndTable();
    }
    ImGui::TextDisabled("semantic ids appear as stored in the level data - "
                        "the cleanup resolves them to their concrete "
                        "tileset; click a texture to select all objects "
                        "using it");
    ImGui::End();
}

void
Editor::drawCleanupTilesetsWindow()
{
    if (not mShowCleanupTilesets) { return; }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(420.f, 0.f), ImGuiCond_Appearing);
    if (ImGui::Begin("Cleanup tilesets", &mShowCleanupTilesets,
                     ImGuiWindowFlags_NoCollapse))
    {
        if (mCleanupUnusedFiles.empty())
        {
            ImGui::TextWrapped("Nothing to clean: every tileset in "
                               "assets/scenes/tilesets is used by a "
                               "level (or the current editor session).");
        }
        else
        {
            ImGui::Text("%d file(s) would be deleted from "
                        "assets/scenes/tilesets:",
                        static_cast<int>(mCleanupUnusedFiles.size()));
            ImGui::BeginChild("unused", ImVec2(-FLT_MIN, 160.f), true);
            for (const auto& file : mCleanupUnusedFiles)
            {
                ImGui::TextWrapped("%s",
                    std::filesystem::path(file).filename().string()
                        .c_str());
            }
            ImGui::EndChild();
            ImGui::TextDisabled("tilesets used by the levels, the current "
                                "brush and the perspective working kit "
                                "are kept; deleted kits regenerate from "
                                "their parameters");
            if (ImGui::Button("Delete"))
            {
                // remove ONLY the deleted entries from the registry: a
                // full load() would destroy the texture objects the
                // built sprites of the current level still point at
                // (they would all render white until a restart)
                SceneTextureRegistry* registry
                    = mWorld != nullptr
                        ? &mWorld->getTextureRegistry() : nullptr;
                for (const auto& file : mCleanupUnusedFiles)
                {
                    std::error_code ec;
                    const std::filesystem::path path{ file };
                    if (path.extension() == ".png")
                    {
                        if (registry != nullptr)
                        {
                            registry->remove(path.stem().string());
                        }
                    }
                    std::filesystem::remove(file, ec);
                }
                fmt::print("LevelEditor: cleanup: deleted {} file(s).\n",
                           mCleanupUnusedFiles.size());
                mCleanupUnusedFiles.clear();
                mShowCleanupTilesets = false;
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel")) { mShowCleanupTilesets = false; }
        }
    }
    ImGui::End();
}

} // namespace RyuLevel
