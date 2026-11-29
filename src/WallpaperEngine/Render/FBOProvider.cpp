#include "FBOProvider.h"
#include <algorithm>
#include <cctype>
#include <gmpxx.h>

using namespace WallpaperEngine::Render;
using namespace WallpaperEngine::Data::Model;

FBOProvider::FBOProvider (const FBOProvider* parent) : m_parent (parent) { }

namespace {
/**
 * Effect files declare their fbos with a format string ("rgba8888" being the
 * default). Float targets need a renderable float texture; everything else
 * keeps the historical 8-bit format.
 */
TextureFormat fboFormatFromString (const std::string& format) {
    std::string lowered = format;

    std::ranges::transform (lowered, lowered.begin (), [] (unsigned char character) {
	return static_cast<char> (std::tolower (character));
    });

    if (lowered == "rgba16161616f" || lowered == "rgba16f" || lowered == "rgba1616f") {
	return TextureFormat_RGBA16161616f;
    }

    if (lowered == "rgb161616f" || lowered == "rgb16f" || lowered == "rgb1616f") {
	return TextureFormat_RGB161616f;
    }

    if (lowered == "rg1616f" || lowered == "rg16f") {
	return TextureFormat_RG1616f;
    }

    if (lowered == "r16f") {
	return TextureFormat_R16f;
    }

    return TextureFormat_ARGB8888;
}
}

std::shared_ptr<CFBO> FBOProvider::create (const FBO& base, uint32_t flags, const glm::vec2 size) {
    return this->m_fbos[base.name] = std::make_shared<CFBO> (
	       base.name, fboFormatFromString (base.format), flags, base.scale, size.x / base.scale,
	       size.y / base.scale, size.x / base.scale, size.y / base.scale
	   );
}

std::shared_ptr<CFBO> FBOProvider::create (
    const std::string& name, TextureFormat format, uint32_t flags, float scale, glm::vec2 realSize,
    glm::vec2 textureSize, bool withDepthBuffer
) {
    return this->m_fbos[name] = std::make_shared<CFBO> (
	       name, format, flags, scale, realSize.x, realSize.y, textureSize.x, textureSize.y, withDepthBuffer
	   );
}

std::shared_ptr<CFBO> FBOProvider::alias (const std::string& newName, const std::string& original) {
    return this->m_fbos[newName] = this->m_fbos[original];
}

std::shared_ptr<CFBO> FBOProvider::find (const std::string& name) const {
    if (const auto it = this->m_fbos.find (name); it != this->m_fbos.end ()) {
	return it->second;
    }

    if (this->m_parent == nullptr) {
	return nullptr;
    }

    return this->m_parent->find (name);
}