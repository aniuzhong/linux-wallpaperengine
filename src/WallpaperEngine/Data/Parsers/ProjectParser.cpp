#include <algorithm>
#include <cctype>

#include "ProjectParser.h"
#include "WallpaperEngine/Logging/Log.h"

#include "WallpaperParser.h"

#include "PropertyParser.h"
#include "WallpaperEngine/Data/Model/Wallpaper.h"
#include "WallpaperEngine/Data/Utils/UserDataKey.h"
#include "WallpaperEngine/FileSystem/Container.h"

using namespace WallpaperEngine::Data::Parsers;
using WallpaperEngine::Data::Utils::sanitizeUserDataKey;
using WallpaperEngine::Data::Utils::userDataKeyFromPath;

static int backgroundId = 0;

ProjectUniquePtr
ProjectParser::parse (const JSON& data, AssetLocatorUniquePtr container, const std::string& sourcePath) {
    const auto general = data.optional ("general");
    const auto workshopId = data.optional ("workshopid");
    auto actualWorkshopId = std::to_string (--backgroundId);

    // Legacy scene projects omit the type entirely. Recognise them by their
    // JSON scene file; other missing-type projects must not default to scene.
    std::string type;
    const auto typeIt = data.find ("type");

    if (typeIt != data.end () && !typeIt->is_null ()) {
	if (typeIt->is_string ()) {
	    type = typeIt->get<std::string> ();
	} else {
	    sLog.error ("Invalid project type: ", typeIt->dump ());
	}
    } else {
	const auto fileIt = data.find ("file");

	if (fileIt != data.end () && fileIt->is_string () && fileIt->get<std::string> ().ends_with (".json")) {
	    type = "scene";
	}
    }

    if (type.empty ()) {
	sLog.exception ("Project type missing and cannot be inferred from the main file");
    }

    if (workshopId.has_value ()) {
	if (workshopId->is_number ()) {
	    actualWorkshopId = std::to_string (workshopId->get<int> ());
	} else if (workshopId->is_string ()) {
	    actualWorkshopId = workshopId->get<std::string> ();
	} else {
	    sLog.error ("Invalid workshop id: ", workshopId->dump ());
	}
    }

    // lowercase for consistency
    std::ranges::transform (type, type.begin (), tolower);

    const std::string title = data.require<std::string> ("title", "Project title missing");

    auto result = std::make_unique<Project> (Project {
	.title = title,
	.type = parseType (type),
	.workshopId = actualWorkshopId,
	.userDataKey = makeUserDataKey (sourcePath, actualWorkshopId, title),
	.supportsAudioProcessing = general.has_value () && general.value ().optional ("supportsaudioprocessing", false),
	.properties = parseProperties (general),
	.assetLocator = std::move (container),
    });

    result->wallpaper = WallpaperParser::parse (data.require ("file", "Project's main file missing"), *result);

    return result;
}

Project::Type ProjectParser::parseType (const std::string& type) {
    if (type == "scene") {
	return Project::Type_Scene;
    }

    if (type == "video") {
	return Project::Type_Video;
    }

    if (type == "web") {
	return Project::Type_Web;
    }

    sLog.exception ("Unsupported project type ", type);
}

std::string ProjectParser::makeUserDataKey (
    const std::string& sourcePath, const std::string& workshopId, const std::string& title
) {
    // The loaded path is trusted (the user selected it); project.json is not.
    // Prefer it so a workshop item cannot claim another item's id or traverse
    // out of the shortcuts directory.
    std::string key = userDataKeyFromPath (sourcePath);

    if (key.empty () && !workshopId.empty () && workshopId.front () != '-'
	&& std::ranges::all_of (workshopId, [] (const unsigned char character) {
	       return character >= '0' && character <= '9';
	   })) {
	key = workshopId;
    }

    if (key.empty ()) {
	const std::string titleKey = sanitizeUserDataKey (title);
	key = titleKey.empty () ? "local-unknown" : "local-" + titleKey;
    }

    return key;
}

Properties ProjectParser::parseProperties (const std::optional<JSON>& data) {
    if (!data.has_value ()) {
	return {};
    }

    const auto properties = data.value ().optional ("properties");

    if (!properties.has_value ()) {
	return {};
    }

    Properties result = {};

    for (const auto& cur : properties.value ().items ()) {
	const auto& property = PropertyParser::parse (cur.value (), cur.key ());

	// ignore properties that failed, these are generally groups
	if (property == nullptr) {
	    continue;
	}

	result.emplace (cur.key (), property);
    }

    return result;
}
