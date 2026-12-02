#pragma once

#include <glm/glm.hpp>

namespace WallpaperEngine::Data::Utils {
/**
 * Constants of Wallpaper Engine's stock `effects/skew` effect in its vertex
 * (MODE=1) form.
 *
 * WE evaluates the skew on the effect quad: the left/right edges are offset
 * vertically and the top/bottom edges horizontally, with the offsets measured
 * in layer pixels. The text effect chain cannot run that pass inside its
 * render target because a full-height offset would be clipped. Instead the
 * chain defers the last vertex pass and CText applies the same affine
 * transform when it composites the effect result.
 */
struct SkewParams {
    float left = 0.0f;
    float right = 0.0f;
    float top = 0.0f;
    float bottom = 0.0f;
    bool valid = false;
};

/**
 * Builds the local-space affine transform for a skew pass.
 *
 * `size` is the *logical* (unquantized) layer box in pixels; it drives the
 * shear slope. The returned matrix is meant to be post-multiplied onto the
 * composite model-view projection, i.e. `mvp * matrix`, because the quad's
 * local coordinates are centred on the layer origin. Callers may keep a
 * larger quantized FBO/quad while passing the live logical size here.
 *
 * The stock vertex shader works in WE's effect-quad space, where +Y points up
 * and +g_Left/+g_Right lift the corresponding edge. CText's glyph quad has +Y
 * pointing down (UV v=0 / glyph top is at -Y), so the Y shear term is negated
 * here. The translation terms keep the edge that the shader leaves untouched
 * (g_Left == 0 or g_Right == 0) at its original position.
 */
[[nodiscard]] inline glm::mat4 buildSkewTransform (const glm::vec2& size, const SkewParams& skew) {
    glm::mat4 result (1.0f);

    if (!skew.valid || size.x <= 0.0f || size.y <= 0.0f) {
	return result;
    }

    // x' = x + size.x * (top + (bottom - top) * yNorm) + cx
    // y' = y - size.y * (left + (right - left) * xNorm) - cy
    const float kx = size.x * (skew.bottom - skew.top) / size.y;
    const float ky = size.y * (skew.right - skew.left) / size.x;
    const float cx = size.x * (skew.top + skew.bottom) * 0.5f;
    const float cy = size.y * (skew.left + skew.right) * 0.5f;

    result[1][0] = kx;
    result[3][0] = cx;
    result[0][1] = -ky;
    result[3][1] = -cy;

    return result;
}
} // namespace WallpaperEngine::Data::Utils
