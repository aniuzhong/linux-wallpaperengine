#pragma once

#include "Adapters/VectorAdapter.h"
#include "ConsoleObject.h"
#include "EngineObject.h"
#include "InputObject.h"
#include "LocalStorageObject.h"
#include "Modules/ScriptModule.h"
#include "SceneObject.h"

#include <chrono>
#include <filesystem>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "WallpaperEngine/Data/Model/DynamicValue.h"
#include "WallpaperEngine/Data/Model/Types.h"
#include "WallpaperEngine/Media/MediaSource.h"

namespace WallpaperEngine::Media {
class MediaSource;
}
extern "C" {
#include "quickjs.h"
}

namespace WallpaperEngine::Render::Wallpapers {
class CScene;
}

namespace WallpaperEngine::Scripting {
class ScriptPropertiesObject;
class ScriptableObject;
namespace Adapters {
    class ScriptableObjectAdapter;
}
using namespace WallpaperEngine::Data::Model;

// Opaque handle returned by createLayerScript. 0 means invalid / not created.
using ScriptLayerHandle = int;
static constexpr ScriptLayerHandle kInvalidLayerHandle = 0;

class ScriptEngine {
public:
    struct LoadedModule {
	DynamicValue& value;
	std::string key;
	JSValue module = JS_UNDEFINED;
	JSValue thisLayer = JS_UNDEFINED;
	ScriptableObject* object = nullptr;
	uint32_t cursorHandlerMask = 0;
	size_t order = 0;
	bool hasInit = false;
	bool initialized = false;
	/** A failed init/update/media/cursor handler disables the script to avoid repeating the failure every frame */
	bool disabled = false;
    };
    struct JSObjectAdapters {
	std::unique_ptr<Adapters::VectorAdapter<4>> vec4;
	std::unique_ptr<Adapters::VectorAdapter<3>> vec3;
	std::unique_ptr<Adapters::VectorAdapter<2>> vec2;
	std::unique_ptr<Adapters::ScriptableObjectAdapter> object;
    };

    ~ScriptEngine ();
    ScriptEngine (Render::Wallpapers::CScene& scene, Media::MediaSource& mediaSource);
    ScriptEngine (const ScriptEngine&) = delete;
    ScriptEngine& operator= (const ScriptEngine&) = delete;

    JSRuntime* getRuntime () const { return m_runtime; }
    JSContext* getContext () const { return m_context; }
    JSValue getGlobalThis () const { return m_globalThis; }
    LoadedModule* getRunningModule () const { return m_runningModule; }
    JSValue dynamicToJs (DynamicValue& value) const;

    /**
     * openUserShortcut is only valid inside cursorDown / cursorUp / cursorClick
     * and only once per user click. These helpers are driven by CScene's cursor
     * dispatch and checked by EngineObject.
     */
    [[nodiscard]] bool isUserShortcutEventActive () const { return m_userShortcutEventActive; }
    [[nodiscard]] bool hasAttemptedUserShortcut () const { return m_userShortcutAttempted; }
    void markUserShortcutAttempted () { m_userShortcutAttempted = true; }
    /**
     * Records that openUserShortcut rejected a second call in the same click.
     * The cursor dispatcher uses this to keep the module enabled: WE throws a
     * SceneScript error, but a duplicate call should not disable the whole
     * layer script for the rest of the wallpaper's lifetime.
     */
    void markUserShortcutLimitExceeded () { m_userShortcutLimitExceeded = true; }
    [[nodiscard]] bool consumeUserShortcutLimitExceeded () {
	const bool result = m_userShortcutLimitExceeded;
	m_userShortcutLimitExceeded = false;
	return result;
    }
    /** Resets the per-click guard when a new mouse press starts. */
    void beginPointerInteraction () { m_userShortcutAttempted = false; }
    /** Builds the JS object exposed to scripts as engine.userProperties. */
    JSValue userPropertiesToJs () const;
    bool writeJsValue (JSContext* ctx, JSValue value, DynamicValue& source);

    /**
     * Evaluate a WallpaperEngine script's update() function.
     *
     * @param key The full JS script text (ES6 module with export function update(value))
     * @param currentValue The current value to pass to update()
     * @return The modified value from update(), or a copy of currentValue on error
     */
    void queueScript (const std::string& key, DynamicValue& currentValue, ScriptableObject& object);

    /** Drop every script attached to an object that is about to be destroyed. */
    void removeScriptsForObject (ScriptableObject& object);

    /**
     * Runs a frame tick in the javascript engine. Dispatches any pending events,
     * timeouts, intervals AND calls any update() functions.
     */
    void tick ();

    /** Runs deferred init() and first update() calls once the scene is fully built. */
    void initialize ();

    /** Whether any script on this object exports one of the cursor event handlers */
    [[nodiscard]] bool hasCursorHandler (ScriptableObject& object) const;
    /** Dispatch a cursor event to every script attached to the object */
    void dispatchCursorEvent (
	ScriptableObject& object, const char* name, const glm::vec3& worldPosition, const glm::vec2& localPosition
    );

    // -------------------------------------------------------------------
    // Layer-script API (Phase 2 — dynamic text)
    // -------------------------------------------------------------------
    //
    // Wallpaper Engine text-object scripts follow a lifecycle pattern that
    // cannot be evaluated with the simple `update(value) -> value` contract
    // above. They typically look like:
    //
    //   'use strict';
    //   export var scriptProperties = createScriptProperties()…finish();
    //   export function init()   { /* subscribe to events, cache data    */ }
    //   export function update() { thisLayer.text = computeCurrentText(); }
    //
    // The script mutates a `thisLayer` object in place instead of returning
    // a value, and lifecycle functions are optional. The API below keeps
    // per-layer state alive across frames so `init()` runs once and
    // `update()` re-runs every tick.

    /**
     * Create a persistent "layer script" from a WE text-object script.
     *
     * @param scriptSource The full JS script text.
     * @param initialScriptProps Initial values for scriptProperties entries.
     *        Ownership stays with the caller; we only snapshot current values.
     * @param initialText Initial value of `thisLayer.text` (usually the
     *        static placeholder carried in the JSON).
     * @return A positive handle, or kInvalidLayerHandle if evaluation failed.
     */
    ScriptLayerHandle createLayerScript (
	const std::string& scriptSource, std::map<std::string, UserSettingUniquePtr>& initialScriptProps,
	const std::string& initialText
    );

    /**
     * Advance a layer by one frame.
     *
     * On the first call, invokes `init()` (if defined) before `update()`.
     * Updates a `thisScene` context visible to the script (time, fps).
     * Silently no-ops if the handle is invalid.
     */
    void tickLayer (ScriptLayerHandle handle, double time, double deltaTime, double fps);

    /**
     * Read the current value of `thisLayer.text` for the given layer.
     * Returns an empty string if the handle is invalid.
     */
    std::string layerText (ScriptLayerHandle handle);

    /**
     * Tear down a layer: invokes `destroy()` (if defined) and frees state.
     */
    void destroyLayer (ScriptLayerHandle handle);

    const JSObjectAdapters& getAdapters () const { return m_adapters; }
    const Render::Wallpapers::CScene& getScene () const { return m_scene; }
    const std::map<std::string, std::unique_ptr<Modules::ScriptModule>>& getModules () const { return m_modules; }

private:
    JSValue call (JSValue module, int argc, JSValueConst argv[], const char* name);
    void activateModule (LoadedModule& module);
    void disableModule (LoadedModule& module, const std::string& context);
    bool runInit (LoadedModule& module);
    bool runUpdate (LoadedModule& module, const std::string& context, const std::string& failure);
    bool initializeModule (LoadedModule& module);

    void installBuiltins ();
    /** Sends the initial (complete) user-properties snapshot to loaded scripts. */
    void dispatchApplyUserProperties ();
    /** Re-sends user properties when the shortcuts config file changed. */
    void refreshUserShortcuts ();

    void notifyMediaUpdate (const Media::MediaSource::MediaInfo& media);

    // Installs globalThis.__layers and related helpers. Called lazily.
    void ensureLayerRegistry ();

    JSRuntime* m_runtime = nullptr;
    JSContext* m_context = nullptr;
    JSValue m_globalThis;
    /** Per-runtime class ID for the ITextureAnimation wrapper objects */
    JSClassID m_textureAnimationClassId = 0;
    Render::Wallpapers::CScene& m_scene;
    std::unique_ptr<EngineObject> m_engineObject;
    std::unique_ptr<InputObject> m_inputObject;
    std::unique_ptr<SceneObject> m_sceneObject;
    std::unique_ptr<ConsoleObject> m_consoleObject;
    std::unique_ptr<ScriptPropertiesObject> m_scriptPropertiesObject;
    std::unique_ptr<LocalStorageObject> m_localStorageObject;

    std::map<std::string, std::unique_ptr<Modules::ScriptModule>> m_modules = {};
    std::map<std::string, LoadedModule> m_scriptModules = {};

    LoadedModule* m_runningModule = nullptr;
    size_t m_nextModuleOrder = 0;
    bool m_sceneReady = false;

    /** True while dispatching cursorDown / cursorUp / cursorClick. */
    bool m_userShortcutEventActive = false;
    /** True once openUserShortcut was attempted during the current click. */
    bool m_userShortcutAttempted = false;
    /** Set when a duplicate call must not permanently disable the script. */
    bool m_userShortcutLimitExceeded = false;
    /** Avoids stat'ing the shortcut config for wallpapers that have no slots. */
    bool m_hasUserShortcutProperties = false;
    std::filesystem::file_time_type m_userShortcutRevision = {};
    std::chrono::steady_clock::time_point m_lastUserShortcutCheck = std::chrono::steady_clock::now ();

    ScriptLayerHandle m_nextLayerId = 1;
    bool m_layerRegistryReady = false;
    std::map<ScriptLayerHandle, bool> m_layerInitialized;
    bool m_builtinsInstalled = false;
    [[maybe_unused]] Media::MediaSource& m_mediaSource;
    std::function<void ()> m_unregisterMediaUpdateCallback;
    std::function<void ()> m_unregisterAlbumArtUpdateCallback;

    JSObjectAdapters m_adapters;
};
} // namespace WallpaperEngine::Scripting
