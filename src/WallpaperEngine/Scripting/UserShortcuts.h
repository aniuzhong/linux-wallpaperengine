#pragma once

#include "WallpaperEngine/Data/JSON.h"

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace WallpaperEngine::Data::Model {
struct Project;
}

namespace WallpaperEngine::Scripting {
/**
 * One user-configured shortcut entry.
 *
 * This is the Linux equivalent of the target the user picks in Wallpaper
 * Engine's "User shortcut" settings dialog. `type` mirrors the four official
 * kinds: open a file, open a directory, open a website or run a command.
 *
 * Commands are stored as an executable plus arguments so they can be executed
 * directly, without a shell. Legacy entries that contain a full command line
 * are split when loaded. Shell syntax (pipes, &&, ~ expansion) is therefore
 * intentionally not interpreted.
 */
struct UserShortcut {
    enum class Type { File, Directory, Web, Command };

    Type type = Type::Command;
    /** File/directory target */
    std::string path;
    /** Website target */
    std::string url;
    /** Executable for Type::Command */
    std::string command;
    /** Arguments passed to Type::Command */
    std::vector<std::string> arguments;
    /** Optional display name (WE uses the file/app/URL label) */
    std::string name;
    /** Optional icon file; rendered into usershortcut texture bindings */
    std::string icon;

    /** Label exposed to SceneScript as `applyUserProperties.<key>.file`. */
    [[nodiscard]] std::string displayLabel () const;

    /** Fully-resolved argv, including `xdg-open` for file/directory/website. */
    [[nodiscard]] std::vector<std::string> commandLine () const;
};

/**
 * Per-wallpaper user shortcut configuration.
 *
 * Wallpaper Engine stores desktop shortcuts as user properties configured in
 * its settings UI; on Linux there is no such UI, so the user mapping lives in
 * a JSON file instead:
 *
 *   $XDG_CONFIG_HOME/linux-wallpaperengine/shortcuts/<key>.json
 *   (falling back to ~/.config)
 *
 * `<key>` is the trusted, filesystem-safe project key derived from the loaded
 * project path (see Project::userDataKey), never the untrusted `workshopid`
 * field from project.json.
 *
 * Entries use the same target kinds as Wallpaper Engine:
 *
 *   {
 *       "shortcut1": {
 *           "type": "command",
 *           "command": "steam",
 *           "arguments": ["-applaunch", "123"],
 *           "name": "Steam",
 *           "icon": "/usr/share/icons/hicolor/256x256/apps/steam.png"
 *       },
 *       "shortcut2": {
 *           "type": "web",
 *           "url": "https://example.com"
 *       },
 *       "shortcut3": { "type": "file", "path": "/home/user/notes.txt" },
 *       "shortcut4": { "type": "directory", "path": "/home/user" }
 *   }
 *
 * `arguments` also accepts a single shell-like string for convenience.
 * Legacy `{ "command": "..." }` / `{ "url": "..." }` entries are still
 * understood and migrated in memory. Icons must be raster images (PNG/JPEG);
 * they are resolved when the scene materials load, so changing an icon while
 * a wallpaper is running updates the label/visibility but needs a wallpaper
 * reload to replace the texture.
 *
 * Slot names without an entry are no-ops, matching Wallpaper Engine when the
 * user has not assigned anything.
 */
class UserShortcuts {
public:
    using ShortcutMap = std::map<std::string, UserShortcut>;
    using Revision = std::filesystem::file_time_type;

    /**
     * Returns the shortcuts configured for the given wallpaper. The file is
     * cached by key and reloaded automatically when its mtime changes.
     */
    [[nodiscard]] static const ShortcutMap& lookup (const Data::Model::Project& project);

    /**
     * Filesystem-safe per-wallpaper key. Never contains path separators, so a
     * malicious project cannot escape the shortcuts directory.
     */
    [[nodiscard]] static std::string keyFor (const Data::Model::Project& project);

    /** Revision of the configured file; used to refresh SceneScript state. */
    [[nodiscard]] static Revision revision (const Data::Model::Project& project);

    /**
     * Parses a material/object "usertextures" array and resolves
     * `type: "usershortcut"` entries to the icon configured for the project.
     */
    [[nodiscard]] static Data::Model::TextureMap
    resolveUserTextureMap (const Data::JSON::JSON& it, const Data::Model::Project& project);

    /**
     * Launches the given shortcut detached from the renderer.
     *
     * Commands are executed directly with execve (no shell); legacy entries
     * that contain a full command line are split when loaded. File/directory/
     * website targets are opened through xdg-open.
     *
     * @return false when the process could not be started at all.
     */
    [[nodiscard]] static bool launch (const UserShortcut& shortcut);
};
} // namespace WallpaperEngine::Scripting
