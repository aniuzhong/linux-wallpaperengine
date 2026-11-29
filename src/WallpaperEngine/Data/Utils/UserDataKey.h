#pragma once

#include <filesystem>
#include <string>
#include <utility>

namespace WallpaperEngine::Data::Utils {
/**
 * Turns arbitrary project metadata into a stable, filesystem-safe key.
 *
 * Per-wallpaper user data (shortcuts, storage, ...) is stored in a file named
 * after this key. ASCII letters, digits, '-', '_', '.' and non-ASCII UTF-8
 * bytes are kept; whitespace becomes '-' and other ASCII punctuation becomes
 * '_'. Keeping UTF-8 bytes means wallpapers named in non-Latin scripts get
 * distinct keys instead of colliding on a run of underscores. Leading/trailing
 * dots and dashes are removed so the result can never become "." / ".." or an
 * absolute-looking path component.
 */
[[nodiscard]] inline std::string sanitizeUserDataKey (std::string value) {
    std::string result;
    result.reserve (value.size ());

    for (const unsigned char character : value) {
	const bool isAsciiAlphanumeric = (character >= 'a' && character <= 'z')
	    || (character >= 'A' && character <= 'Z') || (character >= '0' && character <= '9');

	if (isAsciiAlphanumeric || character == '-' || character == '_' || character == '.' || character >= 0x80) {
	    result.push_back (static_cast<char> (character));
	} else if (
	    character == ' ' || character == '\t' || character == '\n' || character == '\r' || character == '\f'
	    || character == '\v'
	) {
	    result.push_back ('-');
	} else {
	    result.push_back ('_');
	}
    }

    while (!result.empty () && (result.front () == '.' || result.front () == '-')) {
	result.erase (result.begin ());
    }

    while (!result.empty () && (result.back () == '.' || result.back () == '-')) {
	result.pop_back ();
    }

    if (result == "." || result == "..") {
	result.clear ();
    }

    return result;
}

/**
 * Derives the user-data key from the project location that was actually
 * loaded. Workshop items use their numeric folder id; local projects use
 * their folder name. Package/video projects use their parent folder.
 *
 * Returns an empty string when the path does not contain a usable component;
 * callers fall back to the declared workshop id or title.
 */
[[nodiscard]] inline std::string userDataKeyFromPath (const std::string& sourcePath) {
    if (sourcePath.empty ()) {
	return {};
    }

    const std::filesystem::path path (sourcePath);
    std::string name = path.filename ().string ();

    if (name.empty () || name == "." || name == ".." || name == "project.json" || name == "scene.pkg"
	|| name == "gifscene.pkg") {
	name = path.parent_path ().filename ().string ();
    }

    return sanitizeUserDataKey (std::move (name));
}
} // namespace WallpaperEngine::Data::Utils
