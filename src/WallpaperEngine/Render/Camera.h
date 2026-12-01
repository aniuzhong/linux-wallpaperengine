#pragma once

#include "WallpaperEngine/Render/Wallpapers/CScene.h"
#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include "WallpaperEngine/Data/Model/Wallpaper.h"

#include <chrono>

namespace WallpaperEngine::Render::Wallpapers {
class CScene;
}

namespace WallpaperEngine::Render {
using namespace WallpaperEngine::Data::Model;

class Camera {
public:
    Camera (Wallpapers::CScene& scene, const SceneData::Camera& camera);
    ~Camera ();

    void setOrthogonalProjection (const float width, const float height);
    void setPerspectiveProjection (float width, float height, bool flipY);
    /**
     * Applies a static camera transform from SceneScript or a camera layer.
     * Camera paths own the camera when present, so this is ignored while a
     * path is active.
     *
     * `zoom` is a relative zoom applied to both projections; 3D scenes also
     * use setFov() for the field of view itself.
     */
    void setStaticTransforms (const glm::vec3& eye, const glm::vec3& center, const glm::vec3& up, float zoom);
    /**
     * Updates the perspective field of view used by 3D scenes. 2D scenes use
     * CameraTransforms.zoom instead.
     */
    void setFov (float fov);
    /**
     * Rebuilds the projection matrix from the current near/far/fov values.
     * SceneScript can change nearz/farz at runtime; without this the cached
     * projection would keep using the values from setup until the next resize.
     */
    void refreshProjection ();
    /**
     * Advances the camera path animation (if the scene has camera paths) and
     * rebuilds the lookat from the interpolated eye/center/up.
     */
    void tick ();
    /**
     * Applies this frame's camera shake to the render-only view matrix.
     *
     * The logical eye/center/up stay untouched so input mapping, parallax and
     * SceneScript camera transforms never observe the shake offset.
     */
    void updateShake ();

    [[nodiscard]] bool usesCameraPath () const;
    /** Whether the loaded path belongs to the given CameraObject id. */
    [[nodiscard]] bool usesCameraPathFor (int objectId) const;
    /** Whether the loaded path comes from a CameraObject (not the top-level camera). */
    [[nodiscard]] bool hasCameraObjectPath () const;
    /** Temporarily hands camera control back to static/script transforms. */
    void suspendCameraPath ();
    /** Resumes the loaded path from its start. */
    void resumeCameraPath ();

    [[nodiscard]] const glm::vec3& getCenter () const;
    [[nodiscard]] const glm::vec3& getEye () const;
    [[nodiscard]] const glm::vec3& getUp () const;
    [[nodiscard]] const glm::mat4& getProjection () const;
    [[nodiscard]] const glm::mat4& getLookAt () const;
    [[nodiscard]] Wallpapers::CScene& getScene () const;
    [[nodiscard]] bool isOrthogonal () const;
    [[nodiscard]] bool isYFlipped () const;
    [[nodiscard]] float getWidth () const;
    [[nodiscard]] float getHeight () const;
    [[nodiscard]] float getFov () const;
    [[nodiscard]] float getNearZ () const;
    [[nodiscard]] float getFarZ () const;
    [[nodiscard]] float getZoom () const;

private:
    void updatePerspectiveProjection (float fov, float zoom);
    void updateOrthogonalProjection ();
    [[nodiscard]] float getOrthogonalZoom () const;

    float m_width;
    float m_height;
    bool m_isOrthogonal = false;
    bool m_isYFlipped = false;
    glm::mat4 m_projection = {};
    /** Static/path camera view, without shake. */
    glm::mat4 m_lookat = {};
    /** Render-only view matrix with camera shake applied. */
    glm::mat4 m_renderLookat = {};
    const SceneData::Camera& m_camera;
    Wallpapers::CScene& m_scene;

    /** camera path playback state, paths concatenate and loop */
    std::chrono::steady_clock::time_point m_pathStart;
    float m_totalPathDuration = 0.0f;
    bool m_pathSuspended = false;

    /** current eye/center/up/zoom, updated by paths or static script transforms */
    glm::vec3 m_currentEye;
    glm::vec3 m_currentCenter;
    glm::vec3 m_currentUp;
    float m_currentZoom = 1.0f;
    bool m_pathConflictWarned = false;
};
} // namespace WallpaperEngine::Render
