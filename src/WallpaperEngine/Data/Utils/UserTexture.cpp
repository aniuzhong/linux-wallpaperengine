#include "UserTexture.h"

#include <cstdint>
#include <map>
#include <mutex>

using namespace WallpaperEngine::Data::Utils;

namespace {
std::mutex registryMutex;
std::map<std::string, std::string> pathToToken;
std::map<std::string, std::string> tokenToPath;
uint64_t nextToken = 1;
} // namespace

std::string UserTextureRegistry::registerFile (std::string path) {
    std::lock_guard lock (registryMutex);

    if (const auto existing = pathToToken.find (path); existing != pathToToken.end ()) {
	return existing->second;
    }

    const std::string token = std::string (Prefix) + std::to_string (nextToken++);

    pathToToken.emplace (path, token);
    tokenToPath.emplace (token, std::move (path));

    return token;
}

std::optional<std::string> UserTextureRegistry::resolve (std::string_view textureName) {
    std::lock_guard lock (registryMutex);
    const auto it = tokenToPath.find (std::string (textureName));

    if (it == tokenToPath.end ()) {
	return std::nullopt;
    }

    return it->second;
}

bool UserTextureRegistry::isUserTexture (std::string_view textureName) { return textureName.starts_with (Prefix); }
