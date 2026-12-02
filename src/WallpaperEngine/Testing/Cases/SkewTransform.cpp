#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <glm/glm.hpp>

#include "WallpaperEngine/Data/Utils/SkewTransform.h"

using WallpaperEngine::Data::Utils::buildSkewTransform;
using WallpaperEngine::Data::Utils::SkewParams;

namespace {
glm::vec2 transformPoint (const glm::mat4& matrix, const glm::vec2& point) {
    const glm::vec4 result = matrix * glm::vec4 (point.x, point.y, 0.0f, 1.0f);
    return { result.x, result.y };
}
} // namespace

TEST_CASE ("Stock skew lifts the right edge for a vertex-mode right offset") {
    // 2348914357 "Space Journey": Radio Text uses left=0, right=1 on a
    // 214x92 layer. That is the size Wallpaper Engine feeds the skew shader,
    // producing its ~23.3 degree tilt.
    const glm::vec2 size = { 214.0f, 92.0f };
    const glm::mat4 matrix = buildSkewTransform (
	size, SkewParams { .left = 0.0f, .right = 1.0f, .top = 0.0f, .bottom = 0.0f, .valid = true }
    );

    const glm::vec2 left = transformPoint (matrix, { -size.x * 0.5f, 0.0f });
    const glm::vec2 right = transformPoint (matrix, { size.x * 0.5f, 0.0f });

    // The shader leaves the left edge untouched; the right edge moves up by
    // one layer height in local space (local -Y is screen up after the final
    // presentation flip).
    CHECK (left.y == Catch::Approx (0.0f));
    CHECK (right.y == Catch::Approx (-size.y));
    CHECK (left.x == Catch::Approx (-size.x * 0.5f));
    CHECK (right.x == Catch::Approx (size.x * 0.5f));
}

TEST_CASE ("Stock skew lifts the left edge for a vertex-mode left offset") {
    // Music Text uses left=1, right=0.
    const glm::vec2 size = { 214.0f, 92.0f };
    const glm::mat4 matrix = buildSkewTransform (
	size, SkewParams { .left = 1.0f, .right = 0.0f, .top = 0.0f, .bottom = 0.0f, .valid = true }
    );

    const glm::vec2 left = transformPoint (matrix, { -size.x * 0.5f, 0.0f });
    const glm::vec2 right = transformPoint (matrix, { size.x * 0.5f, 0.0f });

    CHECK (left.y == Catch::Approx (-size.y));
    CHECK (right.y == Catch::Approx (0.0f));
}

TEST_CASE ("Stock skew uses the unquantized layer aspect") {
    // The 64px-quantized FBO (256x128) would give a 26.6 degree shear; the
    // shader must see the real 214x92 box instead.
    const glm::mat4 matrix = buildSkewTransform (
	{ 214.0f, 92.0f }, SkewParams { .left = 0.0f, .right = 1.0f, .top = 0.0f, .bottom = 0.0f, .valid = true }
    );
    const glm::vec2 right = transformPoint (matrix, { 107.0f, 0.0f });

    CHECK (right.y == Catch::Approx (-92.0f));
}

TEST_CASE ("Stock skew applies the top and bottom horizontal offsets") {
    // Speed Bars in 2348914357 uses top=0.1, bottom=-0.12.
    const glm::vec2 size = { 303.0f, 134.0f };
    const glm::mat4 matrix = buildSkewTransform (
	size, SkewParams { .left = 0.0f, .right = 0.0f, .top = 0.1f, .bottom = -0.12f, .valid = true }
    );

    // v=0 / local top edge (-Y after the presentation flip) gets g_Top.
    const glm::vec2 top = transformPoint (matrix, { 0.0f, -size.y * 0.5f });
    const glm::vec2 bottom = transformPoint (matrix, { 0.0f, size.y * 0.5f });

    CHECK (top.x == Catch::Approx (size.x * 0.1f));
    CHECK (bottom.x == Catch::Approx (size.x * -0.12f));
}

TEST_CASE ("Invalid skew transforms leave the quad untouched") {
    const glm::vec2 size = { 214.0f, 92.0f };
    const glm::mat4 matrix = buildSkewTransform (size, SkewParams {});

    CHECK (matrix == glm::mat4 (1.0f));
}
