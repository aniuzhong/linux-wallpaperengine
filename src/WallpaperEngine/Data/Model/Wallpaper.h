#pragma once

#include <memory>
#include <vector>

#include <glm/glm.hpp>
#include <utility>

#include "CameraPath.h"
#include "Object.h"
#include "Types.h"
#include "WallpaperEngine/Data/Utils/TypeCaster.h"

namespace WallpaperEngine::Data::Model {
using namespace WallpaperEngine::Data::Utils;

struct WallpaperData {
    std::string filename;
    Project& project;
};

class Wallpaper : public TypeCaster, public WallpaperData {
public:
    explicit Wallpaper (WallpaperData data) noexcept : TypeCaster (), WallpaperData (std::move (data)) { };
    ~Wallpaper () override = default;
};

class Video final : public Wallpaper {
public:
    explicit Video (WallpaperData data) noexcept : Wallpaper (std::move (data)) { }

    ~Video () override = default;
};

class Web final : public Wallpaper {
public:
    explicit Web (WallpaperData data) noexcept : Wallpaper (std::move (data)) { }

    ~Web () override = default;
};

struct SceneData {
    struct {
	UserSettingUniquePtr ambient;
	UserSettingUniquePtr skylight;
	UserSettingUniquePtr clear;
    } colors;
    /** Whether the backbuffer is cleared at the beginning of a frame */
    UserSettingUniquePtr clearEnabled;
    /**
     * Camera configuration
     */
    struct Camera {
	/** Enable fade effect */
	UserSettingUniquePtr fade;
	/** Used by the software to allow the users to preview the background or not? */
	bool preview;

	/**
	 * Bloom effect configuration
	 */
	struct {
	    /** If bloom is enabled or not */
	    UserSettingUniquePtr enabled;
	    /** Bloom's strength to pass onto the shader */
	    UserSettingUniquePtr strength;
	    /** Bloom's threshold to pass onto the shader */
	    UserSettingUniquePtr threshold;
	    /**
	     * Scene supports the HDR bloom tier. Wallpaper Engine uses this
	     * instead of the normal bloom chain when Ultra post-processing is
	     * selected; enabled/strength/threshold still describe the normal
	     * bloom for users without Ultra.
	     */
	    bool hdr = false;
	    /** Bloom tint shared by the normal and HDR chains (bloomtint) */
	    UserSettingUniquePtr tint;
	    /**
	     * HDR bloom parameters (scene.json bloomhdr* fields). They drive
	     * Wallpaper Engine's float-target mip chain (hdr_downsample/
	     * hdr_upsample materials) and are user-property aware, same as the
	     * standard bloom values.
	     */
	    UserSettingUniquePtr hdrStrength; /** bloomhdrstrength */
	    UserSettingUniquePtr hdrScatter; /** bloomhdrscatter */
	    UserSettingUniquePtr hdrIterations; /** bloomhdriterations */
	    UserSettingUniquePtr hdrThreshold; /** bloomhdrthreshold */
	    UserSettingUniquePtr hdrFeather; /** bloomhdrfeather (threshold smoothing) */
	} bloom;
	/**
	 * Parallax effect configuration
	 */
	struct {
	    UserSettingUniquePtr enabled;
	    UserSettingUniquePtr amount;
	    UserSettingUniquePtr delay;
	    UserSettingUniquePtr mouseInfluence;
	} parallax;

	/**
	 * Shake effect configuration
	 */
	struct {
	    UserSettingUniquePtr enabled;
	    UserSettingUniquePtr amplitude;
	    UserSettingUniquePtr roughness;
	    UserSettingUniquePtr speed;
	} shake;

	/**
	 * Position configuration
	 */
	struct {
	    glm::vec3 center;
	    glm::vec3 eye;
	    glm::vec3 up;
	} configuration;

	/**
	 * Projection information
	 */
	struct {
	    int width;
	    int height;
	    bool isAuto;
	    bool isPerspective;
	    UserSettingUniquePtr nearz;
	    UserSettingUniquePtr farz;
	    UserSettingUniquePtr fov;
	} projection;

	/**
	 * Camera animation paths, a 3D scene is driven by these when present
	 */
	std::vector<CameraPathSource> paths;
    } camera;

    ObjectList objects;
};

class Scene final : public Wallpaper, public SceneData {
public:
    explicit Scene (WallpaperData data, SceneData sceneData) noexcept :
	Wallpaper (std::move (data)), SceneData (std::move (sceneData)) { }

    ~Scene () override = default;
};
} // namespace WallpaperEngine::Data::Model
