#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <string>

#include "WallpaperEngine/Data/Builders/UserSettingBuilder.h"
#include "WallpaperEngine/Data/Model/Model.h"
#include "WallpaperEngine/Data/Model/Object.h"
#include "WallpaperEngine/Data/Utils/SceneSpace.h"
#include "WallpaperEngine/Data/Utils/SceneWorldScale.h"

using namespace WallpaperEngine::Data::Builders;
using namespace WallpaperEngine::Data::Model;
using namespace WallpaperEngine::Data::Utils;

namespace {
ObjectData makeObjectData (const int id, const char* name) {
    return ObjectData {
	.id = id,
	.name = name,
	.dependencies = {},
	.parent = std::nullopt,
	.origin = UserSettingBuilder::fromValue (glm::vec3 (0.0f)),
	.groupScale = UserSettingBuilder::fromValue (glm::vec3 (1.0f)),
	.groupAngles = UserSettingBuilder::fromValue (glm::vec3 (0.0f)),
	.groupVisible = UserSettingBuilder::fromValue (true),
	.solid = UserSettingBuilder::fromValue (true),
    };
}

ObjectUniquePtr makeText (const int id) {
    return std::make_unique<Text> (
	makeObjectData (id, "label"),
	TextData {
	    .text = UserSettingBuilder::fromValue (std::string ("text")),
	    .font = "",
	    .pointSize = UserSettingBuilder::fromValue (4.0f),
	    .size = glm::vec2 (100.0f, 40.0f),
	    .parallaxDepth = UserSettingBuilder::fromValue (glm::vec2 (0.25f)),
	    .scale = UserSettingBuilder::fromValue (glm::vec3 (1.0f)),
	    .color = UserSettingBuilder::fromValue (glm::vec3 (1.0f)),
	    .alpha = UserSettingBuilder::fromValue (1.0f),
	    .visible = UserSettingBuilder::fromValue (true),
	    .alignment = "center",
	    .verticalalign = "center",
	    .anchor = "none",
	    .padding = glm::vec2 (0.0f),
	    .effects = {},
	}
    );
}

ObjectUniquePtr makeImage (
    const int id, const glm::vec2& size, const bool fullscreen = false, const bool visible = true,
    const glm::vec3& scale = glm::vec3 (1.0f), const std::optional<glm::ivec2>& modelSize = std::nullopt
) {
    auto model = std::make_unique<ModelStruct> (ModelStruct {
	.filename = "models/test.json",
	.material = nullptr,
	.solidlayer = false,
	.fullscreen = fullscreen,
	.passthrough = false,
	.autosize = true,
	.nopadding = false,
	.width = modelSize.has_value () ? std::optional<int> (modelSize->x) : std::nullopt,
	.height = modelSize.has_value () ? std::optional<int> (modelSize->y) : std::nullopt,
	.puppet = std::nullopt,
    });

    return std::make_unique<Image> (
	makeObjectData (id, "mask"),
	ImageData {
	    .scale = UserSettingBuilder::fromValue (scale),
	    .angles = UserSettingBuilder::fromValue (glm::vec3 (0.0f)),
	    .visible = UserSettingBuilder::fromValue (visible),
	    .alpha = UserSettingBuilder::fromValue (1.0f),
	    .color = UserSettingBuilder::fromValue (glm::vec3 (1.0f)),
	    .alignment = "center",
	    .size = size,
	    .parallaxDepth = UserSettingBuilder::fromValue (glm::vec2 (0.25f)),
	    .colorBlendMode = UserSettingBuilder::fromValue (0),
	    .brightness = UserSettingBuilder::fromValue (1.0f),
	    .model = std::move (model),
	    .effects = {},
	    .animationLayers = {},
	    .copybackground = true,
	}
    );
}

ObjectList makeScene (
    const bool textFirst, const glm::vec2& maskSize, const bool fullscreen = false, const bool visible = true,
    const glm::vec3& scale = glm::vec3 (1.0f), const std::optional<glm::ivec2>& modelSize = std::nullopt
) {
    ObjectList objects = {};

    if (textFirst) {
	objects.push_back (makeText (1));
	objects.push_back (makeImage (2, maskSize, fullscreen, visible, scale, modelSize));
    } else {
	objects.push_back (makeImage (2, maskSize, fullscreen, visible, scale, modelSize));
	objects.push_back (makeText (1));
    }

    return objects;
}
} // namespace

TEST_CASE ("screen mask expands origins from the projection into the mask world") {
    // Space Journey: 1920x1080 projection, 2400x1350 cockpit drawn after the HUD.
    const auto result = computeSceneWorldScale (makeScene (true, { 2400.0f, 1350.0f }), 1920.0f, 1080.0f);

    CHECK (result.scale == Catch::Approx (1.25f));
    CHECK (result.maskObjectId == 2);
}

TEST_CASE ("oversized layers before the HUD are not screen masks") {
    const auto result = computeSceneWorldScale (makeScene (false, { 2400.0f, 1350.0f }), 1920.0f, 1080.0f);

    CHECK (result.scale == Catch::Approx (1.0f));
    CHECK (result.maskObjectId == -1);
}

TEST_CASE ("thin oversized strips do not define the mask world") {
    // 3420380809 has a 10000x200 decorative line after text; its height does
    // not cover the projection, so it must stay a normal layer.
    const auto result = computeSceneWorldScale (makeScene (true, { 10000.0f, 200.0f }), 1920.0f, 1080.0f);

    CHECK (result.scale == Catch::Approx (1.0f));
    CHECK (result.maskObjectId == -1);
}

TEST_CASE ("fullscreen layers never define the mask world") {
    const auto result = computeSceneWorldScale (makeScene (true, { 2400.0f, 1350.0f }, true), 1920.0f, 1080.0f);

    CHECK (result.scale == Catch::Approx (1.0f));
    CHECK (result.maskObjectId == -1);
}

TEST_CASE ("screen mask uses the rendered image extent") {
    // The detector has to see the same size CImage draws: authored size * scale.
    const auto result = computeSceneWorldScale (
	makeScene (true, { 2400.0f, 1350.0f }, false, true, glm::vec3 (1.25f)), 1920.0f, 1080.0f
    );

    CHECK (result.scale == Catch::Approx (1.5625f));
    CHECK (result.maskObjectId == 2);
}

TEST_CASE ("scaled effect overlays are not screen masks") {
    // 3803547930 draws a 2048x2048 water-ripple overlay scaled to cover a
    // 3840x2160 projection. Its authored texture is smaller than the canvas,
    // so it is an effect, not a frame whose alpha holes define the world.
    const auto result = computeSceneWorldScale (
	makeScene (true, { 2048.0f, 2048.0f }, false, true, glm::vec3 (2.1f, 1.2f, 1.0f)), 3840.0f, 2160.0f
    );

    CHECK (result.scale == Catch::Approx (1.0f));
    CHECK (result.maskObjectId == -1);
}

TEST_CASE ("screen mask falls back to the model size when size is omitted") {
    // Autosized images leave ImageData.size at zero; the model's width/height
    // is what CImage resolves at render time.
    const auto result = computeSceneWorldScale (
	makeScene (true, { 0.0f, 0.0f }, false, true, glm::vec3 (1.0f), glm::ivec2 (2400, 1350)), 1920.0f, 1080.0f
    );

    CHECK (result.scale == Catch::Approx (1.25f));
    CHECK (result.maskObjectId == 2);
}

TEST_CASE ("invisible layers never define the mask world") {
    const auto result = computeSceneWorldScale (makeScene (true, { 2400.0f, 1350.0f }, false, false), 1920.0f, 1080.0f);

    CHECK (result.scale == Catch::Approx (1.0f));
    CHECK (result.maskObjectId == -1);
}

TEST_CASE ("screen mask scale is clamped for malformed scenes") {
    const auto result = computeSceneWorldScale (makeScene (true, { 10000.0f, 10000.0f }), 1920.0f, 1080.0f);

    CHECK (result.scale == Catch::Approx (4.0f));
    CHECK (result.maskObjectId == 2);
}

TEST_CASE ("scene space maps authored origins and cursor between the same spaces") {
    const SceneSpace space = {
	.center = { 960.0f, 540.0f },
	.scale = 1.25f,
    };

    // Space Journey HUD origin 595,266 renders at 503.75,197.5; the cursor has
    // to invert the same transform so origin = cursorWorldPosition renders back
    // under the mouse.
    const glm::vec3 authored = { 595.0f, 266.0f, 3.0f };
    const glm::vec3 world = space.designToWorld (authored);

    CHECK (world.x == Catch::Approx (503.75f));
    CHECK (world.y == Catch::Approx (197.5f));
    CHECK (world.z == Catch::Approx (3.0f));

    const glm::vec3 roundTrip = space.worldToDesign (world);
    CHECK (roundTrip.x == Catch::Approx (authored.x));
    CHECK (roundTrip.y == Catch::Approx (authored.y));
    CHECK (roundTrip.z == Catch::Approx (authored.z));

    // Identity scenes must not perturb authored coordinates at all.
    const SceneSpace identity = { .center = { 960.0f, 540.0f }, .scale = 1.0f };
    const glm::vec3 untouched = identity.designToWorld (authored);
    CHECK (untouched.x == Catch::Approx (authored.x));
    CHECK (untouched.y == Catch::Approx (authored.y));
}
