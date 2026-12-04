#pragma once

#include <functional>
#include <glm/gtc/type_ptr.hpp>
#include <memory>
#include <utility>

#include "../../TextureProvider.h"
#include "WallpaperEngine/Data/Model/Material.h"
#include "WallpaperEngine/Render/CFBO.h"
#include "WallpaperEngine/Render/FBOProvider.h"
#include "WallpaperEngine/Render/Helpers/ContextAware.h"
#include "WallpaperEngine/Render/Shaders/Shader.h"
#include "WallpaperEngine/Render/Shaders/Variables/ShaderVariable.h"

namespace WallpaperEngine::Render::Objects {
class CRenderable;
}

namespace WallpaperEngine::Render::Objects::Effects {
using namespace WallpaperEngine::Render;
using namespace WallpaperEngine::Render::Shaders::Variables;
using namespace WallpaperEngine::Data::Model;

class CPass final : public Helpers::ContextAware {
public:
    CPass (
	CRenderable& renderable, std::shared_ptr<const FBOProvider> fboProvider, const MaterialPass& pass,
	std::optional<std::reference_wrapper<const ImageEffectPassOverride>> override,
	std::optional<std::reference_wrapper<const TextureMap>> binds,
	std::optional<std::reference_wrapper<std::string>> target,
	// engine-added composition passes sample an FBO that already carries the
	// object's color/brightness/alpha from the base pass, so g_Color4 must not
	// be applied a second time (setupShaders runs in the constructor, hence a
	// parameter and not a setter)
	bool compositionPass = false
    );
    ~CPass ();

    void render ();

    void setDestination (std::shared_ptr<const CFBO> drawTo);
    void setInput (std::shared_ptr<const TextureProvider> input);

    /** Replace the texture bound to a shader texture unit (composition captures). */
    void setTextureOverride (int index, std::shared_ptr<const TextureProvider> texture);
    void setPreviousInput (std::shared_ptr<const TextureProvider> input);
    void setTexCoord (GLuint texcoord);
    void setPosition (GLuint position);
    /** Scale used by g_TextureReductionScale when the input and target differ. */
    void setTextureReductionScale (float scale);
    /** Override g_Texture0Resolution (used by the image-layer skew pass). */
    void setTexture0ResolutionOverride (const glm::vec4* value) { this->m_texture0ResolutionOverride = value; }
    void setModelViewProjectionMatrix (const glm::mat4* projection);
    void setModelViewProjectionMatrixInverse (const glm::mat4* projection);
    void setModelMatrix (const glm::mat4* model);
    void setViewProjectionMatrix (const glm::mat4* viewProjection);
    void setBlendingMode (BlendingMode blendingmode);
    [[nodiscard]] BlendingMode getBlendingMode () const;
    /** Re-resolve cached FBO textures after their provider was resized. */
    void refreshTextures ();
    [[nodiscard]] std::shared_ptr<const CFBO> resolveFBO (const std::string& name) const;

    [[nodiscard]] std::shared_ptr<const FBOProvider> getFBOProvider () const;
    [[nodiscard]] const CRenderable& getRenderable () const;
    [[nodiscard]] const MaterialPass& getPass () const;
    /**
     * Resolved material constant for this pass (effect override first, then the
     * material's own value), used to read the stock skew transforms.
     */
    [[nodiscard]] float getResolvedConstantFloat (const std::string& name, float fallback = 0.0f) const;
    [[nodiscard]] glm::vec2
    getResolvedConstantVec2 (const std::string& name, const glm::vec2& fallback = glm::vec2 (0.0f)) const;
    /** Whether this pass expects layer-space (pixel) vertex positions. */
    [[nodiscard]] bool usesLayerSpaceVertex () const { return this->m_layerSpaceVertex; }
    /**
     * True only for the stock effects/skew pass in its vertex (MODE=1) form.
     * EffectChain uses this instead of usesLayerSpaceVertex() so future
     * layer-space vertex effects are not mistaken for the deferred skew.
     */
    [[nodiscard]] bool isStockSkewVertexPass () const { return this->m_stockSkewVertexPass; }
    /** Logical layer size used to convert normalized position uniforms. */
    void setLayerSpaceSize (const glm::vec2& size);
    [[nodiscard]] std::optional<std::reference_wrapper<std::string>> getTarget () const;
    [[nodiscard]] Render::Shaders::Shader* getShader () const;
    [[nodiscard]] GLuint getProgramID () const;

    // Custom geometry rendering support (for particles, etc.)
    using GeometryCallback = std::function<void ()>;
    void
    setGeometryCallback (GeometryCallback setupAttribs, GeometryCallback drawGeometry, GeometryCallback cleanupAttribs);

    // Public uniform setters for external callers (pointer-based, updated per-frame)
    void addUniform (const std::string& name, const float* value, int count = 1);
    void addUniform (const std::string& name, const glm::vec3* value);
    void addUniform (const std::string& name, const glm::vec4* value);
    void addUniform (const std::string& name, const glm::mat4* value);
    /** Array uniforms, value points to `count` contiguous elements */
    void addUniform (const std::string& name, const glm::vec3* value, int count);
    void addUniform (const std::string& name, const glm::vec4* value, int count);

private:
    struct TextureChainEntry {
	std::shared_ptr<const TextureProvider> texture;
	std::shared_ptr<TextureChainEntry> next;
    };

    enum UniformType {
	Float = 0,
	Matrix3 = 1,
	Matrix4 = 2,
	Integer = 3,
	Vector2 = 4,
	Vector3 = 5,
	Vector4 = 6,
	Double = 7,
	/** the source is a mat4 but the shader declares the uniform as mat3 */
	Matrix4AsMatrix3 = 8,
	/** fixed-size arrays, value points to `count` contiguous elements */
	Vector3Array = 9,
	Vector4Array = 10
    };

    class UniformEntry {
    public:
	UniformEntry (
	    const GLint id, std::string name, UniformType type, const void* value, int count,
	    std::shared_ptr<const void> ownedValue = nullptr
	) :
	    id (id), name (std::move (name)), type (type), value (value), count (count),
	    ownedValue (std::move (ownedValue)) { }

	const GLint id;
	std::string name;
	UniformType type;
	const void* value;
	int count;

    private:
	/** Keeps value alive when the uniform was registered by value. */
	std::shared_ptr<const void> ownedValue;
    };

    class ReferenceUniformEntry {
    public:
	ReferenceUniformEntry (const GLint id, std::string name, UniformType type, const void** value) :
	    id (id), name (std::move (name)), type (type), value (value) { }

	const GLint id;
	std::string name;
	UniformType type;
	const void** value;
    };

    class AttribEntry {
    public:
	AttribEntry (const GLint id, std::string name, GLint type, GLint elements, const GLuint* value) :
	    id (id), name (std::move (name)), type (type), elements (elements), value (value) { }

	const GLint id;
	std::string name;
	GLint type;
	GLint elements;
	const GLuint* value;
    };

    struct TextureAnimationState {
	uint32_t currentTexture = 0;
	glm::vec2 translation = { 0.0f, 0.0f };
	glm::vec4 rotation = { 0.0f, 0.0f, 0.0f, 0.0f };
    };

    static GLuint compileShader (const char* shader, GLuint type);
    void cleanupProgram ();
    void cleanupResources ();
    void setupShaders ();
    void setupShaderVariables ();
    void setupUniforms ();
    /** Shared lookup for getResolvedConstantFloat/Vec2 (override then material). */
    [[nodiscard]] const DynamicValue* findResolvedConstant (const std::string& name) const;
    /** Applies usershadervalues and material constants; overrides are applied separately. */
    void applyShaderConstants ();
    /**
     * Re-applies override constants after setupUniforms so an explicit effect
     * constant (for example the opacity effect's `alpha`) wins over the
     * renderable's default alpha.
     */
    void applyOverrideConstants ();
    void setupTextureUniforms ();
    void setupAttributes ();
    void addAttribute (const std::string& name, GLint type, GLint elements, const GLuint* value);
    void addUniform (ShaderVariable* value);
    void addUniform (const ShaderVariable* value, const DynamicValue* setting);
    void addUniform (const std::string& name, int value);
    void addUniform (const std::string& name, double value);
    void addUniform (const std::string& name, float value);
    void addUniform (const std::string& name, glm::vec2 value);
    void addUniform (const std::string& name, glm::vec3 value);
    void addUniform (const std::string& name, glm::vec4 value);
    void addUniform (const std::string& name, const glm::mat3& value);
    void addUniform (const std::string& name, glm::mat4 value);
    void addUniform (const std::string& name, const int* value, int count = 1);
    void addUniform (const std::string& name, const double* value, int count = 1);
    void addUniform (const std::string& name, const glm::vec2* value);
    void addUniform (const std::string& name, const glm::mat3* value);
    void addUniform (const std::string& name, const int** value);
    void addUniform (const std::string& name, const double** value);
    void addUniform (const std::string& name, const float** value);
    void addUniform (const std::string& name, const glm::vec2** value);
    void addUniform (const std::string& name, const glm::vec3** value);
    void addUniform (const std::string& name, const glm::vec4** value);
    void addUniform (const std::string& name, const glm::mat3** value);
    void addUniform (const std::string& name, const glm::mat4** value);
    template <typename T> void addUniform (const std::string& name, UniformType type, T value);
    template <typename T> void addUniform (const std::string& name, UniformType type, T* value, int count = 1);
    template <typename T> void addUniform (const std::string& name, UniformType type, T** value);

    void setupRenderFramebuffer () const;
    void setupRenderTexture ();
    [[nodiscard]] std::shared_ptr<const TextureProvider> resolveTexture0 ();
    [[nodiscard]] TextureAnimationState
    resolveTextureAnimationState (const std::shared_ptr<const TextureProvider>& texture) const;
    void bindTextureUnit (int index, const std::shared_ptr<const TextureProvider>& texture, uint32_t frame) const;
    void bindTextureOverrides (uint32_t currentTexture, std::shared_ptr<const TextureProvider>& texture0) const;
    void setupRenderUniforms ();
    void setupRenderReferenceUniforms ();
    [[nodiscard]] GLint getDeclaredUniformType (GLint location) const;
    void setupRenderAttributes () const;
    void renderGeometry () const;
    void cleanupRenderSetup ();

    std::shared_ptr<const TextureProvider> resolveTexture (
	std::shared_ptr<const TextureProvider> expected, int index,
	std::shared_ptr<const TextureProvider> previous = nullptr
    );

    CRenderable& m_renderable;
    std::shared_ptr<const FBOProvider> m_fboProvider;
    const MaterialPass& m_pass;
    const TextureMap& m_binds;
    const ImageEffectPassOverride& m_override;
    std::optional<std::reference_wrapper<std::string>> m_target;
    std::map<int, std::shared_ptr<const CFBO>> m_fbos = {};
    std::map<std::string, int> m_combos = {};
    std::vector<AttribEntry*> m_attribs = {};
    std::map<std::string, UniformEntry*> m_uniforms = {};
    std::map<std::string, ReferenceUniformEntry*> m_referenceUniforms = {};
    BlendingMode m_blendingmode = BlendingMode_Normal;
    bool m_isCompositionPass = false;
    /** Layer-space vertex modes handled here (stock skew and custom spin MODE=1). */
    bool m_layerSpaceVertex = false;
    /** Exact shader/mode identity of the pass deferred to composite time. */
    bool m_stockSkewVertexPass = false;
    /** Exact shader/mode identity of the vertex-mode spin pass. */
    bool m_spinVertexPass = false;
    /** Logical layer size used to map normalized position uniforms to pixels. */
    glm::vec2 m_layerSpaceSize = { 0.0f, 0.0f };
    /**
     * g_SpinCenter converted from normalized layer coordinates to layer pixels.
     * This adapts the workshop spin shader to this engine's pixel-space quad.
     * Whether WE itself scales `"position":true` uniforms has not been captured
     * yet; keep the conversion local to the draw that needs it.
     */
    glm::vec2 m_spinCenter = { 0.0f, 0.0f };
    /** Converts input texels to render-target texels for g_TextureReductionScale. */
    float m_textureReductionScale = 1.0f;
    /** Non-null while a pass needs a logical resolution instead of the input texture's. */
    const glm::vec4* m_texture0ResolutionOverride = nullptr;
    const glm::mat4* m_modelViewProjectionMatrix;
    const glm::mat4* m_modelViewProjectionMatrixInverse;
    const glm::mat4* m_modelMatrix;
    const glm::mat4* m_viewProjectionMatrix;

    /**
     * Contains the final map of textures to be used
     */
    std::map<int, std::shared_ptr<TextureChainEntry>> m_textures = {};

    std::unique_ptr<Render::Shaders::Shader> m_shader = nullptr;

    std::shared_ptr<const CFBO> m_drawTo = nullptr;
    std::shared_ptr<const TextureProvider> m_input = nullptr;
    std::shared_ptr<const TextureProvider> m_previousInput = nullptr;
    glm::vec4 m_texture0Resolution = {};

    GLuint m_programID = GL_NONE;

    // shader variables used temporary
    GLint g_Texture0Rotation;
    GLint g_Texture0Translation;
    GLuint a_TexCoord;
    GLuint a_Position;
    GLuint m_vao;

    // Custom geometry callbacks (for particles, etc.)
    GeometryCallback m_setupAttribsCallback;
    GeometryCallback m_drawGeometryCallback;
    GeometryCallback m_cleanupAttribsCallback;
};
} // namespace WallpaperEngine::Render::Objects::Effects
