#include "Virtual.h"

#include "WallpaperEngine/Assets/AssetLoadException.h"

#include <cstring>
#include <iterator>

using namespace WallpaperEngine::FileSystem;
using namespace WallpaperEngine::FileSystem::Adapters;

ReadStreamSharedPtr VirtualAdapter::open (const std::filesystem::path& path) const {
    const auto file = this->files.find (path);

    if (file == this->files.end ()) {
	throw std::filesystem::filesystem_error ("Cannot find file", path, std::error_code ());
    }

    // Each open gets an independent stream. Virtual files are read repeatedly
    // (the HDR bloom chain compiles its patched shader once per pass), so
    // sharing one stream would leave later readers at EOF.
    const std::string& contents = file->second;
    auto buffer = std::make_unique<char[]> (contents.size ());
    std::memcpy (buffer.get (), contents.data (), contents.size ());

    return std::make_shared<MemoryStream> (std::move (buffer), contents.size ());
}

bool VirtualAdapter::exists (const std::filesystem::path& path) const { return this->files.contains (path); }

std::filesystem::path VirtualAdapter::physicalPath (const std::filesystem::path& path) const {
    throw std::filesystem::filesystem_error ("Virtual adapter does not support realpath", path, std::error_code ());
}

void VirtualAdapter::add (const std::filesystem::path& path, const char* data) { this->add (path, std::string (data)); }

void VirtualAdapter::add (const std::filesystem::path& path, const JSON& data) { this->add (path, data.dump ()); }

void VirtualAdapter::add (const std::filesystem::path& path, const std::string& data) {
    this->files.insert_or_assign (path, data);
}

void VirtualAdapter::add (const std::filesystem::path& path, MemoryStreamSharedPtr stream) {
    if (stream == nullptr) {
	this->files.insert_or_assign (path, std::string ());
	return;
    }

    std::string contents;
    contents.assign (std::istreambuf_iterator<char> (*stream), std::istreambuf_iterator<char> ());
    this->files.insert_or_assign (path, std::move (contents));
}

bool VirtualFactory::handlesMountpoint (const std::filesystem::path& path) const { return path.string () == "virtual"; }

AdapterSharedPtr VirtualFactory::create (const std::filesystem::path& path) const {
    return std::make_unique<VirtualAdapter> ();
}
