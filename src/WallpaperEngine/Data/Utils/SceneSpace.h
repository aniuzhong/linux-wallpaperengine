#pragma once

#include <glm/glm.hpp>

namespace WallpaperEngine::Data::Utils {
/**
 * Design space (the authored `orthogonalprojection` canvas) mapped onto the
 * larger world of a screen-mask scene.
 *
 * Some wallpapers were authored on a canvas bigger than the projection (for
 * example a 2400x1350 cockpit drawn over a 1920x1080 projection). Their layer
 * origins still use the projection canvas while image sizes use native pixels.
 * The compatibility model expands the origins about the projection centre so
 * the HUD lands in the oversized frame's holes; see SceneWorldScale.h for the
 * caveat that this is not a documented WE scene rule.
 *
 * The transform is deliberately only a translation about the centre: sizes and
 * child-local offsets stay in their authored units. Scripts keep reading the
 * authored `origin` values, so `worldToDesign` is the inverse used for
 * `cursorWorldPosition` and both sides stay in the same coordinate space.
 */
struct SceneSpace {
    /** Projection centre in authored pixels */
    glm::vec2 center = { 0.0f, 0.0f };
    /** Design-to-world multiplier (1.0 = identity) */
    float scale = 1.0f;

    [[nodiscard]] bool isIdentity () const { return this->scale <= 1.0f; }

    /** Authored origin (what SceneScript sees) -> rendered world position */
    [[nodiscard]] glm::vec3 designToWorld (const glm::vec3& point) const {
	if (this->isIdentity ()) {
	    return point;
	}

	return {
	    this->center.x + (point.x - this->center.x) * this->scale,
	    this->center.y + (point.y - this->center.y) * this->scale,
	    point.z,
	};
    }

    /** Rendered world position -> authored origin space (used for the cursor) */
    [[nodiscard]] glm::vec3 worldToDesign (const glm::vec3& point) const {
	if (this->isIdentity ()) {
	    return point;
	}

	return {
	    this->center.x + (point.x - this->center.x) / this->scale,
	    this->center.y + (point.y - this->center.y) / this->scale,
	    point.z,
	};
    }
};
} // namespace WallpaperEngine::Data::Utils
