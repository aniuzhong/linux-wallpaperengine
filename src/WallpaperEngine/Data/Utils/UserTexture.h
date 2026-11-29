#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace WallpaperEngine::Data::Utils {
/**
 * Registry for textures loaded from files outside the wallpaper's asset
 * container (currently user shortcut icons).
 *
 * Texture names are resolved by TextureCache without consulting the asset
 * locator, so parsers must never turn a project-controlled string into a file
 * path. They register the trusted path here instead and store the returned
 * opaque token in the material/object data. The token has no relation to the
 * path, so a wallpaper cannot reference an arbitrary local file even if it
 * knows the token format.
 */
class UserTextureRegistry {
public:
    static constexpr std::string_view Prefix = "@usertexture:";

    /** Registers a trusted file path and returns its opaque texture name. */
    [[nodiscard]] static std::string registerFile (std::string path);

    /** Resolves a texture name previously returned by registerFile(). */
    [[nodiscard]] static std::optional<std::string> resolve (std::string_view textureName);

    /** @return true when the name uses the internal user-texture format. */
    [[nodiscard]] static bool isUserTexture (std::string_view textureName);
};
} // namespace WallpaperEngine::Data::Utils
