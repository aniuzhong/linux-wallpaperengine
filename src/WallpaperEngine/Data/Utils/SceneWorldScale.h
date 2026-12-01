#pragma once

#include <algorithm>
#include <cmath>

#include <glm/glm.hpp>

#include "WallpaperEngine/Data/Model/Object.h"
#include "WallpaperEngine/Data/Model/Types.h"

namespace WallpaperEngine::Data::Utils {
/**
 * Compatibility detection for wallpapers whose HUD was authored on a canvas
 * larger than `general.orthogonalprojection`.
 *
 * These scenes draw a large foreground image (a cockpit or monitor frame) after
 * their text layers. Its alpha holes are the screens the HUD is meant to show
 * through, and its authored size defines the world the HUD origins were laid
 * out in. Layer origins then have to be expanded about the projection centre by
 * `maskSize / projectionSize`; image sizes stay in native pixels.
 *
 * This is not a documented Wallpaper Engine scene rule: WE keeps the project
 * resolution as the visible window and oversized layers simply extend beyond
 * it. The detection is therefore deliberately narrow and exists to reproduce
 * wallpapers like workshop 2348914357 ("Space Journey") where the editor
 * resolution and the layer canvas disagree. It is a compatibility heuristic,
 * not a general interpretation of scene.json.
 *
 * Only an image that is (a) larger than the projection on both axes, (b) not
 * fullscreen/passthrough, (c) visible and opaque enough to be a frame, and (d)
 * drawn after at least one text layer can be a screen mask. Normal oversized
 * backgrounds, scrolling scenes and effect overlays stay untouched.
 */
struct SceneWorldScale {
    /** Multiplier applied to authored origins (1.0 = no mapping) */
    float scale = 1.0f;
    /** Object id of the detected mask layer, or -1 */
    int maskObjectId = -1;
};

namespace Detail {
    constexpr float kMinWorldScale = 1.0f;
    /** Guards against malformed scenes: a huge texture must not blow the scene up */
    constexpr float kMaxWorldScale = 4.0f;

    [[nodiscard]] inline glm::vec2 imageAuthoredExtent (const Model::Image& image) {
	glm::vec2 size = image.size;

	if ((size.x <= 0.0f || size.y <= 0.0f) && image.model != nullptr && image.model->width.has_value ()
	    && image.model->height.has_value ()) {
	    size = {
		static_cast<float> (image.model->width.value ()),
		static_cast<float> (image.model->height.value ()),
	    };
	}

	if (size.x <= 0.0f || size.y <= 0.0f) {
	    return { 0.0f, 0.0f };
	}

	return size;
    }

    [[nodiscard]] inline glm::vec2 imageRenderedExtent (const Model::Image& image, const glm::vec2& authored) {
	glm::vec2 size = authored;

	if (image.scale != nullptr && image.scale->value != nullptr) {
	    const glm::vec3 scale = image.scale->value->getVec3 ();
	    size.x *= std::abs (scale.x);
	    size.y *= std::abs (scale.y);
	}

	return size;
    }

    [[nodiscard]] inline bool isVisible (const Model::Image& image) {
	if (image.visible != nullptr && image.visible->value != nullptr && !image.visible->value->getBool ()) {
	    return false;
	}

	if (image.alpha != nullptr && image.alpha->value != nullptr && image.alpha->value->getFloat () <= 0.0f) {
	    return false;
	}

	return true;
    }
} // namespace Detail

[[nodiscard]] inline SceneWorldScale
computeSceneWorldScale (const Model::ObjectList& objects, const float projectionWidth, const float projectionHeight) {
    SceneWorldScale result = {};

    if (projectionWidth <= 0.0f || projectionHeight <= 0.0f) {
	return result;
    }

    bool seenText = false;
    float bestScale = Detail::kMinWorldScale;

    for (const auto& object : objects) {
	if (object == nullptr) {
	    continue;
	}

	if (object->is<Model::Text> ()) {
	    seenText = true;
	    continue;
	}

	if (!object->is<Model::Image> ()) {
	    continue;
	}

	const auto* image = object->as<Model::Image> ();

	if (!seenText || !Detail::isVisible (*image)) {
	    continue;
	}

	// Fullscreen and passthrough layers are compositor helpers, not masks.
	if (image->model != nullptr && (image->model->fullscreen || image->model->passthrough)) {
	    continue;
	}

	const glm::vec2 authored = Detail::imageAuthoredExtent (*image);

	// A mask's own texture/frame has to cover the projection on both axes.
	// Thin decorative strips (a 10000x200 line) and full-screen effect
	// overlays that are small textures scaled up (the water-ripple layers in
	// 3803547930) must not change the scale.
	if (authored.x <= projectionWidth || authored.y <= projectionHeight) {
	    continue;
	}

	// The scale itself uses the rendered extent: a 2400x1350 mask authored at
	// 1.25x still defines a 1.5625x world.
	const glm::vec2 extent = Detail::imageRenderedExtent (*image, authored);
	const float scale = std::max (extent.x / projectionWidth, extent.y / projectionHeight);

	if (scale > bestScale) {
	    bestScale = scale;
	    result.maskObjectId = object->id;
	}
    }

    if (bestScale > Detail::kMinWorldScale) {
	result.scale = std::min (bestScale, Detail::kMaxWorldScale);
    } else {
	result.maskObjectId = -1;
    }

    return result;
}
} // namespace WallpaperEngine::Data::Utils
