#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <GL/glew.h>
#include <glm/glm.hpp>
#include <glm/vec2.hpp>

#include "WallpaperEngine/Data/Assets/Texture.h"
#include "WallpaperEngine/Data/Model/Types.h"

namespace WallpaperEngine::Render {
class CFBO;
class FBOProvider;
class TextureProvider;
}

namespace WallpaperEngine::Render::Objects {
class CRenderable;
}

namespace WallpaperEngine::Data::Model {
class DynamicValue;
}

namespace WallpaperEngine::Render::Objects::Effects {
using namespace WallpaperEngine::Data::Assets;

class CPass;

/**
 * Reusable effect-pass chain for renderables that do not have an image
 * material (currently CText, and later CImage).
 *
 * The chain takes an already-rendered input texture, runs every visible
 * effect in order and leaves the final result in an internal FBO. It handles
 * effect FBOs, multi-pass targets/binds, pass overrides and effect scripts.
 * Geometry is a clip-space quad, so the chain is independent from the layer's
 * scene transform; the caller composites getOutputTexture() itself.
 */
class EffectChain {
public:
    using ScriptRegistrar = std::function<void (const std::string&, Data::Model::DynamicValue&)>;

    EffectChain (
	CRenderable& owner, const std::vector<Data::Model::ImageEffectUniquePtr>& effects, const glm::vec2& size
    );
    ~EffectChain ();

    EffectChain (const EffectChain&) = delete;
    EffectChain& operator= (const EffectChain&) = delete;

    /** Resizes the chain's FBOs without rebuilding/recompiling its passes. */
    void setSize (const glm::vec2& size);

    [[nodiscard]] bool hasPasses () const;
    [[nodiscard]] const glm::vec2& getSize () const;

    /** Register scripts on effect-pass constants with the owning layer. */
    void registerScripts (const ScriptRegistrar& registrar);

    /** Runs the chain; does nothing when the effect list produced no passes. */
    void render (const std::shared_ptr<const TextureProvider>& input);

    /** The texture holding the last rendered effect result. */
    [[nodiscard]] std::shared_ptr<const TextureProvider> getOutputTexture () const;

private:
    void build ();
    void destroy ();
    void createLayerTargets (const glm::vec2& size);

    void setupQuad ();

    CRenderable& m_owner;
    const std::vector<Data::Model::ImageEffectUniquePtr>& m_effects;
    glm::vec2 m_size = { 0.0f, 0.0f };

    std::vector<std::shared_ptr<FBOProvider>> m_fboProviders = {};
    /** Index into m_effects for each entry in m_fboProviders (same order). */
    std::vector<size_t> m_fboProviderEffectIndices = {};
    std::vector<CPass*> m_passes = {};
    std::vector<Data::Model::MaterialPassUniquePtr> m_virtualPasses = {};

    TextureFormat m_format = TextureFormat_ARGB8888;
    uint32_t m_flags = TextureFlags_ClampUVs;
    std::string m_mainName = {};
    std::string m_subName = {};

    std::shared_ptr<const CFBO> m_mainFBO = nullptr;
    std::shared_ptr<const CFBO> m_subFBO = nullptr;
    std::shared_ptr<const CFBO> m_currentMainFBO = nullptr;
    std::shared_ptr<const CFBO> m_currentSubFBO = nullptr;
    std::shared_ptr<const TextureProvider> m_output = nullptr;

    GLuint m_positionBuffer = GL_NONE;
    GLuint m_texCoordBuffer = GL_NONE;

    /**
     * Identity matrices uploaded for effect passes. Effect geometry is a
     * clip-space quad, so the shader's MVP must not apply the scene camera.
     */
    glm::mat4 m_identity = glm::mat4 (1.0f);
};
} // namespace WallpaperEngine::Render::Objects::Effects
