#include "EffectChain.h"

#include <algorithm>
#include <set>
#include <sstream>
#include <utility>

#include <glm/gtc/matrix_transform.hpp>

#include "WallpaperEngine/Data/Model/Object.h"
#include "WallpaperEngine/Logging/Log.h"
#include "WallpaperEngine/Render/CFBO.h"
#include "WallpaperEngine/Render/FBOProvider.h"
#include "WallpaperEngine/Render/Objects/CRenderable.h"
#include "WallpaperEngine/Render/Wallpapers/CScene.h"

#include "CPass.h"

using namespace WallpaperEngine;
using namespace WallpaperEngine::Data::Model;
using namespace WallpaperEngine::Render;
using namespace WallpaperEngine::Render::Objects;
using namespace WallpaperEngine::Render::Objects::Effects;

namespace {
constexpr GLuint kNoBuffer = GL_NONE;

const GLfloat kPassPosition[] = {
    -1.0f, 1.0f, 0.0f, -1.0f, -1.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f, 1.0f, 0.0f, -1.0f, -1.0f, 0.0f, 1.0f, -1.0f, 0.0f,
};

const GLfloat kPassTexCoord[] = {
    0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f,
};
} // namespace

EffectChain::EffectChain (CRenderable& owner, const std::vector<ImageEffectUniquePtr>& effects, const glm::vec2& size) :
    m_owner (owner), m_effects (effects), m_size (size) {
    this->setupQuad ();
    this->updateLayerSpaceQuad ();
    this->build ();
}

EffectChain::~EffectChain () {
    this->destroy ();

    if (this->m_positionBuffer != kNoBuffer) {
	glDeleteBuffers (1, &this->m_positionBuffer);
    }

    if (this->m_texCoordBuffer != kNoBuffer) {
	glDeleteBuffers (1, &this->m_texCoordBuffer);
    }

    if (this->m_layerSpacePositionBuffer != kNoBuffer) {
	glDeleteBuffers (1, &this->m_layerSpacePositionBuffer);
    }
}

void EffectChain::setSize (const glm::vec2& size) {
    if (size == this->m_size) {
	return;
    }

    this->m_size = size;
    this->updateLayerSpaceQuad ();

    if (this->m_passes.empty ()) {
	return;
    }

    this->m_output.reset ();
    this->createLayerTargets (size);

    // Resize the per-effect FBOs in place. CPass keeps a shared_ptr to the
    // provider, so refreshing the cached texture bindings is enough; the
    // shaders and pass objects stay alive.
    for (size_t index = 0; index < this->m_fboProviders.size (); ++index) {
	const auto& effect = this->m_effects[this->m_fboProviderEffectIndices[index]];

	for (const auto& fbo : effect->effect->fbos) {
	    this->m_fboProviders[index]->create (*fbo, this->m_flags, size);
	}
    }

    for (CPass* pass : this->m_passes) {
	pass->refreshTextures ();
    }
}

void EffectChain::createLayerTargets (const glm::vec2& size) {
    auto& scene = this->m_owner.getScene ();

    this->m_mainFBO = scene.create (this->m_mainName, this->m_format, this->m_flags, 1.0f, size, size);
    this->m_subFBO = scene.create (this->m_subName, this->m_format, this->m_flags, 1.0f, size, size);
    this->m_currentMainFBO = this->m_mainFBO;
    this->m_currentSubFBO = this->m_subFBO;
}

bool EffectChain::hasPasses () const { return !this->m_passes.empty (); }

const glm::vec2& EffectChain::getSize () const { return this->m_size; }

void EffectChain::setupQuad () {
    glGenBuffers (1, &this->m_positionBuffer);
    glBindBuffer (GL_ARRAY_BUFFER, this->m_positionBuffer);
    glBufferData (GL_ARRAY_BUFFER, sizeof (kPassPosition), kPassPosition, GL_STATIC_DRAW);

    glGenBuffers (1, &this->m_texCoordBuffer);
    glBindBuffer (GL_ARRAY_BUFFER, this->m_texCoordBuffer);
    glBufferData (GL_ARRAY_BUFFER, sizeof (kPassTexCoord), kPassTexCoord, GL_STATIC_DRAW);

    glBindBuffer (GL_ARRAY_BUFFER, 0);
}

void EffectChain::updateLayerSpaceQuad () {
    // No-target passes always draw into the layer-sized main/sub targets, so
    // the chain size is also the pixel space their shaders address.
    if (this->m_size.x <= 0.0f || this->m_size.y <= 0.0f) {
	this->m_layerSpaceProjection = glm::mat4 (1.0f);
	this->m_layerSpaceProjectionInverse = glm::mat4 (1.0f);
	return;
    }

    if (this->m_layerSpacePositionBuffer == kNoBuffer) {
	glGenBuffers (1, &this->m_layerSpacePositionBuffer);
    }

    const GLfloat width = this->m_size.x;
    const GLfloat height = this->m_size.y;
    const GLfloat positions[] = {
	0.0f,  height, 0.0f, 0.0f, 0.0f, 0.0f, width, height, 0.0f,
	width, height, 0.0f, 0.0f, 0.0f, 0.0f, width, 0.0f,   0.0f,
    };

    glBindBuffer (GL_ARRAY_BUFFER, this->m_layerSpacePositionBuffer);
    glBufferData (GL_ARRAY_BUFFER, sizeof (positions), positions, GL_DYNAMIC_DRAW);
    glBindBuffer (GL_ARRAY_BUFFER, 0);

    this->m_layerSpaceProjection = glm::ortho (0.0f, width, 0.0f, height, -1.0f, 1.0f);
    this->m_layerSpaceProjectionInverse = glm::inverse (this->m_layerSpaceProjection);
}

void EffectChain::build () {
    this->destroy ();

    if (this->m_size.x <= 0.0f || this->m_size.y <= 0.0f) {
	return;
    }

    const bool hasVisibleEffect = std::ranges::any_of (this->m_effects, [] (const auto& effect) {
	return effect != nullptr && effect->visible->value->getBool () && effect->effect != nullptr;
    });

    if (!hasVisibleEffect) {
	return;
    }

    auto& scene = this->m_owner.getScene ();
    const auto sceneFBO = scene.getFBO ();
    this->m_format = sceneFBO != nullptr ? sceneFBO->getFormat () : TextureFormat_ARGB8888;
    this->m_flags
	= this->m_owner.getTexture () != nullptr ? this->m_owner.getTexture ()->getFlags () : TextureFlags_ClampUVs;

    std::ostringstream mainName;
    std::ostringstream subName;
    mainName << "_rt_textEffect_" << this->m_owner.getId () << "_a";
    subName << "_rt_textEffect_" << this->m_owner.getId () << "_b";
    this->m_mainName = mainName.str ();
    this->m_subName = subName.str ();

    this->createLayerTargets (this->m_size);

    for (size_t effectIndex = 0; effectIndex < this->m_effects.size (); ++effectIndex) {
	const auto& effect = this->m_effects[effectIndex];

	if (effect == nullptr || !effect->visible->value->getBool () || effect->effect == nullptr) {
	    continue;
	}

	// Every effect gets its own provider, just like CImage. Effect FBO names
	// are local to the effect and can otherwise collide between effects.
	auto provider = std::make_shared<FBOProvider> (&this->m_owner);

	for (const auto& fbo : effect->effect->fbos) {
	    provider->create (*fbo, this->m_flags, this->m_size);
	}

	const size_t passesBefore = this->m_passes.size ();
	auto curPass = effect->effect->passes.begin ();
	auto endPass = effect->effect->passes.end ();
	auto curOverride = effect->passOverrides.begin ();
	auto endOverride = effect->passOverrides.end ();

	for (; curPass != endPass; ++curPass) {
	    if (!(*curPass)->material.has_value ()) {
		if (!(*curPass)->command.has_value () || !(*curPass)->source.has_value ()
		    || !(*curPass)->target.has_value ()) {
		    sLog.error (
			"Text effect pass without material/command/source/target for object ", this->m_owner.getId ()
		    );
		    continue;
		}

		if ((*curPass)->command != Command_Copy) {
		    sLog.error ("Only copy command is supported for text effect passes");
		    continue;
		}

		auto virtualPass = std::make_unique<MaterialPass> (MaterialPass {
		    .blending = BlendingMode_Normal,
		    .cullmode = CullingMode_Disable,
		    .depthtest = DepthtestMode_Disabled,
		    .depthwrite = DepthwriteMode_Disabled,
		    .shader = "commands/copy",
		    .textures = { { 0, *(*curPass)->source } },
		    .combos = {},
		    .constants = {},
		});

		const auto& config = *this->m_virtualPasses.emplace_back (std::move (virtualPass));

		this->m_passes.push_back (
		    new CPass (this->m_owner, provider, config, std::nullopt, std::nullopt, (*curPass)->target.value ())
		);
		continue;
	    }

	    for (const auto& materialPass : (*curPass)->material.value ()->passes) {
		const auto override = curOverride != endOverride
		    ? std::optional<std::reference_wrapper<const ImageEffectPassOverride>> (**curOverride)
		    : std::optional<std::reference_wrapper<const ImageEffectPassOverride>> (std::nullopt);
		const auto target = (*curPass)->target.has_value ()
		    ? std::optional<std::reference_wrapper<std::string>> (*(*curPass)->target)
		    : std::optional<std::reference_wrapper<std::string>> (std::nullopt);

		this->m_passes.push_back (
		    new CPass (this->m_owner, provider, *materialPass, override, (*curPass)->binds, target)
		);
	    }

	    if (curOverride != endOverride) {
		++curOverride;
	    }
	}

	if (this->m_passes.size () == passesBefore) {
	    continue;
	}

	this->m_fboProviders.push_back (std::move (provider));
	this->m_fboProviderEffectIndices.push_back (effectIndex);
    }

    if (this->m_passes.empty ()) {
	this->destroy ();
    }
}

void EffectChain::destroy () {
    for (CPass* pass : this->m_passes) {
	delete pass;
    }

    this->m_passes.clear ();
    this->m_virtualPasses.clear ();
    this->m_fboProviders.clear ();
    this->m_fboProviderEffectIndices.clear ();
    this->m_output.reset ();
    this->m_mainFBO.reset ();
    this->m_subFBO.reset ();
    this->m_currentMainFBO.reset ();
    this->m_currentSubFBO.reset ();
}

void EffectChain::registerScripts (const ScriptRegistrar& registrar) {
    if (!registrar) {
	return;
    }

    std::set<const DynamicValue*> registered = {};

    for (size_t effectIndex = 0; effectIndex < this->m_effects.size (); ++effectIndex) {
	const auto& effect = this->m_effects[effectIndex];

	if (effect == nullptr) {
	    continue;
	}

	for (size_t passIndex = 0; passIndex < effect->passOverrides.size (); ++passIndex) {
	    const auto& pass = effect->passOverrides[passIndex];

	    if (pass == nullptr) {
		continue;
	    }

	    for (const auto& [name, setting] : pass->constants) {
		if (setting == nullptr || setting->value == nullptr) {
		    continue;
		}

		if (!setting->value->getScriptSource ().has_value ()) {
		    continue;
		}

		if (!registered.insert (setting->value.get ()).second) {
		    continue;
		}

		const std::string key = "effect_" + std::to_string (this->m_owner.getId ()) + "_"
		    + std::to_string (effectIndex) + "_" + std::to_string (passIndex) + "_" + name;
		registrar (key, *setting->value);
	    }
	}
    }
}

void EffectChain::render (const std::shared_ptr<const TextureProvider>& input) {
    this->m_output.reset ();
    this->m_compositeSkew = {};

    if (this->m_passes.empty () || input == nullptr || this->m_mainFBO == nullptr) {
	return;
    }

    // The stock skew vertex pass is an affine transform of the whole layer
    // quad. Running it inside the layer-sized target clips the offset half of
    // the text (a one-height shear cannot fit in a one-height target), so the
    // last one is deferred to the composite quad. Earlier skew passes are not
    // deferred: they still render through the chain.
    //
    // Match the exact stock skew identity here, not the broader
    // usesLayerSpaceVertex() flag: future layer-space vertex effects must keep
    // rendering normally instead of being silently swallowed as a skew.
    CPass* compositeSkewPass = nullptr;

    if (!this->m_passes.empty ()) {
	CPass* last = this->m_passes.back ();

	if (last->isStockSkewVertexPass () && !last->getTarget ().has_value ()) {
	    compositeSkewPass = last;
	}
    }

    // Effect passes overwrite their destinations, but a partial pass (or a
    // failed binding) must not leave stale pixels from the previous frame.
    GLfloat previousClearColor[4] = {};
    glGetFloatv (GL_COLOR_CLEAR_VALUE, previousClearColor);
    glClearColor (0.0f, 0.0f, 0.0f, 0.0f);

    for (const auto& target : { this->m_mainFBO, this->m_subFBO }) {
	glBindFramebuffer (GL_FRAMEBUFFER, target->getFramebuffer ());
	glViewport (0, 0, target->getRealWidth (), target->getRealHeight ());
	glClear (GL_COLOR_BUFFER_BIT);
    }

    glClearColor (previousClearColor[0], previousClearColor[1], previousClearColor[2], previousClearColor[3]);

    auto currentMain = this->m_mainFBO;
    auto currentSub = this->m_subFBO;
    std::shared_ptr<const CFBO> drawTo = currentMain;
    std::shared_ptr<const TextureProvider> asInput = input;
    std::shared_ptr<const TextureProvider> effectInput = nullptr;
    bool inTargetEffectSequence = false;

    for (CPass* pass : this->m_passes) {
	if (pass == compositeSkewPass) {
	    this->m_compositeSkew = {
		.left = pass->getResolvedConstantFloat ("left", 0.0f),
		.right = pass->getResolvedConstantFloat ("right", 0.0f),
		.top = pass->getResolvedConstantFloat ("top", 0.0f),
		.bottom = pass->getResolvedConstantFloat ("bottom", 0.0f),
		.valid = true,
	    };
	    continue;
	}

	const auto prevDrawTo = drawTo;

	if (pass->getTarget ().has_value ()) {
	    const std::string target = pass->getTarget ()->get ();
	    std::shared_ptr<const CFBO> resolved = pass->getFBOProvider ()->find (target);

	    if (resolved == nullptr) {
		resolved = this->m_owner.getScene ().findFBO (target);
	    }

	    if (resolved == nullptr) {
		sLog.error (
		    "Text effect target FBO '", target, "' could not be resolved for object ", this->m_owner.getId (),
		    " shader=", pass->getPass ().shader
		);
		continue;
	    }

	    drawTo = resolved;

	    if (!inTargetEffectSequence) {
		effectInput = asInput;
		inTargetEffectSequence = true;
	    }
	}

	pass->setDestination (drawTo);
	pass->setInput (asInput);
	pass->setPreviousInput (inTargetEffectSequence ? effectInput : nullptr);

	const bool layerSpace = pass->usesLayerSpaceVertex ();

	// g_Texture0Resolution describes the sampled input, not the layer target.
	// When a layer-space pass reads a reduced intermediate, scale its texel
	// offsets back into layer pixels (WE exposes this as TextureReductionScale).
	// Clip-space passes keep the uniform at 1 because their shaders do not use
	// it for geometry.
	const float reductionScale
	    = layerSpace && drawTo != nullptr && asInput != nullptr && asInput->getRealWidth () > 0
	    ? static_cast<float> (drawTo->getRealWidth ()) / static_cast<float> (asInput->getRealWidth ())
	    : 1.0f;

	pass->setTextureReductionScale (reductionScale);
	pass->setPosition (layerSpace ? this->m_layerSpacePositionBuffer : this->m_positionBuffer);
	pass->setTexCoord (this->m_texCoordBuffer);
	pass->setLayerSpaceSize (this->m_size);

	const glm::mat4* projection = layerSpace ? &this->m_layerSpaceProjection : &this->m_identity;
	const glm::mat4* projectionInverse = layerSpace ? &this->m_layerSpaceProjectionInverse : &this->m_identity;

	pass->setModelViewProjectionMatrix (projection);
	pass->setModelViewProjectionMatrixInverse (projectionInverse);
	pass->setModelMatrix (&this->m_identity);
	pass->setViewProjectionMatrix (projection);
	pass->render ();

	if (pass->getTarget ().has_value ()) {
	    asInput = drawTo;
	    drawTo = prevDrawTo;
	} else {
	    drawTo = prevDrawTo;
	    asInput = currentMain;

	    // Ping-pong the two layer-sized targets so the next non-target pass
	    // never samples and writes the same FBO.
	    std::swap (currentMain, currentSub);
	    drawTo = currentMain;
	    inTargetEffectSequence = false;
	    effectInput = nullptr;
	}
    }

    this->m_output = asInput;
}

std::shared_ptr<const TextureProvider> EffectChain::getOutputTexture () const { return this->m_output; }
