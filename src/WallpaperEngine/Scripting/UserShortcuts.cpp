#include "UserShortcuts.h"

#include "WallpaperEngine/Data/JSON.h"
#include "WallpaperEngine/Data/Model/Project.h"
#include "WallpaperEngine/Data/Parsers/TextureParser.h"
#include "WallpaperEngine/Data/Utils/UserDataKey.h"
#include "WallpaperEngine/Logging/Log.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <iterator>
#include <optional>
#include <string_view>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>

using namespace WallpaperEngine::Scripting;
using WallpaperEngine::Data::JSON::JSON;
using WallpaperEngine::Data::Model::Project;
using WallpaperEngine::Data::Model::TextureMap;
using WallpaperEngine::Data::Parsers::TextureParser;
using WallpaperEngine::Data::Utils::sanitizeUserDataKey;

extern char** environ;

namespace {
struct CachedShortcuts {
    UserShortcuts::Revision revision = UserShortcuts::Revision::min ();
    bool loaded = false;
    UserShortcuts::ShortcutMap shortcuts;
};

std::map<std::string, CachedShortcuts> shortcutCache;

std::filesystem::path shortcutsDirectory () {
    // XDG_CONFIG_HOME wins when set, otherwise follow the XDG default
    if (const char* xdg = std::getenv ("XDG_CONFIG_HOME"); xdg != nullptr && *xdg != '\0') {
	return std::filesystem::path (xdg) / "linux-wallpaperengine" / "shortcuts";
    }

    const char* home = std::getenv ("HOME");

    if (home == nullptr || *home == '\0') {
	return {};
    }

    return std::filesystem::path (home) / ".config" / "linux-wallpaperengine" / "shortcuts";
}

std::optional<std::string> stringField (const JSON& object, const char* key) {
    const auto it = object.find (key);

    if (it == object.end () || !it->is_string ()) {
	return std::nullopt;
    }

    return it->get<std::string> ();
}

/**
 * Splits a command-argument string using shell-like quoting, without any
 * shell expansion. This mirrors Wallpaper Engine's "arguments" field while
 * still accepting a single string in the config file.
 */
bool splitArguments (std::string_view input, std::vector<std::string>& output) {
    std::string current;
    bool tokenStarted = false;
    bool inSingleQuote = false;
    bool inDoubleQuote = false;
    bool escaped = false;

    for (const char character : input) {
	if (escaped) {
	    current.push_back (character);
	    escaped = false;
	    tokenStarted = true;
	    continue;
	}

	if (inSingleQuote) {
	    if (character == '\'') {
		inSingleQuote = false;
	    } else {
		current.push_back (character);
	    }

	    tokenStarted = true;
	    continue;
	}

	if (inDoubleQuote) {
	    if (character == '"') {
		inDoubleQuote = false;
	    } else if (character == '\\') {
		escaped = true;
	    } else {
		current.push_back (character);
	    }

	    tokenStarted = true;
	    continue;
	}

	if (character == '\'') {
	    inSingleQuote = true;
	    tokenStarted = true;
	} else if (character == '"') {
	    inDoubleQuote = true;
	    tokenStarted = true;
	} else if (character == '\\') {
	    escaped = true;
	    tokenStarted = true;
	} else if (std::isspace (static_cast<unsigned char> (character))) {
	    if (tokenStarted) {
		output.push_back (current);
		current.clear ();
		tokenStarted = false;
	    }
	} else {
	    current.push_back (character);
	    tokenStarted = true;
	}
    }

    if (escaped || inSingleQuote || inDoubleQuote) {
	return false;
    }

    if (tokenStarted) {
	output.push_back (current);
    }

    return true;
}

/**
 * Resolves a bare command name through PATH in the parent process. Doing this
 * before forking lets the renderer report "not found" synchronously and keeps
 * the child limited to async-signal-safe calls (execve, not execvp).
 */
std::string resolveExecutable (const std::string& command) {
    if (command.empty ()) {
	return {};
    }

    if (command.find ('/') != std::string::npos) {
	return command;
    }

    const char* path = std::getenv ("PATH");

    if (path == nullptr || *path == '\0') {
	path = "/usr/local/bin:/usr/bin:/bin";
    }

    const std::string_view value (path);
    std::size_t start = 0;

    while (start <= value.size ()) {
	const std::size_t end = value.find (':', start);
	const std::size_t length = end == std::string_view::npos ? value.size () - start : end - start;
	std::string directory (value.substr (start, length));

	if (directory.empty ()) {
	    directory = ".";
	}

	const std::filesystem::path candidate = std::filesystem::path (directory) / command;

	if (access (candidate.c_str (), X_OK) == 0) {
	    return candidate.string ();
	}

	if (end == std::string_view::npos) {
	    break;
	}

	start = end + 1;
    }

    return {};
}

bool parseArguments (const JSON& object, std::vector<std::string>& arguments) {
    const auto it = object.find ("arguments");

    if (it == object.end () || it->is_null ()) {
	return true;
    }

    if (it->is_string ()) {
	return splitArguments (it->get<std::string> (), arguments);
    }

    if (it->is_array ()) {
	for (const auto& value : *it) {
	    if (!value.is_string ()) {
		return false;
	    }

	    arguments.push_back (value.get<std::string> ());
	}

	return true;
    }

    return false;
}

UserShortcuts::ShortcutMap loadShortcuts (const std::filesystem::path& file) {
    UserShortcuts::ShortcutMap result;

    // no config for this wallpaper: the shortcut slots simply stay no-ops
    std::ifstream input (file);

    if (!input.good ()) {
	return result;
    }

    try {
	const JSON data = JSON::parse (input);

	if (!data.is_object ()) {
	    sLog.error ("Shortcuts file ", file, " must contain a JSON object");
	    return result;
	}

	for (auto entry = data.begin (); entry != data.end (); ++entry) {
	    if (!entry.value ().is_object ()) {
		sLog.error ("Shortcuts file ", file, ": entry \"", entry.key (), "\" must be an object, skipping");
		continue;
	    }

	    const auto& object = entry.value ();
	    UserShortcut shortcut;

	    std::string type;

	    if (const auto typeValue = stringField (object, "type"); typeValue.has_value ()) {
		type = *typeValue;
		std::ranges::transform (type, type.begin (), [] (const unsigned char character) {
		    return static_cast<char> (std::tolower (character));
		});
	    }

	    if (const auto name = stringField (object, "name"); name.has_value () && !name->empty ()) {
		shortcut.name = *name;
	    } else if (const auto label = stringField (object, "label"); label.has_value () && !label->empty ()) {
		shortcut.name = *label;
	    }

	    if (const auto icon = stringField (object, "icon"); icon.has_value () && !icon->empty ()) {
		std::filesystem::path iconPath (*icon);

		if (iconPath.is_relative ()) {
		    iconPath = file.parent_path () / iconPath;
		}

		std::error_code error;

		if (std::filesystem::is_regular_file (iconPath, error)) {
		    shortcut.icon = iconPath.lexically_normal ().string ();
		} else {
		    sLog.error (
			"Shortcuts file ", file, ": icon \"", *icon, "\" for entry \"", entry.key (),
			"\" does not exist"
		    );
		}
	    }

	    if (!parseArguments (object, shortcut.arguments)) {
		sLog.error ("Shortcuts file ", file, ": entry \"", entry.key (), "\" has invalid arguments");
		continue;
	    }

	    const auto path = stringField (object, "path");
	    const auto url = stringField (object, "url");
	    const auto command = stringField (object, "command");

	    if (type.empty ()) {
		// Legacy entries wrote either a shell command or a URL. A command
		// was a full command line, so split it into executable + arguments.
		if (command.has_value () && !command->empty ()) {
		    shortcut.type = UserShortcut::Type::Command;

		    if (shortcut.arguments.empty ()) {
			std::vector<std::string> tokens;

			if (!splitArguments (*command, tokens) || tokens.empty ()) {
			    sLog.error (
				"Shortcuts file ", file, ": entry \"", entry.key (), "\" has an invalid command"
			    );
			    continue;
			}

			shortcut.command = tokens.front ();
			shortcut.arguments.assign (tokens.begin () + 1, tokens.end ());
		    } else {
			shortcut.command = *command;
		    }
		} else if (url.has_value () && !url->empty ()) {
		    shortcut.type = UserShortcut::Type::Web;
		    shortcut.url = *url;
		} else if (path.has_value () && !path->empty ()) {
		    shortcut.type = UserShortcut::Type::File;
		    shortcut.path = *path;
		} else {
		    sLog.error (
			"Shortcuts file ", file, ": entry \"", entry.key (), "\" has no type, command, url or path"
		    );
		    continue;
		}
	    } else if (type == "command") {
		if (!command.has_value () || command->empty ()) {
		    sLog.error (
			"Shortcuts file ", file, ": entry \"", entry.key (), "\" is a command but has no command"
		    );
		    continue;
		}

		shortcut.type = UserShortcut::Type::Command;
		shortcut.command = *command;
	    } else if (type == "web") {
		if (!url.has_value () || url->empty ()) {
		    sLog.error ("Shortcuts file ", file, ": entry \"", entry.key (), "\" is a website but has no url");
		    continue;
		}

		shortcut.type = UserShortcut::Type::Web;
		shortcut.url = *url;
	    } else if (type == "file" || type == "directory") {
		if (!path.has_value () || path->empty ()) {
		    sLog.error (
			"Shortcuts file ", file, ": entry \"", entry.key (), "\" is a ", type, " but has no path"
		    );
		    continue;
		}

		shortcut.type = type == "file" ? UserShortcut::Type::File : UserShortcut::Type::Directory;
		shortcut.path = *path;
	    } else {
		sLog.error ("Shortcuts file ", file, ": entry \"", entry.key (), "\" has unknown type \"", type, "\"");
		continue;
	    }

	    result.emplace (entry.key (), std::move (shortcut));
	}
    } catch (const std::exception& e) {
	sLog.error ("Cannot parse shortcuts file ", file, ": ", e.what ());
    }

    return result;
}
} // namespace

std::string UserShortcuts::keyFor (const Project& project) {
    std::string key = sanitizeUserDataKey (project.userDataKey);

    if (key.empty () && !project.workshopId.empty () && project.workshopId.front () != '-'
	&& std::ranges::all_of (project.workshopId, [] (const unsigned char character) {
	       return character >= '0' && character <= '9';
	   })) {
	key = project.workshopId;
    }

    if (key.empty ()) {
	const std::string titleKey = sanitizeUserDataKey (project.title);
	key = titleKey.empty () ? "local-unknown" : "local-" + titleKey;
    }

    return key;
}

TextureMap UserShortcuts::resolveUserTextureMap (const JSON& it, const Project& project) {
    return TextureParser::parseUserTextureMap (it, [&project] (const std::string& name) -> std::string {
	const auto& shortcuts = UserShortcuts::lookup (project);
	const auto shortcut = shortcuts.find (name);

	return shortcut == shortcuts.end () ? std::string {} : shortcut->second.icon;
    });
}

UserShortcuts::Revision UserShortcuts::revision (const Project& project) {
    const std::string key = keyFor (project);
    const std::filesystem::path directory = shortcutsDirectory ();

    if (key.empty () || directory.empty ()) {
	return Revision::min ();
    }

    const std::filesystem::path file = directory / (key + ".json");
    std::error_code error;

    if (!std::filesystem::is_regular_file (file, error)) {
	return Revision::min ();
    }

    const Revision result = std::filesystem::last_write_time (file, error);

    return error ? Revision::min () : result;
}

const UserShortcuts::ShortcutMap& UserShortcuts::lookup (const Project& project) {
    static const ShortcutMap empty = {};

    const std::string key = keyFor (project);
    const std::filesystem::path directory = shortcutsDirectory ();

    if (key.empty () || directory.empty ()) {
	return empty;
    }

    const std::filesystem::path file = directory / (key + ".json");
    const Revision currentRevision = revision (project);

    auto [it, inserted] = shortcutCache.try_emplace (key);

    if (!inserted && it->second.loaded && it->second.revision == currentRevision) {
	return it->second.shortcuts;
    }

    it->second.shortcuts = loadShortcuts (file);
    it->second.revision = currentRevision;
    it->second.loaded = true;

    if (!it->second.shortcuts.empty ()) {
	sLog.out ("Loaded ", it->second.shortcuts.size (), " user shortcut(s) for wallpaper ", key, " from ", file);
    }

    return it->second.shortcuts;
}

std::string UserShortcut::displayLabel () const {
    if (!this->name.empty ()) {
	return this->name;
    }

    switch (this->type) {
	case Type::File:
	case Type::Directory:
	    {
		const std::filesystem::path value (this->path);
		std::string label = value.filename ().string ();

		if (label.empty ()) {
		    label = value.parent_path ().filename ().string ();
		}

		return label.empty () ? this->path : label;
	    }
	case Type::Web:
	    return this->url;
	case Type::Command:
	    {
		std::string label = this->command;

		for (const auto& argument : this->arguments) {
		    label += ' ';
		    label += argument;
		}

		return label;
	    }
    }

    return {};
}

std::vector<std::string> UserShortcut::commandLine () const {
    std::vector<std::string> result;

    switch (this->type) {
	case Type::File:
	case Type::Directory:
	case Type::Web:
	    result.push_back ("xdg-open");
	    result.push_back (this->type == Type::Web ? this->url : this->path);
	    break;
	case Type::Command:
	    if (this->command.empty ()) {
		return {};
	    }

	    result.push_back (this->command);
	    result.insert (result.end (), this->arguments.begin (), this->arguments.end ());
	    break;
    }

    return result;
}

bool UserShortcuts::launch (const UserShortcut& shortcut) {
    const std::vector<std::string> args = shortcut.commandLine ();

    if (args.empty ()) {
	sLog.error ("openUserShortcut: shortcut has no executable or target");
	return false;
    }

    const std::string executable = resolveExecutable (args.front ());

    if (executable.empty ()) {
	sLog.error ("openUserShortcut: executable not found: ", args.front ());
	return false;
    }

    std::vector<char*> argv;
    argv.reserve (args.size () + 1);

    argv.push_back (const_cast<char*> (executable.c_str ()));

    for (auto it = std::next (args.begin ()); it != args.end (); ++it) {
	argv.push_back (const_cast<char*> (it->c_str ()));
    }

    argv.push_back (nullptr);

    // The pipe reports an exec failure synchronously: it is close-on-exec, so
    // a successful exec leaves the read end at EOF; a failed one writes errno.
    int errorPipe[2] = { -1, -1 };

    if (pipe (errorPipe) != 0) {
	sLog.error ("openUserShortcut: pipe failed, cannot launch ", args.front ());
	return false;
    }

    if (fcntl (errorPipe[1], F_SETFD, FD_CLOEXEC) < 0) {
	close (errorPipe[0]);
	close (errorPipe[1]);
	sLog.error ("openUserShortcut: cannot configure exec pipe, cannot launch ", args.front ());
	return false;
    }

    // Double fork: the intermediate child is reaped here, the actual process
    // is reparented to init. This keeps the renderer from waiting on (or
    // reaping) the application it launched.
    const pid_t pid = fork ();

    if (pid < 0) {
	close (errorPipe[0]);
	close (errorPipe[1]);
	sLog.error ("openUserShortcut: fork failed, cannot launch ", args.front ());
	return false;
    }

    if (pid == 0) {
	close (errorPipe[0]);

	const pid_t grandchild = fork ();

	if (grandchild != 0) {
	    _exit (grandchild < 0 ? 1 : 0);
	}

	// Detach from the wallpaper's session so the app survives wallpaper shutdown.
	setsid ();

	// Do not leak the renderer's stdio into the launched application.
	const int devnull = open ("/dev/null", O_RDWR);

	if (devnull >= 0) {
	    dup2 (devnull, STDIN_FILENO);
	    dup2 (devnull, STDOUT_FILENO);
	    dup2 (devnull, STDERR_FILENO);

	    if (devnull > STDERR_FILENO) {
		close (devnull);
	    }
	}

	execve (argv[0], argv.data (), environ);

	const int error = errno;

	if (write (errorPipe[1], &error, sizeof (error)) < 0) {
	    // the parent will see EOF and fall back to the exit status
	}

	_exit (127);
    }

    close (errorPipe[1]);

    int status = 0;

    while (waitpid (pid, &status, 0) < 0) {
	if (errno != EINTR) {
	    close (errorPipe[0]);
	    sLog.error ("openUserShortcut: waitpid failed for ", args.front ());
	    return false;
	}
    }

    int execError = 0;
    std::size_t bytesRead = 0;

    while (bytesRead < sizeof (execError)) {
	const ssize_t result
	    = read (errorPipe[0], reinterpret_cast<char*> (&execError) + bytesRead, sizeof (execError) - bytesRead);

	if (result == 0) {
	    break;
	}

	if (result < 0) {
	    if (errno == EINTR) {
		continue;
	    }

	    close (errorPipe[0]);
	    sLog.error ("openUserShortcut: cannot read exec status for ", args.front ());
	    return false;
	}

	bytesRead += static_cast<std::size_t> (result);
    }

    close (errorPipe[0]);

    if (bytesRead == sizeof (execError)) {
	sLog.error ("openUserShortcut: cannot execute ", args.front (), ": ", std::strerror (execError));
	return false;
    }

    if (WIFEXITED (status) && WEXITSTATUS (status) == 0) {
	return true;
    }

    sLog.error ("openUserShortcut: cannot launch ", args.front ());
    return false;
}
