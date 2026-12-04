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
#include "WallpaperEngine/Data/Utils/SkewTransform.h"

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
 * Passes with an explicit effect target are fullscreen clip-space resamples,
 * exactly like WE's offscreen effect passes. Passes that write back to the
 * layer use a layer-space quad with an ortho projection: WE's final effect
 * pass expects pixel positions, so stock skew and custom spin MODE=1 vertex
 * modes can address layer pixels and the chain stays independent from the
 * scene transform. Other vertex effects remain clip-space until they get
 * their own handling.
 *
 * The stock skew vertex pass is special-cased: a full-height shear cannot fit
 * inside the layer-sized target (it would clip the offset half of the text).
 * When that exact pass is the chain's last one it is skipped and exposed as
 * getCompositeSkew(); the caller applies the equivalent affine transform to
 * its composite quad instead. The pass is matched with
 * CPass::isStockSkewVertexPass(), not the broader layer-space flag, so future
 * layer-space vertex effects keep rendering normally. Earlier skew passes are
 * not deferred and still run through the chain. The caller composites
 * getOutputTexture() itself.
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

    /**
     * True when the chain's last pass is the stock skew vertex effect and was
     * skipped during render(). The caller has to apply buildSkewTransform() to
     * its composite quad instead.
     */
    [[nodiscard]] bool hasCompositeSkew () const { return this->m_compositeSkew.valid; }
    /** Current resolved skew constants (valid after render()). */
    [[nodiscard]] const Data::Utils::SkewParams& getCompositeSkew () const { return this->m_compositeSkew; }

private:
    void build ();
    void destroy ();
    void createLayerTargets (const glm::vec2& size);

    void setupQuad ();
    void updateLayerSpaceQuad ();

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
    /** Set when the last pass is a stock skew vertex pass handled at composite time. */
    Data::Utils::SkewParams m_compositeSkew = {};

    GLuint m_positionBuffer = GL_NONE;
    GLuint m_texCoordBuffer = GL_NONE;
    /** Layer-space quad used by passes that write back to the layer (pixels). */
    GLuint m_layerSpacePositionBuffer = GL_NONE;
    glm::mat4 m_layerSpaceProjection = glm::mat4 (1.0f);
    glm::mat4 m_layerSpaceProjectionInverse = glm::mat4 (1.0f);

    /**
     * Identity matrices uploaded for clip-space effect passes. The shader's
     * MVP must not apply the layer or scene transform there.
     */
    glm::mat4 m_identity = glm::mat4 (1.0f);
};
} // namespace WallpaperEngine::Render::Objects::Effects
