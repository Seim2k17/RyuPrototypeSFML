#include "Ryu/Core/Renderer.h"
#include "Ryu/Core/AssetIdentifiers.h"
#include "Ryu/Events/EventEnums.h"
#include "Ryu/Events/EventBus.h"
#include "Ryu/Core/Utilities.h"
#include "Ryu/Scene/Entity.h"
#include "Ryu/Scene/SceneEnums.h"
#include "Ryu/Core/EventManager.h"
#include "Ryu/Character/CharacterIchi.h"
#include <cmath>
#include <SFML/Graphics/Color.hpp>
#include <SFML/Graphics/PrimitiveType.hpp>
#include <SFML/Graphics/RectangleShape.hpp>
#include <SFML/Graphics/Vertex.hpp>

#include <vector>

namespace
{

bool
bodyIdsEqual(const b2BodyId& lhs, const b2BodyId& rhs)
{
    return lhs.index1 == rhs.index1 && lhs.generation == rhs.generation
           && lhs.world0 == rhs.world0;
}

} // anonymous namespace

Renderer::Renderer(sf::RenderWindow& window, EventManager& eventManager, const std::map<ELevel, std::vector<SceneObjectPhysicsParameters>>& sceneObjects)
     : mPhysicsAssetsManager()
     , mWindow(window)
     , mSceneAssetsManager()
     , mCharacterAssetsManager()
     , mSceneGraph()
     , mWorldBounds(
          {0.f, 0.f},
          {640.f, 360.f})  // Use fixed canvas resolution for world bounds
     , mSpawnPosition(mWorldBounds.size.x / 2.f,
              mWorldBounds.size.y - 50)  // Spawn near bottom (50 units from bottom)
     , mPushBox(nullptr)
     , mHoveredBodyId(b2_nullBodyId)
     , mHoverShowsOutline(false)
     , mSelectedBodyId(b2_nullBodyId)
     , mMultiSelectedBodyIds()
     , mSelectionStyle(SelectionStyle::ResizeHandles)
     , mShowPivotMarker(false)
     , mPivotMarkerPositionPx()
     , mShowResizePreview(false)
     , mResizePreviewPositionPx()
     , mResizePreviewSizePx()
     , mResizePreviewRotationRad(0.f)
     , mShowGridOverlay(false)
     , mGridCellSizePx({32.f, 32.f})
     , mGridColor(255, 0, 0, 90)
     , mShowCharacterSelection(false)
     , mActiveCommands()
     , mSceneObjects(sceneObjects)
     , mEventManager(eventManager)
 {
     // TODO: add assets to assetmanager like
     // baseTextureManager.load(Textures::PhysicAssetsID::Empty, "assets/scenes/99_dummy/box_empty.png");
     loadTextures();
     buildScene();
     // Scene nodes for the physics scene objects are created exclusively via
     // the ObjectCreated physics events (single source of truth: Physics).

     // Subscribe to physics events
     EventBus::subscribe(Ryu::EPhysicsEvent::ObjectCreated
                         , [this](std::any data)
                         {
                             auto event = std::any_cast<PhysicsObjectCreatedEvent>(data);
                             this->onPhysicsObjectCreated(event);
                         });

     EventBus::subscribe(Ryu::EPhysicsEvent::ObjectUpdated
                         , [this](std::any data)
                         {
                             auto event = std::any_cast<PhysicsObjectUpdatedEvent>(data);
                             this->onPhysicsObjectUpdated(event);
                         });


     EventBus::subscribe(Ryu::EPhysicsEvent::ObjectDestroyed
         , [this](std::any data)
         {
             auto event = std::any_cast<PhysicsObjectDestroyedEvent>(data);
             this->onPhysicsObjectDestroyed(event);
         });

}

void Renderer::loadTextures()
{
    mTextureRegistry.load();

    mPhysicsAssetsManager.load(Textures::PhysicAssetsID::Crate,
                            "assets/scenes/99_dummy/box_wood.png");
    
    mSceneAssetsManager.load(Textures::SceneID::BoxPushable,
                        "assets/scenes/99_dummy/box_wood.png");
    mSceneAssetsManager.load(Textures::SceneID::BGMountain,
                        "assets/backgrounds/99_dummy/722756.png");
    mSceneAssetsManager.load(Textures::SceneID::Grass,
                        "assets/scenes/99_dummy/tile_grass_1.png");
    mSceneAssetsManager.load(Textures::SceneID::Button,
                        "assets/scenes/99_dummy/tile_button_1.png");
    mSceneAssetsManager.load(Textures::SceneID::Teleport,
                        "assets/scenes/99_dummy/tile_teleport_1.png");
    mSceneAssetsManager.load(Textures::SceneID::Grate,
                        "assets/scenes/99_dummy/tile_grate_1.png");

}

void Renderer::buildScene() {
    // set Layer
    for (std::size_t i = 0; i < size_t(Layer::LayerCount); ++i) {
        std::shared_ptr<SceneNode> layer = std::make_shared<SceneNode>();
        mSceneLayers[i] = layer;
        mSceneGraph.attachChild(std::move(layer));
    }
    
    // TODO: background is also scene-dependent
    // move to where all the sceneobjects of a scene will be located
    sf::Texture &textureBg =
        mSceneAssetsManager.getResource(Textures::SceneID::BGMountain);
    sf::IntRect textureRect(sf::Vector2i(0, 0), sf::Vector2i(static_cast<int>(mWorldBounds.size.x), static_cast<int>(mWorldBounds.size.y)));

    std::unique_ptr<SpriteNode> backgroundSprite =
        std::make_unique<SpriteNode>(textureBg, textureRect);
    backgroundSprite->setPosition({mWorldBounds.position.x, mWorldBounds.position.y});
    mSceneLayers[static_cast<unsigned>(Layer::Background)]->attachChild(
        std::move(backgroundSprite));

    // pushable Box / moving platform test
    std::unique_ptr<Box> box =
        std::make_unique<Box>(Box::Type::Pushable, mSceneAssetsManager);
    mPushBox = box.get();
    mPushBox->setPosition(sf::Vector2f(760.f,80.f));
    
    mSceneLayers[static_cast<size_t>(Layer::Ground1)]->attachChild(
        std::move(box));

    auto player = mEventManager.requestPlayer();

    if (player) {
        mPlayerNode = std::static_pointer_cast<SceneNode>(player);
        mSceneLayers[static_cast<size_t>(Layer::Ground1)]->attachChild(
            mPlayerNode);
    } else {
        std::cerr << "WARNING: Player is null in Renderer::buildScene()" << std::endl;
    }
}

void
Renderer::setPlayerOnTop(bool onTop)
{
    if (not mPlayerNode) { return; }

    const auto attachLayer = onTop ? Layer::Foreground : Layer::Ground1;
    auto owner = std::find_if(mSceneLayers.begin(), mSceneLayers.end(),
        [this](const auto &layer) {
            return layer && layer.get() == mPlayerNode->getParent();
        });

    // already in the requested layer (detachChild asserts otherwise)
    if (owner != mSceneLayers.end()
        && owner->get()
             == mSceneLayers[static_cast<size_t>(attachLayer)].get())
    {
        return;
    }
    if (owner != mSceneLayers.end())
    {
        (*owner)->detachChild(*mPlayerNode);
    }
    mSceneLayers[static_cast<size_t>(attachLayer)]->attachChild(mPlayerNode);
}

void Renderer::draw()
{
    // parallax: a layer with factor f shifts by (1 - f) * cameraOffset, so
    // f = 1 keeps it glued to the world, f < 1 moves it slower (background)
    // and f > 1 faster (foreground) - the camera offset is the current view
    // center relative to the world start position (fixed canvas origin)
    const sf::View view = mWindow.getView();
    const sf::Vector2f cameraOffset = view.getCenter()
        - (mWorldBounds.position + mWorldBounds.size / 2.f);
    for (std::size_t i = 0; i < mSceneLayers.size(); ++i)
    {
        if (i < mLayerParallax.size())
        {
            mSceneLayers.at(i)->setPosition(
                (1.f - mLayerParallax.at(i)) * cameraOffset);
        }
    }

    mWindow.draw(mSceneGraph);
    drawGridOverlay();
    drawLevelEditorOverlay();

    // the grid/editor overlays are drawn in world coordinates: reset the
    // layer roots so selections/marker overlays stay where they were
    for (auto& layer : mSceneLayers) { layer->setPosition({}); }
}

void
Renderer::setCharacterSelection(const sf::Vector2f& centerPx,
                                const sf::Vector2f& sizePx, bool show)
{
    mCharacterSelectionCenterPx = centerPx;
    mCharacterSelectionSizePx = sizePx;
    mShowCharacterSelection = show;
}

void
Renderer::setGridOverlay(bool show, const sf::Vector2f& cellSizePx,
                         const sf::Color& color)
{
    mShowGridOverlay = show;
    mGridCellSizePx = cellSizePx;
    mGridColor = color;
}

void
Renderer::drawGridOverlay()
{
    if (not mShowGridOverlay) { return; }

    const float cellW = mGridCellSizePx.x;
    const float cellH = mGridCellSizePx.y;
    if (cellW < 2.f || cellH < 2.f) { return; }

    // vertical + horizontal lines over the whole world bounds, drawn after
    // the scene graph so the grid stays visible in the foreground
    std::vector<sf::Vertex> lines;
    lines.reserve(static_cast<std::size_t>((mWorldBounds.size.x / cellW + 1)
                                           + (mWorldBounds.size.y / cellH + 1)) * 2);

    for (float x = mWorldBounds.position.x; x <= mWorldBounds.position.x + mWorldBounds.size.x + 0.5f; x += cellW)
    {
        lines.push_back(sf::Vertex{{x, mWorldBounds.position.y}, mGridColor});
        lines.push_back(sf::Vertex{{x, mWorldBounds.position.y + mWorldBounds.size.y}, mGridColor});
    }
    for (float y = mWorldBounds.position.y; y <= mWorldBounds.position.y + mWorldBounds.size.y + 0.5f; y += cellH)
    {
        lines.push_back(sf::Vertex{{mWorldBounds.position.x, y}, mGridColor});
        lines.push_back(sf::Vertex{{mWorldBounds.position.x + mWorldBounds.size.x, y}, mGridColor});
    }
    mWindow.draw(lines.data(), lines.size(), sf::PrimitiveType::Lines);
}

b2BodyId
Renderer::getSceneObjectAt(ELevel level, const b2Vec2& position) const
{
    if (not mSceneObjects.contains(level)) { return b2_nullBodyId; }

    for (const auto& object : mSceneObjects.at(level))
    {
        if (B2_IS_NULL(object.mPhysicsBodyId)) { continue; }

        // object rects use center positions; stored in world meters,
        // hit-test happens in pixels and is rotation-aware: the cursor is
        // rotated into the object's unrotated frame and compared against its
        // half extents (same math as the editor's insideSelectedObject)
        const sf::Vector2f centerPx{
            Converter::metersToPixels(object.mPosition.x),
            Converter::metersToPixels(object.mPosition.y)};
        const sf::Vector2f sizePx{
            Converter::metersToPixels(object.mSize.x),
            Converter::metersToPixels(object.mSize.y)};
        const float c = std::cos(object.mRotation);
        const float s = std::sin(object.mRotation);
        const sf::Vector2f cursorPx{ position.x - centerPx.x,
                                     position.y - centerPx.y };
        const sf::Vector2f localPx{ cursorPx.x * c + cursorPx.y * s,
                                    -cursorPx.x * s + cursorPx.y * c };

        if (std::abs(localPx.x) <= sizePx.x / 2.f
            && std::abs(localPx.y) <= sizePx.y / 2.f)
        {
            return object.mPhysicsBodyId;
        }
    }
    return b2_nullBodyId;
}

void
Renderer::setHoverHighlight(b2BodyId bodyId, bool withOutline)
{
    mHoveredBodyId = bodyId;
    mHoverShowsOutline = withOutline;
}

void
Renderer::setSelectedHighlight(b2BodyId bodyId)
{
    mSelectedBodyId = bodyId;
}

void
Renderer::setMultiSelectionHighlight(const std::vector<b2BodyId>& bodyIds)
{
    mMultiSelectedBodyIds = bodyIds;
}

void
Renderer::setSelectionStyle(SelectionStyle style)
{
    mSelectionStyle = style;
}

void
Renderer::setPivotMarker(const sf::Vector2f& positionPx, bool show)
{
    mPivotMarkerPositionPx = positionPx;
    mShowPivotMarker = show;
}

void
Renderer::setResizePreview(const sf::Vector2f& positionPx,
                           const sf::Vector2f& sizePx, bool show,
                           float angleRad)
{
    mResizePreviewPositionPx = positionPx;
    mResizePreviewSizePx = sizePx;
    mResizePreviewRotationRad = angleRad;
    mShowResizePreview = show;
}

void
Renderer::drawLevelEditorOverlay()
{
    constexpr float overlayAlpha = 180.f; // 70% opacity
    const sf::Color hoverFill{255, 140, 0,
                              static_cast<std::uint8_t>(overlayAlpha)};
    const sf::Color outline = sf::Color::Red;
    const float outlineThickness = 1.f;

    sf::RectangleShape rect;

    // live-resize preview of the object currently being resized
    if (mShowResizePreview)
    {
        rect.setOrigin(mResizePreviewSizePx / 2.f);
        rect.setPosition(mResizePreviewPositionPx);
        rect.setRotation(sf::radians(mResizePreviewRotationRad));
        rect.setSize(mResizePreviewSizePx);
        rect.setFillColor(hoverFill);
        rect.setOutlineColor(outline);
        rect.setOutlineThickness(outlineThickness);
        mWindow.draw(rect);
        rect.setOrigin({0.f, 0.f});
        rect.setRotation(sf::degrees(0.f));
    }

    // local->world helper: marker positions are given in the unrotated
    // object frame and rotated around the object center
    auto rotateAround = [](const sf::Vector2f& centerPx, float angleRad,
                           const sf::Vector2f& localPx) -> sf::Vector2f
    {
        const float c = std::cos(angleRad);
        const float s = std::sin(angleRad);
        return { centerPx.x + localPx.x * c - localPx.y * s,
                 centerPx.y + localPx.x * s + localPx.y * c };
    };

    // live rotation of a scene-object body (0 for unrotated/invalid bodies)
    auto bodyAngle = [](b2BodyId bodyId) -> float
    {
        if (B2_IS_NULL(bodyId) || not b2Body_IsValid(bodyId)) { return 0.f; }
        return b2Rot_GetAngle(b2Body_GetRotation(bodyId));
    };

    // 8 resize handles (4 corners + edge midpoints) around the object rect;
    // on small objects the edge-midpoint handles are dropped so markers
    // don't overlap (corners always stay)
    constexpr float kMarkerFootprint = 12.f; /// px, marker + spacing
    auto drawEdgeMarkers = [&](const sf::Vector2f& centerPx,
                               const sf::Vector2f& sizePx, float angleRad)
    {
        constexpr float handleSize = 4.f;
        const sf::Vector2f half = sizePx / 2.f;
        const bool showHorizontalMid = sizePx.x >= 3.f * kMarkerFootprint;
        const bool showVerticalMid = sizePx.y >= 3.f * kMarkerFootprint;

        std::vector<sf::Vector2f> handlePoints{
            {-half.x, -half.y}, {half.x, -half.y},
            {-half.x, half.y}, {half.x, half.y},
        };
        if (showHorizontalMid)
        {
            handlePoints.push_back({0.f, -half.y});
            handlePoints.push_back({0.f, half.y});
        }
        if (showVerticalMid)
        {
            handlePoints.push_back({-half.x, 0.f});
            handlePoints.push_back({half.x, 0.f});
        }

        // the rect was last used for the rotated highlight: reset origin and
        // rotation, otherwise the markers are drawn shifted/rotated
        rect.setOrigin({0.f, 0.f});
        rect.setRotation(sf::degrees(0.f));
        rect.setFillColor(outline);
        rect.setOutlineThickness(0.f);
        for (const auto& point : handlePoints)
        {
            rect.setPosition(rotateAround(centerPx, angleRad, point)
                             - sf::Vector2f{handleSize, handleSize} / 2.f);
            rect.setSize({handleSize, handleSize});
            mWindow.draw(rect);
        }
    };

    // one rounded-arrow rotation marker (arc + arrowhead) at a corner of the
    // object rect; the arc curls around the corner point
    auto drawRotationMarker = [&](const sf::Vector2f& cornerPx)
    {
        constexpr float radius = 5.f;
        constexpr float arrowLength = 3.5f;
        constexpr float startAngle = 0.6f;  // rad, gap so the arc reads as open
        constexpr float sweep = 4.4f;      // rad (~250 degrees)
        constexpr int segments = 14;

        sf::VertexArray arc{sf::PrimitiveType::LineStrip};
        sf::Vector2f arrowTip{};
        for (int i = 0; i <= segments; ++i)
        {
            const float t = startAngle + sweep * i / segments;
            const sf::Vector2f point{ cornerPx.x + radius * std::cos(t),
                                     cornerPx.y + radius * std::sin(t) };
            arc.append({point, outline});
            arrowTip = point;
        }
        mWindow.draw(arc);

        // arrowhead: two short tangential lines at the arc's end
        const float endAngle = startAngle + sweep;
        const sf::Vector2f tangent{ -std::sin(endAngle), std::cos(endAngle) };
        const sf::Vector2f inward{ -std::cos(endAngle), -std::sin(endAngle) };
        const sf::Vector2f headBase{ arrowTip - tangent * arrowLength };
        const sf::Vertex head[] = {
            { headBase - inward * (arrowLength / 2.f), outline },
            { arrowTip, outline },
            { headBase + inward * (arrowLength / 2.f), outline },
            { arrowTip, outline },
        };
        mWindow.draw(head, 4, sf::PrimitiveType::Lines);
    };

    // 4 rotation markers at the corners of the object rect
    auto drawRotateMarkers = [&](const sf::Vector2f& centerPx,
                                 const sf::Vector2f& sizePx, float angleRad)
    {
        const sf::Vector2f half = sizePx / 2.f;
        const sf::Vector2f corners[4] = {
            {-half.x, -half.y}, {half.x, -half.y},
            {-half.x, half.y}, {half.x, half.y},
        };
        for (const auto& corner : corners)
        {
            drawRotationMarker(rotateAround(centerPx, angleRad, corner));
        }
    };

    // pivot-point marker of the selected object (rotate tool): filled circle
    // + crosshair so it stays visible over the orange selection fill
    auto drawPivotMarker = [&](const sf::Vector2f& positionPx)
    {
        constexpr float radius = 4.f;
        constexpr float crossHalf = 9.f;
        sf::CircleShape pivot{radius};
        pivot.setOrigin({radius, radius});
        pivot.setPosition(positionPx);
        pivot.setFillColor(outline);
        pivot.setOutlineColor(sf::Color::White);
        pivot.setOutlineThickness(1.f);
        mWindow.draw(pivot);

        const sf::Vertex cross[] = {
            { {positionPx.x - crossHalf, positionPx.y}, outline },
            { {positionPx.x + crossHalf, positionPx.y}, outline },
            { {positionPx.x, positionPx.y - crossHalf}, outline },
            { {positionPx.x, positionPx.y + crossHalf}, outline },
        };
        mWindow.draw(cross, 4, sf::PrimitiveType::Lines);
    };

    // hull of a tile-editor authored object collision: green outline of
    // every polygon part (edittime overlay, O(vertices) per frame)
    auto drawCollisionHull = [&](const SceneObjectPhysicsParameters& object,
                                  const sf::Vector2f& centerPx, float angleRad)
    {
        if (object.mCollisionParts.empty()) { return; }
        const float cosA = std::cos(angleRad);
        const float sinA = std::sin(angleRad);
        const sf::Color hullColor(0, 255, 0, 200);
        for (const auto& part : object.mCollisionParts)
        {
            if (part.size() < 2) { continue; }
            sf::VertexArray lines(sf::PrimitiveType::LineStrip, part.size() + 1);
            for (std::size_t k = 0; k < part.size(); ++k)
            {
                const sf::Vector2f localPx{ Converter::metersToPixels(part.at(k).x),
                                            Converter::metersToPixels(part.at(k).y) };
                lines[k].position = centerPx + sf::Vector2f{ localPx.x * cosA - localPx.y * sinA,
                                                             localPx.x * sinA + localPx.y * cosA };
                lines[k].color = hullColor;
            }
            lines[part.size()] = lines[0];
            mWindow.draw(lines);
        }
    };

    auto drawHoverHighlight = [&](b2BodyId bodyId)
    {
        if (B2_IS_NULL(bodyId)) { return; }
        for (const auto& [level, objects] : mSceneObjects)
        {
            for (const auto& object : objects)
            {
                if (not bodyIdsEqual(object.mPhysicsBodyId, bodyId)) { continue; }

                const sf::Vector2f centerPx{
                    Converter::metersToPixels(object.mPosition.x),
                    Converter::metersToPixels(object.mPosition.y)};
                const sf::Vector2f sizePx{
                    Converter::metersToPixels(object.mSize.x),
                    Converter::metersToPixels(object.mSize.y)};
                const float angleRad = bodyAngle(bodyId);

                rect.setOrigin(sizePx / 2.f);
                rect.setPosition(centerPx);
                rect.setRotation(sf::radians(angleRad));
                rect.setSize(sizePx);
                rect.setFillColor(hoverFill);
                rect.setOutlineColor(mHoverShowsOutline ? outline
                                                        : sf::Color::Transparent);
                rect.setOutlineThickness(mHoverShowsOutline ? outlineThickness
                                                            : 0.f);
                mWindow.draw(rect);
                if (mHoverShowsOutline)
                {
                    drawEdgeMarkers(centerPx, sizePx, angleRad);
                }
                return;
            }
        }
    };

    // plain fill + outline, no handles/markers: shift-click rows of the
    // object list (a plain red rect per body); its collision hull shows too
    auto drawMultiSelectionHighlight = [&](b2BodyId bodyId)
    {
        if (B2_IS_NULL(bodyId)) { return; }
        for (const auto& [level, objects] : mSceneObjects)
        {
            for (const auto& object : objects)
            {
                if (not bodyIdsEqual(object.mPhysicsBodyId, bodyId))
                {
                    continue;
                }
                const sf::Vector2f centerPx{
                    Converter::metersToPixels(object.mPosition.x),
                    Converter::metersToPixels(object.mPosition.y)};
                const sf::Vector2f sizePx{
                    Converter::metersToPixels(object.mSize.x),
                    Converter::metersToPixels(object.mSize.y)};
                const float angleRad = bodyAngle(bodyId);
                rect.setOrigin(sizePx / 2.f);
                rect.setPosition(centerPx);
                rect.setRotation(sf::radians(angleRad));
                rect.setSize(sizePx);
                rect.setFillColor(hoverFill);
                rect.setOutlineColor(outline);
                rect.setOutlineThickness(outlineThickness);
                mWindow.draw(rect);
                drawCollisionHull(object, centerPx, angleRad);
                return;
            }
        }
    };

    auto drawSelectionHighlight = [&](b2BodyId bodyId)
    {
        if (B2_IS_NULL(bodyId)) { return; }
        for (const auto& [level, objects] : mSceneObjects)
        {
            for (const auto& object : objects)
            {
                if (not bodyIdsEqual(object.mPhysicsBodyId, bodyId)) { continue; }

                const sf::Vector2f centerPx{
                    Converter::metersToPixels(object.mPosition.x),
                    Converter::metersToPixels(object.mPosition.y)};
                const sf::Vector2f sizePx{
                    Converter::metersToPixels(object.mSize.x),
                    Converter::metersToPixels(object.mSize.y)};
                const float angleRad = bodyAngle(bodyId);

                rect.setOrigin(sizePx / 2.f);
                rect.setPosition(centerPx);
                rect.setRotation(sf::radians(angleRad));
                rect.setSize(sizePx);
                rect.setFillColor(hoverFill);
                rect.setOutlineColor(outline);
                rect.setOutlineThickness(outlineThickness);
                mWindow.draw(rect);

                // the authored collision hull shows along with the object
                drawCollisionHull(object, centerPx, angleRad);
                if (mSelectionStyle == SelectionStyle::RotateMarkers)
                {
                    drawRotateMarkers(centerPx, sizePx, angleRad);
                }
                else if (mSelectionStyle == SelectionStyle::FillOnly)
                {
                    // selected without a transform tool: no handles/markers
                }
                else
                {
                    drawEdgeMarkers(centerPx, sizePx, angleRad);
                }
                return;
            }
        }
    };

    // hover tint from the level-object list (fill only, no outline)
    // main-character selection (level editor): orange fill + red outline,
    // drawn after the scene graph so it stays in the foreground
    if (mShowCharacterSelection)
    {
        rect.setPosition(mCharacterSelectionCenterPx
                         - mCharacterSelectionSizePx / 2.f);
        rect.setSize(mCharacterSelectionSizePx);
        rect.setFillColor(hoverFill);
        rect.setOutlineColor(outline);
        rect.setOutlineThickness(outlineThickness);
        mWindow.draw(rect);
    }

    if (not bodyIdsEqual(mHoveredBodyId, mSelectedBodyId)
        && not B2_IS_NULL(mHoveredBodyId))
    {
        drawHoverHighlight(mHoveredBodyId);
    }

    // selection mode visuals (fill + red outline + handles) only while a
    // transform tool (resize/rotate) is on
    if (not B2_IS_NULL(mSelectedBodyId))
    {
        drawSelectionHighlight(mSelectedBodyId);
    }

    // shift-click multi-selection of the object list: a plain red rect
    // per selected body (marker style follows the primary selection)
    for (const auto& bodyId : mMultiSelectedBodyIds)
    {
        if (bodyIdsEqual(bodyId, mSelectedBodyId)) { continue; }
        drawMultiSelectionHighlight(bodyId);
    }

    // pivot point of the selected object (rotate tool)
    if (mShowPivotMarker)
    {
        drawPivotMarker(mPivotMarkerPositionPx);
    }
}

void Renderer::update(sf::Time dt)
{
    while (!mActiveCommands.isEmpty()) {
        mSceneGraph.onCommand(mActiveCommands.pop(), dt);
    }
    mSceneGraph.update(dt);
}

CommandQueue& Renderer::getActiveCommands()
{
    return mActiveCommands;
}


void
Renderer::onPhysicsObjectCreated(const PhysicsObjectCreatedEvent& event)
{
    // scene objects render through the data-driven texture registry
    // (whole image or one tile of a tileset); the legacy variant path
    // below stays for character/crate assets
    if (not event.textureName.empty())
    {
        const sf::Texture* texture = mTextureRegistry.texture(event.textureName);
        const sf::IntRect textureRect = mTextureRegistry.textureRect(
            event.textureName, event.tileCol, event.tileRow);
        if (texture == nullptr) { texture = &mTextureRegistry.fallbackTexture(); }

        const sf::Vector2f rectSize{ static_cast<float>(textureRect.size.x),
                                     static_cast<float>(textureRect.size.y) };
        const sf::Vector2f sizePixels{
            Converter::metersToPixels(event.size.x),
            Converter::metersToPixels(event.size.y)
        };

        auto spriteNode = std::make_unique<SpriteNode>(*texture, textureRect);
        spriteNode->setScale(sizePixels.componentWiseDiv(rectSize));
        spriteNode->setOrigin(rectSize / 2.f);
        const sf::Vector2f bodyPx{
            Converter::metersToPixels(event.position.x),
            Converter::metersToPixels(event.position.y)
        };
        const sf::Vector2f offsetPx{
            Converter::metersToPixels(event.visualOffset.x)
                + mTextureRegistry.semanticOffsetPx(event.textureName).x,
            Converter::metersToPixels(event.visualOffset.y)
                + mTextureRegistry.semanticOffsetPx(event.textureName).y
        };
        mBodyVisualOffsets[event.bodyId] = offsetPx;
        spriteNode->setPosition(bodyPx + offsetPx);
        spriteNode->setRotation(sf::radians(event.rotation));

        auto& layerNode = mSceneLayers[static_cast<size_t>(
            std::clamp(event.layer,
                       static_cast<int>(Layer::Background),
                       static_cast<int>(Layer::LayerCount) - 1))];
        auto nodeShared = layerNode->attachChildReturningPtr(std::move(spriteNode));
        mPhysicsBodyToNode[event.bodyId] = nodeShared;
        return;
    }

    // scene objects WITHOUT a texture (the collider tool's invisible
    // colliders) render nothing at all: no sprite node is created, the
    // object lives in the physics world (and the editor overlays) only
    if (event.textureName.empty()) { return; }

    // Create a SpriteNode for the physics object
    sf::Texture* texture = nullptr;
    
    if (auto* physicsTextureId = std::get_if<Textures::PhysicAssetsID>(&event.textureId))
    {
        if (*physicsTextureId != Textures::PhysicAssetsID::Empty)
        {
            texture = &mPhysicsAssetsManager.getResource(*physicsTextureId);
        }
        else
        {
            texture = &mPhysicsAssetsManager.getResource(Textures::PhysicAssetsID::Empty);
        }
    }
    else if (auto* sceneTextureId = std::get_if<Textures::SceneID>(&event.textureId))
    {
        texture = &mSceneAssetsManager.getResource(*sceneTextureId);
    }
    else if(auto* spriteSheetTextureId = std::get_if<Textures::SpritesheetID>(&event.textureId))
    {
        // no spritesheet textures are loaded into the renderer (the
        // character draws itself via its SpritesheetAnimation), so only
        // resolve the texture when it actually exists
        if (mCharacterAssetsManager.hasResource(*spriteSheetTextureId))
        {
            texture = &mCharacterAssetsManager.getResource(*spriteSheetTextureId);
        }
    }

    if (texture)
    {
        // Convert size from meters (Box2D) to pixels (SFML)
        sf::Vector2f sizePixels{
            Converter::metersToPixels(event.size.x),
            Converter::metersToPixels(event.size.y)
        };
        
        auto spriteNode = std::make_unique<SpriteNode>(*texture);
        
        // Scale the sprite to match the physics object size
        sf::Vector2f textureSize(static_cast<float>(texture->getSize().x), 
                                static_cast<float>(texture->getSize().y));
        sf::Vector2f scale(sizePixels.x / textureSize.x, sizePixels.y / textureSize.y);
        spriteNode->setScale(scale);
        
        // Set origin to center for proper positioning
        spriteNode->setOrigin(textureSize / 2.0f);
        
        // Convert position from meters (Box2D) to pixels (SFML)
        spriteNode->setPosition(sf::Vector2f{
            Converter::metersToPixels(event.position.x),
            Converter::metersToPixels(event.position.y)
        });
        // rotation of the (re)created body, so a recreated sprite keeps the
        // object's orientation
        spriteNode->setRotation(sf::radians(event.rotation));
        
        // Attach to the layer specified in the scene object configuration
        auto& layerNode = mSceneLayers[static_cast<size_t>(
            std::clamp(event.layer,
                       static_cast<int>(Layer::Background),
                       static_cast<int>(Layer::LayerCount) - 1))];
        auto nodeShared = layerNode->attachChildReturningPtr(std::move(spriteNode));
        
        // Store the mapping from bodyId to the sprite node for updates
        mPhysicsBodyToNode[event.bodyId] = nodeShared;
    }
}

void
Renderer::onPhysicsObjectUpdated(const PhysicsObjectUpdatedEvent& event)
{
    // Find the sprite node for this physics body
    auto it = mPhysicsBodyToNode.find(event.bodyId);
    if (it != mPhysicsBodyToNode.end() && !it->second.expired())
    {
        auto node = it->second.lock();
        if (node)
        {
            // Convert position from meters (Box2D) to pixels (SFML)
            const sf::Vector2f bodyPx{
                Converter::metersToPixels(event.position.x),
                Converter::metersToPixels(event.position.y)
            };
            auto offsetIt = mBodyVisualOffsets.find(event.bodyId);
            const sf::Vector2f offset =
                offsetIt != mBodyVisualOffsets.end() ? offsetIt->second
                                                     : sf::Vector2f{};
            node->setPosition(bodyPx + offset);
            node->setRotation(sf::radians(event.rotation));
        }
    }
}

void
Renderer::onPhysicsObjectDestroyed(const PhysicsObjectDestroyedEvent& event)
{
    // Remove the destroyed physics object from the mapping and detach its
    // sprite node from the scene graph
    auto it = mPhysicsBodyToNode.find(event.bodyId);
    if (it != mPhysicsBodyToNode.end() && !it->second.expired())
    {
        if (auto node = it->second.lock())
        {
            // detach from the node's actual parent layer (detachChild asserts
            // when the node is not a child of the node it is called on)
            auto owner = std::find_if(mSceneLayers.begin(), mSceneLayers.end(),
                [&node](const auto &layer) {
                    return layer && layer.get() == node->getParent();
                });
            if (owner != mSceneLayers.end()) { (*owner)->detachChild(*node); }
        }
    }
    mPhysicsBodyToNode.erase(event.bodyId);
    mBodyVisualOffsets.erase(event.bodyId);

    // The node itself is destroyed by the scenegraph (detachChild owns it).
    // Note: With the scenegraph approach, we don't need to manually destroy
    // objects.
}

void Renderer::createSceneFromConfiguration(ELevel level)
{
    for (auto& obj : mSceneObjects.at(level))
    {
        const sf::Texture* texturePtr = mTextureRegistry.texture(obj.mTextureId);
        if (texturePtr == nullptr)
        {
            texturePtr = &mTextureRegistry.fallbackTexture();
        }
        const sf::Texture& texture = *texturePtr;
        const sf::IntRect textureRect = mTextureRegistry.textureRect(
            obj.mTextureId, obj.mTileCol, obj.mTileRow);
        sf::Vector2f rectSize{ static_cast<float>(textureRect.size.x),
                               static_cast<float>(textureRect.size.y) };
        
        // Convert size from meters (Box2D) to pixels (SFML)
        sf::Vector2f sizePixels{
            Converter::metersToPixels(obj.mSize.x),
            Converter::metersToPixels(obj.mSize.y)
        };
        
        // Create SpriteNode with texture and scale it to the desired size
        auto spriteNode = std::make_unique<SpriteNode>(texture, textureRect);
        
        // Scale the sprite to match the physics object size
        sf::Vector2f scale(sizePixels.x / rectSize.x, sizePixels.y / rectSize.y);
        spriteNode->setScale(scale);
        
        // Set origin to center for proper positioning
        spriteNode->setOrigin(rectSize / 2.0f);
        
        // Convert position from meters (Box2D) to pixels (SFML)
        spriteNode->setPosition(sf::Vector2f{
            Converter::metersToPixels(obj.mPosition.x),
            Converter::metersToPixels(obj.mPosition.y)
        });
        spriteNode->setRotation(sf::radians(obj.mRotation));
        spriteNode->setPosition(spriteNode->getPosition()
            + sf::Vector2f{
                Converter::metersToPixels(obj.mVisualOffset.x)
                    + mTextureRegistry.semanticOffsetPx(obj.mTextureId).x,
                Converter::metersToPixels(obj.mVisualOffset.y)
                    + mTextureRegistry.semanticOffsetPx(obj.mTextureId).y
            });
        
        // Use the layer specified in the scene object configuration
        mSceneLayers[static_cast<size_t>(obj.mLayer)]->attachChild(std::move(spriteNode));
    }
}
