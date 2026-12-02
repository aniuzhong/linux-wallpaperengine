#pragma once

#include <memory>
#include <string>
#include <vector>

#include <GL/glew.h>
#include <glm/vec2.hpp>
#include <glm/vec4.hpp>

#include "WallpaperEngine/Render/Objects/CRenderable.h"
#include "WallpaperEngine/Render/Objects/Effects/EffectChain.h"
#include "WallpaperEngine/Scripting/ScriptEngine.h"
#include "WallpaperEngine/Scripting/ScriptableObject.h"

// Forward-declare FreeType types to avoid leaking the header into users.
struct FT_LibraryRec_;
struct FT_FaceRec_;
typedef struct FT_LibraryRec_* FT_Library;
typedef struct FT_FaceRec_* FT_Face;

namespace WallpaperEngine::Render::Wallpapers {
class CScene;
}

namespace WallpaperEngine::Render::Objects {
using namespace WallpaperEngine::Data::Model;

/**
 * Text renderer.
 *
 * Renders text objects as a FreeType-rasterized single-channel (GL_RED)
 * texture. Text layers without effects keep the direct textured-quad path;
 * layers with effects render the glyphs into an RGBA FBO and run the shared
 * Effects::EffectChain before compositing the result into the scene (or into a
 * composition layer's local framebuffer).
 *
 * Supports UTF-8 (malformed sequences become U+FFFD), multiline text,
 * embedded/system fonts, scripted/dynamic text, basic line alignment,
 * anchor-based placement and the authored size/padding box. Wrapping and
 * per-glyph font fallback are not implemented yet.
 */
class CText final : public CRenderable, public Scripting::ScriptableObject {
public:
    CText (Wallpapers::CScene& scene, const Text& text);
    ~CText () override;

    void setup () override;
    void render () override;
    [[nodiscard]] bool isVisible () const override;

    /**
     * Render into a composition layer's local framebuffer. Uses the text's own
     * transform relative to its parent (the composition layer), ignoring the
     * parent's scale, which is applied when the captured texture is composited.
     */
    void renderLocal (float width, float height);

    // CRenderable material uniforms. Text color/alpha are baked into the base
    // FBO and applied once when the final effect result is composited, so the
    // effect passes see neutral values and cannot multiply them twice.
    [[nodiscard]] const float& getBrightness () const override;
    [[nodiscard]] const float& getUserAlpha () const override;
    [[nodiscard]] const float& getAlpha () const override;
    [[nodiscard]] const glm::vec3& getColor () const override;
    [[nodiscard]] const glm::vec4& getColor4 () const override;
    [[nodiscard]] const glm::vec3& getCompositeColor () const override;

private:
    // Rebuilds the glyph texture (and matching quad VBO) from the given string.
    // Reuses existing GL handles if already allocated, so this is safe to call
    // every time the rendered text changes.
    void rebuildTextureFrom (const std::string& text);
    void buildShader ();
    void buildEffectShader ();
    void uploadQuadVertices ();
    void draw (const glm::mat4& mvp, const glm::vec4& color);
    void drawTexturedQuad (const glm::mat4& mvp, const glm::vec4& color, GLuint program, GLuint texture, bool blend);
    void drawEffectTexture (const glm::mat4& mvp, const glm::vec4& color);

    /** Updates scripted text, font size and the glyph texture for this frame. */
    bool prepareFrame ();
    /** Final vertex color, including composition-layer tint and text alpha. */
    [[nodiscard]] glm::vec4 resolveDrawColor () const;
    /**
     * Offset from the text center to the authored anchor point.
     * topIsPositive is false in capture space, where the composited result flips Y.
     */
    [[nodiscard]] glm::vec3 anchorOffset (const glm::vec3& scale, bool topIsPositive) const;

    // setup() helpers (kept small to keep the setup flow linear).
    bool initFreeType ();
    bool loadEmbeddedFont ();
    bool loadSystemFont ();
    unsigned int computeEffectivePixelSize () const;
    void initScriptLayer ();

    void setupEffects ();
    void ensureEffectResources ();
    void renderTextToFBO ();
    void renderWithEffects (const glm::mat4& mvp);

    const Text& m_text;
    std::string m_lastRenderedText;
    unsigned int m_lastPixelSize = 0;
    Scripting::ScriptLayerHandle m_layerHandle = Scripting::kInvalidLayerHandle;

    FT_Library m_ftLibrary = nullptr;
    FT_Face m_ftFace = nullptr;
    std::vector<uint8_t> m_fontData;

    GLuint m_glyphTexture = 0;
    GLuint m_program = 0;
    GLuint m_effectProgram = 0;
    GLuint m_vao = 0;
    GLuint m_vbo = 0;

    GLint m_uMVP = -1;
    GLint m_uColor = -1;
    GLint m_uTexture = -1;

    GLint m_effectUMVP = -1;
    GLint m_effectUColor = -1;
    GLint m_effectUTexture = -1;

    glm::vec2 m_quadSize = { 0.0f, 0.0f };
    /** Measured glyph bounds without the stable box padding. */
    glm::vec2 m_contentSize = { 0.0f, 0.0f };
    /**
     * Stable layout box in pixels. Authored size is the minimum and the box
     * only grows (in 64px steps) when dynamic text no longer fits, so effect
     * FBOs do not get reallocated on every glyph-width change.
     */
    glm::vec2 m_boxSize = { 0.0f, 0.0f };
    /**
     * Current unquantized layout box. Effect FBOs use the 64px-quantized
     * m_boxSize for stability, but WE-sized effects (the stock skew) must see
     * the live layer aspect or their angles drift when dynamic text changes.
     * This intentionally follows grow/shrink; m_boxSize stays grow-only.
     */
    glm::vec2 m_logicalSize = { 0.0f, 0.0f };

    /** Base RGBA target for the glyphs, only allocated when effects are used. */
    std::shared_ptr<CFBO> m_textFBO = nullptr;
    std::unique_ptr<Effects::EffectChain> m_effectChain = nullptr;
    glm::vec2 m_effectSize = { 0.0f, 0.0f };
    /** Effects are set up lazily on the first visible render. */
    bool m_effectsInitialized = false;

    bool m_valid = false;
};
} // namespace WallpaperEngine::Render::Objects
