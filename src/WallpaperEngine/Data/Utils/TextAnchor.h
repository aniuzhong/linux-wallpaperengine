#pragma once

#include <cmath>
#include <string_view>

#include <glm/glm.hpp>

namespace WallpaperEngine::Data::Utils {
/**
 * Inputs for the text anchor offset. Kept as plain values so the anchoring
 * rules can be unit-tested without a font renderer or an OpenGL context.
 */
struct TextAnchorInput {
    /** Measured glyph content extent (excluding padding) */
    glm::vec2 contentSize = { 0.0f, 0.0f };
    /** Stable layout box extent (quantized, includes padding) */
    glm::vec2 boxSize = { 0.0f, 0.0f };
    /** Authored padding inside the layout box */
    glm::vec2 padding = { 0.0f, 0.0f };
    /** Authored anchor ("none" when WE did not set one) */
    std::string_view anchor = {};
    /** Horizontal alignment ("left"/"center"/"right") */
    std::string_view alignment = {};
    /** Vertical alignment ("top"/"center"/"bottom") */
    std::string_view verticalAlignment = {};
    /** Layer scale */
    glm::vec3 scale = { 1.0f, 1.0f, 1.0f };
    /** Whether positive local Y points up (2D compositor) or down (capture) */
    bool topIsPositive = true;
};

/**
 * Offset from the layer origin to the centre of the text quad.
 *
 * Explicit anchors use the measured content. When the scene does not author an
 * anchor (WE writes "none"), the alignment doubles as the anchor: a
 * left-aligned label starts at origin.x, a right-aligned one ends there. Those
 * alignment-derived anchors have to use the padded layout box, because the
 * glyphs are laid out against the box edge, not the measured content centre.
 */
[[nodiscard]] inline glm::vec3 computeTextAnchorOffset (const TextAnchorInput& input) {
    glm::vec3 result = { 0.0f, 0.0f, 0.0f };

    const auto contains = [] (const std::string_view value, const std::string_view needle) {
	return value.find (needle) != std::string_view::npos;
    };

    const bool anchorIsNone = input.anchor.empty () || input.anchor == "none";
    // TextLayout rounds padding before rasterizing; anchor math must match it.
    const glm::vec2 padding = {
	static_cast<float> (std::round (input.padding.x)),
	static_cast<float> (std::round (input.padding.y)),
    };

    const bool explicitLeft = contains (input.anchor, "left");
    const bool explicitRight = contains (input.anchor, "right");
    const bool alignmentLeft = anchorIsNone && input.alignment == "left";
    const bool alignmentRight = anchorIsNone && input.alignment == "right";

    if (explicitLeft) {
	result.x += input.contentSize.x * input.scale.x * 0.5f;
    } else if (explicitRight) {
	result.x -= input.contentSize.x * input.scale.x * 0.5f;
    } else if (alignmentLeft) {
	result.x += (input.boxSize.x * 0.5f - padding.x) * input.scale.x;
    } else if (alignmentRight) {
	result.x -= (input.boxSize.x * 0.5f - padding.x) * input.scale.x;
    }

    const bool explicitTop = contains (input.anchor, "top");
    const bool explicitBottom = contains (input.anchor, "bottom");
    const bool alignmentTop = anchorIsNone && input.verticalAlignment == "top";
    const bool alignmentBottom = anchorIsNone && input.verticalAlignment == "bottom";

    if (explicitTop) {
	result.y += (input.topIsPositive ? 1.0f : -1.0f) * input.contentSize.y * input.scale.y * 0.5f;
    } else if (explicitBottom) {
	result.y += (input.topIsPositive ? -1.0f : 1.0f) * input.contentSize.y * input.scale.y * 0.5f;
    } else if (alignmentTop) {
	result.y += (input.topIsPositive ? 1.0f : -1.0f) * (input.boxSize.y * 0.5f - padding.y) * input.scale.y;
    } else if (alignmentBottom) {
	result.y += (input.topIsPositive ? -1.0f : 1.0f) * (input.boxSize.y * 0.5f - padding.y) * input.scale.y;
    }

    return result;
}
} // namespace WallpaperEngine::Data::Utils
