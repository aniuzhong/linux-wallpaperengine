#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>

#include "WallpaperEngine/Data/Model/Project.h"
#include "WallpaperEngine/Data/Model/Wallpaper.h"
#include "WallpaperEngine/Data/Utils/UserDataKey.h"
#include "WallpaperEngine/Data/Utils/UserTexture.h"
#include "WallpaperEngine/Scripting/UserShortcuts.h"

using namespace WallpaperEngine::Data::Model;
using namespace WallpaperEngine::Data::Utils;
using namespace WallpaperEngine::Scripting;

namespace {
class ScopedEnvironment {
public:
    ScopedEnvironment (const char* name, const std::string& value) : m_name (name) {
	const char* old = std::getenv (name);
	if (old != nullptr) {
	    m_old = old;
	}

	setenv (name, value.c_str (), 1);
    }

    ~ScopedEnvironment () {
	if (this->m_old.has_value ()) {
	    setenv (this->m_name.c_str (), this->m_old->c_str (), 1);
	} else {
	    unsetenv (this->m_name.c_str ());
	}
    }

private:
    std::string m_name;
    std::optional<std::string> m_old;
};

Project makeProject (const std::string& key) {
    Project result {};
    result.title = "Shortcut test";
    result.workshopId = "";
    result.userDataKey = key;
    return result;
}
} // namespace

TEST_CASE ("user shortcut config parses all official target kinds") {
    const auto suffix = std::to_string (std::chrono::steady_clock::now ().time_since_epoch ().count ());
    const std::filesystem::path base = std::filesystem::temp_directory_path () / ("lwe-shortcuts-" + suffix);
    const std::filesystem::path shortcuts = base / "linux-wallpaperengine" / "shortcuts";

    std::filesystem::create_directories (shortcuts);

    const std::string key = "shortcut-test-" + suffix;
    const std::filesystem::path icon = shortcuts / "test-icon.png";
    {
	std::ofstream iconFile (icon, std::ios::binary);
	iconFile << "not a real image";
    }

    {
	std::ofstream file (shortcuts / (key + ".json"));
	file << R"({
	    "shortcut1": { "type": "command", "command": "steam", "arguments": ["-applaunch", "123"], "name": "Steam" },
	    "shortcut2": { "type": "web", "url": "https://example.com" },
	    "shortcut3": { "type": "file", "path": "/home/user/notes.txt" },
	    "shortcut4": { "type": "directory", "path": "/home/user" },
	    "shortcut5": { "type": "command", "command": "mpv", "arguments": "--no-video --pause" },
	    "shortcut6": { "type": "command", "command": "player", "arguments": "one 'two three'", "icon": "test-icon.png" },
	    "legacyCommand": { "command": "steam -applaunch 456" },
	    "legacyUrl": { "url": "https://example.org" },
	    "invalid": { "type": "web" }
	})";
    }

    ScopedEnvironment environment ("XDG_CONFIG_HOME", base.string ());
    const Project project = makeProject (key);
    const auto& parsed = UserShortcuts::lookup (project);

    REQUIRE (parsed.size () == 8);

    const auto& command = parsed.at ("shortcut1");
    CHECK (command.type == UserShortcut::Type::Command);
    CHECK (command.command == "steam");
    const std::vector<std::string> expectedCommand = { "-applaunch", "123" };
    CHECK (command.arguments == expectedCommand);
    CHECK (command.displayLabel () == "Steam");

    const auto& web = parsed.at ("shortcut2");
    CHECK (web.type == UserShortcut::Type::Web);
    const std::vector<std::string> expectedWeb = { "xdg-open", "https://example.com" };
    CHECK (web.commandLine () == expectedWeb);

    const auto& file = parsed.at ("shortcut3");
    CHECK (file.type == UserShortcut::Type::File);
    CHECK (file.displayLabel () == "notes.txt");
    const std::vector<std::string> expectedFile = { "xdg-open", "/home/user/notes.txt" };
    CHECK (file.commandLine () == expectedFile);

    const auto& directory = parsed.at ("shortcut4");
    CHECK (directory.type == UserShortcut::Type::Directory);
    CHECK (directory.displayLabel () == "user");

    const auto& stringArguments = parsed.at ("shortcut5");
    CHECK (stringArguments.command == "mpv");
    const std::vector<std::string> expectedStringArguments = { "--no-video", "--pause" };
    CHECK (stringArguments.arguments == expectedStringArguments);

    const auto& explicitArguments = parsed.at ("shortcut6");
    const std::vector<std::string> expectedArguments = { "one", "two three" };
    CHECK (explicitArguments.arguments == expectedArguments);
    CHECK_FALSE (explicitArguments.icon.empty ());
    CHECK (explicitArguments.icon == icon.lexically_normal ().string ());

    const auto& legacy = parsed.at ("legacyCommand");
    CHECK (legacy.type == UserShortcut::Type::Command);
    CHECK (legacy.command == "steam");
    const std::vector<std::string> expectedLegacy = { "-applaunch", "456" };
    CHECK (legacy.arguments == expectedLegacy);

    CHECK (parsed.at ("legacyUrl").type == UserShortcut::Type::Web);

    std::filesystem::remove_all (base);
}

TEST_CASE ("user shortcut launch reports exec failures") {
    UserShortcut command;
    command.type = UserShortcut::Type::Command;
    command.command = "/bin/true";

    CHECK (UserShortcuts::launch (command));

    command.command = "linux-wallpaperengine-test-command-that-does-not-exist";
    CHECK_FALSE (UserShortcuts::launch (command));
}

TEST_CASE ("user data keys are derived from the trusted project path") {
    CHECK (userDataKeyFromPath ("/steam/workshop/content/431960/123456789") == "123456789");
    CHECK (userDataKeyFromPath ("/home/user/My Local Wallpaper") == "My-Local-Wallpaper");
    CHECK (userDataKeyFromPath ("/home/user/My Local Wallpaper/scene.pkg") == "My-Local-Wallpaper");
    CHECK (userDataKeyFromPath ("/home/user/My Local Wallpaper/project.json") == "My-Local-Wallpaper");

    const std::string traversal = userDataKeyFromPath ("../../evil");
    CHECK (traversal.find ('/') == std::string::npos);
    CHECK (traversal.find ('\\') == std::string::npos);
    CHECK_FALSE (traversal.empty ());

    // Non-Latin names must stay distinguishable instead of collapsing to a
    // run of underscores (byte vs. codepoint iteration).
    const std::string first = userDataKeyFromPath ("/home/user/我的壁纸");
    const std::string second = userDataKeyFromPath ("/home/user/测试壁纸");
    CHECK (first == "我的壁纸");
    CHECK (first != second);
}

TEST_CASE ("user texture tokens do not expose filesystem paths") {
    const std::string token = UserTextureRegistry::registerFile ("/tmp/shortcut-icon.png");

    CHECK (UserTextureRegistry::isUserTexture (token));
    CHECK (token.starts_with (UserTextureRegistry::Prefix));
    CHECK (token.find ("/tmp") == std::string::npos);

    const auto resolved = UserTextureRegistry::resolve (token);
    REQUIRE (resolved.has_value ());
    CHECK (*resolved == "/tmp/shortcut-icon.png");

    // The old @file: scheme must no longer be a valid way to load files.
    CHECK_FALSE (UserTextureRegistry::isUserTexture ("@file:/tmp/shortcut-icon.png"));
    CHECK_FALSE (UserTextureRegistry::resolve ("@file:/tmp/shortcut-icon.png").has_value ());
}

TEST_CASE ("user data keys cannot escape the shortcuts directory") {
    Project project = makeProject ("../../outside");
    const std::string key = UserShortcuts::keyFor (project);

    CHECK (key.find ('/') == std::string::npos);
    CHECK (key != ".");
    CHECK (key != "..");
    CHECK_FALSE (key.empty ());

    project.userDataKey = "";
    project.workshopId = "-12";
    project.title = "My Local Wallpaper";
    CHECK (UserShortcuts::keyFor (project) == "local-My-Local-Wallpaper");
}
