#pragma once
#include "sources/ContentSource.h"
#include "sources/AudioFeatures.h"
#include "render/ShaderProgram.h"
#include "render/Framebuffer.h"
#include "render/Mesh.h"
#include <glm/glm.hpp>
#include <string>
#include <vector>
#include <variant>
#include <memory>
#include <map>

// ISF input parameter types
// Native 3D scene role (ISF header "ROLE": surface | emissive | volume |
// sdf | post). None = a plain 2D shader (a card facing the camera in 3D).
enum class SceneRole { None = 0, Surface, Emissive, Volume, SDF, Post };
inline const char* sceneRoleName(SceneRole r) {
    switch (r) {
        case SceneRole::Surface:  return "surface";
        case SceneRole::Emissive: return "emissive";
        case SceneRole::Volume:   return "volume";
        case SceneRole::SDF:      return "sdf";
        case SceneRole::Post:     return "post";
        default: return "";
    }
}
// What the compositor hands a role shader each frame (card -> world model,
// the zone camera and lights). Uploaded as the scene* uniforms.
struct SceneView {
    glm::mat4 model{1.0f}, view{1.0f}, proj{1.0f};
    glm::vec3 camPos{0.0f, 0.0f, 3.0f};
    bool lightOn = false;
    glm::vec3 lightDir{0.0f, 0.0f, 1.0f}, lightColor{1.0f}, ambient{0.35f};
    int pointCount = 0;
    glm::vec4 pointPos[4];
    glm::vec3 pointCol[4];
};

struct ISFInput {
    std::string name;
    std::string type; // "float", "color", "bool", "point2D", "text"

    // Optional ISF JSON fields used only for display clarity — never touched
    // by persistence, audio/image/text bindings, or event-target lookups
    // (all of those key by `name`, confirmed safe to add without migration).
    //   "LABEL": human-readable param name, shown instead of the raw NAME.
    //   "GROUP": clusters params under a subtle sub-header in the panel;
    //            empty = ungrouped (renders exactly as before this field existed).
    std::string label;
    std::string group;
    //   "AUDIO": false → structural control (count, pitch, resolution…) that
    //            no automatic reactivity recipe may bind. Manual bindings
    //            still work; the inspector just never rolls it into a recipe.
    bool noAudio = false;

    // Current value (variant for type safety)
    std::variant<float, glm::vec4, bool, glm::vec2, std::string> value;

    // Float range
    float minVal = 0.0f;
    float maxVal = 1.0f;
    float defaultFloat = 0.0f;

    // Color default
    glm::vec4 defaultColor = {1.0f, 1.0f, 1.0f, 1.0f};

    // Bool default
    bool defaultBool = false;

    // Point2D range/default
    glm::vec2 minVec = {0.0f, 0.0f};
    glm::vec2 maxVec = {1.0f, 1.0f};
    glm::vec2 defaultVec = {0.5f, 0.5f};

    // Text default
    std::string defaultText;

    // Long (enum) — parallel arrays for VALUES and LABELS so the UI can show
    // named pills instead of a numeric slider when labels are present.
    std::vector<int>         longValues;
    std::vector<std::string> longLabels;

    // Event (button) extras — set from custom ISF JSON fields:
    //   "MOMENTARY": true  -> press-and-hold; uniform mirrors held state.
    //   "TARGET": "seed"   -> on tap, randomize the named float param.
    bool        momentary  = false;
    std::string eventTarget;

    // ISF "IMPORTED" image (data texture shipped next to the .fs, e.g. a
    // baked SDF atlas): path relative to the shader. Auto-bound on load,
    // hidden from the TEXTURE pickers.
    std::string importedPath;

    // Easel kit input (TEXTURE kit): lives in the param list / pickers but is
    // never declared in the shader's GLSL — the kit post pass consumes it.
    bool kit = false;
};

// Ping-pong FBO pair for persistent ISF pass buffers
struct PingPongFBO {
    Framebuffer a;
    Framebuffer b;
    int current = 0; // 0: read from a, write to b; 1: read from b, write to a

    Framebuffer& readFBO()  { return current == 0 ? a : b; }
    Framebuffer& writeFBO() { return current == 0 ? b : a; }
    void swap() { current ^= 1; }
};

// ISF pass descriptor
struct ISFPass {
    std::string target;     // buffer name, empty for final pass
    bool persistent = false;
    int simWidth = 0, simHeight = 0; // downscaled size for simulation passes
    // ISF per-pass WIDTH/HEIGHT expressions (e.g. "1024", "$HEIGHT/2",
    // "floor($simRes*$HEIGHT/$WIDTH)"). Empty = canvas size.
    std::string widthExpr, heightExpr;
    bool floatTarget = false;   // ISF "FLOAT": true -> RGBA32F buffers
    std::unique_ptr<PingPongFBO> ppFBO; // only for passes with a target
};

// External texture bound to an ISF image input
struct ImageBinding {
    GLuint textureId = 0;
    int width = 0;
    int height = 0;
    uint32_t sourceLayerId = 0; // layer ID providing the texture (0 = none)
    bool flippedV = false;      // source is top-down (NDI etc.)
    // File-backed binding (TEXTURE dropdown "Load Image File..."):
    // the ShaderSource OWNS the texture; sourceLayerId stays 0.
    std::string filePath;
    std::shared_ptr<class Texture> ownedTex;
    bool flippedH = false;      // sample mirrored (selfie-view body camera fed to an un-mirrored shader)
};

// AudioSignal + AudioBinding moved to a shared header so non-shader sources
// (FluidSource) can reuse the same binding model + follower.
#include "sources/AudioBinding.h"

class ShaderSource : public ContentSource {
public:
    ~ShaderSource() override = default;

    // Load from ISF .fs file (optionally with paired .vs)
    bool loadFromFile(const std::string& path);

    // GLSL compile/link error from the last failed load (for Push Further
    // retry feedback). Empty if the last load succeeded.
    std::string lastError() const { return m_lastError; }
    std::string m_lastError;

    // Load from raw ISF source code (for live bridge)
    bool loadFromCode(const std::string& isfSource);

    // Recompile with new source (hot-reload)
    bool reload(const std::string& isfSource);

    void update() override;

    // Undo-orphan parking: drops the render target + multipass ping-pong
    // buffers (the VRAM); keeps m_rawFragment, parsed metadata and the
    // compiled program. update() lazily rebuilds the FBO storage.
    void suspend() override;

    // The MOTION kit's post pass (drift/spin/breath/sway) writes to a second
    // FBO; when it ran this frame the composite reads that instead.
    GLuint textureId() const override {
        if (!m_initialized) return 0;
        return m_motionActive ? m_motionFbo.textureId() : m_fbo.textureId();
    }
    bool isInitialized() const { return m_initialized; }
    int width() const override { return m_width; }
    int height() const override { return m_height; }
    std::string typeName() const override { return "Shader"; }
    std::string sourcePath() const override { return m_path; }

    // ISF parameter access
    const std::vector<ISFInput>& inputs() const { return m_inputs; }
    std::vector<ISFInput>& inputs() { return m_inputs; }

    // Set parameter by name
    void setFloat(const std::string& name, float v);
    void setColor(const std::string& name, const glm::vec4& v);
    void setBool(const std::string& name, bool v);
    void setPoint2D(const std::string& name, const glm::vec2& v);
    void setText(const std::string& name, const std::string& text);

    // Audio state for ISF shaders (Shader-Claw naming convention)
    void setAudioState(float rms, float bass, float mid, float high, GLuint fftTex);

    // New Audio Feature Bus — full per-frame perceptual feature set. Stores the
    // struct AND mirrors the legacy audioLevel/Bass/Mid/High/FFT fields so old
    // shaders keep working unchanged.
    void setAudioFeatures(const AudioFeatures& f);

    // Mouse state for interactive shaders (CFD paint, etc.)
    void setMouseState(float x, float y, bool down);

    // Age (seconds) of the currently displayed `msg` text. Set by Application
    // from the typewriter timer in the DataBus binding push. Drives spawn/
    // exit lifecycle for shaders like text_clusters that animate around the
    // utterance window. -1 = no active message; 0+ = seconds since the
    // current utterance started typing.
    void setMsgAge(float seconds) { m_msgAge = seconds; }

    // Bind an external texture to an ISF image input by name
    void bindImageInput(const std::string& name, GLuint texId, int w, int h, uint32_t sourceLayerId, bool flippedV = false);
    // Bind an image FILE directly (the source owns the loaded texture).
    bool bindImageFileInput(const std::string& name, const std::string& path);
    void bindImportedImages();
    void unbindImageInput(const std::string& name);

    // Global Motion Ease (0 = raw audio, 1 = very smooth): attack/release
    // smoothing applied to the core audio uniforms of EVERY shader so music
    // never slams the visuals. One knob, app-wide (Output menu).
    static float sMotionEase;
    const std::map<std::string, ImageBinding>& imageBindings() const { return m_imageBindings; }
    std::map<std::string, ImageBinding>& imageBindings() { return m_imageBindings; }

    // Audio-reactive parameter bindings
    std::map<std::string, AudioBinding>& audioBindings() { return m_audioBindings; }
    const std::map<std::string, AudioBinding>& audioBindings() const { return m_audioBindings; }
    void applyAudioBindings(float level, float bass, float mid, float high, float beat,
                            float dt, class MIDIManager* midi = nullptr,
                            float energy = 0.0f, float build = 0.0f, float drop = 0.0f,
                            float silence = 0.0f, float momentum = 0.5f);

    // Resolution (defaults to 1920x1080, can be changed)
    void setResolution(int w, int h);

    // ISF metadata
    const std::string& description() const { return m_description; }
    const std::string& credit() const { return m_credit; }

    bool isShader() const { return true; }

    // ── native 3D scene role ──────────────────────────────────────────
    SceneRole sceneRole() const { return m_role; }
    bool sceneWantsDepth() const { return m_role == SceneRole::SDF || m_role == SceneRole::Volume; }
    // The first image input (a post shader reads the composite through it).
    std::string firstImageInput() const;
    // current value of a float/long input (fallback if missing)
    float getFloat(const std::string& name, float fallback) const { return kitValue(name.c_str(), fallback); }
    // Depth side-output (RGBA16F, z = scene depth 0..1) for SDF / volume roles.
    GLuint sceneDepthTexture() const { return m_auxTex; }
    // Render now through the zone camera; update() skips its own render on
    // the frames the compositor drives (one-frame arm, like Fluid 3D).
    void renderSceneView(const SceneView& v);

private:
    ShaderProgram m_shader;
    Framebuffer m_fbo;
    Mesh m_quad;
    int m_width = 1920;
    int m_height = 1080;
    float m_mouseX = 0.5f;
    float m_mouseY = 0.5f;
    float m_prevMouseX = 0.5f;
    float m_prevMouseY = 0.5f;
    float m_mouseDown = 0.0f;
    float m_msgAge = -1.0f;       // -1 until first text bound; else seconds-since-utterance-start
    std::string m_path;
    bool m_initialized = false;
    bool m_suspended = false;   // FBOs dropped by suspend(); update() revives
    int m_frameIndex = 0;
    float m_lastTime = 0;

    // ── MOTION kit (host-side, every shader) ──────────────────────────
    // TIME is an integrated clock: m_clock += dt * motionClock, so turning
    // the Speed knob never jumps the phase the way scaling wall-clock would.
    // Drift/Spin/Breath/Sway are a post pass over the finished frame.
    float m_clock = 0.0f, m_clockDelta = 0.0f;
    bool  m_clockInit = false;
    Framebuffer m_motionFbo;
    bool  m_motionActive = false;
    // TEXTURE "Inside": the kit texture is compiled into the shader so it
    // drives the shader's own params / clock / colours per pixel. Turned
    // off (and the shader rebuilt plain) if the injected macros don't compile.
    bool  m_kitInject = true;
    std::vector<size_t> kitDriveParams() const;
    bool  m_paused = false;
public:
    // Deck transport: paused freezes the shader's clock (TIME stops, no
    // TIMEDELTA) — persistent sims hold still, the frame keeps rendering.
    void setPaused(bool p) { m_paused = p; }
    bool isPaused() const { return m_paused; }
private:
    float kitValue(const char* name, float fallback) const;
    void  renderMotionPass();
    std::string dedupeInputUniforms(const std::string& src) const;
public:
    bool  motionPassActive() const { return m_motionActive; }
    // Body tracking as textures, in the layout ShaderClaw web shaders expect
    // (MediaPipe names): mpPoseLandmarks = 33x1 joints (x, y-up, 0.5,
    // visibility), mpSegMask = person silhouette, rows top-down. The app
    // hands the live textures over once per frame; with none set (or off
    // macOS) every shader samples an all-zero texture = "nobody there".
    static void setBodyTextures(GLuint poseTex, GLuint segTex) { s_mpPoseTex = poseTex; s_mpSegTex = segTex; }
    bool  usesBodyTextures() const { return m_usesBodyTex; }
private:
    static GLuint s_mpPoseTex, s_mpSegTex, s_mpZeroTex;
    bool  m_usesBodyTex = false;
    bool  m_usesMpTex = false;
public:
    bool  kitInsideCompiled() const { return m_kitInject; }
private:
    void  appendMotionKitInputs();

    // ISF metadata
    std::string m_description;
    std::string m_credit;
    std::vector<ISFInput> m_inputs;

    // Raw sources (kept for save/reload)
    std::string m_rawFragment;
    std::string m_rawVertex;

    // Multi-pass support
    std::vector<ISFPass> m_passes;
    std::vector<std::string> m_passBuffers; // kept for translateFragment

    // Parse ISF JSON header from shader source
    bool parseISF(const std::string& source);

    // Create ping-pong FBOs for multi-pass
    void createPassFBOs();
    // Resolve a pass's buffer size from its WIDTH/HEIGHT expressions (or the
    // canvas-size default), and re-allocate any pass whose size changed.
    void passSize(const ISFPass& pass, int& pw, int& ph) const;
    float evalSizeExpr(const std::string& expr, float fallback) const;
    void refreshPassSizes();

    // Translate ISF GLSL to OpenGL 3.3 core
    std::string translateFragment(const std::string& isfBody);
    std::string translateVertex(const std::string& isfBody);
    std::string generateDefaultVertex();

    // Audio state cached for upload
    float m_audioRMS = 0, m_audioBass = 0, m_audioMid = 0, m_audioHigh = 0;
    GLuint m_audioFFTTex = 0;
    AudioFeatures m_af;   // full feature bus (uploaded alongside legacy fields)

    // Image input bindings (input name -> external texture)
    std::map<std::string, ImageBinding> m_imageBindings;

    // Motion Ease follower state (per instance)
    float m_easeL = 0.0f, m_easeB = 0.0f, m_easeLM = 0.0f,
          m_easeHM = 0.0f, m_easeT = 0.0f, m_easeBt = 0.0f;

    // Audio-reactive bindings (param name -> binding)
    std::map<std::string, AudioBinding> m_audioBindings;

    // Upload all uniforms to shader (pass index for multi-pass)
    void uploadUniforms(int passIndex = 0, int passWidth = 0, int passHeight = 0);

    // ── native 3D scene role state ────────────────────────────────────
    SceneRole m_role = SceneRole::None;
    SceneView m_sceneView;
    bool      m_sceneActive = false;   // uniforms come from the zone (else a default camera)
    bool      m_sceneArmed = false;    // set by renderSceneView, consumed by the next update()
    GLuint    m_auxTex = 0;            // depth side-output attached to m_fbo as COLOR_ATTACHMENT1
    int       m_auxW = 0, m_auxH = 0;
    void      ensureAuxTexture();
    void      render();                // the body of update()
    void      uploadSceneUniforms();
};
