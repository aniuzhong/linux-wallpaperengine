#pragma once

#include <nlohmann/json.hpp>

#include "WallpaperEngine/Assets/AssetLocator.h"
#include "WallpaperEngine/Data/JSON.h"
#include "WallpaperEngine/Data/Model/Project.h"

namespace WallpaperEngine::Data::Parsers {
using JSON = WallpaperEngine::Data::JSON::JSON;

using namespace WallpaperEngine::Assets;
using namespace WallpaperEngine::Data::Model;

/**
 * Parses a project file and returns an object representing it
 */
class ProjectParser {
public:
    /**
     * @param data Parsed project.json
     * @param container Asset locator for the project
     * @param sourcePath Path the project was loaded from. Used to derive a
     *        trusted, stable per-wallpaper user-data key.
     */
    static ProjectUniquePtr
    parse (const JSON& data, AssetLocatorUniquePtr container, const std::string& sourcePath = {});

private:
    static Project::Type parseType (const std::string& type);
    static Properties parseProperties (const std::optional<JSON>& data);
    static std::string
    makeUserDataKey (const std::string& sourcePath, const std::string& workshopId, const std::string& title);
};
} // namespace WallpaperEngine::Data::Parsers
