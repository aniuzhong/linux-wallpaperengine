#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "WallpaperEngine/Data/Utils/TextAnchor.h"

using namespace WallpaperEngine::Data::Utils;

namespace {
TextAnchorInput makeInput () {
    return TextAnchorInput {
	.contentSize = { 100.0f, 40.0f },
	.boxSize = { 200.0f, 100.0f },
	.padding = { 20.0f, 10.0f },
	.anchor = "none",
	.alignment = "center",
	.verticalAlignment = "center",
	.scale = { 2.0f, 1.0f, 1.0f },
	.topIsPositive = true,
    };
}
} // namespace

TEST_CASE ("centred text keeps the origin at the box centre") {
    const glm::vec3 offset = computeTextAnchorOffset (makeInput ());

    CHECK (offset.x == Catch::Approx (0.0f));
    CHECK (offset.y == Catch::Approx (0.0f));
}

TEST_CASE ("anchor none uses the alignment as the anchor edge") {
    TextAnchorInput input = makeInput ();

    input.alignment = "left";
    CHECK (computeTextAnchorOffset (input).x == Catch::Approx (160.0f));

    input.alignment = "right";
    CHECK (computeTextAnchorOffset (input).x == Catch::Approx (-160.0f));

    input.alignment = "center";
    input.verticalAlignment = "top";
    CHECK (computeTextAnchorOffset (input).y == Catch::Approx (40.0f));

    input.verticalAlignment = "bottom";
    CHECK (computeTextAnchorOffset (input).y == Catch::Approx (-40.0f));
}

TEST_CASE ("explicit anchors use the measured content") {
    TextAnchorInput input = makeInput ();

    input.anchor = "left";
    input.alignment = "right";
    CHECK (computeTextAnchorOffset (input).x == Catch::Approx (100.0f));

    input.anchor = "topright";
    const glm::vec3 offset = computeTextAnchorOffset (input);
    CHECK (offset.x == Catch::Approx (-100.0f));
    CHECK (offset.y == Catch::Approx (20.0f));
}

TEST_CASE ("capture-space anchors flip the vertical sign") {
    TextAnchorInput input = makeInput ();

    input.anchor = "top";
    input.topIsPositive = false;
    CHECK (computeTextAnchorOffset (input).y == Catch::Approx (-20.0f));

    input.anchor = "bottom";
    CHECK (computeTextAnchorOffset (input).y == Catch::Approx (20.0f));
}

TEST_CASE ("anchor offsets follow the layer scale and rounded padding") {
    TextAnchorInput input = makeInput ();

    input.alignment = "left";
    input.padding = { 20.4f, 10.0f };
    // Layout rounds padding before drawing; the anchor has to match it.
    CHECK (computeTextAnchorOffset (input).x == Catch::Approx (160.0f));

    input.scale = { 0.5f, 0.5f, 1.0f };
    CHECK (computeTextAnchorOffset (input).x == Catch::Approx (40.0f));
}
