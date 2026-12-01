#include <glm/geometric.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>

#include "Camera.h"
#include "CameraProjection.h"
#include "WallpaperEngine/Logging/Log.h"
#include "WallpaperEngine/Render/Wallpapers/CScene.h"

using namespace WallpaperEngine;
using namespace WallpaperEngine::Render;

namespace {
float shakeHash (const float value) {
    float p = value * 0.1031f;
    p -= std::floor (p);
    p *= p + 33.33f;
    p *= p + p;
    return p - std::floor (p);
}

float shakeNoise (const float x) {
    const float cell = std::floor (x);
    const float t = x - cell;
    const float smooth = t * t * (3.0f - 2.0f * t);

    return glm::mix (shakeHash (cell), shakeHash (cell + 1.0f), smooth);
}

/**
 * One shake axis. Roughness mixes in higher-frequency octaves; speed is
 * applied by the caller to the phase. Returns -1..1.
 */
float shakeAxis (const float phase, const float seed, const float roughness) {
    const float smooth = shakeNoise (phase + seed);
    const float detail = shakeNoise (phase * 2.13f + seed * 1.7f + 11.0f);
    const float fine = shakeNoise (phase * 4.31f + seed * 2.3f + 23.0f);
    const float weight = 0.6f + 0.3f * roughness + 0.1f * roughness;

    return ((smooth * 0.6f + detail * 0.3f * roughness + fine * 0.1f * roughness) / weight) * 2.0f - 1.0f;
}
} // namespace

Camera::Camera (Wallpapers::CScene& scene, const SceneData::Camera& camera) :
    m_width (0), m_height (0), m_camera (camera), m_scene (scene), m_pathStart (std::chrono::steady_clock::now ()),
    m_currentEye (camera.configuration.eye), m_currentCenter (camera.configuration.center),
    m_currentUp (camera.configuration.up) {
    // get the lookat position
    // TODO: ENSURE THIS IS ONLY USED WHEN NOT DOING AN ORTOGRAPHIC CAMERA AS IT THROWS OFF POINTS
    this->m_lookat = glm::lookAt (this->getEye (), this->getCenter (), this->getUp ());
    this->m_renderLookat = this->m_lookat;

    for (const auto& source : this->m_camera.paths) {
	for (const auto& path : source.paths) {
	    this->m_totalPathDuration += path.duration;
	}
    }
}

void Camera::tick () {
    if (this->m_pathSuspended || this->m_camera.paths.empty () || this->m_totalPathDuration <= 0.0f) {
	return;
    }

    // paths play back to back and loop as a whole
    const float elapsed = std::chrono::duration<float> (std::chrono::steady_clock::now () - this->m_pathStart).count ();
    float pathTime = std::fmod (elapsed, this->m_totalPathDuration);

    // find the path holding this time slice
    const CameraPath* currentPath = nullptr;
    const CameraPath* lastPath = nullptr;

    for (const auto& source : this->m_camera.paths) {
	for (const auto& path : source.paths) {
	    lastPath = &path;

	    if (pathTime < path.duration) {
		currentPath = &path;
		break;
	    }

	    pathTime -= path.duration;
	}

	if (currentPath != nullptr) {
	    break;
	}
    }

    if (currentPath == nullptr) {
	currentPath = lastPath;
    }

    if (currentPath == nullptr) {
	return;
    }

    const CameraTransform fallback = {
	.center = this->m_currentCenter,
	.eye = this->m_currentEye,
	.up = this->m_currentUp,
	.fov = this->getFov (),
	.zoom = 1.0f,
    };
    const CameraTransform sample = currentPath->evaluate (pathTime, fallback);

    // store the interpolated values so uniforms that follow the camera
    // (g_EyePosition, skybox shaders) stay in sync with the animation
    this->m_currentEye = sample.eye;
    this->m_currentCenter = sample.center;
    this->m_currentUp = sample.up;
    this->m_currentZoom = sample.zoom;
    this->m_lookat = glm::lookAt (this->m_currentEye, this->m_currentCenter, this->m_currentUp);

    // camera path fov/zoom channels drive both projections; legacy paths fall
    // back to the scene fov and zoom 1.0. 2D and 3D use different projection
    // builders, but the zoom channel is shared by Wallpaper Engine.
    if (this->m_isOrthogonal) {
	this->updateOrthogonalProjection ();
    } else {
	this->updatePerspectiveProjection (sample.fov, sample.zoom);
    }
}

Camera::~Camera () = default;

const glm::vec3& Camera::getCenter () const { return this->m_currentCenter; }

const glm::vec3& Camera::getEye () const { return this->m_currentEye; }

const glm::vec3& Camera::getUp () const { return this->m_currentUp; }

const glm::mat4& Camera::getProjection () const { return this->m_projection; }

const glm::mat4& Camera::getLookAt () const { return this->m_renderLookat; }

bool Camera::isOrthogonal () const { return this->m_isOrthogonal; }

bool Camera::isYFlipped () const { return this->m_isYFlipped; }

Wallpapers::CScene& Camera::getScene () const { return this->m_scene; }

float Camera::getWidth () const {
    // Callers use these values as the world region currently shown on screen
    // (mouse mapping, parallax), so 2D zoom has to affect them.
    return this->m_isOrthogonal ? this->m_width / this->getOrthogonalZoom () : this->m_width;
}

float Camera::getHeight () const {
    return this->m_isOrthogonal ? this->m_height / this->getOrthogonalZoom () : this->m_height;
}

float Camera::getFov () const { return this->m_camera.projection.fov->value->getFloat (); }

float Camera::getNearZ () const { return this->m_camera.projection.nearz->value->getFloat (); }

float Camera::getFarZ () const { return this->m_camera.projection.farz->value->getFloat (); }

float Camera::getZoom () const { return this->m_currentZoom; }

bool Camera::usesCameraPath () const {
    return !this->m_pathSuspended && !this->m_camera.paths.empty () && this->m_totalPathDuration > 0.0f;
}

bool Camera::usesCameraPathFor (const int objectId) const {
    return std::ranges::any_of (this->m_camera.paths, [objectId] (const CameraPathSource& source) {
	return source.objectId == objectId && !source.paths.empty ();
    });
}

bool Camera::hasCameraObjectPath () const {
    return std::ranges::any_of (this->m_camera.paths, [] (const CameraPathSource& source) {
	return source.objectId.has_value () && !source.paths.empty ();
    });
}

void Camera::suspendCameraPath () { this->m_pathSuspended = true; }

void Camera::resumeCameraPath () {
    if (!this->m_pathSuspended) {
	return;
    }

    this->m_pathSuspended = false;
    this->m_pathStart = std::chrono::steady_clock::now ();
}

void Camera::setStaticTransforms (
    const glm::vec3& eye, const glm::vec3& center, const glm::vec3& up, const float zoom
) {
    // SceneScript documentation explicitly says not to mix static camera
    // transforms with camera paths. Paths keep ownership so interactive
    // scripts cannot fight the authored cinematic.
    if (this->usesCameraPath ()) {
	if (!this->m_pathConflictWarned) {
	    sLog.debug ("Ignoring SceneScript camera transforms because a camera path is active");
	    this->m_pathConflictWarned = true;
	}

	return;
    }

    this->m_currentEye = eye;
    this->m_currentCenter = center;

    if (glm::dot (up, up) > 0.000001f) {
	this->m_currentUp = glm::normalize (up);
    }

    // CameraTransforms.zoom is relative: values above 1 zoom in. It applies to
    // both projection modes (the helper scales the perspective axes too). A
    // camera path owns every channel and never reaches this point.
    if (zoom > 0.0f) {
	this->m_currentZoom = zoom;
    }

    this->m_lookat = glm::lookAt (this->m_currentEye, this->m_currentCenter, this->m_currentUp);
    this->m_renderLookat = this->m_lookat;

    if (this->m_isOrthogonal) {
	this->updateOrthogonalProjection ();
    } else {
	this->updatePerspectiveProjection (this->getFov (), this->m_currentZoom);
    }
}

void Camera::updateShake () {
    this->m_renderLookat = this->m_lookat;

    const auto& shake = this->m_camera.shake;

    if (shake.enabled == nullptr || shake.amplitude == nullptr || shake.roughness == nullptr || shake.speed == nullptr
	|| !shake.enabled->value->getBool ()) {
	return;
    }

    const float amplitude = std::max (0.0f, shake.amplitude->value->getFloat ());
    const float speed = std::max (0.0f, shake.speed->value->getFloat ());

    if (amplitude <= 0.0f || speed <= 0.0f) {
	return;
    }

    // 2D amplitude is authored as a percentage of the viewport height; 3D
    // amplitude is authored in world units, matching the small values used by
    // perspective projects.
    const float scale = this->m_isOrthogonal ? amplitude * 0.01f * this->m_height : amplitude;
    const float roughness = std::max (0.0f, shake.roughness->value->getFloat ());
    const float phase = this->m_scene.getTime () * speed;

    const glm::vec3 offset = {
	shakeAxis (phase, 1.7f, roughness) * scale,
	shakeAxis (phase, 9.3f, roughness) * scale,
	0.0f,
    };

    this->m_renderLookat = glm::translate (glm::mat4 (1.0f), offset) * this->m_lookat;
}

void Camera::refreshProjection () {
    if (this->m_isOrthogonal) {
	this->updateOrthogonalProjection ();
    } else {
	this->updatePerspectiveProjection (this->getFov (), this->m_currentZoom);
    }
}

void Camera::setFov (const float fov) {
    if (this->m_camera.projection.fov == nullptr || this->m_camera.projection.fov->value == nullptr
	|| !std::isfinite (fov)) {
	return;
    }

    const float clamped = glm::clamp (fov, 1.0f, 179.0f);

    // updateCameraFromObject() calls this every frame; avoid rewriting the
    // authored value and rebuilding the projection when nothing changed.
    if (std::abs (this->getFov () - clamped) <= 1e-6f) {
	return;
    }

    this->m_camera.projection.fov->value->update (clamped, DynamicValue::UpdateSource::Script);

    if (!this->m_isOrthogonal) {
	this->updatePerspectiveProjection (clamped, this->m_currentZoom);
    }
}

void Camera::setOrthogonalProjection (const float width, const float height) {
    this->m_width = width;
    this->m_height = height;
    this->m_isOrthogonal = true;
    this->m_isYFlipped = false;

    this->updateOrthogonalProjection ();
}

void Camera::updateOrthogonalProjection () {
    const float nearz = this->m_camera.projection.nearz->value->getFloat ();
    const float farz = this->m_camera.projection.farz->value->getFloat ();

    // The authored eye is the projection's fixed origin. Camera paths and
    // SceneScript move m_currentEye relative to it; using the animated eye here
    // would make the 2D view jump whenever a window resize rebuilds the
    // projection (and would double-apply the camera translation each tick).
    this->m_projection = CameraProjection::buildOrthogonalProjection (
	this->m_width, this->m_height, nearz, farz, this->m_camera.configuration.eye, this->getOrthogonalZoom ()
    );
}

float Camera::getOrthogonalZoom () const { return this->m_currentZoom > 0.0f ? this->m_currentZoom : 1.0f; }

void Camera::setPerspectiveProjection (const float width, const float height, const bool flipY) {
    this->m_width = width;
    this->m_height = height;
    this->m_isOrthogonal = false;
    this->m_isYFlipped = flipY;

    this->updatePerspectiveProjection (this->getFov (), this->m_currentZoom);
}

void Camera::updatePerspectiveProjection (const float fov, const float zoom) {
    const float aspect = this->m_height > 0.0f ? this->m_width / this->m_height : 1.0f;

    this->m_projection = CameraProjection::buildPerspectiveProjection (
	fov, aspect, this->getNearZ (), this->getFarZ (), this->m_isYFlipped, zoom
    );
}
