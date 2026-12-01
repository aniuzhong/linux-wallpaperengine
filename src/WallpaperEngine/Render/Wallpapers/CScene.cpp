#include "WallpaperEngine/Render/Objects/CImage.h"
#include "WallpaperEngine/Render/Objects/CModel.h"
#include "WallpaperEngine/Render/Objects/CParticle.h"
#include "WallpaperEngine/Render/Objects/CScriptHost.h"
#include "WallpaperEngine/Render/Objects/CSound.h"
#include "WallpaperEngine/Render/Objects/CText.h"

#include "WallpaperEngine/Render/WallpaperState.h"
#include "WallpaperEngine/Scripting/ScriptableObject.h"

#include "CScene.h"
#include "WallpaperEngine/Logging/Log.h"

#include "WallpaperEngine/Data/Model/Wallpaper.h"
#include "WallpaperEngine/Data/Parsers/ObjectParser.h"
#include "WallpaperEngine/Data/Utils/SceneWorldScale.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <ranges>

#include <GL/glew.h>
#include <glm/gtc/matrix_transform.hpp>

extern float g_Time;
extern float g_TimeLast;

using namespace WallpaperEngine;
using namespace WallpaperEngine::Render;
using namespace WallpaperEngine::Data::Model;
using namespace WallpaperEngine::Data::Parsers;
using namespace WallpaperEngine::Render::Wallpapers;

namespace {
bool isPointLight (const LightObject& light) { return light.type == "lpoint" || light.type == "point"; }
bool isDirectionalLight (const LightObject& light) {
    return light.type == "ldirectional" || light.type == "directional";
}

} // namespace

CScene::CScene (
    const Wallpaper& wallpaper, RenderContext& context, AudioContext& audioContext,
    const WallpaperState::TextureUVsScaling& scalingMode, const uint32_t& clampMode, const glm::ivec2& renderSize,
    const glm::ivec2& viewportSize
) : CWallpaper (wallpaper, context, audioContext, scalingMode, clampMode, renderSize), m_viewportSize (viewportSize) {
    // caller should check this, if not a std::bad_cast is good to throw
    auto scene = wallpaper.as<Scene> ();

    const auto& renderSettings = this->getContext ().getApp ().getContext ().settings.render;
    const bool bloomEnabled = scene->camera.bloom.enabled->value->getBool ()
	&& renderSettings.postProcessing != Application::ApplicationContext::POST_PROCESSING_DISABLED;

    // setup scripting engine
    this->m_scriptEngine = std::make_unique<Scripting::ScriptEngine> (*this, context.getMediaSource ());
    // setup the scene camera
    this->m_camera = std::make_unique<Camera> (*this, scene->camera);

    // HDR bloom (Wallpaper Engine's Ultra post-processing): the scene enables
    // bloom and opts into hdr, and the chain needs float render targets — the
    // threshold pass selects overbright values above 1.0 that 8-bit targets
    // would clamp away before the bloom ever sees them.
    //
    // Decided by building a tiny RGBA16F target and checking completeness:
    // core-profile drivers hide EXT_color_buffer_float from the extension
    // list once its functionality is part of core GL, so the string lookup
    // alone is not reliable.
    const bool floatTargets = scene->camera.bloom.hdr && bloomEnabled
	    && renderSettings.postProcessing == Application::ApplicationContext::POST_PROCESSING_ULTRA
	? [] () {
	      GLint previousFbo = 0;
	      GLuint testFbo = 0;
	      GLuint testTexture = 0;
	      glGetIntegerv (GL_FRAMEBUFFER_BINDING, &previousFbo);
	      glGenFramebuffers (1, &testFbo);
	      glBindFramebuffer (GL_FRAMEBUFFER, testFbo);
	      glGenTextures (1, &testTexture);
	      glBindTexture (GL_TEXTURE_2D, testTexture);
	      glTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA16F, 4, 4, 0, GL_RGBA, GL_HALF_FLOAT, nullptr);
	      glFramebufferTexture2D (GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, testTexture, 0);
	      const bool complete = glCheckFramebufferStatus (GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;

	      glDeleteTextures (1, &testTexture);
	      glBindFramebuffer (GL_FRAMEBUFFER, previousFbo);
	      glDeleteFramebuffers (1, &testFbo);

	      return complete;
	  }()
	: false;
    this->m_hdrBloom = floatTargets;

    if (scene->camera.bloom.hdr && bloomEnabled && !floatTargets
	&& renderSettings.postProcessing == Application::ApplicationContext::POST_PROCESSING_ULTRA) {
	sLog.out ("Scene requested HDR bloom but float render targets are unavailable, using the LDR bloom chain");
    }

    // The HDR materials pass their tap offsets through g_RenderVar0, which the
    // official shader does not expose as a material constant. Prepare the
    // virtual copy before any shader is compiled so the HDR chain can use it.
    if (this->m_hdrBloom && !this->prepareHDRBloomShader ()) {
	sLog.out ("HDR bloom shader is not compatible, using the LDR bloom chain");
	this->m_hdrBloom = false;
    }

    // Scenes render into a per-wallpaper target (one viewport for a single
    // screen, the span bounding box for a span group).  Projection fallbacks
    // must use that target's aspect ratio, not the whole X11 output: with two
    // independent per-screen wallpapers the output is the combined desktop and
    // would squeeze each scene horizontally into its own screen.
    const auto& output = this->getContext ().getOutput ();
    const glm::ivec2 fallbackSize = this->m_viewportSize.x > 0 && this->m_viewportSize.y > 0
	? this->m_viewportSize
	: glm::ivec2 { output.getFullWidth (), output.getFullHeight () };

    float width = static_cast<float> (scene->camera.projection.width);
    float height = static_cast<float> (scene->camera.projection.height);
    const bool isPerspective = scene->camera.projection.isPerspective;

    // 3D scenes have no authored projection size; render at the per-wallpaper
    // viewport resolution.
    if (isPerspective) {
	width = static_cast<float> (fallbackSize.x);
	height = static_cast<float> (fallbackSize.y);
    } else if (scene->camera.projection.isAuto) {
	// detect size if the orthogonal project is auto
	glm::vec2 maxExtent = { 0.0f, 0.0f };

	for (const auto& object : scene->objects) {
	    if (!object->is<Image> ()) {
		continue;
	    }

	    const auto* image = object->as<Image> ();
	    if (!image->origin || !image->origin->value) {
		continue;
	    }

	    const glm::vec3 origin = image->origin->value->getVec3 ();
	    const glm::vec2 halfSize = image->size / 2.0f;

	    maxExtent.x = glm::max (maxExtent.x, glm::abs (origin.x) + halfSize.x);
	    maxExtent.y = glm::max (maxExtent.y, glm::abs (origin.y) + halfSize.y);
	}

	if (maxExtent.x > 0.0f && maxExtent.y > 0.0f) {
	    width = maxExtent.x * 2.0f;
	    height = maxExtent.y * 2.0f;
	} else {
	    width = static_cast<float> (fallbackSize.x);
	    height = static_cast<float> (fallbackSize.y);
	    sLog.debug ("Auto projection: falling back to viewport resolution ", width, "x", height);
	}
    }

    this->m_parallaxDisplacement = { 0, 0 };

    this->m_projectionWidth = width;
    this->m_projectionHeight = height;

    // Some 2D wallpapers were authored on a larger canvas than the projection
    // and draw a large foreground frame (cockpit/screen mask) after their HUD.
    // Their origins have to be expanded about the projection centre to land in
    // the mask's alpha holes. This is a compatibility heuristic, not a general
    // WE scene rule; see Data/Utils/SceneWorldScale.h. 3D origins are already
    // world-space, so only 2D scenes are considered.
    this->m_sceneSpace = {};
    if (!isPerspective) {
	const auto worldScale = Data::Utils::computeSceneWorldScale (scene->objects, width, height);

	if (worldScale.scale > 1.0f) {
	    this->m_sceneSpace = {
		.center = { width * 0.5f, height * 0.5f },
		.scale = worldScale.scale,
	    };

	    sLog.out (
		"Scene compatibility: screen mask ", worldScale.maskObjectId, " maps authored origins by ",
		worldScale.scale, "x"
	    );
	}
    }

    // pixel size the scene renders at: the output viewport scaled by --render-scale,
    // falling back to the projection size when the caller did not provide one
    this->m_renderWidth = this->getRenderSize ().x > 0 ? static_cast<float> (this->getRenderSize ().x) : width;
    this->m_renderHeight = this->getRenderSize ().y > 0 ? static_cast<float> (this->getRenderSize ().y) : height;

    // TODO: CONVERSION
    // instead of rendering the projection 1:1 into a small FBO and cropping UVs at composite
    // time (which bilinearly upscales pixel art into a blur), adapt the camera's orthogonal
    // window to the render target's aspect ratio so the scene renders directly at screen
    // resolution — the same world region ends up visible, matching Wallpaper Engine semantics
    if (isPerspective) {
	// 3D scenes render through a perspective camera. The composite pass samples
	// the scene FBO with the same UV convention as video textures, so the
	// perspective projection must be mirrored vertically even on X11 (whose
	// XImage/root-pixmap output has no present-time flip). Wayland and GLFW
	// already use a flipped projection, so this is true for every output.
	this->m_camera->setPerspectiveProjection (width, height, true);
    } else {
	float windowWidth = width;
	float windowHeight = height;

	if (this->getState ().getTextureUVsScaling () != WallpaperState::TextureUVsScaling::StretchUVs) {
	    const float m1 = this->m_renderWidth / width;
	    const float m2 = this->m_renderHeight / height;
	    // cover (default/fill) crops the overflowing axis, fit letterboxes with clear color
	    const float m = this->getState ().getTextureUVsScaling () == WallpaperState::TextureUVsScaling::ZoomFitUVs
		? glm::min (m1, m2)
		: glm::max (m1, m2);

	    if (m > 0.0f) {
		windowWidth = this->m_renderWidth / m;
		windowHeight = this->m_renderHeight / m;
	    }
	}

	this->m_camera->setOrthogonalProjection (windowWidth, windowHeight);
    }

    // setup framebuffers here as they're required for the scene setup;
    // 3D scenes depth-test their models, so only their scene framebuffer gets
    // a depth attachment
    this->setupFramebuffers (isPerspective);

    // intermediate render targets follow the render resolution, not the projection:
    // effect shaders address them through g_TexelSize, which tracks the scene FBO
    const uint32_t sceneWidth = static_cast<uint32_t> (glm::max (1.0f, this->m_renderWidth));
    const uint32_t sceneHeight = static_cast<uint32_t> (glm::max (1.0f, this->m_renderHeight));

    this->_rt_shadowAtlas = this->create (
	"_rt_shadowAtlas", TextureFormat_ARGB8888, TextureFlags_ClampUVs, 1.0, { sceneWidth, sceneHeight },
	{ sceneWidth, sceneHeight }
    );
    this->alias ("_alias_lightCookie", "_rt_shadowAtlas");

    // model materials sample the reflection render target (e.g. the grid in
    // Fantastic Car); the pass below fills it with the mirrored reflected
    // models. It needs its own depth buffer because models depth-test inside it.
    if (isPerspective) {
	this->_rt_Reflection = this->create (
	    "_rt_Reflection", TextureFormat_ARGB8888, TextureFlags_ClampUVs, 1.0, { sceneWidth, sceneHeight },
	    { sceneWidth, sceneHeight }, true
	);
    }

    // Collect the lights before creating the render objects: model/image pass
    // shaders are compiled during creation and need to know how many
    // LIGHTS_POINT/LIGHTS_DIRECTIONAL slots to declare. Every light is kept so
    // the per-type assignment stays stable when visibility changes at runtime;
    // invisible lights keep their slot but contribute a zero color.
    for (const auto& object : scene->objects) {
	if (!object->is<LightObject> ()) {
	    continue;
	}

	const auto* light = object->as<LightObject> ();

	this->m_lightObjects.push_back (light);

	if (isPointLight (*light)) {
	    if (this->m_shaderLightState.pointCount < kMaxShaderLights) {
		this->m_shaderLightState.pointCount++;
	    }
	} else if (isDirectionalLight (*light)) {
	    if (this->m_shaderLightState.directionalCount < kMaxShaderLights) {
		this->m_shaderLightState.directionalCount++;
	    }
	}
    }

    // create all objects based off their dependencies
    for (const auto& object : scene->objects) {
	this->createObject (*object);
    }

    // light objects have no render object of their own, but their settings are
    // still regular UserSettings and can carry timeline animations
    for (const auto& object : scene->objects) {
	if (!object->is<LightObject> () || object->id <= 0) {
	    continue;
	}

	const auto& light = *object->as<LightObject> ();

	this->m_animationRuntime.registerSetting (light.origin);
	this->m_animationRuntime.registerSetting (light.color);
	this->m_animationRuntime.registerSetting (light.intensity);
	this->m_animationRuntime.registerSetting (light.radius);
	this->m_animationRuntime.registerSetting (light.exponent);
    }

    // copy over objects by render order
    for (const auto& object : scene->objects) {
	this->addObjectToRenderOrder (*object);
    }

    // reflection state is static, resolve it once the objects exist
    this->setupReflection ();

    // LDR bloom targets are only needed when the HDR chain is not used. They
    // are also the fallback when HDR setup fails after the scene FBO has already
    // been created as a float target.
    const auto setupLDRBloomTargets = [this, sceneWidth, sceneHeight] () {
	this->_rt_4FrameBuffer = this->create (
	    "_rt_4FrameBuffer", TextureFormat_ARGB8888, TextureFlags_ClampUVs, 1.0, { sceneWidth / 4, sceneHeight / 4 },
	    { sceneWidth / 4, sceneHeight / 4 }
	);
	this->_rt_8FrameBuffer = this->create (
	    "_rt_8FrameBuffer", TextureFormat_ARGB8888, TextureFlags_ClampUVs, 1.0, { sceneWidth / 8, sceneHeight / 8 },
	    { sceneWidth / 8, sceneHeight / 8 }
	);
	this->_rt_Bloom = this->create (
	    "_rt_Bloom", TextureFormat_ARGB8888, TextureFlags_ClampUVs, 1.0, { sceneWidth / 8, sceneHeight / 8 },
	    { sceneWidth / 8, sceneHeight / 8 }
	);
    };

    //
    // Had to get a little creative with the effects to achieve the same bloom effect without any custom code
    // this custom image loads some effect files from the virtual container to achieve the same bloom effect
    // this approach requires of two extra draw calls due to the way the effect works in official WPE
    // (it renders directly to the screen, whereas here we never do that from a scene)
    //

    const auto bloomOrigin = glm::vec3 { sceneWidth / 2, sceneHeight / 2, 0.0f };
    const auto bloomSize = glm::vec2 { sceneWidth, sceneHeight };
    const glm::vec3 bloomTint = scene->camera.bloom.tint->value->getVec3 ();
    const std::string bloomTintString
	= std::to_string (bloomTint.r) + " " + std::to_string (bloomTint.g) + " " + std::to_string (bloomTint.b);

    const JSON bloom
	= { { "image", "models/wpenginelinux.json" },
	    { "name", "bloomimagewpenginelinux" },
	    { "visible", true },
	    { "scale", "1.0 1.0 1.0" },
	    { "angles", "0.0 0.0 0.0" },
	    { "origin",
	      std::to_string (bloomOrigin.x) + " " + std::to_string (bloomOrigin.y) + " "
		  + std::to_string (bloomOrigin.z) },
	    { "size", std::to_string (bloomSize.x) + " " + std::to_string (bloomSize.y) },
	    { "id", -1 },
	    { "effects",
	      JSON::array (
		  { { { "file", "effects/wpenginelinux/bloomeffect.json" },
		      { "id", 15242000 },
		      { "name", "" },
		      { "passes",
			JSON::array (
			    { { { "constantshadervalues",
				  { { "bloomstrength", this->getScene ().camera.bloom.strength->value->getFloat () },
				    { "bloomthreshold", this->getScene ().camera.bloom.threshold->value->getFloat () },
				    { "bloomtint", bloomTintString } } } },
			      { { "constantshadervalues",
				  { { "bloomstrength", this->getScene ().camera.bloom.strength->value->getFloat () },
				    { "bloomthreshold",
				      this->getScene ().camera.bloom.threshold->value->getFloat () } } } },
			      { { "constantshadervalues",
				  { { "bloomstrength", this->getScene ().camera.bloom.strength->value->getFloat () },
				    { "bloomthreshold",
				      this->getScene ().camera.bloom.threshold->value->getFloat () } } } } }
			) } } }
	      ) } };

    const auto createLDRBloomObject = [this, &bloom, scene] () {
	try {
	    this->m_bloomObjectData = ObjectParser::parse (bloom, scene->project);
	    this->m_bloomObject = this->createObject (*this->m_bloomObjectData);
	} catch (const std::exception& e) {
	    sLog.error ("Bloom object failed to setup: ", e.what ());
	    this->m_bloomObject = nullptr;
	    return;
	}

	// createObject() can return null when the object fails to setup (e.g. shader errors),
	if (this->m_bloomObject != nullptr) {
	    this->bindLDRBloomConstants ();
	    this->m_objectsByRenderOrder.push_back (this->m_bloomObject);
	} else {
	    sLog.error ("Bloom object failed to setup, bloom disabled for this wallpaper");
	}
    };

    // HDR bloom replaces the normal bloom chain on the Ultra tier; otherwise
    // the standard bloom effect below is used. A failed HDR setup must still
    // leave the wallpaper with its LDR bloom instead of silently disabling it.
    if (this->m_hdrBloom) {
	bool hdrReady = false;

	try {
	    hdrReady = this->setupHDRBloom (*scene, sceneWidth, sceneHeight);
	} catch (const std::exception& e) {
	    sLog.error ("HDR bloom setup failed: ", e.what ());
	}

	if (!hdrReady) {
	    this->m_hdrBloom = false;

	    if (bloomEnabled) {
		setupLDRBloomTargets ();
		createLDRBloomObject ();
	    }
	}
    } else if (bloomEnabled) {
	setupLDRBloomTargets ();
	createLDRBloomObject ();
    }

    this->m_scriptEngine->initialize ();
}

void CScene::bindLDRBloomConstants () {
    if (this->m_bloomObjectData == nullptr || !this->m_bloomObjectData->is<Image> ()) {
	return;
    }

    const auto* image = this->m_bloomObjectData->as<Image> ();
    const auto& bloom = this->getScene ().camera.bloom;

    const auto bind = [&] (const char* name, DynamicValue* source) {
	if (source == nullptr) {
	    return;
	}

	for (const auto& effect : image->effects) {
	    for (const auto& pass : effect->passOverrides) {
		const auto constant = pass->constants.find (name);

		if (constant != pass->constants.end () && constant->second != nullptr
		    && constant->second->value != nullptr) {
		    constant->second->value->connect (source);
		}
	    }
	}
    };

    bind ("bloomstrength", bloom.strength != nullptr ? bloom.strength->value.get () : nullptr);
    bind ("bloomthreshold", bloom.threshold != nullptr ? bloom.threshold->value.get () : nullptr);
}

CScene::~CScene () {
    // bloom object is in the objects list, so no need to explicitly delete it
    this->m_bloomObject = nullptr;

    for (const auto& val : this->m_objects | std::views::values) {
	delete val;
    }

    this->m_objectsByRenderOrder.clear ();
    this->m_objects.clear ();
}

Render::CObject* CScene::createObject (const Object& object) {
    Render::CObject* renderObject = nullptr;

    // ensure the item is not loaded already
    if (const auto current = this->m_objects.find (object.id); current != this->m_objects.end ()) {
	return current->second;
    }

    // check dependencies too!
    for (const auto& cur : object.dependencies) {
	// self-dependency is a possibility...
	if (cur == object.id) {
	    continue;
	}

	const auto dep
	    = std::ranges::find_if (this->getScene ().objects, [&cur] (const auto& o) { return o->id == cur; });

	if (dep != this->getScene ().objects.end ()) {
	    this->createObject (**dep);
	}
    }

    // check if the item has any parent and also create it first
    if (object.parent.has_value ()) {
	int parentId = object.parent.value ();

	const auto dep = std::ranges::find_if (this->getScene ().objects, [&parentId] (const auto& o) {
	    return o->id == parentId;
	});

	if (dep == this->getScene ().objects.end ()) {
	    sLog.exception ("Cannot find parent ", parentId, " for object ", object.id);
	}

	this->createObject (**dep);
    }

    renderObject = this->dispatchObjectType (object);

    if (renderObject != nullptr) {
	this->m_objects.emplace (renderObject->getId (), renderObject);
    }

    return renderObject;
}

Render::CObject* CScene::dispatchObjectType (const Object& object) {
    Render::CObject* renderObject = nullptr;

    if (object.is<Image> ()) {
	renderObject = new Objects::CImage (*this, *object.as<Image> ());
    } else if (object.is<Sound> ()) {
	renderObject = new Objects::CSound (*this, *object.as<Sound> ());
    } else if (object.is<Text> ()) {
	renderObject = new Objects::CText (*this, *object.as<Text> ());
    } else if (object.is<ModelObject> ()) {
	renderObject = new Objects::CModel (*this, *object.as<ModelObject> ());
    } else if (object.is<Particle> ()) {
	const auto& particleData = *object.as<Particle> ();

	if (this->getContext ().getApp ().getContext ().settings.general.disableParticles == true) {
	    sLog.debug ("Ignoring particle system (disabled in settings): ", particleData.name);
	    return nullptr;
	}

	if (particleData.material == nullptr || particleData.material->material == nullptr) {
	    sLog.error ("Ignoring particle system without a material: ", particleData.name);
	    return nullptr;
	}

	renderObject = new Objects::CParticle (*this, particleData);
    } else {
	// Layers without a renderer of their own still need a scene-graph node:
	// group/container objects take part in the parent transform chain, and
	// cameras, lights and groups can all carry SceneScripts. The active camera
	// layer is read back in updateCameraFromObject after the script tick.
	renderObject = new Objects::CScriptHost (*this, object);
    }

    try {
	renderObject->setup ();
    } catch (const std::exception& e) {
	sLog.error ("Failed to setup object ", object.id, ": ", e.what ());
	delete renderObject;
	renderObject = nullptr;
    }

    return renderObject;
}

void CScene::addObjectToRenderOrder (const Object& object) {
    const auto obj = this->m_objects.find (object.id);

    // ignores not created objects like particle systems
    if (obj == this->m_objects.end ()) {
	return;
    }

    // take into account any dependency first
    for (const auto& dep : object.dependencies) {
	// self-dependency is possible
	if (dep == object.id) {
	    continue;
	}

	// add the dependency to the list if it's created
	auto depIt = std::ranges::find_if (this->getScene ().objects, [&dep] (const auto& o) { return o->id == dep; });

	if (depIt != this->getScene ().objects.end ()) {
	    this->addObjectToRenderOrder (**depIt);
	} else {
	    sLog.error ("Cannot find dependency ", dep, " for object ", object.id);
	}
    }

    // ensure we're added only once to the render list
    const auto renderIt = std::ranges::find_if (this->m_objectsByRenderOrder, [&object] (const auto& o) {
	return o->getId () == object.id;
    });

    if (renderIt == this->m_objectsByRenderOrder.end ()) {
	this->m_objectsByRenderOrder.emplace_back (obj->second);
    }
}

void CScene::sortModelsByDepth () {
    // 2d scenes use the array order as their draw order; only perspective
    // scenes have real 3d depth to sort against
    if (this->m_camera == nullptr || this->m_camera->isOrthogonal ()) {
	return;
    }

    const glm::vec3 eye = this->m_camera->getEye ();
    const glm::vec3 view = this->m_camera->getCenter () - eye;

    if (glm::dot (view, view) <= 0.0f) {
	return;
    }

    const glm::vec3 forward = glm::normalize (view);

    struct ModelDepth {
	Objects::CModel* model;
	float depth;
    };

    std::vector<ModelDepth> models = {};
    models.reserve (this->m_objectsByRenderOrder.size ());

    for (CObject* object : this->m_objectsByRenderOrder) {
	if (!object->is<Objects::CModel> ()) {
	    continue;
	}

	auto* model = object->as<Objects::CModel> ();

	// Only alpha-blended models need back-to-front ordering. Opaque models
	// rely on depth testing, and additive passes are order-independent.
	// Background models often disable depth writes while using normal
	// blending; sorting those by origin can put them after foreground
	// geometry and paint over it (dna_fragment does exactly that).
	if (!model->needsDepthSort ()) {
	    continue;
	}

	// camera-space depth: distance along the view direction, not the
	// euclidean distance, so objects outside the frustum sort consistently
	models.push_back ({ model, glm::dot (model->getWorldOrigin () - eye, forward) });
    }

    if (models.size () < 2) {
	return;
    }

    // back-to-front: the farthest alpha-blended model first so overlapping
    // surfaces blend over the geometry behind them. Opaque, additive and
    // screen-space layers keep their authored slots.
    std::ranges::stable_sort (models, std::greater {}, &ModelDepth::depth);

    auto nextModel = models.begin ();
    for (CObject*& object : this->m_objectsByRenderOrder) {
	if (!object->is<Objects::CModel> () || !object->as<Objects::CModel> ()->needsDepthSort ()) {
	    continue;
	}

	object = (nextModel++)->model;
    }
}

void CScene::updateCameraFromObject () {
    if (this->m_camera == nullptr || this->m_camera->isOrthogonal ()) {
	return;
    }

    // Visibility is a user-property/SceneScript value and scenes can switch
    // between several camera layers at runtime (e.g. 2886819832's camera type).
    // Re-evaluate instead of keeping the construction-time selection.
    const CameraObject* cameraObject = findActiveCameraObject (this->getScene ().objects);

    if (cameraObject == nullptr) {
	// No layer owns the camera: stop a removed camera layer's path so
	// SceneScript camera transforms (e.g. free-cam layers) are not overwritten,
	// but let the legacy top-level camera path keep playing.
	if (this->m_camera->hasCameraObjectPath ()) {
	    this->m_camera->suspendCameraPath ();
	} else {
	    this->m_camera->resumeCameraPath ();
	}
	return;
    }

    // The parser loads the path of the initially active camera only. Keep it
    // running while that same layer is active; another layer falls back to its
    // static pose until per-layer path loading is implemented.
    if (this->m_camera->usesCameraPathFor (cameraObject->id) && this->m_camera->usesCameraPath ()) {
	return;
    }

    this->m_camera->suspendCameraPath ();

    const CameraPose pose = resolveCameraPose (*cameraObject);

    this->m_camera->setStaticTransforms (pose.eye, pose.center, pose.up, cameraObject->zoom->value->getFloat ());

    if (cameraObject->hasFov) {
	this->m_camera->setFov (cameraObject->fov->value->getFloat ());
    }

    if (this->m_camera->usesCameraPathFor (cameraObject->id)) {
	this->m_camera->resumeCameraPath ();
    }
}

void CScene::updateLights () {
    this->m_lightPositions.fill (glm::vec3 (0.0f));
    this->m_lightColorsRadius.fill (glm::vec4 (0.0f));

    this->m_shaderLightState.pointColors.fill (glm::vec4 (0.0f));
    this->m_shaderLightState.pointOrigins.fill (glm::vec4 (0.0f));
    this->m_shaderLightState.directionalColors.fill (glm::vec4 (0.0f));
    this->m_shaderLightState.directionalDirections.fill (glm::vec4 (0.0f));

    int legacySlot = 0;
    int pointSlot = 0;
    int directionalSlot = 0;

    for (const auto* lightPtr : this->m_lightObjects) {
	const auto& light = *lightPtr;
	const bool visible = light.groupVisible->value->getBool ();
	const glm::vec3 color
	    = visible ? light.color->value->getVec3 () * light.intensity->value->getFloat () : glm::vec3 (0.0f);
	const glm::vec3 origin = light.origin->value->getVec3 ();
	const float radius = light.radius->value->getFloat ();

	if (isPointLight (light)) {
	    if (pointSlot < this->m_shaderLightState.pointCount) {
		// PBR path matches WE's uniform packing: color is premultiplied by
		// intensity and its w component carries the falloff radius, while
		// the exponent travels in origin.w.
		this->m_shaderLightState.pointColors[pointSlot] = glm::vec4 (color, glm::max (radius, 1.0e-4f));
		this->m_shaderLightState.pointOrigins[pointSlot]
		    = glm::vec4 (origin, glm::max (light.exponent->value->getFloat (), 0.0f));
		pointSlot++;
	    }
	} else if (isDirectionalLight (light)) {
	    if (directionalSlot < this->m_shaderLightState.directionalCount) {
		// Layer angles are stored in radians; SceneScript values are converted
		// at the ScriptableObject boundary.
		const glm::vec3 angles = light.groupAngles->value->getVec3 ();

		// Directional lights point along their local -X axis; rotating it by
		// the layer angles matches the convention used by WE scene scripts
		// (see the sun-direction script in 3589454154).
		glm::mat4 rotation = glm::rotate (glm::mat4 (1.0f), -angles.z, glm::vec3 (0.0f, 0.0f, 1.0f));
		rotation = glm::rotate (rotation, angles.y, glm::vec3 (0.0f, 1.0f, 0.0f));
		rotation = glm::rotate (rotation, -angles.x, glm::vec3 (1.0f, 0.0f, 0.0f));

		const glm::vec3 direction = glm::normalize (glm::vec3 (rotation * glm::vec4 (-1.0f, 0.0f, 0.0f, 0.0f)));

		this->m_shaderLightState.directionalColors[directionalSlot] = glm::vec4 (color, 1.0f);
		this->m_shaderLightState.directionalDirections[directionalSlot] = glm::vec4 (direction, 0.0f);
		directionalSlot++;
	    }
	}

	// Legacy generic/generic2 path: visible lights keep their authored order and
	// are packed as color * intensity with the falloff radius in alpha.
	if (visible && legacySlot < kMaxShaderLights) {
	    this->m_lightPositions[legacySlot] = origin;
	    this->m_lightColorsRadius[legacySlot] = glm::vec4 (color, radius);
	    legacySlot++;
	}
    }
}

ScriptEngine& CScene::getScriptEngine () const { return *this->m_scriptEngine; }
Camera& CScene::getCamera () const { return *this->m_camera; }
AnimationRuntime& CScene::getAnimationRuntime () { return this->m_animationRuntime; }

void CScene::renderFrame (const glm::ivec4& viewport) {
    // ensure the virtual mouse position is up to date
    this->updateMouse (viewport);
    this->dispatchCursorEvents ();

    // update the parallax position if required
    if (this->getScene ().camera.parallax.enabled->value->getBool ()
	&& !this->getContext ().getApp ().getContext ().settings.mouse.disableparallax) {
	const float influence = this->getScene ().camera.parallax.mouseInfluence->value->getFloat ();
	const float amount = this->getScene ().camera.parallax.amount->value->getFloat ();
	const float delay = this->getScene ().camera.parallax.delay->value->getFloat ();
	// Camera parallax parameter conventions and tuning references:
	//
	//   cameraparallaxdelay           smoothing time in seconds (WE editor range 0..2, default 0.1)
	//   cameraparallaxamount          overall strength (WE editor range 0..2)
	//   cameraparallaxmouseinfluence  mouse influence (WE editor range -1..1; 0 disables it,
	//                                 negative values invert the movement direction)
	//   parallaxDepth (per layer)     X/Y strength; 0 disables that axis, negative inverts it
	//
	// Delay is a time constant, not a rate. Use first-order exponential smoothing:
	//   alpha = 1 - exp(-dt / delay), with delay <= 0 snapping to the target immediately.
	// The old `delay * dt` lerp is equivalent to tau = 1/delay: the common 0.1 value produced
	// a 10 s lag while 2.0 produced 0.5 s, so larger authored delays moved faster.
	//
	// Sources:
	//   - WE editor Delay slider range 0..2 s (registration of
	//     ui_editor_scene_options_camera_parallax_delay in bin/wallpaperui.exe: min 0.0, max 2.0)
	//   - https://docs.wallpaperengine.io/en/scene/parallax/introduction.html
	//   - upstream PR Almamu/linux-wallpaperengine#741 (delay in seconds, exp smoothing)
	//   - upstream PR Almamu/linux-wallpaperengine#624 uses delay * 0.1; not adopted because it compresses the
	//     editor's 0..2 s range to 0..0.2 s (0.1 would be only 10 ms)
	const float timeConstant = delay;
	const float dt = g_Time - g_TimeLast;
	const float response = timeConstant > 0.0f ? 1.0f - std::exp (-dt / timeConstant) : 1.0f;

	// m_mousePosition is scene UV with y top-down; center it so the pointer spans -0.5..0.5.
	// With mouse input disabled the position reads as {0,0}, which would sit the virtual
	// cursor at a screen corner and apply a constant saturated displacement; center it instead.
	const glm::vec2 centeredMouse = this->getContext ().getApp ().getContext ().settings.mouse.enabled
	    ? this->m_mousePosition - glm::vec2 (0.5f, 0.5f)
	    : glm::vec2 (0.0f, 0.0f);

	// The smoothed pointer is shared by layer displacement and g_ParallaxPosition.
	this->m_parallaxPointer = glm::mix (this->m_parallaxPointer, centeredMouse, response);
	// Layer displacement is a screen fraction and already contains amount and influence;
	// CImage/CParticle multiply it by the layer's authored parallaxDepth.
	this->m_parallaxDisplacement = (this->m_parallaxPointer * amount) * influence;

	// Shader-driven depth effects (built-in effects/depthparallax) sample g_ParallaxPosition.
	// WE feeds a -1..1 centered pointer scaled by mouse influence and camera parallax amount,
	// with y flipped for the shader-space viewport direction. m_parallaxPointer is -0.5..0.5,
	// hence the *2. The 0.5 center makes an unscaled/no-parallax value neutral.
	this->m_parallaxPosition = glm::vec2 (
	    0.5f + (this->m_parallaxPointer.x * 2.0f) * influence * amount,
	    0.5f - (this->m_parallaxPointer.y * 2.0f) * influence * amount
	);
    } else {
	// neutral pointer so shaders that sample g_ParallaxPosition do not keep a stale offset
	this->m_parallaxPointer = glm::vec2 (0.0f);
	this->m_parallaxDisplacement = glm::vec2 (0.0f);
	this->m_parallaxPosition = glm::vec2 (0.5f);
    }

    // run a tick in the javascript logic
    this->getScriptEngine ().tick ();

    // apply scripted camera layer pose/fov before the camera path tick
    this->updateCameraFromObject ();

    // advance the camera path animation before drawing anything
    this->m_camera->tick ();

    // apply camera shake after paths/scripts have settled the logical camera.
    // The shake only affects the render view; input and parallax keep using the
    // unshaken eye/center/up.
    this->m_camera->updateShake ();

    // drive authored timeline animations after scripts/camera have run, so the
    // render pass below sees the current transform values
    this->m_animationRuntime.tick (this->getTime ());

    // depth order the 3d objects for the current camera pose; translucent
    // surfaces only composite correctly when they are drawn back-to-front
    this->sortModelsByDepth ();

    // refresh the shader light arrays so materials pick up current light state
    this->updateLights ();

    // update main textures for images
    for (const auto& cur : this->m_objectsByRenderOrder) {
	if (!cur->is<Objects::CImage> ()) {
	    continue;
	}

	const Objects::CImage* image = cur->as<Objects::CImage> ();

#if !NDEBUG
	const std::string message = "Updating texture " + image->getImage ().model->filename;

	glPushDebugGroup (GL_DEBUG_SOURCE_APPLICATION, 0, -1, message.c_str ());
#endif

	image->getTexture ()->update ();

#if !NDEBUG
	glPopDebugGroup ();
#endif
    }

    // render the mirrored models into _rt_Reflection before the scene itself;
    // mirror-surface materials sample it while they draw
    this->renderReflection ();

    // bind the vertex array
    glBindVertexArray (this->m_vaoBuffer);
    // use the scene's framebuffer by default
    glBindFramebuffer (GL_FRAMEBUFFER, this->getWallpaperFramebuffer ());
    // ensure we render over the whole framebuffer
    glViewport (0, 0, this->m_sceneFBO->getRealWidth (), this->m_sceneFBO->getRealHeight ());

    // depth clear is ignored while the depth mask is off (the last pass of a
    // frame may leave it disabled, e.g. translucent model materials)
    glDepthMask (GL_TRUE);
    // Each wallpaper owns its clear color.  glClearColor is global GL state, so
    // it must be set for this scene every frame: with multiple independent
    // screens the last scene constructed would otherwise define the background
    // of every other scene. Read it live so scripted/user-property changes to
    // thisScene.clearcolor take effect immediately.
    const glm::vec3 clearColor = this->getScene ().colors.clear->value->getVec3 ();
    glClearColor (clearColor.r, clearColor.g, clearColor.b, 1.0f);
    // clearenabled controls the colour backbuffer only; the depth buffer must
    // still be reset or previous-frame geometry rejects this frame's draws.
    GLbitfield clearMask = GL_DEPTH_BUFFER_BIT;
    if (this->getScene ().clearEnabled->value->getBool ()) {
	clearMask |= GL_COLOR_BUFFER_BIT;
    }
    glClear (clearMask);

    for (const auto& cur : this->m_objectsByRenderOrder) {
	// The synthetic bloom object post-processes the already-rendered scene
	// target in place; skip it while SceneScript has bloom turned off.
	if (cur == this->m_bloomObject && !this->getScene ().camera.bloom.enabled->value->getBool ()) {
	    continue;
	}

	if (!cur->isVisibleInTree ()) {
	    continue;
	}

	const auto& debug = this->getContext ().getApp ().getContext ().settings.render.debug;
	if (debug.objectFilter.has_value () && cur->getId () != debug.objectFilter.value ()) {
	    continue;
	}
	if (std::ranges::find (debug.skipObjects, cur->getId ()) != debug.skipObjects.end ()) {
	    continue;
	}

	// text/model children of a capturing composition layer are rendered into
	// the layer's capture target, not directly into the scene; image children
	// never have a capturing parent (the layer skips itself instead)
	if ((cur->is<Objects::CText> () || cur->is<Objects::CModel> ()) && this->isCapturedByCompositionParent (*cur)) {
	    continue;
	}

	cur->render ();
    }
}

bool CScene::isCapturedByCompositionParent (const CObject& object) const {
    if (!object.getObject ().parent.has_value ()) {
	return false;
    }

    const auto* parent = this->getObject (object.getObject ().parent.value ());

    return parent != nullptr && parent->is<Objects::CImage> () && parent->as<Objects::CImage> ()->capturesChildren ();
}

void CScene::setupReflection () {
    // only perspective scenes have a reflection target to fill
    if (this->_rt_Reflection == nullptr) {
	return;
    }

    for (auto* object : this->m_objectsByRenderOrder) {
	if (!object->is<Objects::CModel> ()) {
	    continue;
	}

	auto* model = object->as<Objects::CModel> ();

	if (model->getModel ().reflected) {
	    this->m_reflectedModels.push_back (model);
	}

	// the first surface sampling the target defines the mirror plane
	// (WE scenes have a single floor)
	if (!this->m_reflectionPlaneY.has_value () && model->samplesReflection ()) {
	    this->m_reflectionPlaneY = model->getWorldOriginY ();
	}
    }

    if (!this->m_reflectionPlaneY.has_value ()) {
	this->m_reflectedModels.clear ();
    }
}

void CScene::renderReflection () {
    if (this->_rt_Reflection == nullptr || !this->m_reflectionPlaneY.has_value () || this->m_reflectedModels.empty ()) {
	return;
    }

    // the reflection is the original camera viewing the world mirrored over
    // the mirror plane; the model matrices carry the mirror (see CModel) so
    // the camera and its uniforms stay untouched
    glm::mat4 mirror = glm::mat4 (1.0f);
    mirror[1][1] = -1.0f;
    mirror[3][1] = 2.0f * *this->m_reflectionPlaneY;

    glBindFramebuffer (GL_FRAMEBUFFER, this->_rt_Reflection->getFramebuffer ());
    glViewport (
	0, 0, static_cast<GLsizei> (this->_rt_Reflection->getRealWidth ()),
	static_cast<GLsizei> (this->_rt_Reflection->getRealHeight ())
    );

    glDepthMask (GL_TRUE);
    const glm::vec3 reflectionClearColor = this->getScene ().colors.clear->value->getVec3 ();
    glClearColor (reflectionClearColor.r, reflectionClearColor.g, reflectionClearColor.b, 1.0f);
    glClear (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    // the world mirror reverses triangle orientation, hand the winding back
    // so backface culling keeps culling the same faces as the main pass
    glFrontFace (GL_CW);

    for (auto* model : this->m_reflectedModels) {
	model->render (this->_rt_Reflection, mirror);
    }

    glFrontFace (GL_CCW);
}

void CScene::updateMouse (const glm::ivec4& viewport) {
    // With mouse input disabled there is no reliable pointer position; use the
    // center of the visible UV region so scripts that follow the cursor start
    // from a neutral pose instead of saturating at a screen corner. Set the
    // previous position to the same value to avoid a synthetic first-frame
    // pointer delta (g_PointerPositionLast and cursor-velocity scripts).
    if (!this->getContext ().getApp ().getContext ().settings.mouse.enabled) {
	const auto uvs = this->getState ().getTextureUVs ();
	const glm::vec2 center = {
	    (uvs.ustart + uvs.uend) * 0.5f,
	    (uvs.vstart + uvs.vend) * 0.5f,
	};

	this->m_mousePosition = center;
	this->m_mousePositionLast = center;
	this->m_mousePositionNormalized = center;
	this->m_mousePositionViewport = { 0.5f, 0.5f };
	return;
    }

    // update virtual mouse position first
    const glm::dvec2 position = this->getContext ().getInputContext ().getMouseInput ().position ();

    // rollover the position to the last
    this->m_mousePositionLast = this->m_mousePosition;

    // calculate the current position of the mouse in viewport space [0, 1]
    double mouseX = glm::clamp ((position.x - viewport.x) / viewport.z, 0.0, 1.0);
    // Normalize Y coordinate (OpenGL convention: 0=bottom, 1=top)
    // Particle code expects this convention: 0=bottom results in negative Y (down), 1=top results in positive Y (up)
    double normalizedMouseY = glm::clamp ((position.y - viewport.y) / viewport.w, 0.0, 1.0);

    // SceneScript cursor events use a top-left origin
    this->m_mousePositionViewport = { mouseX, 1.0 - normalizedMouseY };

    // Account for UV cropping when using fill/fit scaling modes
    // The scene may be rendered larger than viewport and cropped via UVs
    const auto uvs = this->getState ().getTextureUVs ();

    // Map mouse position from viewport space to scene UV space
    // UVs define what portion of the scene texture is visible
    this->m_mousePositionNormalized.x = uvs.ustart + mouseX * (uvs.uend - uvs.ustart);
    this->m_mousePositionNormalized.y = uvs.vstart + normalizedMouseY * (uvs.vend - uvs.vstart);

    // Invert previous normalization of Y to match what the shader expects
    double mouseY = 1.0 - normalizedMouseY;

    this->m_mousePosition.x = this->m_mousePositionNormalized.x;
    this->m_mousePosition.y = uvs.vstart + mouseY * (uvs.vend - uvs.vstart);
}

void CScene::dispatchCursorEvents () {
    if (!this->getContext ().getApp ().getContext ().settings.mouse.enabled) {
	return;
    }

    // the last object in render order is the top-most one
    Scripting::ScriptableObject* target = nullptr;
    glm::vec2 targetLocal = {};

    // Wallpaper Engine only dispatches cursor events to solid layers. The
    // layer's own "visible" flag does not disable the hitbox: many scenes keep
    // the interaction state in the hotspot's `visible` flag (for example the
    // Radio/Music Click Area in 2348914357 starts hidden and its click handler
    // toggles it). A hidden parent must still hide the whole subtree.
    for (auto it = this->m_objectsByRenderOrder.rbegin (); it != this->m_objectsByRenderOrder.rend (); ++it) {
	auto* scriptable = dynamic_cast<Scripting::ScriptableObject*> (*it);

	// non-scripted layers cannot receive cursor events, so avoid hit-testing them
	if (scriptable == nullptr || !this->m_scriptEngine->hasCursorHandler (*scriptable)) {
	    continue;
	}

	if (!(*it)->getObject ().solid->value->getBool () || !(*it)->isVisibleInTree (true)) {
	    continue;
	}

	if ((*it)->hitTest (this->m_mousePositionViewport, &targetLocal)) {
	    target = scriptable;
	    break;
	}
    }

    const glm::vec3 worldPosition = this->getMousePositionWorld ();

    if (target != this->m_cursorTarget) {
	if (this->m_cursorTarget != nullptr) {
	    this->m_scriptEngine->dispatchCursorEvent (
		*this->m_cursorTarget, "cursorLeave", worldPosition, this->m_cursorTargetLocal
	    );
	}

	if (target != nullptr) {
	    this->m_scriptEngine->dispatchCursorEvent (*target, "cursorEnter", worldPosition, targetLocal);
	}

	this->m_cursorTarget = target;
	this->m_cursorTargetLocal = targetLocal;
    }

    const bool moved = this->m_mousePositionViewport != this->m_lastCursorEventPosition;

    if (target != nullptr && moved) {
	this->m_scriptEngine->dispatchCursorEvent (*target, "cursorMove", worldPosition, targetLocal);
    }

    if (moved) {
	this->m_lastCursorEventPosition = this->m_mousePositionViewport;
    }

    if (target != nullptr) {
	this->m_cursorTargetLocal = targetLocal;
    }

    const bool leftDown = this->getContext ().getInputContext ().getMouseInput ().leftClick ()
	== WallpaperEngine::Input::MouseClickStatus::Clicked;

    if (leftDown && !this->m_mouseLeftDown) {
	this->m_cursorPressTarget = target;
	this->m_scriptEngine->beginPointerInteraction ();

	if (target != nullptr) {
	    this->m_scriptEngine->dispatchCursorEvent (*target, "cursorDown", worldPosition, targetLocal);
	}
    } else if (!leftDown && this->m_mouseLeftDown) {
	if (this->m_cursorPressTarget != nullptr) {
	    glm::vec2 pressLocal = {};

	    // even when the cursor left the object this still yields its local
	    // coordinates, which is what cursorUp/cursorClick should report. The
	    // boolean result is intentionally discarded.
	    (void)this->m_cursorPressTarget->hitTest (this->m_mousePositionViewport, &pressLocal);

	    this->m_scriptEngine->dispatchCursorEvent (
		*this->m_cursorPressTarget, "cursorUp", worldPosition, pressLocal
	    );

	    // cursorClick only exists when press and release happened on the same object
	    if (target == this->m_cursorPressTarget) {
		this->m_scriptEngine->dispatchCursorEvent (
		    *this->m_cursorPressTarget, "cursorClick", worldPosition, pressLocal
		);
	    }
	}

	this->m_cursorPressTarget = nullptr;
    }

    this->m_mouseLeftDown = leftDown;
}

const Scene& CScene::getScene () const { return *this->getWallpaperData ().as<Scene> (); }

int CScene::getWidth () const { return static_cast<int> (this->m_projectionWidth); }

int CScene::getHeight () const { return static_cast<int> (this->m_projectionHeight); }

glm::vec3 CScene::mapOriginToWorld (const Object& object, const glm::vec3& origin) const {
    // Child origins are relative to their parent, not to the scene canvas.
    if (object.parent.has_value ()) {
	return origin;
    }

    return this->m_sceneSpace.designToWorld (origin);
}

const Properties& CScene::getUserProperties () const { return this->m_wallpaperData.project.properties; }

const Project& CScene::getProject () const { return this->m_wallpaperData.project; }

glm::ivec2 CScene::getScreenResolution () const {
    if (this->m_viewportSize.x > 0 && this->m_viewportSize.y > 0) {
	return this->m_viewportSize;
    }

    const auto& output = this->getContext ().getOutput ();

    return { output.getFullWidth (), output.getFullHeight () };
}

const glm::vec2* CScene::getTexelSize () const { return &this->m_texelSize; }

const glm::vec2* CScene::getTexelSizeHalf () const { return &this->m_texelSizeHalf; }

void CScene::setupFramebuffers (bool sceneDepthBuffer) {
    const auto width = static_cast<uint32_t> (glm::max (1.0f, this->m_renderWidth));
    const auto height = static_cast<uint32_t> (glm::max (1.0f, this->m_renderHeight));
    const uint32_t clamp = this->getState ().getClampingMode ();

    // create framebuffer for the scene at the render resolution, scenes render
    // directly at screen resolution instead of the projection size
    // HDR bloom scenes render into a float target so the threshold pass can
    // select the overbright values the glow is built from
    this->m_sceneFBO = this->create (
	"_rt_FullFrameBuffer", this->m_hdrBloom ? TextureFormat_RGBA16161616f : TextureFormat_ARGB8888, clamp, 1.0,
	{ width, height }, { width, height }, sceneDepthBuffer
    );

    this->alias ("_rt_MipMappedFrameBuffer", "_rt_FullFrameBuffer");

    this->m_texelSize = glm::vec2 (1.0f / static_cast<float> (width), 1.0f / static_cast<float> (height));
    this->m_texelSizeHalf = this->m_texelSize * 0.5f;
}

bool CScene::prepareHDRBloomShader () {
    // Wallpaper Engine feeds hdr_downsample's g_RenderVar0 from code, so the
    // official shader has no material annotation for it. Add one to a virtual
    // copy (the GLSL is untouched) so the per-pass tap offsets can go through
    // constantshadervalues like every other material constant.
    try {
	std::string hdrDownsample = this->getAssetLocator ().readString ("shaders/hdr_downsample.frag");

	if (hdrDownsample.find ("\"material\":\"rendervar0\"") != std::string::npos) {
	    return true;
	}

	const std::string needle = "uniform vec4 g_RenderVar0;";
	const auto needlePos = hdrDownsample.find (needle);

	if (needlePos == std::string::npos) {
	    sLog.error ("HDR bloom disabled: hdr_downsample.frag no longer declares g_RenderVar0");
	    return false;
	}

	this->getAssetLocator ().addVirtualFile (
	    "shaders/hdr_downsample.frag",
	    hdrDownsample.replace (
		needlePos, needle.size (),
		"uniform vec4 g_RenderVar0; // {\"material\":\"rendervar0\",\"default\":\"0 0 0 0\"}"
	    )
	);

	return true;
    } catch (const std::exception& e) {
	sLog.error ("HDR bloom disabled: could not patch hdr_downsample.frag: ", e.what ());
	return false;
    }
}

bool CScene::setupHDRBloom (const Scene& scene, const uint32_t sceneWidth, const uint32_t sceneHeight) {
    const auto& bloom = scene.camera.bloom;
    const glm::ivec2 client = glm::max (glm::ivec2 { sceneWidth, sceneHeight }, glm::ivec2 { 2 });

    // A level per halving of the smaller side, 8 at most. Wallpaper Engine
    // builds the complete chain and then decides how many levels the scene
    // enables with bloomhdriterations.
    int available = 0;

    for (int side = glm::min (client.x, client.y) / 2; side > 0 && available < 8; side /= 2) {
	available++;
    }

    if (available < 2) {
	sLog.out ("HDR bloom skipped: scene render size too small for a mip chain");
	return false;
    }

    // The renderer always needs at least two levels: the threshold pass and
    // one downsample. Wallpaper Engine clamps bloomhdriterations the same way.
    const int levels = glm::clamp (bloom.hdrIterations->value->getInt (), 2, available);

    // Float mip chain, divisor 2^level, level 0 at half resolution. These are
    // the same target names the engine uses (_rt_2FrameBuffer ...).
    for (int level = 0; level < available; level++) {
	const int divisor = 1 << (level + 1);
	const glm::ivec2 size = glm::max (client / divisor, glm::ivec2 { 1 });

	this->create (
	    "_rt_" + std::to_string (divisor) + "FrameBuffer", TextureFormat_RGBA16161616f, TextureFlags_ClampUVs, 1.0,
	    size, size
	);
    }

    const float scatter = bloom.hdrScatter->value->getFloat ();
    const float threshold = bloom.hdrThreshold->value->getFloat ();
    const float feather = bloom.hdrFeather->value->getFloat ();
    const float knee = threshold * feather;
    // The additive upsample chain accumulates every coarser level, so the
    // threshold strength is normalized by the scatter factor's geometric
    // accumulation. This mirrors the engine's bloom setup.
    const float strength
	= bloom.hdrStrength->value->getFloat () / (std::pow (scatter, static_cast<float> (levels - 2)) + 1.0f);
    // Soft-knee threshold for hdr_downsample's BLOOM combo:
    // x = threshold, y = ramp start, z = ramp width, w = 1 / (4 * knee).
    const std::string blend = std::to_string (threshold) + " " + std::to_string (threshold - knee) + " "
	+ std::to_string (knee + knee) + " " + std::to_string (0.25f / (knee + 0.00001f));
    const glm::vec3 tint = bloom.tint->value->getVec3 ();
    const std::string tintString
	= std::to_string (tint.r) + " " + std::to_string (tint.g) + " " + std::to_string (tint.b);

    // g_RenderVar0 carries the four tap offsets. The threshold pass and the
    // downsample levels step in source texels; the upsample levels spread in
    // target texels. This is the value the engine supplies to the pass.
    const glm::vec2 texel = 1.0f / glm::vec2 { client };
    const auto rendervar0 = [texel] (const float step) {
	return std::to_string (texel.x * step) + " " + std::to_string (texel.y * step) + " "
	    + std::to_string (-texel.x * step) + " " + std::to_string (-texel.y * step);
    };

    const auto levelName = [] (const int level) { return "_rt_" + std::to_string (1 << (level + 1)) + "FrameBuffer"; };

    JSON::array_t passes = {};
    JSON::array_t overrides = {};

    // Threshold extraction into the first level.
    passes.push_back (
	{ { "material", "materials/util/hdr_downsample_bloom.json" },
	  { "target", levelName (0) },
	  { "bind", JSON::array ({ { { "name", "_rt_FullFrameBuffer" }, { "index", 0 } } }) } }
    );
    overrides.push_back (
	{ { "constantshadervalues",
	    { { "bloomstrength", strength },
	      { "blend", blend },
	      { "bloomtint", tintString },
	      { "rendervar0", rendervar0 (1.0f) } } } }
    );

    // Plain box downsamples building the rest of the pyramid.
    for (int level = 1; level < levels; level++) {
	passes.push_back (
	    { { "material", "materials/util/hdr_downsample.json" },
	      { "target", levelName (level) },
	      { "bind", JSON::array ({ { { "name", levelName (level - 1) }, { "index", 0 } } }) } }
	);
	overrides.push_back (
	    { { "constantshadervalues", { { "rendervar0", rendervar0 (static_cast<float> (1 << level)) } } } }
	);
    }

    // Additive upsamples, bicubic for the two lowest levels, like the engine.
    for (int level = levels - 1; level > 0; level--) {
	passes.push_back (
	    { { "material",
		level < levels - 2 ? "materials/util/hdr_upsample.json" : "materials/util/hdr_upsample_cubic.json" },
	      { "target", levelName (level - 1) },
	      { "bind", JSON::array ({ { { "name", levelName (level) }, { "index", 0 } } }) } }
	);
	overrides.push_back (
	    { { "constantshadervalues",
		{ { "scatter", scatter }, { "rendervar0", rendervar0 (static_cast<float> (2 << (level - 1))) } } } }
	);
    }

    // Final combine: base scene + upsampled glow. The base comes from this
    // object's composite instead of _rt_FullFrameBuffer because the pass
    // writes back into the scene target.
    passes.push_back (
	{ { "material", "materials/util/combine_hdr_upsample_linear.json" },
	  { "target", "_rt_FullFrameBuffer" },
	  { "bind",
	    JSON::array (
		{ { { "name", "_rt_imageLayerComposite_-1_a" }, { "index", 0 } },
		  { { "name", levelName (0) }, { "index", 1 } } }
	    ) } }
    );
    overrides.push_back ({ { "textures", JSON::array ({ nullptr, levelName (0) }) } });

    // The pass list depends on the render size and the scene's iteration
    // setting, so the effect is generated at runtime instead of shipped as
    // a static asset.
    const JSON hdrEffect = {
	{ "name", "hdrbloom_wpenginelinux" },
	{ "group", "wpenginelinux_camera" },
	{ "dependencies", JSON::array () },
	{ "passes", passes },
    };

    this->getAssetLocator ().addVirtualFile ("effects/wpenginelinux/bloomhdreffect.json", hdrEffect.dump ());

    const auto bloomOrigin = glm::vec3 { sceneWidth / 2.0f, sceneHeight / 2.0f, 0.0f };
    const auto bloomSize = glm::vec2 { sceneWidth, sceneHeight };

    const JSON bloomObject = { { "image", "models/wpenginelinux.json" },
			       { "name", "hdrbloomimagewpenginelinux" },
			       { "visible", true },
			       { "scale", "1.0 1.0 1.0" },
			       { "angles", "0.0 0.0 0.0" },
			       { "origin",
				 std::to_string (bloomOrigin.x) + " " + std::to_string (bloomOrigin.y) + " "
				     + std::to_string (bloomOrigin.z) },
			       { "size", std::to_string (bloomSize.x) + " " + std::to_string (bloomSize.y) },
			       { "id", -1 },
			       { "effects",
				 JSON::array (
				     { { { "file", "effects/wpenginelinux/bloomhdreffect.json" },
					 { "id", 15242001 },
					 { "name", "" },
					 { "passes", overrides } } }
				 ) } };

    this->m_bloomObjectData = ObjectParser::parse (bloomObject, scene.project);
    this->m_bloomObject = this->createObject (*this->m_bloomObjectData);

    if (this->m_bloomObject != nullptr) {
	this->m_objectsByRenderOrder.push_back (this->m_bloomObject);
	sLog.out (
	    "HDR bloom enabled: ", levels, " level(s) of ", available, " available, strength ",
	    bloom.hdrStrength->value->getFloat (), ", scatter ", scatter, ", threshold ", threshold, ", feather ",
	    feather
	);
	return true;
    }

    sLog.error ("HDR bloom object failed to setup, using the LDR bloom chain");
    return false;
}

void CScene::updateUVs (const glm::ivec4& viewport, const bool vflip) {
    // the scene FBO matches the output viewport, so the composite maps it 1:1 and
    // any aspect adaptation already happened in the camera's orthogonal window
    this->updateStateUVs (
	viewport, vflip, static_cast<int> (this->m_renderWidth), static_cast<int> (this->m_renderHeight)
    );
}

float CScene::getTime () const { return g_Time; }

float CScene::getDeltaTime () const { return g_Time - g_TimeLast; }

float CScene::getFps () const {
    const float dt = g_Time - g_TimeLast;
    // Guard against the first frame (where g_TimeLast is 0 so dt == g_Time)
    // and division by zero on the very first call.
    if (dt <= 1e-6f) {
	return 60.0f;
    }
    return 1.0f / dt;
}

const glm::vec2* CScene::getMousePosition () const { return &this->m_mousePosition; }

const glm::vec2* CScene::getMousePositionLast () const { return &this->m_mousePositionLast; }

const glm::vec2* CScene::getMousePositionNormalized () const { return &this->m_mousePositionNormalized; }

const glm::vec2* CScene::getMousePositionViewport () const { return &this->m_mousePositionViewport; }

glm::vec3 CScene::mapMousePositionToWorld (
    const glm::vec2& mousePosition, float ustart, float uend, float vstart, float vend, float sceneWidth,
    float sceneHeight, float shownWidth, float shownHeight, float worldScale
) {
    // Undo the UV crop to recover the viewport fractions, then map them onto the world region the
    // camera actually shows. Scaling by the authored projection size alone breaks whenever the
    // camera window is cropped (cover/fill on a non-matching aspect ratio): the cursor would move
    // faster than the mouse on the cropped axis.
    const float uRange = uend - ustart;
    const float vRange = vend - vstart;
    const float u = uRange != 0.0f ? (mousePosition.x - ustart) / uRange : 0.5f;
    const float v = vRange != 0.0f ? (mousePosition.y - vstart) / vRange : 0.5f;

    // y keeps the orientation layer origins use for SceneScript (measured from the bottom); only
    // the visible range is scaled by the camera window.
    glm::vec3 result = {
	sceneWidth / 2.0f + (u - 0.5f) * shownWidth,
	sceneHeight / 2.0f - (v - 0.5f) * shownHeight,
	0.0f,
    };

    // Layer origins are expanded into the screen-mask world when the scene has
    // one, but SceneScript keeps seeing the authored origin values. The cursor
    // must be expressed in that same authored space, so undo the expansion
    // instead of applying it a second time. Otherwise a script that assigns
    // `origin = input.cursorWorldPosition` (the cockpit pointer in 2348914357)
    // would place its layer outside the camera window near the screen edges.
    const Data::Utils::SceneSpace space = {
	.center = { sceneWidth / 2.0f, sceneHeight / 2.0f },
	.scale = worldScale,
    };

    return space.worldToDesign (result);
}

glm::vec3 CScene::getMousePositionWorld () const {
    // https://docs.wallpaperengine.io/en/scene/scenescript/reference/class/IInput.html
    const auto uvs = this->getState ().getTextureUVs ();

    return mapMousePositionToWorld (
	this->m_mousePosition, uvs.ustart, uvs.uend, uvs.vstart, uvs.vend, static_cast<float> (this->getWidth ()),
	static_cast<float> (this->getHeight ()), this->m_camera->getWidth (), this->m_camera->getHeight (),
	this->m_sceneSpace.scale
    );
}

const glm::vec2* CScene::getParallaxDisplacement () const { return &this->m_parallaxDisplacement; }

const glm::vec2* CScene::getParallaxPosition () const { return &this->m_parallaxPosition; }

glm::vec2 CScene::clampParallaxOffset (const glm::vec2& offset, const glm::vec2& scaledSize) const {
    // the camera's orthogonal window is the world region actually shown on screen,
    // so a layer that covers it must not be displaced past its own bounds
    const float shownWidth = this->m_camera->getWidth ();
    const float shownHeight = this->m_camera->getHeight ();

    glm::vec2 result = offset;

    // a layer that covers the shown region must not be displaced past its own
    // bounds, otherwise the clear color becomes visible around the edges. zero
    // margin (stretch mode, aspect-equal output) pins the layer in place.
    // smaller (interior) layers have negative margins and keep their full parallax
    const float marginX = (scaledSize.x - shownWidth) / 2.0f;
    const float marginY = (scaledSize.y - shownHeight) / 2.0f;

    if (marginX >= 0.0f) {
	result.x = glm::clamp (result.x, -marginX, marginX);
    }
    if (marginY >= 0.0f) {
	result.y = glm::clamp (result.y, -marginY, marginY);
    }

    return result;
}

const std::vector<CObject*>& CScene::getObjectsByRenderOrder () const { return this->m_objectsByRenderOrder; }

const CObject* CScene::getObject (int id) const {
    const auto object = this->m_objects.find (id);
    return object == this->m_objects.end () ? nullptr : object->second;
}

CObject* CScene::getObject (int id) {
    const auto object = this->m_objects.find (id);
    return object == this->m_objects.end () ? nullptr : object->second;
}

CObject* CScene::getObjectByName (const std::string& name) const {
    // Layer scripts resolve other layers by name. Render order is not populated
    // yet while object constructors run their scripts, so search every object
    // created so far instead of only the draw list.
    for (const auto& [id, object] : this->m_objects) {
	if (object != nullptr && object->getObject ().name == name) {
	    return object;
	}
    }

    return nullptr;
}

CObject* CScene::createLayerFromAsset (const std::string& asset) {
    if (asset.empty ()) {
	return nullptr;
    }

    const int id = this->m_nextDynamicObjectId--;
    const bool isParticle = asset.rfind ("particles/", 0) == 0;
    JSON layer = {
	{ "id", id },          { "name", "dynamic_" + std::to_string (id) },
	{ "origin", "0 0 0" }, { "scale", "1 1 1" },
	{ "angles", "0 0 0" }, { "visible", true },
    };

    layer[isParticle ? "particle" : "image"] = asset;

    try {
	auto data = ObjectParser::parse (layer, this->getScene ().project);
	auto* object = this->createObject (*data);

	if (object == nullptr) {
	    return nullptr;
	}

	this->addObjectToRenderOrder (*data);
	this->m_dynamicObjects.emplace (id, std::move (data));

	return object;
    } catch (const std::exception& e) {
	sLog.error ("Cannot create layer from asset ", asset, ": ", e.what ());
	return nullptr;
    }
}

bool CScene::destroyLayer (CObject* object) {
    if (object == nullptr) {
	return false;
    }

    const int id = object->getId ();

    if (this->m_dynamicObjects.find (id) == this->m_dynamicObjects.end ()) {
	return false;
    }

    if (this->m_cursorTarget == object) {
	this->m_cursorTarget = nullptr;
    }
    if (this->m_cursorPressTarget == object) {
	this->m_cursorPressTarget = nullptr;
    }

    this->m_objects.erase (id);

    const auto renderIt = std::ranges::find (this->m_objectsByRenderOrder, object);
    if (renderIt != this->m_objectsByRenderOrder.end ()) {
	this->m_objectsByRenderOrder.erase (renderIt);
    }

    delete object;
    this->m_dynamicObjects.erase (id);

    return true;
}

void CScene::sortLayer (CObject* object, int index) {
    if (object == nullptr) {
	return;
    }

    const auto current = std::ranges::find (this->m_objectsByRenderOrder, object);

    if (current == this->m_objectsByRenderOrder.end ()) {
	return;
    }

    this->m_objectsByRenderOrder.erase (current);

    const auto size = static_cast<int> (this->m_objectsByRenderOrder.size ());
    index = std::clamp (index, 0, size);
    this->m_objectsByRenderOrder.insert (this->m_objectsByRenderOrder.begin () + index, object);
}
