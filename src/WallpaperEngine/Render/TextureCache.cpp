#include "TextureCache.h"

#include "AlbumTexture.h"
#include "WallpaperEngine/FileSystem/Container.h"

#include "CTexture.h"
#include "WallpaperEngine/Assets/AssetLoadException.h"
#include "WallpaperEngine/Render/Helpers/ContextAware.h"

#include "WallpaperEngine/Data/Model/Project.h"
#include "WallpaperEngine/Data/Parsers/TextureParser.h"
#include "WallpaperEngine/Data/Utils/UserTexture.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <stb_image.h>

using namespace WallpaperEngine::Render;
using namespace WallpaperEngine::FileSystem;
using namespace WallpaperEngine::Data::Parsers;
using namespace WallpaperEngine::Data::Assets;

namespace {
/**
 * A plain image file (shortcut icon) loaded outside the wallpaper's asset
 * container. Wallpaper Engine renders uploaded shortcut icons as textures;
 * this is the equivalent for user-selected application icons on Linux.
 */
class FileTexture final : public TextureProvider {
public:
    explicit FileTexture (const std::string& filename) {
	int width = 0;
	int height = 0;
	int channels = 0;
	stbi_uc* pixels = stbi_load (filename.c_str (), &width, &height, &channels, 4);

	if (pixels == nullptr) {
	    throw AssetLoadException (
		std::filesystem::filesystem_error ("Cannot load texture file", filename, std::error_code ())
	    );
	}

	glGenTextures (1, &this->m_textureId);
	glBindTexture (GL_TEXTURE_2D, this->m_textureId);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
	glTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);

	stbi_image_free (pixels);

	this->m_width = static_cast<uint32_t> (width);
	this->m_height = static_cast<uint32_t> (height);
	this->m_resolution = { static_cast<float> (width), static_cast<float> (height), static_cast<float> (width),
			       static_cast<float> (height) };
    }

    ~FileTexture () override {
	if (this->m_textureId != 0) {
	    glDeleteTextures (1, &this->m_textureId);
	}
    }

    [[nodiscard]] GLuint getTextureID (uint32_t) const override { return this->m_textureId; }
    [[nodiscard]] uint32_t getTextureWidth (uint32_t) const override { return this->m_width; }
    [[nodiscard]] uint32_t getTextureHeight (uint32_t) const override { return this->m_height; }
    [[nodiscard]] uint32_t getRealWidth () const override { return this->m_width; }
    [[nodiscard]] uint32_t getRealHeight () const override { return this->m_height; }
    [[nodiscard]] TextureFormat getFormat () const override { return TextureFormat_ARGB8888; }
    [[nodiscard]] uint32_t getFlags () const override { return 0; }
    [[nodiscard]] const std::vector<FrameSharedPtr>& getFrames () const override {
	static const std::vector<FrameSharedPtr> frames = {};
	return frames;
    }
    [[nodiscard]] const glm::vec4* getResolution () const override { return &this->m_resolution; }
    [[nodiscard]] bool isAnimated () const override { return false; }
    [[nodiscard]] uint32_t getSpritesheetCols () const override { return 0; }
    [[nodiscard]] uint32_t getSpritesheetRows () const override { return 0; }
    [[nodiscard]] uint32_t getSpritesheetFrames () const override { return 0; }
    [[nodiscard]] float getSpritesheetDuration () const override { return 0.0f; }
    [[nodiscard]] bool isReady () const override { return true; }
    void incrementUsageCount () const override { }
    void decrementUsageCount () const override { }
    void update () const override { }

private:
    GLuint m_textureId = 0;
    uint32_t m_width = 0;
    uint32_t m_height = 0;
    glm::vec4 m_resolution = {};
};
} // namespace

TextureCache::TextureCache (RenderContext& context) : Helpers::ContextAware (context) {
    // these textures are special cases, so make sure they're created only upon request
    this->m_currentThumbnail = std::make_shared<AlbumTexture> (this->getContext ());

#if !NDEBUG
    glObjectLabel (GL_TEXTURE, this->m_currentThumbnail->getTextureID (0), -1, "$mediaThumbnail");
#endif

    this->m_previousThumbnail = std::make_shared<AlbumTexture> (this->getContext ());

#if !NDEBUG
    glObjectLabel (GL_TEXTURE, this->m_previousThumbnail->getTextureID (0), -1, "$mediaPreviousThumbnail");
#endif

    // load the latest texture (if available)
    this->m_currentThumbnail->load ();

    // add these to the cache and return the right one
    this->store ("$mediaThumbnail", this->m_currentThumbnail);
    this->store ("$mediaPreviousThumbnail", this->m_previousThumbnail);

    this->m_mediaCallback = this->getContext ().getMediaSource ().addAlbumArtListener (
	[this] (const Media::MediaSource::MediaInfo& data) {
	    if (this->m_currentThumbnail->isReady ()) {
		// copy over pixel data and setup the new texture with the new data
		this->m_previousThumbnail->copyContents (*this->m_currentThumbnail);
	    }

	    // load the next image
	    this->m_currentThumbnail->load ();
	}
    );
}

TextureCache::~TextureCache () { this->m_mediaCallback (); }

std::shared_ptr<const TextureProvider> TextureCache::resolve (const std::string& filename) {
    if (const auto found = this->m_textureCache.find (filename); found != this->m_textureCache.end ()) {
	return found->second;
    }

    if (WallpaperEngine::Data::Utils::UserTextureRegistry::isUserTexture (filename)) {
	const auto path = WallpaperEngine::Data::Utils::UserTextureRegistry::resolve (filename);

	if (!path.has_value ()) {
	    throw AssetLoadException ("Unknown user texture", filename, std::error_code ());
	}

	auto texture = std::make_shared<FileTexture> (*path);

	this->store (filename, texture);

	return texture;
    }

    // search for the texture in all the different containers just in case
    for (const auto& project : this->getContext ().getApp ().getBackgrounds () | std::views::values) {
	try {
	    const auto contents = project->assetLocator->texture (filename);
	    auto stream = BinaryReader (contents);

	    // Create metadata loader lambda that captures the assetLocator
	    // so we need to construct the full path here
	    auto metadataLoader = [&project] (const std::string& metaFilename) -> std::string {
		std::filesystem::path fullPath = std::filesystem::path ("materials") / metaFilename;
		return project->assetLocator->readString (fullPath);
	    };

	    auto parsedTexture = TextureParser::parse (stream, filename, metadataLoader);
	    auto texture = std::make_shared<CTexture> (this->getContext (), std::move (parsedTexture));

#if !NDEBUG
	    glObjectLabel (GL_TEXTURE, texture->getTextureID (0), -1, filename.c_str ());
#endif

	    this->store (filename, texture);

	    return texture;
	} catch (AssetLoadException&) {
	    // ignored, this happens if we're looking at the wrong background
	}
    }

    // TODO: FILL IN WITH A CHECKERED PATTERN TEXTURE INSTEAD?
    throw AssetLoadException ("Cannot find file", filename, std::error_code ());
}

void TextureCache::store (const std::string& name, std::shared_ptr<const TextureProvider> texture) {
    this->m_textureCache.insert_or_assign (name, texture);
}
