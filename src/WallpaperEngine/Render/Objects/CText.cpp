#include "CText.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <sstream>
#include <vector>

#include <ft2build.h>
#include FT_FREETYPE_H

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#include "WallpaperEngine/Data/Model/DynamicValue.h"
#include "WallpaperEngine/Data/Model/Object.h"
#include "WallpaperEngine/Data/Model/UserSetting.h"
#include "WallpaperEngine/Data/Utils/SkewTransform.h"
#include "WallpaperEngine/Data/Utils/TextAnchor.h"
#include "WallpaperEngine/Logging/Log.h"
#include "WallpaperEngine/Render/CFBO.h"
#include "WallpaperEngine/Render/Camera.h"
#include "WallpaperEngine/Render/Objects/CImage.h"
#include "WallpaperEngine/Render/Objects/Effects/EffectChain.h"
#include "WallpaperEngine/Render/Utils/CompositionLayer.h"
#include "WallpaperEngine/Render/Utils/TextDecoder.h"
#include "WallpaperEngine/Render/Utils/TextLayout.h"
#include "WallpaperEngine/Render/Wallpapers/CScene.h"
#include "WallpaperEngine/Scripting/ScriptEngine.h"

using namespace WallpaperEngine::Render::Objects;
using namespace WallpaperEngine::Render::Utils;

namespace {
// System-font candidates used when the wallpaper does not ship a usable font.
const std::vector<std::string> kFontCandidates = {
    "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
    "/usr/share/fonts/TTF/DejaVuSans.ttf",
    "/usr/share/fonts/dejavu/DejaVuSans.ttf",
    "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
};

// CText is not material-based, but CRenderable/CPass need a material
// reference. Effect passes come from the effect files themselves; this dummy
// material is never rendered.
const Material kTextDummyMaterial = { .filename = "<text>", .passes = {} };

const glm::vec3 kIdentityColor3 = { 1.0f, 1.0f, 1.0f };
const glm::vec4 kIdentityColor4 = { 1.0f, 1.0f, 1.0f, 1.0f };
const float kIdentityFloat = 1.0f;

// Text boxes are rounded up to this many pixels. Dynamic text changes width
// frequently; quantizing keeps the glyph/effect FBOs stable between frames.
constexpr float kTextBoxQuantum = 64.0f;

int quantizeTextBox (const float value) {
    return static_cast<int> (std::ceil (std::max (1.0f, value) / kTextBoxQuantum) * kTextBoxQuantum);
}

/**
 * Restores the GL state that text/effect rendering changes. Effect passes set
 * their own state, and the previous CImage path relied on the next pass doing
 * the same; keeping the text path self-contained avoids leaking depth/cull/blend
 * state into unrelated objects.
 */
class ScopedRenderState {
public:
    ScopedRenderState () {
	glGetIntegerv (GL_FRAMEBUFFER_BINDING, &this->m_framebuffer);
	glGetIntegerv (GL_VIEWPORT, this->m_viewport);
	glGetBooleanv (GL_COLOR_WRITEMASK, this->m_colorMask);
	glGetIntegerv (GL_BLEND_SRC_RGB, &this->m_blendSrcRGB);
	glGetIntegerv (GL_BLEND_DST_RGB, &this->m_blendDstRGB);
	glGetIntegerv (GL_BLEND_SRC_ALPHA, &this->m_blendSrcAlpha);
	glGetIntegerv (GL_BLEND_DST_ALPHA, &this->m_blendDstAlpha);
	glGetBooleanv (GL_DEPTH_WRITEMASK, &this->m_depthMask);
	glGetIntegerv (GL_DEPTH_FUNC, &this->m_depthFunc);
	this->m_depthTest = glIsEnabled (GL_DEPTH_TEST);
	this->m_cullFace = glIsEnabled (GL_CULL_FACE);
	this->m_blend = glIsEnabled (GL_BLEND);
    }

    ~ScopedRenderState () {
	this->restoreFramebuffer ();
	glColorMask (this->m_colorMask[0], this->m_colorMask[1], this->m_colorMask[2], this->m_colorMask[3]);
	glDepthMask (this->m_depthMask);
	glDepthFunc (static_cast<GLenum> (this->m_depthFunc));
	glBlendFuncSeparate (
	    static_cast<GLenum> (this->m_blendSrcRGB), static_cast<GLenum> (this->m_blendDstRGB),
	    static_cast<GLenum> (this->m_blendSrcAlpha), static_cast<GLenum> (this->m_blendDstAlpha)
	);

	if (this->m_depthTest) {
	    glEnable (GL_DEPTH_TEST);
	} else {
	    glDisable (GL_DEPTH_TEST);
	}

	if (this->m_cullFace) {
	    glEnable (GL_CULL_FACE);
	} else {
	    glDisable (GL_CULL_FACE);
	}

	if (this->m_blend) {
	    glEnable (GL_BLEND);
	} else {
	    glDisable (GL_BLEND);
	}
    }

    /** Restores the framebuffer/viewport before compositing the effect result. */
    void restoreFramebuffer () const {
	glBindFramebuffer (GL_FRAMEBUFFER, static_cast<GLuint> (this->m_framebuffer));
	glViewport (this->m_viewport[0], this->m_viewport[1], this->m_viewport[2], this->m_viewport[3]);
    }

    ScopedRenderState (const ScopedRenderState&) = delete;
    ScopedRenderState& operator= (const ScopedRenderState&) = delete;

private:
    GLint m_framebuffer = 0;
    GLint m_viewport[4] = {};
    GLboolean m_colorMask[4] = {};
    GLint m_blendSrcRGB = GL_SRC_ALPHA;
    GLint m_blendDstRGB = GL_ONE_MINUS_SRC_ALPHA;
    GLint m_blendSrcAlpha = GL_SRC_ALPHA;
    GLint m_blendDstAlpha = GL_ONE_MINUS_SRC_ALPHA;
    GLboolean m_depthMask = GL_TRUE;
    GLint m_depthFunc = GL_LESS;
    GLboolean m_depthTest = GL_FALSE;
    GLboolean m_cullFace = GL_FALSE;
    GLboolean m_blend = GL_FALSE;
};

const char* kVertexShader = R"glsl(
#version 330 core
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUV;
uniform mat4 uMVP;
out vec2 vUV;
void main() {
    vUV = aUV;
    gl_Position = uMVP * vec4(aPos, 0.0, 1.0);
}
)glsl";

const char* kFragmentShader = R"glsl(
#version 330 core
in vec2 vUV;
uniform sampler2D uTexture;
uniform vec4 uColor;
out vec4 FragColor;
void main() {
    float coverage = texture(uTexture, vUV).r;
    FragColor = vec4(uColor.rgb, uColor.a * coverage);
}
)glsl";

// WE only composites child objects into an effect chain for composition layers
// (https://docs.wallpaperengine.io/en/scene/effects/introduction.html). Ordinary
// parent effects stay local to their own layer, so only composition layer
// ancestors are considered here. The scene-level `disablepropagation` flag is
// unrelated: it controls click propagation, not effects
// (https://docs.wallpaperengine.io/en/scene/userproperties/usershortcut.html).
//
// This is still an approximation of the built-in tint effect: it treats the
// tint color as a multiply, which matches WE for white text with alpha 1 and the
// default BLENDMODE=30. Tint masks and other blend modes are not reproduced.
glm::vec3 collectCompositeTint (const Wallpapers::CScene& scene, const Object& object) {
    glm::vec3 tint (1.0f);
    const Object* current = &object;

    for (int depth = 0; depth < 32 && current->parent.has_value (); ++depth) {
	const auto* parentRenderable = scene.getObject (*current->parent);
	if (parentRenderable == nullptr) {
	    break;
	}

	current = &parentRenderable->getObject ();
	if (!isCompositionLayer (*current)) {
	    continue;
	}

	const auto* composition = current->as<Image> ();

	// The effect chain of a capture layer already applies its tint to the
	// captured text; propagating it here as well would tint twice. Layers
	// whose children are not captured (the tint-only shortcut, or an
	// unsupported child mix) rely on this approximation instead.
	if (const auto* renderedComposition = dynamic_cast<const CImage*> (parentRenderable);
	    renderedComposition != nullptr && renderedComposition->capturesChildren ()) {
	    continue;
	}

	for (const auto& effect : composition->effects) {
	    if (!effect->visible->value->getBool () || !isTintEffect (*effect)) {
		continue;
	    }

	    for (const auto& passOverride : effect->passOverrides) {
		const auto color = passOverride->constants.find ("color");
		if (color != passOverride->constants.end () && color->second != nullptr
		    && color->second->value != nullptr) {
		    tint *= color->second->value->getVec3 ();
		}
	    }
	}
    }

    return tint;
}

GLuint compileShader (GLenum type, const char* source) {
    GLuint shader = glCreateShader (type);
    glShaderSource (shader, 1, &source, nullptr);
    glCompileShader (shader);

    GLint status = GL_FALSE;
    glGetShaderiv (shader, GL_COMPILE_STATUS, &status);
    if (status != GL_TRUE) {
	char log[1024];
	glGetShaderInfoLog (shader, sizeof (log), nullptr, log);
	sLog.error ("CText shader compile failed: ", log);
	glDeleteShader (shader);
	return 0;
    }
    return shader;
}
} // namespace

CText::CText (Wallpapers::CScene& scene, const Text& text) :
    CObject (scene, text), CRenderable (scene, text, kTextDummyMaterial), Scripting::ScriptableObject (scene, text),
    m_text (text) {
    // Texture-animation commands issued by scripts during base construction
    // are replayed once the renderable is fully attached.
    this->attachRenderable (this);

    this->registerProperty ("color", *text.color->value);
    this->registerProperty ("alpha", *text.alpha->value);
    this->registerProperty ("origin", *text.origin->value);
    this->registerProperty ("scale", *text.scale->value);
    this->registerProperty ("visible", *text.visible->value);
    this->registerProperty ("solid", *text.solid->value);
    this->registerProperty ("parallaxDepth", *text.parallaxDepth->value);
    this->registerProperty ("pointSize", *text.pointSize->value);
    this->registerProperty ("text", *text.text->value);

    // Origin is registered by CObject.
    this->registerAnimations (
	{
	    text.scale.get (),
	    text.color.get (),
	    text.alpha.get (),
	    text.parallaxDepth.get (),
	    text.pointSize.get (),
	}
    );
}

CText::~CText () {
    if (m_layerHandle != Scripting::kInvalidLayerHandle) {
	this->getScene ().getScriptEngine ().destroyLayer (m_layerHandle);
	m_layerHandle = Scripting::kInvalidLayerHandle;
    }

    // The chain owns CPass instances that point at this renderable and the
    // base text FBO, so tear it down before any of those resources.
    this->m_effectChain.reset ();
    this->m_textFBO.reset ();
    this->m_texture.reset ();

    if (m_vbo != 0) {
	glDeleteBuffers (1, &m_vbo);
    }
    if (m_vao != 0) {
	glDeleteVertexArrays (1, &m_vao);
    }
    if (m_program != 0) {
	glDeleteProgram (m_program);
    }
    if (m_effectProgram != 0) {
	glDeleteProgram (m_effectProgram);
    }
    if (m_glyphTexture != 0) {
	glDeleteTextures (1, &m_glyphTexture);
    }
    if (m_ftFace != nullptr) {
	FT_Done_Face (m_ftFace);
    }
    if (m_ftLibrary != nullptr) {
	FT_Done_FreeType (m_ftLibrary);
    }
}

bool CText::isVisible () const { return this->m_text.visible->value->getBool (); }

const float& CText::getBrightness () const { return kIdentityFloat; }

const float& CText::getUserAlpha () const { return kIdentityFloat; }

const float& CText::getAlpha () const { return kIdentityFloat; }

const glm::vec3& CText::getColor () const { return kIdentityColor3; }

const glm::vec4& CText::getColor4 () const { return kIdentityColor4; }

const glm::vec3& CText::getCompositeColor () const { return kIdentityColor3; }

void CText::setup () {
    const bool scripted = m_text.text->value->getScriptSource ().has_value ();
    const auto& text = m_text.text->value->getString ();

    // Nothing to render and no script to produce text later → bail.
    if (text.empty () && !scripted) {
	return;
    }

    if (!initFreeType ()) {
	return;
    }

    if (!loadEmbeddedFont () && !loadSystemFont ()) {
	return;
    }

    const unsigned int pixelSize = computeEffectivePixelSize ();
    if (FT_Set_Pixel_Sizes (m_ftFace, 0, static_cast<FT_UInt> (pixelSize)) != 0) {
	sLog.error ("CText: FT_Set_Pixel_Sizes failed for object ", m_text.name);
	return;
    }
    m_lastPixelSize = pixelSize;

    buildShader ();
    // Scripted text may have an empty placeholder; use a single space so the
    // glyph texture has non-zero dimensions until the script produces a value.
    rebuildTextureFrom (text.empty () ? std::string (" ") : text);

    if (scripted) {
	initScriptLayer ();
    }

    // Effects are set up lazily on the first visible render: hidden language
    // layers, for example, should not allocate FBOs or compile effect shaders.
    m_valid = m_glyphTexture != 0 && m_program != 0 && m_vao != 0;
}

void CText::setupEffects () {
    if (this->m_effectsInitialized || m_text.effects.empty ()) {
	return;
    }

    const bool hasVisibleEffect = std::ranges::any_of (m_text.effects, [] (const auto& effect) {
	return effect != nullptr && effect->visible->value->getBool () && effect->effect != nullptr;
    });

    // Do not mark the layer as initialized when all effects are hidden: a
    // script may make one visible later, and setup should be retried then.
    if (!hasVisibleEffect) {
	return;
    }

    // Do not retry every frame when a shader/framebuffer cannot be created.
    this->m_effectsInitialized = true;

    // This runs from the first visible render, so creating FBOs/shader programs
    // must not leave the caller's framebuffer/viewport behind.
    ScopedRenderState renderState;

    this->buildEffectShader ();

    if (this->m_effectProgram == 0) {
	sLog.error ("CText: effects disabled for '", m_text.name, "' because the composite shader failed");
	return;
    }

    this->ensureEffectResources ();

    if (this->m_textFBO == nullptr) {
	return;
    }

    this->m_effectChain = std::make_unique<Effects::EffectChain> (*this, m_text.effects, this->m_effectSize);
    this->m_effectChain->registerScripts ([this] (const std::string& key, DynamicValue& value) {
	this->registerValueScript (key, value);
    });

    if (!this->m_effectChain->hasPasses ()) {
	this->m_effectChain.reset ();
	this->m_textFBO.reset ();
	this->m_texture.reset ();
    }
}

void CText::ensureEffectResources () {
    if (m_text.effects.empty () || m_effectProgram == 0) {
	return;
    }

    const glm::vec2 size = {
	std::max (1.0f, std::ceil (m_quadSize.x)),
	std::max (1.0f, std::ceil (m_quadSize.y)),
    };

    if (this->m_textFBO != nullptr && this->m_effectSize == size) {
	return;
    }

    this->m_effectSize = size;

    std::ostringstream name;
    name << "_rt_textGlyph_" << this->getId ();
    this->m_textFBO = this->create (name.str (), TextureFormat_ARGB8888, TextureFlags_ClampUVs, 1.0f, size, size);
    this->m_texture = this->m_textFBO;

    if (this->m_effectChain != nullptr) {
	this->m_effectChain->setSize (size);
    }
}

void CText::renderTextToFBO () {
    if (this->m_textFBO == nullptr) {
	return;
    }

    const auto width = static_cast<float> (this->m_textFBO->getRealWidth ());
    const auto height = static_cast<float> (this->m_textFBO->getRealHeight ());

    glBindFramebuffer (GL_FRAMEBUFFER, this->m_textFBO->getFramebuffer ());
    glViewport (0, 0, static_cast<GLsizei> (width), static_cast<GLsizei> (height));
    glDisable (GL_DEPTH_TEST);
    glDisable (GL_CULL_FACE);
    glDisable (GL_BLEND);
    glColorMask (true, true, true, true);
    GLfloat previousClearColor[4] = {};
    glGetFloatv (GL_COLOR_CLEAR_VALUE, previousClearColor);
    glClearColor (0.0f, 0.0f, 0.0f, 0.0f);
    glClear (GL_COLOR_BUFFER_BIT);
    glClearColor (previousClearColor[0], previousClearColor[1], previousClearColor[2], previousClearColor[3]);

    // The glyph quad is centered around the origin in its local pixel space.
    // Its color is baked into the FBO; only the layer alpha is applied when
    // the effect result is composited, so effect passes cannot double-tint.
    glm::vec4 color = this->resolveDrawColor ();
    color.a = 1.0f;

    const glm::mat4 mvp = glm::ortho (-width * 0.5f, width * 0.5f, -height * 0.5f, height * 0.5f, -1.0f, 1.0f);
    this->drawTexturedQuad (mvp, color, this->m_program, this->m_glyphTexture, false);
}

void CText::renderWithEffects (const glm::mat4& mvp) {
    // Capture before ensureEffectResources(): resizing FBOs binds/creates
    // framebuffers and must not become the destination we restore to.
    ScopedRenderState renderState;

    this->ensureEffectResources ();

    if (this->m_effectChain == nullptr || !this->m_effectChain->hasPasses () || this->m_effectProgram == 0) {
	// FBO creation during ensureEffectResources() may have left a text
	// framebuffer bound; return to the caller's target before the direct draw.
	renderState.restoreFramebuffer ();
	this->draw (mvp, this->resolveDrawColor ());
	return;
    }

    this->renderTextToFBO ();
    this->m_effectChain->render (this->m_textFBO);

    // The effect chain leaves its last target bound; composite into the
    // framebuffer that was active before the text layer started.
    renderState.restoreFramebuffer ();

    // The stock skew vertex pass was skipped inside the chain (it cannot fit
    // in the layer target); apply the same affine shear to the composite quad
    // here instead.
    glm::mat4 compositeMvp = mvp;

    if (this->m_effectChain->hasCompositeSkew ()) {
	compositeMvp
	    = mvp * Data::Utils::buildSkewTransform (this->m_logicalSize, this->m_effectChain->getCompositeSkew ());
    }

    const auto output = this->m_effectChain->getOutputTexture ();

    if (output == nullptr) {
	this->draw (compositeMvp, this->resolveDrawColor ());
	return;
    }

    // Color was baked into the base FBO. Apply only the layer alpha here so
    // opacity/glow/blur effects do not multiply the text color a second time.
    glm::vec4 finalColor = { 1.0f, 1.0f, 1.0f, this->resolveDrawColor ().a };
    this->drawEffectTexture (compositeMvp, finalColor);
}

bool CText::initFreeType () {
    if (FT_Init_FreeType (&m_ftLibrary) == 0) {
	return true;
    }
    sLog.error ("CText: FT_Init_FreeType failed for object ", m_text.name);
    return false;
}

bool CText::loadEmbeddedFont () {
    // Wallpapers packed in .pkg don't expose physical paths, so we read the font
    // into memory and use FT_New_Memory_Face. m_fontData must outlive the face.
    // `systemfont_*` references signal "use a system font"; let the fallback handle them.
    if (m_text.font.empty () || m_text.font.rfind ("systemfont_", 0) == 0) {
	return false;
    }

    try {
	auto stream = getAssetLocator ().read (m_text.font);
	stream->seekg (0, std::ios::end);
	const auto size = stream->tellg ();
	stream->seekg (0, std::ios::beg);
	m_fontData.resize (static_cast<size_t> (size));
	stream->read (reinterpret_cast<char*> (m_fontData.data ()), size);

	if (FT_New_Memory_Face (
		m_ftLibrary, m_fontData.data (), static_cast<FT_Long> (m_fontData.size ()), 0, &m_ftFace
	    )
	    == 0) {
	    return true;
	}

	sLog.error ("CText: FT_New_Memory_Face failed for '", m_text.font, "', falling back to system font");
    } catch (const std::exception& e) {
	sLog.error ("CText: cannot read font '", m_text.font, "': ", e.what (), ", falling back to system font");
    }

    m_fontData.clear ();
    return false;
}

bool CText::loadSystemFont () {
    const auto candidate = std::ranges::find_if (kFontCandidates, [] (const std::string& path) {
	return std::filesystem::exists (path);
    });

    if (candidate == kFontCandidates.end ()) {
	sLog.error ("CText: no usable system font found");
	return false;
    }

    if (FT_New_Face (m_ftLibrary, candidate->c_str (), 0, &m_ftFace) != 0) {
	sLog.error ("CText: FT_New_Face failed for ", *candidate);
	return false;
    }

    return true;
}

unsigned int CText::computeEffectivePixelSize () const {
    // WE converts pointsize to a fixed pixel EM independent of the canvas:
    // EM = pointsize * 4. The object's resolved scale then applies through the
    // model matrix like any other object; the size box is only used for effect
    // frames, and overflowing text is not shrunk.
    const float emPixels = m_text.pointSize->value->getFloat () * 4.0f;
    return std::min<unsigned int> (1024, std::max<unsigned int> (1u, static_cast<unsigned int> (emPixels)));
}

void CText::initScriptLayer () {
    const auto& script = m_text.text->value->getScriptSource ();

    if (!script.has_value ()) {
	return;
    }

    m_layerHandle = this->getScene ().getScriptEngine ().createLayerScript (
	*script, m_text.text->value->getProperties (), m_text.text->value->getString ()
    );

    if (m_layerHandle == Scripting::kInvalidLayerHandle) {
	sLog.error ("CText: createLayerScript failed for '", m_text.name, "'");
    }
}

void CText::rebuildTextureFrom (const std::string& text) {
    // Lay out before rasterizing; TextLayout owns line metrics and alignment so
    // dynamic text regenerates into the same box.
    //
    // Safe to call repeatedly: GL handles (texture, VAO, VBO) are reused when
    // already allocated, so dynamic/scripted text can regenerate the glyph
    // bitmap every time the rendered string changes without leaking.
    if (m_ftFace == nullptr || m_ftFace->size == nullptr) {
	sLog.error ("CText: font size is not initialized for object ", m_text.name);
	return;
    }

    const FontMetrics fontMetrics {
	.ascent = static_cast<int> (m_ftFace->size->metrics.ascender >> 6),
	.descent = static_cast<int> (-(m_ftFace->size->metrics.descender >> 6)),
	.lineHeight = static_cast<int> (m_ftFace->size->metrics.height >> 6),
    };

    const auto measureGlyph = [this] (const char32_t codepoint) -> GlyphMetrics {
	if (FT_Load_Char (m_ftFace, static_cast<FT_ULong> (codepoint), FT_LOAD_DEFAULT) != 0) {
	    return {};
	}

	const FT_GlyphSlot glyph = m_ftFace->glyph;
	return {
	    .advance = static_cast<int> (glyph->advance.x >> 6),
	    .width = static_cast<int> (glyph->metrics.width >> 6),
	    .height = static_cast<int> (glyph->metrics.height >> 6),
	    .bearingX = static_cast<int> (glyph->metrics.horiBearingX >> 6),
	    .bearingY = static_cast<int> (glyph->metrics.horiBearingY >> 6),
	};
    };

    TextLayoutOptions layoutOptions;
    layoutOptions.paddingX = static_cast<int> (std::max (0.0f, std::round (m_text.padding.x)));
    layoutOptions.paddingY = static_cast<int> (std::max (0.0f, std::round (m_text.padding.y)));

    if (m_text.alignment == "left") {
	layoutOptions.alignment = TextAlignment::Left;
    } else if (m_text.alignment == "right") {
	layoutOptions.alignment = TextAlignment::Right;
    }

    if (m_text.verticalalign == "top") {
	layoutOptions.verticalAlignment = TextVerticalAlignment::Top;
    } else if (m_text.verticalalign == "bottom") {
	layoutOptions.verticalAlignment = TextVerticalAlignment::Bottom;
    }

    const std::vector<std::u32string> lines = decodeLines (text);

    // Measure without a fixed box first so dynamic text can grow the stable
    // layout box when needed (but never shrink it back on shorter strings).
    TextLayoutOptions measureOptions = layoutOptions;
    measureOptions.boxWidth = 0;
    measureOptions.boxHeight = 0;
    const TextLayout measured = layoutLines (lines, fontMetrics, measureOptions, measureGlyph);

    // Anchors follow the glyph content, not the padding/stable box. This keeps
    // top/bottom-anchored text at the same scene position as before the box
    // was introduced while the box can still grow for effect FBO stability.
    m_contentSize = {
	std::max (0, measured.width - 2 * layoutOptions.paddingX),
	std::max (0, measured.height - 2 * layoutOptions.paddingY),
    };

    const int authoredWidth = static_cast<int> (std::max (0.0f, std::ceil (m_text.size.x)));
    const int authoredHeight = static_cast<int> (std::max (0.0f, std::ceil (m_text.size.y)));
    const int requiredWidth = std::max (authoredWidth, measured.width);
    const int requiredHeight = std::max (authoredHeight, measured.height);

    // Keep the current unquantized box for geometry-using effects. Unlike
    // m_boxSize below this may shrink: the stock skew angle follows the live
    // text aspect, while the FBO stays quantized and grow-only for stability.
    m_logicalSize = {
	static_cast<float> (std::max (1, requiredWidth)),
	static_cast<float> (std::max (1, requiredHeight)),
    };

    m_boxSize.x = std::max (m_boxSize.x, static_cast<float> (quantizeTextBox (static_cast<float> (requiredWidth))));
    m_boxSize.y = std::max (m_boxSize.y, static_cast<float> (quantizeTextBox (static_cast<float> (requiredHeight))));

    layoutOptions.boxWidth = static_cast<int> (m_boxSize.x);
    layoutOptions.boxHeight = static_cast<int> (m_boxSize.y);
    const TextLayout layout = layoutLines (lines, fontMetrics, layoutOptions, measureGlyph);

    std::vector<uint8_t> pixels (static_cast<size_t> (layout.width) * layout.height, 0);
    FT_GlyphSlot slot = m_ftFace->glyph;

    for (const auto& line : layout.lines) {
	int penX = line.x;

	for (const char32_t codepoint : line.text) {
	    if (FT_Load_Char (m_ftFace, static_cast<FT_ULong> (codepoint), FT_LOAD_RENDER) != 0) {
		continue;
	    }

	    const auto& bitmap = slot->bitmap;
	    const int originX = penX + slot->bitmap_left;
	    const int originY = line.baseline - slot->bitmap_top;

	    for (unsigned int row = 0; row < bitmap.rows; ++row) {
		const int dstY = originY + static_cast<int> (row);

		if (dstY < 0 || dstY >= layout.height) {
		    continue;
		}

		const auto* rowData = bitmap.buffer + static_cast<std::ptrdiff_t> (row) * bitmap.pitch;
		const int srcBegin = std::max (0, -originX);
		const int srcEnd = std::min (static_cast<int> (bitmap.width), layout.width - originX);

		if (srcEnd > srcBegin) {
		    std::copy_n (
			rowData + srcBegin, srcEnd - srcBegin,
			pixels.begin () + static_cast<std::ptrdiff_t> (dstY) * layout.width + originX + srcBegin
		    );
		}
	    }

	    penX += slot->advance.x >> 6;
	}
    }

    const bool firstUpload = (m_glyphTexture == 0);
    if (firstUpload) {
	glGenTextures (1, &m_glyphTexture);
    }
    glBindTexture (GL_TEXTURE_2D, m_glyphTexture);
    glPixelStorei (GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D (GL_TEXTURE_2D, 0, GL_RED, layout.width, layout.height, 0, GL_RED, GL_UNSIGNED_BYTE, pixels.data ());
    if (firstUpload) {
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }

    m_quadSize = { static_cast<float> (layout.width), static_cast<float> (layout.height) };
    m_lastRenderedText = text;

    uploadQuadVertices ();
}

void CText::buildShader () {
    GLuint vs = compileShader (GL_VERTEX_SHADER, kVertexShader);
    GLuint fs = compileShader (GL_FRAGMENT_SHADER, kFragmentShader);
    if (vs == 0 || fs == 0) {
	if (vs) {
	    glDeleteShader (vs);
	}
	if (fs) {
	    glDeleteShader (fs);
	}
	return;
    }

    m_program = glCreateProgram ();
    glAttachShader (m_program, vs);
    glAttachShader (m_program, fs);
    glLinkProgram (m_program);
    glDeleteShader (vs);
    glDeleteShader (fs);

    GLint status = GL_FALSE;
    glGetProgramiv (m_program, GL_LINK_STATUS, &status);
    if (status != GL_TRUE) {
	char log[1024];
	glGetProgramInfoLog (m_program, sizeof (log), nullptr, log);
	sLog.error ("CText program link failed: ", log);
	glDeleteProgram (m_program);
	m_program = 0;
	return;
    }

    m_uMVP = glGetUniformLocation (m_program, "uMVP");
    m_uColor = glGetUniformLocation (m_program, "uColor");
    m_uTexture = glGetUniformLocation (m_program, "uTexture");
}

void CText::buildEffectShader () {
    constexpr const char* kEffectFragmentShader = R"glsl(
#version 330 core
in vec2 vUV;
uniform sampler2D uTexture;
uniform vec4 uColor;
out vec4 FragColor;
void main() {
    vec4 c = texture(uTexture, vUV);
    FragColor = vec4(c.rgb * uColor.rgb, c.a * uColor.a);
}
)glsl";

    GLuint vs = compileShader (GL_VERTEX_SHADER, kVertexShader);
    GLuint fs = compileShader (GL_FRAGMENT_SHADER, kEffectFragmentShader);

    if (vs == 0 || fs == 0) {
	if (vs) {
	    glDeleteShader (vs);
	}
	if (fs) {
	    glDeleteShader (fs);
	}
	return;
    }

    m_effectProgram = glCreateProgram ();
    glAttachShader (m_effectProgram, vs);
    glAttachShader (m_effectProgram, fs);
    glLinkProgram (m_effectProgram);
    glDeleteShader (vs);
    glDeleteShader (fs);

    GLint status = GL_FALSE;
    glGetProgramiv (m_effectProgram, GL_LINK_STATUS, &status);

    if (status != GL_TRUE) {
	char log[1024];
	glGetProgramInfoLog (m_effectProgram, sizeof (log), nullptr, log);
	sLog.error ("CText effect program link failed: ", log);
	glDeleteProgram (m_effectProgram);
	m_effectProgram = 0;
	return;
    }

    m_effectUMVP = glGetUniformLocation (m_effectProgram, "uMVP");
    m_effectUColor = glGetUniformLocation (m_effectProgram, "uColor");
    m_effectUTexture = glGetUniformLocation (m_effectProgram, "uTexture");
}

void CText::uploadQuadVertices () {
    // Quad centered at the origin, sized in pixels. Scene-space placement is
    // done via the model matrix using the object's origin/scale. VBO contents
    // are re-uploaded whenever the glyph bitmap is rebuilt so the quad always
    // matches the current texture dimensions.
    const float hx = m_quadSize.x * 0.5f;
    const float hy = m_quadSize.y * 0.5f;
    // With vflip=true (Wayland/GLFW), GL y- = screen top. So the quad bottom (y=-hy,
    // lower GL y) appears at screen top. UV.v=0 here = FT glyph top → shows at screen top ✓
    const float verts[] = {
	// pos        // uv
	-hx, -hy, 0.0f, 0.0f, hx, -hy, 1.0f, 0.0f, hx,  hy, 1.0f, 1.0f,
	-hx, -hy, 0.0f, 0.0f, hx, hy,  1.0f, 1.0f, -hx, hy, 0.0f, 1.0f,
    };

    const bool firstUpload = (m_vao == 0);
    if (firstUpload) {
	glGenVertexArrays (1, &m_vao);
	glGenBuffers (1, &m_vbo);
    }
    glBindVertexArray (m_vao);
    glBindBuffer (GL_ARRAY_BUFFER, m_vbo);
    glBufferData (GL_ARRAY_BUFFER, sizeof (verts), verts, GL_DYNAMIC_DRAW);
    if (firstUpload) {
	glEnableVertexAttribArray (0);
	glVertexAttribPointer (0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof (float), reinterpret_cast<void*> (0));
	glEnableVertexAttribArray (1);
	glVertexAttribPointer (
	    1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof (float), reinterpret_cast<void*> (2 * sizeof (float))
	);
    }
    glBindVertexArray (0);
}

bool CText::prepareFrame () {
    std::string renderedText = m_lastRenderedText;

    if (m_layerHandle != Scripting::kInvalidLayerHandle) {
	auto& se = this->getScene ().getScriptEngine ();
	se.tickLayer (
	    m_layerHandle, static_cast<double> (getScene ().getTime ()),
	    static_cast<double> (getScene ().getDeltaTime ()), static_cast<double> (getScene ().getFps ())
	);
	const std::string current = se.layerText (m_layerHandle);
	renderedText = current.empty () ? std::string (" ") : current;
    } else {
	renderedText = m_text.text->value->getString ();

	if (renderedText.empty ()) {
	    renderedText = " ";
	}
    }

    const unsigned int pixelSize = computeEffectivePixelSize ();

    if (pixelSize != m_lastPixelSize) {
	if (FT_Set_Pixel_Sizes (m_ftFace, 0, static_cast<FT_UInt> (pixelSize)) != 0) {
	    sLog.error ("CText: FT_Set_Pixel_Sizes failed for object ", m_text.name);
	    return false;
	}

	m_lastPixelSize = pixelSize;
	// A font-size change may legitimately make the box smaller; dynamic text
	// width changes at the same size stay grow-only.
	m_boxSize = { 0.0f, 0.0f };
	m_logicalSize = { 0.0f, 0.0f };
	rebuildTextureFrom (renderedText);
    } else if (renderedText != m_lastRenderedText) {
	rebuildTextureFrom (renderedText);
    }

    return true;
}

glm::vec4 CText::resolveDrawColor () const {
    const glm::vec4 color = m_text.color->value->getVec4 ();
    const float alpha = m_text.alpha->value->getFloat ();
    // SceneScript color updates are Vec3 values: their fourth component is not
    // authored opacity. Using it here made every scripted text layer fully
    // transparent. Only a real Vec4 color carries its own alpha; Vec3 colors
    // rely on the text layer's separate alpha setting.
    const float colorAlpha = m_text.color->value->getType () == DynamicValue::Vec4 ? color.a : 1.0f;
    const glm::vec3 propagatedTint = collectCompositeTint (this->getScene (), this->getObject ());

    return {
	color.r * propagatedTint.r,
	color.g * propagatedTint.g,
	color.b * propagatedTint.b,
	colorAlpha * alpha,
    };
}

glm::vec3 CText::anchorOffset (const glm::vec3& scale, bool topIsPositive) const {
    // Anchoring is pure math on layout values; keep it out of the renderer so
    // it can be covered by unit tests (see Data/Utils/TextAnchor.h).
    const Data::Utils::TextAnchorInput input = {
	.contentSize = m_contentSize,
	.boxSize = m_boxSize,
	.padding = m_text.padding,
	.anchor = m_text.anchor,
	.alignment = m_text.alignment,
	.verticalAlignment = m_text.verticalalign,
	.scale = scale,
	.topIsPositive = topIsPositive,
    };

    return Data::Utils::computeTextAnchorOffset (input);
}

void CText::render () {
    if (!m_valid || !m_text.visible->value->getBool ()) {
	return;
    }

    if (!prepareFrame ()) {
	return;
    }

    if (!m_text.effects.empty () && !m_effectsInitialized) {
	this->setupEffects ();
    }

#if !NDEBUG
    std::string str = "Text " + this->getObject ().name + " (" + std::to_string (this->getObject ().id) + ")";
    glPushDebugGroup (GL_DEBUG_SOURCE_APPLICATION, 0, -1, str.c_str ());
#endif /* DEBUG */

    const auto transform = this->resolveTransform (this->getObject ());
    const glm::vec3& scale = transform.scale;
    const glm::vec3& origin = transform.origin;
    const auto& camera = getScene ().getCamera ();
    const bool isOrthogonal = camera.isOrthogonal ();

    // 2D scenes position layers in design/projection pixels with a Y-down
    // top-left origin; GL is Y-up and centered, so shift X by -sceneWidth/2
    // and mirror Y about y = sceneHeight/2. 3D scenes author layer origins in
    // world units, so the origin is used as-is through the perspective camera.
    glm::vec3 modelOrigin = origin;

    if (isOrthogonal) {
	const auto sceneWidth = static_cast<float> (getScene ().getWidth ());
	const auto sceneHeight = static_cast<float> (getScene ().getHeight ());

	modelOrigin = {
	    origin.x - sceneWidth * 0.5f,
	    sceneHeight * 0.5f - origin.y,
	    origin.z,
	};
    }

    // The anchor point stays on the origin; the box is offset from it and
    // rotates with the object. Rotate by the parent-chain accumulated angle,
    // negated like CImage/CParticle to compensate the Y-flipped coordinate system.
    glm::mat4 model = glm::translate (glm::mat4 (1.0f), modelOrigin);
    if (transform.angle != 0.0f) {
	model = glm::rotate (model, -transform.angle, glm::vec3 (0.0f, 0.0f, 1.0f));
    }
    model = glm::translate (model, this->anchorOffset (scale, true));
    model = glm::scale (model, scale);

    if (camera.isYFlipped ()) {
	// The projection is Y-flipped for the scene FBO while the glyph quad is
	// authored for the 2D (non-flipped) path, so mirror the quad vertically in
	// its own plane. The quad is centered, so this does not move the layer.
	model = glm::scale (model, glm::vec3 (1.0f, -1.0f, 1.0f));
    }

    const glm::mat4 viewProjection = camera.getProjection () * camera.getLookAt ();
    glm::mat4 mvp = viewProjection * model;

    // Text is a 2D layer first, even when it has effects. Apply the authored
    // parallax depth exactly like CImage so labels stay attached to their
    // screens/cockpit when the cursor moves. 3D scenes move the camera instead
    // of individual layers, matching CParticle.
    const auto& sceneData = this->getScene ().getScene ();
    if (isOrthogonal && sceneData.camera.parallax.enabled
	&& !this->getScene ().getContext ().getApp ().getContext ().settings.mouse.disableparallax) {
	const glm::vec2 depth = m_text.parallaxDepth->value->getVec2 ();
	const glm::vec2* displacement = this->getScene ().getParallaxDisplacement ();
	const glm::vec2 offset = {
	    -depth.x * displacement->x * camera.getWidth (),
	    -depth.y * displacement->y * camera.getHeight (),
	};
	// The layout box is the actual rendered extent; m_text.size is only the
	// authored minimum and may be zero for auto-sized labels.
	const glm::vec2 scaledSize = m_boxSize * glm::vec2 (scale);
	const glm::vec2 clamped = this->getScene ().clampParallaxOffset (offset, scaledSize);

	// The offset is a world-space displacement. Multiply it into the view
	// projection instead of post-multiplying the model matrix, otherwise the
	// text's own scale/rotation would scale the parallax (0.5 scale moved the
	// label half as far as its click area in 2348914357).
	const glm::mat4 parallax = glm::translate (glm::mat4 (1.0f), glm::vec3 (clamped.x, clamped.y, 0.0f));
	mvp = viewProjection * parallax * model;
    }

    if (this->m_effectChain != nullptr && this->m_effectChain->hasPasses ()) {
	this->renderWithEffects (mvp);
    } else {
	this->draw (mvp, this->resolveDrawColor ());
    }

#if !NDEBUG
    glPopDebugGroup ();
#endif /* DEBUG */
}

void CText::renderLocal (float width, float height) {
    if (!m_valid || !m_text.visible->value->getBool () || width <= 0.0f || height <= 0.0f) {
	return;
    }

    if (!prepareFrame ()) {
	return;
    }

    if (!m_text.effects.empty () && !m_effectsInitialized) {
	this->setupEffects ();
    }

    const glm::vec3 localOrigin = m_text.origin->value->getVec3 ();
    const glm::vec3 localScale = m_text.scale->value->getVec3 ();
    const glm::vec3 localAnchor = { width * 0.5f + localOrigin.x, height * 0.5f - localOrigin.y, 0.0f };

    // Capture space: the composition layer's local rectangle. The child's
    // origin is relative to the layer center and uses the scene's Y-down
    // convention; the local ortho projection is Y-up because the composited
    // capture flips V again. As in CText::render, the text's own angle is
    // ignored; the layer's rotation is applied when the capture is composited.
    glm::mat4 model = glm::translate (glm::mat4 (1.0f), localAnchor);
    model = glm::translate (model, this->anchorOffset (localScale, false));
    model = glm::scale (model, localScale);

    const glm::mat4 mvp = glm::ortho (0.0f, width, 0.0f, height, -1.0f, 1.0f) * model;

    if (this->m_effectChain != nullptr && this->m_effectChain->hasPasses ()) {
	this->renderWithEffects (mvp);
    } else {
	this->draw (mvp, this->resolveDrawColor ());
    }
}

void CText::draw (const glm::mat4& mvp, const glm::vec4& color) {
    this->drawTexturedQuad (mvp, color, this->m_program, this->m_glyphTexture, true);
}

void CText::drawEffectTexture (const glm::mat4& mvp, const glm::vec4& color) {
    if (this->m_effectChain == nullptr) {
	return;
    }

    const auto output = this->m_effectChain->getOutputTexture ();

    if (output == nullptr) {
	return;
    }

    this->drawTexturedQuad (mvp, color, this->m_effectProgram, output->getTextureID (0), true);
}

void CText::drawTexturedQuad (
    const glm::mat4& mvp, const glm::vec4& color, GLuint program, GLuint texture, bool blend
) {
    if (program == 0) {
	return;
    }

    if (blend) {
	glEnable (GL_BLEND);
	glBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    } else {
	glDisable (GL_BLEND);
    }

    glUseProgram (program);

    if (program == this->m_effectProgram) {
	glUniformMatrix4fv (this->m_effectUMVP, 1, GL_FALSE, glm::value_ptr (mvp));
	glUniform4f (this->m_effectUColor, color.r, color.g, color.b, color.a);
    } else {
	glUniformMatrix4fv (this->m_uMVP, 1, GL_FALSE, glm::value_ptr (mvp));
	glUniform4f (this->m_uColor, color.r, color.g, color.b, color.a);
    }

    glActiveTexture (GL_TEXTURE0);
    glBindTexture (GL_TEXTURE_2D, texture);

    if (program == this->m_effectProgram) {
	glUniform1i (this->m_effectUTexture, 0);
    } else {
	glUniform1i (this->m_uTexture, 0);
    }

    glBindVertexArray (m_vao);
    glDrawArrays (GL_TRIANGLES, 0, 6);
    glBindVertexArray (0);
}
