#include <limits>
#include <cstring>
#include "sources/ShaderSource.h"
#include "app/MIDIManager.h"
#include "render/FontAtlas.h"
#include "render/Texture.h"
#include <nlohmann/json.hpp>
#include "scene/SceneCamera.h"
#include <glm/gtc/matrix_transform.hpp>
#include <fstream>
#include <unordered_map>
#include <unordered_set>
#include <cctype>
#include <sstream>
#include <iostream>
#include <regex>
#include <unordered_map>
#include <cctype>
#include <cmath>
#include <algorithm>
#include <functional>
#include <GLFW/glfw3.h>

using json = nlohmann::json;

// --- ISF JSON Parsing ---

// Helper: get a bool from JSON that might be bool, int, or string
static bool jsonToBool(const json& j, bool fallback) {
    if (j.is_boolean()) return j.get<bool>();
    if (j.is_number()) return j.get<int>() != 0;
    if (j.is_string()) return j.get<std::string>() == "true" || j.get<std::string>() == "1";
    return fallback;
}

// Helper: get a float from JSON that might be float, int, or string
static float jsonToFloat(const json& j, float fallback) {
    if (j.is_number()) return j.get<float>();
    if (j.is_string()) {
        try { return std::stof(j.get<std::string>()); } catch (...) {}
    }
    return fallback;
}

bool ShaderSource::parseISF(const std::string& source) {
    // ISF shaders have a JSON block inside /* { ... } */
    auto start = source.find("/*");
    if (start == std::string::npos) return false;

    // Find the opening brace within the comment
    auto jsonStart = source.find('{', start);
    if (jsonStart == std::string::npos) return false;

    // Find the closing */ to bound our search
    auto commentEnd = source.find("*/", start);
    if (commentEnd == std::string::npos) return false;

    // Find matching closing brace (handle nested braces) within the comment
    int depth = 0;
    size_t jsonEnd = std::string::npos;
    for (size_t i = jsonStart; i < commentEnd; i++) {
        if (source[i] == '{') depth++;
        else if (source[i] == '}') {
            depth--;
            if (depth == 0) {
                jsonEnd = i;
                break;
            }
        }
    }
    if (jsonEnd == std::string::npos) return false;

    std::string jsonStr = source.substr(jsonStart, jsonEnd - jsonStart + 1);

    try {
        json j = json::parse(jsonStr);

        m_description = j.value("DESCRIPTION", "");
        m_credit = j.value("CREDIT", "");
        {
            std::string role = j.value("ROLE", "");
            if (role.empty() && j.contains("SCENE") && j["SCENE"].is_object()) role = j["SCENE"].value("ROLE", "");
            for (auto& ch : role) ch = (char)tolower((unsigned char)ch);
            m_role = (role == "surface")  ? SceneRole::Surface
                   : (role == "emissive") ? SceneRole::Emissive
                   : (role == "volume")   ? SceneRole::Volume
                   : (role == "sdf")      ? SceneRole::SDF
                   : (role == "post")     ? SceneRole::Post : SceneRole::None;
        }

        m_inputs.clear();
        if (j.contains("INPUTS") && j["INPUTS"].is_array()) {
            for (const auto& input : j["INPUTS"]) {
                ISFInput param;
                param.name  = input.value("NAME", "");
                param.type  = input.value("TYPE", "float");
                param.label = input.value("LABEL", "");
                param.group = input.value("GROUP", "");
                param.noAudio = input.contains("AUDIO") && input["AUDIO"].is_boolean() && !input["AUDIO"].get<bool>();

                if (param.type == "float") {
                    param.minVal = input.contains("MIN") ? jsonToFloat(input["MIN"], 0.0f) : 0.0f;
                    param.maxVal = input.contains("MAX") ? jsonToFloat(input["MAX"], 1.0f) : 1.0f;
                    param.defaultFloat = input.contains("DEFAULT") ? jsonToFloat(input["DEFAULT"], 0.5f) : 0.5f;
                    param.value = param.defaultFloat;
                } else if (param.type == "color") {
                    param.defaultColor = {1.0f, 1.0f, 1.0f, 1.0f};
                    if (input.contains("DEFAULT") && input["DEFAULT"].is_array()) {
                        auto& def = input["DEFAULT"];
                        if (def.size() >= 4) {
                            param.defaultColor = {
                                def[0].get<float>(), def[1].get<float>(),
                                def[2].get<float>(), def[3].get<float>()
                            };
                        } else if (def.size() >= 3) {
                            param.defaultColor = {
                                def[0].get<float>(), def[1].get<float>(),
                                def[2].get<float>(), 1.0f
                            };
                        }
                    }
                    param.value = param.defaultColor;
                } else if (param.type == "bool") {
                    param.defaultBool = input.contains("DEFAULT") ? jsonToBool(input["DEFAULT"], false) : false;
                    param.value = param.defaultBool;
                } else if (param.type == "point2D") {
                    param.defaultVec = {0.5f, 0.5f};
                    param.minVec = {0.0f, 0.0f};
                    param.maxVec = {1.0f, 1.0f};
                    if (input.contains("DEFAULT") && input["DEFAULT"].is_array()) {
                        auto& def = input["DEFAULT"];
                        if (def.size() >= 2) {
                            param.defaultVec = {def[0].get<float>(), def[1].get<float>()};
                        }
                    }
                    if (input.contains("MIN") && input["MIN"].is_array()) {
                        auto& m = input["MIN"];
                        if (m.size() >= 2) param.minVec = {m[0].get<float>(), m[1].get<float>()};
                    }
                    if (input.contains("MAX") && input["MAX"].is_array()) {
                        auto& m = input["MAX"];
                        if (m.size() >= 2) param.maxVec = {m[0].get<float>(), m[1].get<float>()};
                    }
                    param.value = param.defaultVec;
                } else if (param.type == "long") {
                    // Enumeration type — represented as int with VALUES array
                    param.type = "long";
                    param.minVal = 0;
                    param.maxVal = 0;
                    if (input.contains("VALUES") && input["VALUES"].is_array()) {
                        for (const auto& v : input["VALUES"]) {
                            if (v.is_number()) param.longValues.push_back(v.get<int>());
                        }
                        if (!param.longValues.empty())
                            param.maxVal = (float)(param.longValues.size() - 1);
                    }
                    param.defaultFloat = input.contains("DEFAULT") ? jsonToFloat(input["DEFAULT"], 0.0f) : 0.0f;
                    param.value = param.defaultFloat;
                    if (input.contains("LABELS") && input["LABELS"].is_array()) {
                        for (const auto& l : input["LABELS"]) {
                            param.longLabels.push_back(l.get<std::string>());
                        }
                    }
                } else if (param.type == "event") {
                    // Event trigger — behaves like a momentary bool
                    param.defaultBool = false;
                    param.value = false;
                    // Optional ISF fields used by PropertyPanel's hit-button:
                    //   MOMENTARY: press-and-hold mode (uniform mirrors held).
                    //   TARGET:    on tap, randomize this sibling float param.
                    param.momentary   = input.value("MOMENTARY", false);
                    param.eventTarget = input.value("TARGET",    std::string(""));
                } else if (param.type == "text") {
                    // Text input — Shader-Claw compiles to NAME_0..NAME_N + NAME_len uniforms
                    // Store default text and max length
                    if (input.contains("MAX_LENGTH") && input["MAX_LENGTH"].is_number()) {
                        param.maxVal = input["MAX_LENGTH"].get<float>();
                    } else {
                        param.maxVal = 12.0f;
                    }
                    param.defaultText = input.value("DEFAULT", "");
                    // Uppercase the default text
                    for (auto& c : param.defaultText) c = (char)toupper((unsigned char)c);
                    param.value = param.defaultText;
                } else if (param.type == "image") {
                    // Image input — texture sampler, stub for generators
                    param.value = false; // placeholder
                }

                if (!param.name.empty()) {
                    m_inputs.push_back(std::move(param));
                }
            }
        }

        // ISF "IMPORTED" images — object {name: {PATH}} or array [{NAME, PATH}]
        // become hidden image inputs, bound to the file in bindImportedImages().
        if (j.contains("IMPORTED")) {
            auto addImported = [&](const std::string& name, const json& e) {
                if (name.empty() || !e.is_object() || !e.contains("PATH") || !e["PATH"].is_string()) return;
                for (const auto& in : m_inputs) if (in.name == name) return;
                ISFInput param;
                param.name = name;
                param.type = "image";
                param.value = false;
                param.importedPath = e["PATH"].get<std::string>();
                m_inputs.push_back(std::move(param));
            };
            const auto& imp = j["IMPORTED"];
            if (imp.is_object()) {
                for (auto it = imp.begin(); it != imp.end(); ++it) addImported(it.key(), it.value());
            } else if (imp.is_array()) {
                for (const auto& e : imp) addImported(e.value("NAME", ""), e);
            }
        }

        appendMotionKitInputs();

        // Parse PASSES — multi-pass buffer names
        m_passBuffers.clear();
        if (j.contains("PASSES") && j["PASSES"].is_array()) {
            for (const auto& pass : j["PASSES"]) {
                if (pass.contains("TARGET") && pass["TARGET"].is_string()) {
                    m_passBuffers.push_back(pass["TARGET"].get<std::string>());
                }
            }
        }
    } catch (const json::exception& e) {
        std::cerr << "ISF parse error: " << e.what() << std::endl;
        return false;
    }

    return true;
}

// --- ISF -> GLSL 330 core translation ---

std::string ShaderSource::translateFragment(const std::string& isfBody) {
    // Strip the ISF JSON comment block
    std::string body = isfBody;
    auto commentStart = body.find("/*");
    if (commentStart != std::string::npos) {
        auto commentEnd = body.find("*/", commentStart);
        if (commentEnd != std::string::npos) {
            body = body.substr(commentEnd + 2);
        }
    }

    m_usesBodyTex = std::regex_search(body, std::regex(R"(\b(mpPoseLandmarks|mpSegMask)\b)"));
    m_usesMpTex = std::regex_search(body, std::regex(R"(\bmp(PoseLandmarks|SegMask|Segmentation|FaceLandmarks|HandLandmarks|Depth)\b)"));

    // Strip any embedded #version directive (we provide our own)
    std::regex versionRe(R"(#version\s+\d+[^\n]*)");
    body = std::regex_replace(body, versionRe, "// (version stripped by Easel)");

    // Strip precision qualifiers (GLSL ES, not valid in 330 core)
    body = std::regex_replace(body, std::regex(R"(precision\s+(highp|mediump|lowp)\s+\w+\s*;)"), "// (precision stripped)");

    // Replace legacy GLSL keywords for 330 core compatibility
    // varying -> in (for fragment shader)
    body = std::regex_replace(body, std::regex(R"(\bvarying\b)"), "in");
    // texture2D -> texture
    body = std::regex_replace(body, std::regex(R"(\btexture2D\b)"), "texture");

    // Route every sampling of a top-down image input (NDI, Video, etc.) through
    // a per-input wrapper that flips v when _flip_<name> is true. Without this
    // the _flip_<name> uniform is set but never consumed and the source ends up
    // upside down inside the shader.
    for (const auto& input : m_inputs) {
        if (input.type != "image" || input.kit) continue;
        const std::string& n = input.name;
        body = std::regex_replace(body,
            std::regex("\\btexture\\s*\\(\\s*" + n + "\\s*,"),
            "_flippedTex_" + n + "(");
        body = std::regex_replace(body,
            std::regex("\\bIMG_NORM_PIXEL\\s*\\(\\s*" + n + "\\s*,"),
            "_flippedTex_" + n + "(");
        body = std::regex_replace(body,
            std::regex("\\bIMG_PIXEL\\s*\\(\\s*" + n + "\\s*,"),
            "_flippedTexPixel_" + n + "(");
        body = std::regex_replace(body,
            std::regex("\\bIMG_THIS_PIXEL\\s*\\(\\s*" + n + "\\s*\\)"),
            "_flippedTexThis_" + n + "()");
        body = std::regex_replace(body,
            std::regex("\\bIMG_THIS_NORM_PIXEL\\s*\\(\\s*" + n + "\\s*\\)"),
            "_flippedTexThisNorm_" + n + "()");
    }

    std::stringstream out;
    out << "#version 330 core\n";
    out << "layout(location = 0) out vec4 FragColor;\n";
    out << "layout(location = 1) out vec4 isf_FragAux;\n";   // z = scene depth (SDF / volume roles)
    out << "in vec2 isf_FragNormCoord;\n";
    out << "\n";

    // ISF built-in uniforms
    out << "uniform float TIME;\n";
    out << "uniform float TIMEDELTA;\n";
    out << "uniform vec2 RENDERSIZE;\n";
    out << "uniform int PASSINDEX;\n";
    out << "uniform int FRAMEINDEX;\n";
    out << "uniform vec2 mousePos;\n";
    out << "uniform vec2 mouseDelta;\n";
    out << "uniform float pinchHold;\n";
    out << "uniform float msgAge;\n";
    out << "\n";

    // Mouse interaction (for painting shaders)
    out << "uniform float mouseDown;\n";
    out << "\n";

    // Phase V scaffolding — MediaPipe-compatible landmark samplers so
    // shaders authored against ShaderClaw3 web (which feeds these via
    // browser MediaPipe) compile in Easel. VisionSource will populate
    // these in V1.1; until then they sample whatever texture is bound
    // to unit 0 (typically zero — shaders check the alpha channel as
    // confidence before drawing pose-driven elements).
    out << "uniform sampler2D mpPoseLandmarks;\n";
    out << "uniform sampler2D mpFaceLandmarks;\n";
    out << "uniform sampler2D mpHandLandmarks;\n";
    out << "uniform sampler2D mpSegmentation;\n";
    out << "uniform sampler2D mpSegMask;\n";
    out << "uniform sampler2D mpDepth;\n";
    out << "\n";

    // ISF image input stubs — provide samplers + IMG_SIZE + flip uniforms
    bool hasImageInputs = false;
    for (const auto& input : m_inputs) {
        if (input.type == "image" && !input.kit) {
            hasImageInputs = true;
            out << "uniform sampler2D " << input.name << ";\n";
            out << "uniform vec2 IMG_SIZE_" << input.name << ";\n";
            out << "uniform bool _flip_" << input.name << ";\n";
            out << "uniform bool _fliph_" << input.name << ";\n";
        }
    }

    // Multi-pass buffer textures
    for (const auto& buf : m_passBuffers) {
        out << "uniform sampler2D " << buf << ";\n";
        hasImageInputs = true;
    }

    // Shader-Claw font atlas (dummy sampler for text shaders)
    if (isfBody.find("fontAtlasTex") != std::string::npos) {
        out << "uniform sampler2D fontAtlasTex;\n";
        hasImageInputs = true;
    }

    // Shader-Claw audio FFT sampler (always declared — bound by setAudioState)
    out << "uniform sampler2D audioFFT;\n";
    hasImageInputs = true;

    // Shader-Claw audio reactivity builtins (always declared)
    out << "uniform float audioLevel;\n";
    out << "uniform float audioBass;\n";
    out << "uniform float audioMid;\n";
    out << "uniform float audioHigh;\n";

    // --- Audio Feature Bus (always declared; see AudioFeatures.h) ----------
    // Tier 1 — core energy & bands
    out << "uniform float audioSub, audioLowMid, audioHighMid, audioTreble, audioPunch;\n";
    out << "uniform float audioBeat, audioBeatPhase, audioBeatPulse, audioBarPhase, audioBPM, audioTempo01;\n";
    // Tier 2 — spectral character
    out << "uniform float audioBrightness, audioSpread, audioRolloff, audioFlatness, audioTexture;\n";
    out << "uniform float audioFlux, audioOnset, audioOnsetRate, audioTilt, audioZCR;\n";
    // Tier 3 — affect / mood
    out << "uniform float audioValence, audioArousal, audioTension, audioWarmth, audioSoftness, audioRoughness, audioCharm;\n";
    out << "uniform vec2  audioMood;\n";
    // Tier 4 — structure / build-up
    out << "uniform float audioEnergy, audioEnergyVel, audioEnergyAcc, audioBuildup, audioBuildupRate, audioDrop;\n";
    out << "uniform float audioNovelty, audioSectionPhase, audioSectionAge, audioLayers, audioDensity;\n";
    out << "uniform vec4  audioPresence;\n";
    out << "uniform vec2  audioFlow;\n";
    // Tier 5 — palette anchors (linear RGB)
    out << "uniform vec3  audioPalShadow, audioPalMid, audioPalHigh, audioPalAccent;\n";
    out << "uniform float audioPalTemp, audioPalSat;\n";
    // Harmony scalars (chroma[] + chroma/occupancy textures land with the palette engine)
    out << "uniform float audioDominantPitch, audioMajorMinor, audioHCDF;\n";
    // ── EaselAudio v1 (spec/easel_audio_bus.json) ─────────────────────
    // Temperament matrix — Hit / Presence / Time per band + mix.
    // (audioLevelPresence: the schema's mix "audioPresence" name is already
    // taken by the vec4 per-band presence uniform above — nothing renamed.)
    out << "uniform float audioBassHit, audioMidHit, audioHighHit;\n";
    out << "uniform float audioBassPresence, audioMidPresence, audioHighPresence, audioLevelPresence;\n";
    out << "uniform float audioBassTime, audioMidTime, audioHighTime, audioTime;\n";
    // Rhythm bus — detected tempo confidence + multi-beat phase ramps + eased one-shots
    out << "uniform float audioBPMConfidence, audioPhase2, audioPhase4, audioPhase8, audioPhase16;\n";
    out << "uniform float audioOnBeat, audioToggleOnBeat;\n";
    // Tier-1 pseudo-stems (band split + causal median HPSS) + temperaments
    out << "uniform float stemBass, stemDrums, stemMelody, stemAir, stemVocal;\n";
    out << "uniform float stemBassHit, stemDrumsHit, stemMelodyHit, stemAirHit, stemVocalHit;\n";
    out << "uniform float stemBassPresence, stemDrumsPresence, stemMelodyPresence, stemAirPresence, stemVocalPresence;\n";

    // Shader-Claw voice reactivity builtins
    if (isfBody.find("_voiceGlitch") != std::string::npos) {
        out << "uniform float _voiceGlitch;\n";
    }
    out << "uniform float _voiceLevel;\n";

    // ISF texture sampling macros
    // IMG_SIZE returns the actual size of the named image (via IMG_SIZE_<name> uniform),
    // falling back to RENDERSIZE for pass buffers and unknown textures.
    // IMG_PIXEL uses the image's own size for pixel-coordinate lookups.
    out << "#define IMG_NORM_PIXEL(img, coord) texture(img, coord)\n";
    out << "#define IMG_THIS_NORM_PIXEL(img) texture(img, isf_FragNormCoord)\n";
    out << "#define IMG_THIS_PIXEL(img) texture(img, gl_FragCoord.xy / RENDERSIZE)\n";
    out << "\n";
    // Per-image IMG_SIZE and IMG_PIXEL overloads for each image input
    for (const auto& input : m_inputs) {
        if (input.type == "image" && !input.kit) {
            // IMG_SIZE(inputName) -> IMG_SIZE_inputName (actual image dimensions)
            out << "vec2 _isf_img_size_" << input.name << "() { return IMG_SIZE_" << input.name << "; }\n";
            // IMG_PIXEL(inputName, coord) -> sample using image's own dimensions
            out << "vec4 _isf_img_pixel_" << input.name << "(vec2 coord) { return texture(" << input.name << ", coord / IMG_SIZE_" << input.name << "); }\n";
            // Flip-aware wrappers — the regex pass on the user body redirects
            // texture/IMG_*_PIXEL calls on this input to these helpers so
            // top-down NDI/Video sources read right-side-up inside the shader.
            const std::string& n = input.name;
            out << "vec4 _flippedTex_" << n << "(vec2 uv) { if (_flip_" << n
                << ") uv.y = 1.0 - uv.y; if (_fliph_" << n
                << ") uv.x = 1.0 - uv.x; return texture(" << n << ", uv); }\n";
            out << "vec4 _flippedTexPixel_" << n << "(vec2 px) { return _flippedTex_"
                << n << "(px / IMG_SIZE_" << n << "); }\n";
            out << "vec4 _flippedTexThis_" << n << "() { return _flippedTex_"
                << n << "(gl_FragCoord.xy / RENDERSIZE); }\n";
            out << "vec4 _flippedTexThisNorm_" << n << "() { return _flippedTex_"
                << n << "(isf_FragNormCoord); }\n";
        }
    }
    // Default fallbacks for pass buffers and unknown textures
    out << "#define IMG_SIZE(img) RENDERSIZE\n";
    out << "#define IMG_PIXEL(img, coord) texture(img, (coord) / RENDERSIZE)\n";
    out << "\n";

    // Declare user ISF INPUTS as uniforms
    for (const auto& input : m_inputs) {
        if (input.type == "float") {
            out << "uniform float " << input.name << ";\n";
        } else if (input.type == "color") {
            out << "uniform vec4 " << input.name << ";\n";
        } else if (input.type == "bool" || input.type == "event") {
            out << "uniform bool " << input.name << ";\n";
        } else if (input.type == "point2D") {
            out << "uniform vec2 " << input.name << ";\n";
        } else if (input.type == "long") {
            out << "uniform int " << input.name << ";\n";
        } else if (input.type == "text") {
            // Text inputs in Shader-Claw compile to int arrays: name_0..name_N + name_len
            int maxLen = (int)input.maxVal;
            if (maxLen <= 0) maxLen = 12;
            out << "uniform int " << input.name << "_len;\n";
            for (int i = 0; i < maxLen; i++) {
                out << "uniform int " << input.name << "_" << i << ";\n";
            }
        }
        // image type already declared above
    }
    out << "\n";

    // Redirect gl_FragColor -> FragColor
    out << "#define gl_FragColor FragColor\n";
    out << "\n";

    // --- Audio Feature Bus helpers (auto-injected; see audio-reactive-system.md).
    // Shared idioms so shaders adopt the bus consistently. Names are audio-
    // prefixed to avoid colliding with the audioFFT sampler / user symbols.
    out << "vec3 audioPalette(float t){\n"
           "  t = clamp(t,0.0,1.0);\n"
           "  vec3 c = (t<0.5)? mix(audioPalShadow,audioPalMid,t*2.0)\n"
           "                  : mix(audioPalMid,audioPalHigh,t*2.0-1.0);\n"
           "  return mix(c, audioPalAccent, audioBeat*smoothstep(0.6,1.0,t)*0.6);\n"
           "}\n";
    out << "float audioSpectrum(float f){ return texture(audioFFT, vec2(clamp(f,0.0,1.0),0.5)).r; }\n";
    out << "float audioKick(){ return audioBeatPulse; }\n";      // bass transient
    out << "float audioHit(){ return audioOnset; }\n";           // broadband transient
    out << "float audioBreath(){ return pow(max(audioLevel,0.0),0.6); }\n"; // perceptual loudness
    out << "float audioAlive(float rest,float drive,float amount){ return rest+drive*amount; }\n"; // living baseline
    out << "\n";

    // --- Native 3D scene contract (always declared; a shader with a ROLE
    // uses it, any other shader may). Card space = the layer's own plane,
    // [-1,1] square, +z toward the camera; sceneModel takes it to the world.
    out << "uniform mat4 sceneModel, sceneInvModel, sceneView, sceneProj, sceneViewProj, sceneInvViewProj;\n";
    out << "uniform vec3 sceneCamPos;\n";
    out << "uniform int  sceneActive;\n";
    out << "uniform int  sceneLightOn;\n";
    out << "uniform vec3 sceneLightDir, sceneLightColor, sceneAmbient;\n";
    out << "uniform int  scenePointCount;\n";
    out << "uniform vec4 scenePointPos[4];\n";
    out << "uniform vec3 scenePointCol[4];\n";
    const bool depthRole = (m_role == SceneRole::SDF || m_role == SceneRole::Volume);
    if (depthRole)
        out << "float sceneDepth = 1.0;\n";   // set to sceneDepthOf(hit) to sort against the world
    out << "void sceneRay(vec2 uv, out vec3 ro, out vec3 rd){\n"
           "  vec2 ndc = uv*2.0 - 1.0;\n"
           "  vec4 p0 = sceneInvViewProj*vec4(ndc, -1.0, 1.0);\n"
           "  vec4 p1 = sceneInvViewProj*vec4(ndc,  1.0, 1.0);\n"
           "  vec3 w0 = p0.xyz/p0.w, w1 = p1.xyz/p1.w;\n"
           "  vec3 c0 = (sceneInvModel*vec4(w0,1.0)).xyz, c1 = (sceneInvModel*vec4(w1,1.0)).xyz;\n"
           "  ro = c0; rd = normalize(c1 - c0);\n"
           "}\n";
    out << "vec3 sceneCamPosCard(){ return (sceneInvModel*vec4(sceneCamPos,1.0)).xyz; }\n";
    out << "float sceneDepthOf(vec3 pCard){ vec4 c = sceneViewProj*sceneModel*vec4(pCard,1.0); return clamp(c.z/c.w*0.5+0.5, 0.0, 1.0); }\n";
    out << "vec3 sceneLightDirCard(){ return normalize(mat3(sceneInvModel)*sceneLightDir); }\n";
    out << "vec3 sceneNormalWorld(vec3 nCard){ return normalize(transpose(mat3(sceneInvModel))*nCard); }\n";
    out << "vec3 sceneShade(vec3 albedo, vec3 nCard, vec3 pCard, float gloss){\n"
           "  vec3 n = sceneNormalWorld(nCard);\n"
           "  vec3 pw = (sceneModel*vec4(pCard,1.0)).xyz;\n"
           "  vec3 v = normalize(sceneCamPos - pw);\n"
           "  vec3 col = albedo*sceneAmbient;\n"
           "  if(sceneLightOn == 1){\n"
           "    float nd = max(dot(n, sceneLightDir), 0.0);\n"
           "    vec3 h = normalize(sceneLightDir + v);\n"
           "    col += albedo*sceneLightColor*nd + sceneLightColor*pow(max(dot(n,h),0.0), mix(8.0,160.0,gloss*gloss))*gloss*0.5;\n"
           "    for(int i=0;i<4;i++){ if(i>=scenePointCount) break;\n"
           "      vec3 L = scenePointPos[i].xyz - pw; float d = length(L); L /= max(d,1e-4);\n"
           "      float att = 1.0/(1.0 + d*d/max(scenePointPos[i].w*scenePointPos[i].w,1e-4));\n"
           "      col += albedo*scenePointCol[i]*max(dot(n,L),0.0)*att; }\n"
           "  } else { col += albedo*max(dot(n, normalize(vec3(0.4,0.7,0.6))),0.0)*0.8; }\n"
           "  return col;\n"
           "}\n";
    out << "\n";

    // --- TEXTURE "Inside": the kit texture is sampled once per pixel before
    // the shader's main runs, and the shader's own knobs / TIME / colour
    // inputs are re-defined as macros that read it. The image ends up built
    // out of the shader's own vocabulary instead of blended over the result.
    // Self-referencing macros (#define TIME (TIME + x)) don't re-expand, so
    // the uniforms keep their names and C++ uploads are untouched.
    bool kitInside = false;
    static const bool kNoInside = std::getenv("EASEL_NO_TEXTURE_INSIDE") != nullptr;   // kill switch
    if (m_kitInject && !kNoInside) {
        for (const auto& in : m_inputs) if (in.name == "kitTexture" && in.kit) { kitInside = true; break; }
        if (kitInside && !std::regex_search(body, std::regex("\\bvoid\\s+main\\s*\\(\\s*(void)?\\s*\\)")))
            kitInside = false;
    }
    if (kitInside) {
        out << "uniform sampler2D _kitImg;\n"
               "uniform vec2  _kitImgSize;\n"
               "uniform float _kitAmt;\n"
               "uniform int   _kitDrive, _kitFit;\n"
               "uniform bool  _kitFlip;\n"
               "float _kitL = 0.5, _kitW = 0.0, _kitDT = 0.0; vec3 _kitRGB = vec3(0.5);\n"
               "void _kitSample(){\n"
               "  _kitL = 0.5; _kitW = 0.0; _kitDT = 0.0; _kitRGB = vec3(0.5);\n"
               "  if (_kitAmt <= 0.0001 || _kitImgSize.x < 0.5) return;\n"
               "  vec2 p = gl_FragCoord.xy / RENDERSIZE;\n"
               "  float a = RENDERSIZE.x / max(RENDERSIZE.y, 1.0), ia = _kitImgSize.x / max(_kitImgSize.y, 1.0);\n"
               "  vec2 k = vec2(1.0);\n"
               "  if (_kitFit == 0) k = (a > ia) ? vec2(1.0, ia / a) : vec2(a / ia, 1.0);\n"
               "  else if (_kitFit == 1) k = (a > ia) ? vec2(a / ia, 1.0) : vec2(1.0, ia / a);\n"
               "  vec2 q = 0.5 + (p - 0.5) * k;\n"
               "  float inside = step(0.0, q.x) * step(q.x, 1.0) * step(0.0, q.y) * step(q.y, 1.0);\n"
               "  if (_kitFlip) q.y = 1.0 - q.y;\n"
               "  // a little softness so a knob driven by the image doesn't alias\n"
               "  vec2 e = 1.5 / _kitImgSize;\n"
               "  vec3 c = texture(_kitImg, clamp(q, 0.0, 1.0)).rgb * 0.4\n"
               "         + (texture(_kitImg, clamp(q + vec2(e.x, 0.0), 0.0, 1.0)).rgb\n"
               "         +  texture(_kitImg, clamp(q - vec2(e.x, 0.0), 0.0, 1.0)).rgb\n"
               "         +  texture(_kitImg, clamp(q + vec2(0.0, e.y), 0.0, 1.0)).rgb\n"
               "         +  texture(_kitImg, clamp(q - vec2(0.0, e.y), 0.0, 1.0)).rgb) * 0.15;\n"
               "  _kitRGB = c;\n"
               "  // near-black counts as zero, so \"dark = the shader as set\" holds exactly\n"
               "  _kitL = smoothstep(0.07, 1.0, dot(c, vec3(0.2126, 0.7152, 0.0722)));\n"
               "  _kitW = _kitAmt * inside;\n"
               "  // dark = in sync with the deck, bright = runs ahead (seconds)\n"
               "  if (_kitDrive <= 1) _kitDT = _kitL * (_kitDrive == 1 ? 6.0 : 3.0) * _kitW;\n"
               "}\n"
               "float _kitP(float v, int i, float lo, float hi){\n"
               "  if (_kitW <= 0.0) return v;\n"
               "  // Everything: dark = the knob as set, bright = pushed up to 45% of its range\n"
               "  // further — the shader stays alive everywhere, the image is where it's 'more'\n"
               "  if (_kitDrive == 0) { float d = _kitL * (hi - lo) * 0.45 * _kitW;\n"
               "      return v + d <= hi ? v + d : v - d; }\n"
               "  // one knob: dark = as set, bright = swept to the far end of its range\n"
               "  if (_kitDrive == 3 + i) { float far = (v - lo) < (hi - v) ? hi : lo;\n"
               "      return mix(v, far, _kitL * _kitW); }\n"
               "  return v;\n"
               "}\n"
               "vec4 _kitC(vec4 c){\n"
               "  if (_kitW <= 0.0 || (_kitDrive != 0 && _kitDrive != 2)) return c;\n"
               "  // the image's hue at the colour's own brightness (black/grey image areas\n"
               "  // just desaturate); Colors goes all the way, Everything follows brightness\n"
               "  vec3 LW = vec3(0.2126, 0.7152, 0.0722);\n"
               "  vec3 k = _kitRGB + 0.03;\n"
               "  vec3 h = k / dot(k, LW) * dot(c.rgb, LW);\n"
               "  return vec4(mix(c.rgb, h, _kitDrive == 2 ? _kitW : _kitW * _kitL), c.a);\n"
               "}\n";
        // Rewrite uses of TIME / the knobs / colour inputs INSIDE function
        // bodies only. Global initializers (float SEA_TIME = TIME * speed;)
        // stay untouched — Apple's GLSL compiler segfaults on a function call
        // that reads a written global from a global initializer.
        std::unordered_map<std::string, std::string> repl;
        repl["TIME"] = "(TIME + _kitDT)";
        auto targets = kitDriveParams();
        for (size_t i = 0; i < targets.size(); i++) {
            const auto& in = m_inputs[targets[i]];
            repl[in.name] = "_kitP(" + in.name + ", " + std::to_string(i) + ", " +
                std::to_string(std::min(in.minVal, in.maxVal)) + ", " +
                std::to_string(std::max(in.minVal, in.maxVal)) + ")";
        }
        for (const auto& in : m_inputs)
            if (in.type == "color") repl[in.name] = "_kitC(" + in.name + ")";
        std::string nb; nb.reserve(body.size() + body.size() / 4);
        int depth = 0; size_t n = body.size();
        static const std::unordered_set<std::string> kTypes = {
            "float", "int", "uint", "bool", "vec2", "vec3", "vec4", "ivec2", "ivec3", "ivec4",
            "mat2", "mat3", "mat4", "in", "out", "inout", "const", "highp", "mediump", "lowp"};
        std::unordered_set<std::string> shadow; std::string prevWord;
        for (size_t k = 0; k < n;) {
            char c = body[k];
            if (c == '/' && k + 1 < n && body[k + 1] == '/') {            // line comment
                size_t e = body.find('\n', k); if (e == std::string::npos) e = n;
                nb.append(body, k, e - k); k = e; continue;
            }
            if (c == '/' && k + 1 < n && body[k + 1] == '*') {            // block comment
                size_t e = body.find("*/", k + 2); e = (e == std::string::npos) ? n : e + 2;
                nb.append(body, k, e - k); k = e; continue;
            }
            if (c == '#') {                                               // preprocessor line (with continuations)
                size_t e = k;
                while (e < n) { size_t nl = body.find('\n', e); if (nl == std::string::npos) { e = n; break; }
                                e = nl + 1; if (nl > 0 && body[nl - 1] == '\\') continue; break; }
                nb.append(body, k, e - k); k = e; continue;
            }
            if (c == '{') depth++;
            else if (c == '}') { depth = std::max(0, depth - 1); if (depth == 0) shadow.clear(); }
            if (std::isalpha((unsigned char)c) || c == '_') {
                size_t e = k + 1;
                while (e < n && (std::isalnum((unsigned char)body[e]) || body[e] == '_')) e++;
                std::string id = body.substr(k, e - k);
                auto it = repl.find(id);
                if (it != repl.end()) {
                    size_t pb = nb.find_last_not_of(" \t\r\n");
                    bool member = pb != std::string::npos && nb[pb] == '.';
                    size_t nx = body.find_first_not_of(" \t\r\n", e);
                    bool call = nx != std::string::npos && body[nx] == '(';
                    // a local / parameter reusing a knob's name shadows it until the function ends
                    if (!member && !call && prevWord.size() && kTypes.count(prevWord)) shadow.insert(id);
                    if (depth > 0 && !member && !call && !shadow.count(id)) nb += it->second; else nb += id;
                } else nb += id;
                prevWord = id;
                k = e; continue;
            }
            if (!std::isspace((unsigned char)c) && c != ',') prevWord.clear();
            nb += c; k++;
        }
        body = std::move(nb);
        body = std::regex_replace(body, std::regex("\\bvoid\\s+main\\s*\\(\\s*(void)?\\s*\\)"), "void isf_kitMain()");
    }
    const char* userMain = kitInside ? "_kitSample(); isf_kitMain();" : "isf_sceneMain();";

    if (depthRole) {
        // Wrap main so the depth the shader wrote lands in the side output.
        if (!kitInside)
            body = std::regex_replace(body, std::regex("\\bvoid\\s+main\\s*\\(\\s*(void)?\\s*\\)"), "void isf_sceneMain()");
        out << body << "\n";
        out << "void main(){ " << userMain << " isf_FragAux = vec4(0.0, 0.0, sceneDepth, 1.0); }\n";
    } else if (kitInside) {
        out << body << "\n";
        out << "void main(){ " << userMain << " }\n";
    } else {
        out << body << "\n";
    }

    return dedupeInputUniforms(out.str());
}

// A shader input named like one of Easel's always-declared built-ins (e.g.
// an "audioDensity" knob vs the Audio Feature Bus uniform) was declared
// twice and failed to compile. Keep the input's own declaration; drop the
// name from the built-in lists. Inputs upload after the bus, so the knob wins.
std::string ShaderSource::dedupeInputUniforms(const std::string& src) const {
    std::vector<std::string> lines;
    {
        std::istringstream is(src);
        std::string l;
        while (std::getline(is, l)) lines.push_back(l);
    }
    // only the preamble (everything before the shader body) holds declarations we generated
    auto tokenIn = [](const std::string& line, const std::string& name) {
        size_t p = 0;
        while ((p = line.find(name, p)) != std::string::npos) {
            bool l = p == 0 || !(std::isalnum((unsigned char)line[p - 1]) || line[p - 1] == '_');
            size_t e = p + name.size();
            bool r = e >= line.size() || !(std::isalnum((unsigned char)line[e]) || line[e] == '_');
            if (l && r) return true;
            p = e;
        }
        return false;
    };
    bool changed = false;
    for (const auto& in : m_inputs) {
        const std::string& n = in.name;
        if (n.empty()) continue;
        std::vector<size_t> hits;
        for (size_t i = 0; i < lines.size(); i++) {
            const std::string& l = lines[i];
            if (l.rfind("uniform ", 0) != 0 || l.find('(') != std::string::npos) continue;
            if (tokenIn(l, n)) hits.push_back(i);
        }
        if (hits.size() < 2) continue;
        // the input's own line = first single-name declaration
        size_t keep = hits.front();
        for (size_t h : hits) if (lines[h].find(',') == std::string::npos) { keep = h; break; }
        for (size_t h : hits) {
            if (h == keep) continue;
            std::string& l = lines[h];
            if (l.find(',') == std::string::npos) { l = "// (input " + n + " declared above)"; changed = true; continue; }
            // remove "n" from a comma list: "uniform float a, n, b;"
            size_t sp = l.find(' ', 8);                 // after the type
            std::string head = l.substr(0, sp + 1), list = l.substr(sp + 1);
            size_t semi = list.find(';');
            std::string tail = semi == std::string::npos ? "" : list.substr(semi);
            list = list.substr(0, semi);
            std::stringstream ls(list); std::string item, rebuilt;
            while (std::getline(ls, item, ',')) {
                size_t a = item.find_first_not_of(' '), b = item.find_last_not_of(' ');
                std::string t = a == std::string::npos ? "" : item.substr(a, b - a + 1);
                if (t.empty() || t == n) continue;
                rebuilt += (rebuilt.empty() ? "" : ", ") + t;
            }
            l = rebuilt.empty() ? "// (input " + n + " declared above)" : head + rebuilt + tail;
            changed = true;
        }
    }
    if (!changed) return src;
    std::string out;
    for (auto& l : lines) { out += l; out += '\n'; }
    return out;
}

std::string ShaderSource::firstImageInput() const {
    for (const auto& in : m_inputs) if (in.type == "image" && in.importedPath.empty() && !in.kit) return in.name;
    return "";
}

void ShaderSource::ensureAuxTexture() {
    if (!sceneWantsDepth() || m_fbo.fboId() == 0) return;
    int w = m_fbo.width(), h = m_fbo.height();
    if (m_auxTex && m_auxW == w && m_auxH == h) return;
    if (m_auxTex) glDeleteTextures(1, &m_auxTex);
    glGenTextures(1, &m_auxTex);
    glBindTexture(GL_TEXTURE_2D, m_auxTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, w, h, 0, GL_RGBA, GL_FLOAT, nullptr);   // full float: half precision steps the depth into AO rings
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
    GLint prev = 0; glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev);
    glBindFramebuffer(GL_FRAMEBUFFER, m_fbo.fboId());
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, m_auxTex, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prev);
    m_auxW = w; m_auxH = h;
}

void ShaderSource::uploadSceneUniforms() {
    SceneView v = m_sceneView;
    if (!m_sceneActive) {
        // Flat zone: a default perspective camera 3 units out, the card
        // filling the frame, so an SDF shader looks the same on its own.
        float aspect = m_height > 0 ? (float)m_width / (float)m_height : 1.0f;
        SceneCameraParams cam; cam.perspective = true;
        scene::CameraMatrices cm = scene::buildCamera(cam, aspect);
        v = SceneView();
        v.model = glm::scale(glm::mat4(1.0f), glm::vec3(aspect, 1.0f, 1.0f));
        v.view = cm.view; v.proj = cm.proj; v.camPos = cm.eye;
    }
    glm::mat4 vp = v.proj * v.view;
    m_shader.setMat4("sceneModel", v.model);
    m_shader.setMat4("sceneInvModel", glm::inverse(v.model));
    m_shader.setMat4("sceneView", v.view);
    m_shader.setMat4("sceneProj", v.proj);
    m_shader.setMat4("sceneViewProj", vp);
    m_shader.setMat4("sceneInvViewProj", glm::inverse(vp));
    m_shader.setVec3("sceneCamPos", v.camPos);
    m_shader.setInt("sceneActive", m_sceneActive ? 1 : 0);
    m_shader.setInt("sceneLightOn", v.lightOn ? 1 : 0);
    m_shader.setVec3("sceneLightDir", v.lightDir);
    m_shader.setVec3("sceneLightColor", v.lightColor);
    m_shader.setVec3("sceneAmbient", v.ambient);
    m_shader.setInt("scenePointCount", v.pointCount);
    for (int i = 0; i < 4; i++) {
        char nm[32];
        snprintf(nm, sizeof(nm), "scenePointPos[%d]", i); m_shader.setVec4(nm, i < v.pointCount ? v.pointPos[i] : glm::vec4(0.0f));
        snprintf(nm, sizeof(nm), "scenePointCol[%d]", i); m_shader.setVec3(nm, i < v.pointCount ? v.pointCol[i] : glm::vec3(0.0f));
    }
}

void ShaderSource::renderSceneView(const SceneView& v) {
    m_sceneView = v;
    m_sceneActive = true;
    m_sceneArmed = true;
    GLint prevFBO = 0; glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFBO);
    GLint prevVP[4]; glGetIntegerv(GL_VIEWPORT, prevVP);
    GLboolean prevDepth = glIsEnabled(GL_DEPTH_TEST);
    glDisable(GL_DEPTH_TEST);
    render();
    glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prevFBO);
    glViewport(prevVP[0], prevVP[1], prevVP[2], prevVP[3]);
    if (prevDepth) glEnable(GL_DEPTH_TEST);
}

std::string ShaderSource::translateVertex(const std::string& isfBody) {
    // Strip ISF comment if present
    std::string body = isfBody;
    auto commentStart = body.find("/*");
    if (commentStart != std::string::npos) {
        auto commentEnd = body.find("*/", commentStart);
        if (commentEnd != std::string::npos) {
            body = body.substr(commentEnd + 2);
        }
    }

    // Strip embedded #version and legacy keywords
    std::regex versionRe(R"(#version\s+\d+[^\n]*)");
    body = std::regex_replace(body, versionRe, "// (version stripped by Easel)");
    body = std::regex_replace(body, std::regex(R"(\bvarying\b)"), "out");
    body = std::regex_replace(body, std::regex(R"(\battribute\b)"), "in");

    // Strip declarations that the preamble already provides (custom .vs files redeclare these)
    body = std::regex_replace(body, std::regex(R"(out\s+vec2\s+isf_FragNormCoord\s*;)"), "// (provided by Easel)");
    body = std::regex_replace(body, std::regex(R"(in\s+vec2\s+position\s*;)"), "// (provided by Easel)");

    std::stringstream out;
    out << "#version 330 core\n";
    out << "layout(location = 0) in vec2 aPos;\n";
    out << "layout(location = 1) in vec2 aTexCoord;\n";
    out << "out vec2 isf_FragNormCoord;\n";
    out << "#define position aPos\n";
    out << "\n";

    // Provide both naming conventions for the vertex init function
    out << "void isf_vertShaderInit() {\n";
    out << "    gl_Position = vec4(aPos, 0.0, 1.0);\n";
    out << "    isf_FragNormCoord = aTexCoord;\n";
    out << "}\n";
    out << "#define vv_vertShaderInit isf_vertShaderInit\n";
    out << "\n";
    out << body << "\n";

    return out.str();
}

std::string ShaderSource::generateDefaultVertex() {
    return
        "#version 330 core\n"
        "layout(location = 0) in vec2 aPos;\n"
        "layout(location = 1) in vec2 aTexCoord;\n"
        "out vec2 isf_FragNormCoord;\n"
        "\n"
        "void main() {\n"
        "    gl_Position = vec4(aPos, 0.0, 1.0);\n"
        "    isf_FragNormCoord = aTexCoord;\n"
        "}\n";
}

// --- Loading ---

bool ShaderSource::loadFromFile(const std::string& path) {
    std::ifstream file(path);
    if (!file.is_open()) {
        std::cerr << "Failed to open shader: " << path << std::endl;
        return false;
    }

    std::stringstream ss;
    ss << file.rdbuf();
    m_rawFragment = ss.str();
    m_path = path;

    // Check for paired .vs file
    std::string vsPath = path;
    if (vsPath.size() > 3 && vsPath.substr(vsPath.size() - 3) == ".fs") {
        vsPath = vsPath.substr(0, vsPath.size() - 3) + ".vs";
        std::ifstream vsFile(vsPath);
        if (vsFile.is_open()) {
            std::stringstream vss;
            vss << vsFile.rdbuf();
            m_rawVertex = vss.str();
        }
    }

    return loadFromCode(m_rawFragment);
}

// Tiny recursive-descent evaluator for ISF pass WIDTH/HEIGHT expressions:
// numbers, $WIDTH, $HEIGHT, $<float/long input>, + - * / ( ), and
// floor/ceil/round/min/max/abs/sqrt. Anything unparseable -> fallback.
float ShaderSource::evalSizeExpr(const std::string& expr, float fallback) const {
    if (expr.empty()) return fallback;
    size_t pos = 0;
    bool ok = true;
    auto skip = [&]() { while (pos < expr.size() && isspace((unsigned char)expr[pos])) pos++; };
    std::function<float()> parseSum;
    std::function<float()> parseAtom = [&]() -> float {
        skip();
        if (pos >= expr.size()) { ok = false; return 0.0f; }
        char c = expr[pos];
        if (c == '(') { pos++; float v = parseSum(); skip(); if (pos < expr.size() && expr[pos] == ')') pos++; else ok = false; return v; }
        if (c == '-') { pos++; return -parseAtom(); }
        if (c == '+') { pos++; return parseAtom(); }
        if (isdigit((unsigned char)c) || c == '.') {
            size_t used = 0;
            float v = 0.0f;
            try { v = std::stof(expr.substr(pos), &used); } catch (...) { ok = false; return 0.0f; }
            pos += used;
            return v;
        }
        bool isVar = (c == '$');
        if (isVar) pos++;
        size_t s = pos;
        while (pos < expr.size() && (isalnum((unsigned char)expr[pos]) || expr[pos] == '_')) pos++;
        std::string name = expr.substr(s, pos - s);
        if (name.empty()) { ok = false; return 0.0f; }
        if (isVar) {
            if (name == "WIDTH")  return (float)m_width;
            if (name == "HEIGHT") return (float)m_height;
            for (const auto& in : m_inputs) {
                if (in.name != name) continue;
                if (auto f = std::get_if<float>(&in.value)) return *f;
                if (auto b = std::get_if<bool>(&in.value)) return *b ? 1.0f : 0.0f;
            }
            ok = false;
            return 0.0f;
        }
        // function call
        skip();
        if (pos >= expr.size() || expr[pos] != '(') { ok = false; return 0.0f; }
        pos++;
        float a = parseSum(), b = 0.0f;
        skip();
        bool two = pos < expr.size() && expr[pos] == ',';
        if (two) { pos++; b = parseSum(); skip(); }
        if (pos < expr.size() && expr[pos] == ')') pos++; else ok = false;
        if (name == "floor") return std::floor(a);
        if (name == "ceil")  return std::ceil(a);
        if (name == "round") return std::round(a);
        if (name == "abs")   return std::fabs(a);
        if (name == "sqrt")  return std::sqrt(std::max(a, 0.0f));
        if (name == "min" && two) return std::min(a, b);
        if (name == "max" && two) return std::max(a, b);
        ok = false;
        return 0.0f;
    };
    auto parseProduct = [&]() -> float {
        float v = parseAtom();
        for (;;) {
            skip();
            if (pos < expr.size() && expr[pos] == '*') { pos++; v *= parseAtom(); }
            else if (pos < expr.size() && expr[pos] == '/') { pos++; float d = parseAtom(); v = (d != 0.0f) ? v / d : 0.0f; }
            else return v;
        }
    };
    parseSum = [&]() -> float {
        float v = parseProduct();
        for (;;) {
            skip();
            if (pos < expr.size() && expr[pos] == '+') { pos++; v += parseProduct(); }
            else if (pos < expr.size() && expr[pos] == '-') { pos++; v -= parseProduct(); }
            else return v;
        }
    };
    float v = parseSum();
    skip();
    if (!ok || pos != expr.size() || !std::isfinite(v)) return fallback;
    return v;
}

void ShaderSource::passSize(const ISFPass& pass, int& pw, int& ph) const {
    if (pass.widthExpr.empty() && pass.heightExpr.empty()) {
        // Auto-downscale simulation passes on large canvases
        // (fluid sim is low-frequency, half-res looks identical)
        pw = m_width;
        ph = m_height;
        if (m_width > 4096) {
            pw = std::max(1, m_width / 2);
            ph = std::max(1, m_height / 2);
        }
        return;
    }
    // Explicit sizes are clamped to the canvas so a runaway expression
    // can't allocate a giant half-float pair.
    pw = (int)std::lround(evalSizeExpr(pass.widthExpr, (float)m_width));
    ph = (int)std::lround(evalSizeExpr(pass.heightExpr, (float)m_height));
    pw = std::clamp(pw, 1, std::max(1, std::max(m_width, 4096)));
    ph = std::clamp(ph, 1, std::max(1, std::max(m_height, 4096)));
}

// Called each frame: a WIDTH/HEIGHT expression that references an input
// (e.g. a resolution slider) re-allocates its buffers when the value moves.
void ShaderSource::refreshPassSizes() {
    bool changed = false;
    for (auto& pass : m_passes) {
        if (!pass.ppFBO || (pass.widthExpr.empty() && pass.heightExpr.empty())) continue;
        int pw, ph;
        passSize(pass, pw, ph);
        if (pw == pass.simWidth && ph == pass.simHeight) continue;
        pass.simWidth = pw;
        pass.simHeight = ph;
        pass.ppFBO->a.resize(pw, ph);
        pass.ppFBO->b.resize(pw, ph);
        changed = true;
    }
    if (changed) m_frameIndex = 0; // re-seed persistent state at the new size
}

void ShaderSource::createPassFBOs() {
    m_passes.clear();
    m_frameIndex = 0; // reset frame counter so shader seeds correctly

    // Build ISFPass structs from parsed PASSES metadata
    // m_passBuffers has only the named targets; we also need the final pass (no target)
    // Re-parse from raw source to get full PASSES array including final empty pass
    auto start = m_rawFragment.find("/*");
    auto commentEnd = m_rawFragment.find("*/", start);
    auto jsonStart = m_rawFragment.find('{', start);
    if (jsonStart != std::string::npos && jsonStart < commentEnd) {
        int depth = 0;
        size_t jsonEnd = std::string::npos;
        for (size_t i = jsonStart; i < commentEnd; i++) {
            if (m_rawFragment[i] == '{') depth++;
            else if (m_rawFragment[i] == '}') { depth--; if (depth == 0) { jsonEnd = i; break; } }
        }
        if (jsonEnd != std::string::npos) {
            try {
                auto j = json::parse(m_rawFragment.substr(jsonStart, jsonEnd - jsonStart + 1));
                if (j.contains("PASSES") && j["PASSES"].is_array()) {
                    for (const auto& p : j["PASSES"]) {
                        ISFPass pass;
                        if (p.contains("TARGET") && p["TARGET"].is_string())
                            pass.target = p["TARGET"].get<std::string>();
                        if (p.contains("PERSISTENT") && p["PERSISTENT"].is_boolean())
                            pass.persistent = p["PERSISTENT"].get<bool>();
                        auto sizeExpr = [&](const char* key) -> std::string {
                            if (!p.contains(key)) return "";
                            if (p[key].is_string()) return p[key].get<std::string>();
                            if (p[key].is_number()) return std::to_string(p[key].get<double>());
                            return "";
                        };
                        if (p.contains("FLOAT") && p["FLOAT"].is_boolean())
                            pass.floatTarget = p["FLOAT"].get<bool>();
                        pass.widthExpr = sizeExpr("WIDTH");
                        pass.heightExpr = sizeExpr("HEIGHT");

                        if (!pass.target.empty()) {
                            int pw, ph;
                            passSize(pass, pw, ph);
                            pass.simWidth = pw;
                            pass.simHeight = ph;
                            pass.ppFBO = std::make_unique<PingPongFBO>();
                            pass.ppFBO->a.createHalfFloat(pw, ph, pass.floatTarget);
                            pass.ppFBO->b.createHalfFloat(pw, ph, pass.floatTarget);
                        }
                        m_passes.push_back(std::move(pass));
                    }
                }
            } catch (...) {}
        }
    }
}

bool ShaderSource::loadFromCode(const std::string& isfSource) {
    m_rawFragment = isfSource;

    if (!parseISF(isfSource)) {
        std::cerr << "Failed to parse ISF metadata" << std::endl;
        // Still try to compile - might be plain GLSL
    }

    m_kitInject = true;
    std::string fragSrc = translateFragment(isfSource);
    std::string vertSrc;

    if (!m_rawVertex.empty()) {
        vertSrc = translateVertex(m_rawVertex);
    } else {
        vertSrc = generateDefaultVertex();
    }

    m_kitInject = true;
    bool ok = m_shader.loadFromSource(vertSrc, fragSrc);
    if (!ok && fragSrc.find("isf_kitMain") != std::string::npos) {
        // The Texture-Inside macros clashed with something in this shader
        // (a local shadowing a knob name, a .field named like one…): build it
        // plain. Inside mode then just leaves the shader untouched.
        m_kitInject = false;
        fragSrc = translateFragment(isfSource);
        ok = m_shader.loadFromSource(vertSrc, fragSrc);
    }
    if (!ok) {
        m_lastError = m_shader.lastError();
        std::cerr << "Failed to compile ISF shader" << std::endl;
        {
            FILE* f = fopen("/tmp/etherea_debug.log", "a");
            if (f) {
                fprintf(f, "FAILED SHADER: %s\n", m_path.c_str());
                fprintf(f, "GENERATED FRAG:\n%s\n===\n", fragSrc.c_str());
                fclose(f);
            }
        }
        return false;
    }

    if (!m_initialized) {
        if (!m_fbo.create(m_width, m_height)) {
            std::cerr << "Failed to create shader FBO" << std::endl;
            return false;
        }
        m_quad.createQuad();
        m_initialized = true;
    }

    // Create ping-pong FBOs for multi-pass shaders
    if (!m_passBuffers.empty()) {
        createPassFBOs();
    }

    bindImportedImages();
    return true;
}

bool ShaderSource::reload(const std::string& isfSource) {
    // Try to compile new source; keep old shader if it fails
    ShaderProgram newShader;
    std::string oldRawFrag = m_rawFragment;
    auto oldInputs = m_inputs;
    auto oldPassBuffers = m_passBuffers;

    m_rawFragment = isfSource;
    parseISF(isfSource);

    bool kitWas = m_kitInject;
    m_kitInject = true;
    std::string fragSrc = translateFragment(isfSource);
    m_kitInject = kitWas;
    std::string vertSrc;
    if (!m_rawVertex.empty()) {
        vertSrc = translateVertex(m_rawVertex);
    } else {
        vertSrc = generateDefaultVertex();
    }

    bool oldKitInject = m_kitInject;
    m_kitInject = true;
    bool ok = newShader.loadFromSource(vertSrc, fragSrc);
    if (!ok && fragSrc.find("isf_kitMain") != std::string::npos) {
        m_kitInject = false;
        fragSrc = translateFragment(isfSource);
        ok = newShader.loadFromSource(vertSrc, fragSrc);
    }
    if (!ok) {
        m_kitInject = oldKitInject;
        // Restore old state. m_passBuffers must roll back too — the next
        // successful reload compares against it to decide whether the pass
        // FBOs need rebuilding, and the failed candidate's layout would
        // make that comparison lie.
        m_rawFragment = oldRawFrag;
        m_inputs = oldInputs;
        m_passBuffers = oldPassBuffers;
        std::cerr << "Shader reload failed, keeping previous version" << std::endl;
        return false;
    }

    // Transfer matching parameter values from old inputs
    for (auto& newInput : m_inputs) {
        for (const auto& oldInput : oldInputs) {
            if (newInput.name == oldInput.name && newInput.type == oldInput.type) {
                newInput.value = oldInput.value;
                break;
            }
        }
    }

    // Swap in the new shader (old one gets destroyed)
    m_shader.loadFromSource(vertSrc, fragSrc);

    // Rebuild the multi-pass ping-pong FBOs when the PASSES layout changed.
    // Without this, a hot-reload that dropped passes left their half-float
    // buffers resident AND still dispatched every frame, while added passes
    // had no storage at all. When the layout is unchanged (the common case —
    // ShaderImprover mandates pass-union preservation) the buffers are kept
    // so persistent-pass state survives the reload.
    if (m_passBuffers != oldPassBuffers) {
        createPassFBOs();
    }
    bindImportedImages();
    return true;
}

// --- Rendering ---

// Park the GPU storage while this source is reachable only from undo/redo
// snapshots. Called from UndoStack::suspendOrphanedSources on the main-thread
// frame sweep — the GL context is current there, so the deletes are safe.
// Drops the output FBO (~33 MB RGBA8 at 4K) plus every pass's ping-pong pair
// (2× half-float per pass — up to ~132 MB for multipass shaders at 4K).
// Persistent-pass state (fluid sims etc.) is lost; accepted for undo-orphaned
// sources — a restored shader re-seeds from frame 0.
void ShaderSource::suspend() {
    if (!m_initialized) return;
    m_fbo.destroy();
    if (m_motionFbo.width() > 0) m_motionFbo.destroy();
    m_motionActive = false;
    m_passes.clear();   // frees each pass's ping-pong Framebuffers
    m_initialized = false;
    m_suspended = true;
}

void ShaderSource::update() {
    // A 3D zone's compositor renders role shaders itself (renderSceneView)
    // so the camera is this frame's; the arm lasts one frame.
    const bool armed = m_sceneArmed;
    m_sceneArmed = false;
    if (armed) return;
    m_sceneActive = false;
    render();
}

void ShaderSource::render() {
    if (!m_initialized) {
        // Lazy revive after suspend(): rebuild the FBO storage. m_width/
        // m_height still track the host's setResolution() calls while
        // suspended, so buffers come back at the current canvas size, not a
        // stale one. m_frameIndex resets so persistent passes re-seed.
        if (!m_suspended || m_width <= 0 || m_height <= 0 || m_shader.id() == 0) return;
        m_suspended = false;   // one attempt — no retry storm on failure
        if (!m_fbo.create(m_width, m_height)) return;
        if (!m_passBuffers.empty()) createPassFBOs();   // resets m_frameIndex
        m_frameIndex = 0;
        m_initialized = true;
    }
    ensureAuxTexture();
    static const GLenum kBufs[2] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1 };
    static const float  kAuxClear[4] = { 0.0f, 0.0f, 1.0f, 1.0f };   // depth 1 = nothing hit

    m_shader.use();

    // Integrated clock — once per frame, not per pass. Speed (motionClock)
    // scales the step, so the phase stays continuous under a moving knob.
    {
        float now = (float)glfwGetTime();
        if (!m_clockInit) { m_clock = now; m_lastTime = now; m_clockInit = true; }
        float dtw = now - m_lastTime;
        if (!(dtw > 0.0f)) dtw = 0.0f;
        if (dtw > 0.1f) dtw = 0.1f;
        m_lastTime = now;
        m_clockDelta = m_paused ? 0.0f : dtw * kitValue("motionClock", 1.0f);
        m_clock += m_clockDelta;
    }

    // ISF passes write their pixels straight: a blend state left on by the
    // compositor or the UI would multiply a pass by its own alpha (which
    // multi-pass shaders use for depth / emissive data, not coverage).
    GLboolean prevBlend = glIsEnabled(GL_BLEND);
    glDisable(GL_BLEND);

    if (m_passes.empty()) {
        // Single-pass shader (no PASSES in ISF header)
        m_fbo.bind();
        if (m_auxTex) glDrawBuffers(2, kBufs);
        glClearColor(0, 0, 0, 0);
        glClear(GL_COLOR_BUFFER_BIT);
        if (m_auxTex) glClearBufferfv(GL_COLOR, 1, kAuxClear);
        uploadUniforms(0, m_width, m_height);
        m_quad.draw();
        if (m_auxTex) glDrawBuffers(1, kBufs);
        Framebuffer::unbind();
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, 0);
        glUseProgram(0);
    } else {
        refreshPassSizes();

        // Multi-pass rendering with ping-pong persistent buffers
        // Reserve texture units for pass buffers (start after audio=2, font=3)
        int targetBaseUnit = 4;

        for (int i = 0; i < (int)m_passes.size(); i++) {
            auto& pass = m_passes[i];
            bool isFinal = pass.target.empty();

            // Determine output FBO
            Framebuffer* outFBO;
            if (isFinal) {
                outFBO = &m_fbo;
            } else {
                outFBO = &pass.ppFBO->writeFBO();
            }

            // Bind output
            glBindFramebuffer(GL_FRAMEBUFFER, outFBO->fboId());
            glViewport(0, 0, outFBO->width(), outFBO->height());
            if (isFinal && m_auxTex) glDrawBuffers(2, kBufs);

            // Clear: skip for persistent passes, always clear final
            if (!pass.persistent || isFinal) {
                glClearColor(0, 0, 0, 0);
                glClear(GL_COLOR_BUFFER_BIT);
                if (isFinal && m_auxTex) glClearBufferfv(GL_COLOR, 1, kAuxClear);
            }

            // Upload uniforms with current pass index and dimensions
            uploadUniforms(i, outFBO->width(), outFBO->height());

            // Bind all pass buffer textures (read side of ping-pong)
            int unit = targetBaseUnit;
            for (int pi = 0; pi < (int)m_passes.size(); pi++) {
                auto& p = m_passes[pi];
                if (p.target.empty() || !p.ppFBO) continue;

                glActiveTexture(GL_TEXTURE0 + unit);
                glBindTexture(GL_TEXTURE_2D, p.ppFBO->readFBO().textureId());
                m_shader.setInt(p.target, unit);
                unit++;
            }

            m_quad.draw();
            if (isFinal && m_auxTex) glDrawBuffers(1, kBufs);

            // Swap ping-pong after ANY targeted pass so subsequent passes (and
            // the final pass) read what this pass just wrote. Previously only
            // persistent passes swapped, so a plain intermediate TARGET buffer
            // stayed on the stale read side → later passes sampled an empty
            // buffer (the black-output bug that blocked multi-pass shaders).
            if (pass.ppFBO) {
                pass.ppFBO->swap();
            }
        }

        Framebuffer::unbind();
        glViewport(0, 0, m_width, m_height);
    }

    renderMotionPass();
    if (prevBlend) glEnable(GL_BLEND);

    // Restore default GL state so other sources (NDI, etc.) aren't affected
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glUseProgram(0);

    m_frameIndex++;
}

// ── MOTION kit ────────────────────────────────────────────────────────
// Five float inputs every shader gets, placed FIRST so the SHOW surface's
// top knob row reads the same on every shader: Speed · Drift · Spin ·
// Breath · Sway. Defaults are identity (Speed 1, the rest 0), so a shader
// looks exactly as authored until a knob moves. A shader that declares one
// of these names itself keeps its own definition.
void ShaderSource::appendMotionKitInputs() {
    struct K { const char* name; const char* label; float lo, hi, def; };
    static const K kKit[] = {
        {"motionClock",  "Speed",  0.0f, 3.0f, 1.0f},
        {"motionDrift",  "Drift",  0.0f, 1.0f, 0.0f},
        {"motionSpin",   "Spin",  -1.0f, 1.0f, 0.0f},
        {"motionBreath", "Breath", 0.0f, 1.0f, 0.0f},
        {"motionSway",   "Sway",   0.0f, 1.0f, 0.0f},
        // COLOR kit — same idea for colour: every shader gets the same four
        // colour knobs (the XL's second row), done in the same post pass.
        // Identity defaults, so nothing changes until a knob moves.
        {"colorHue",      "Hue Rotate", 0.0f, 1.0f, 0.0f},
        {"colorSat",      "Color Sat",  0.0f, 2.0f, 1.0f},
        {"colorBright",   "Brightness", 0.0f, 2.0f, 1.0f},
        {"colorContrast", "Contrast",   0.0f, 2.0f, 1.0f},
    };
    std::vector<ISFInput> kit;
    for (const auto& k : kKit) {
        bool have = false;
        for (const auto& in : m_inputs) if (in.name == k.name) { have = true; break; }
        if (have) continue;
        ISFInput p;
        p.name = k.name; p.label = k.label; p.type = "float";
        p.group = strncmp(k.name, "color", 5) == 0 ? "Color" : "Motion";
        p.minVal = k.lo; p.maxVal = k.hi; p.defaultFloat = k.def; p.value = k.def;
        kit.push_back(std::move(p));
    }
    m_inputs.insert(m_inputs.begin(), std::make_move_iterator(kit.begin()),
                    std::make_move_iterator(kit.end()));

    // TEXTURE kit — every shader without an image input of its own gets one
    // (WebRTC / NDI / camera / video / image file), blended over its output
    // in the kit post pass. Appended at the END so the XL auto-map order of
    // the shader's own knobs never shifts. Mix 0 = identity, zero cost.
    bool hasImage = false;
    for (const auto& in : m_inputs)
        if (in.type == "image" && in.importedPath.empty() && !in.kit) { hasImage = true; break; }
    bool haveKit = false;
    for (const auto& in : m_inputs) if (in.name == "kitTexture") { haveKit = true; break; }
    if (!hasImage && !haveKit) {
        ISFInput img;
        img.name = "kitTexture"; img.label = "Texture"; img.type = "image"; img.group = "Texture";
        img.kit = true; img.value = false;
        m_inputs.push_back(std::move(img));
        ISFInput mix;
        mix.name = "kitTexMix"; mix.label = "Texture Mix"; mix.type = "float"; mix.group = "Texture";
        mix.minVal = 0.0f; mix.maxVal = 1.0f; mix.defaultFloat = 0.0f; mix.value = 0.0f; mix.noAudio = true;
        m_inputs.push_back(std::move(mix));
        ISFInput mode;
        mode.name = "kitTexMode"; mode.label = "Texture Mode"; mode.type = "long"; mode.group = "Texture";
        // 10 = INSIDE (default): the texture is compiled into the shader and
        // drives its own params / clock / colours per pixel (see Texture Drives).
        // 0-5 sit ON TOP of the finished frame; 6-9 reshape it in the post pass
        // (Wrap / Refract / Recolor lay the texture on the shader's relief,
        // Bend pushes the frame along the texture's edges).
        mode.longValues = {10, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
        mode.longLabels = {"Inside", "Mix", "Multiply", "Screen", "Overlay", "Fill Dark", "Shader Mask",
                           "Wrap", "Refract", "Recolor", "Bend"};
        mode.minVal = 0.0f; mode.maxVal = 10.0f; mode.defaultFloat = 10.0f; mode.value = 10.0f; mode.noAudio = true;
        m_inputs.push_back(std::move(mode));
        // What the texture drives in Inside mode: everything at once, the
        // clock (time runs ahead in bright areas), the shader's colour inputs,
        // or one of its own knobs (bright = top of the range, dark = bottom).
        ISFInput drive;
        drive.name = "kitTexDrive"; drive.label = "Texture Drives"; drive.type = "long"; drive.group = "Texture";
        drive.longValues = {0, 1, 2};
        drive.longLabels = {"Everything", "Time", "Colors"};
        auto targets = kitDriveParams();
        for (size_t i = 0; i < targets.size(); i++) {
            const auto& in = m_inputs[targets[i]];
            drive.longValues.push_back(3 + (int)i);
            drive.longLabels.push_back(in.label.empty() ? in.name : in.label);
        }
        drive.minVal = 0.0f; drive.maxVal = (float)(drive.longValues.size() - 1);
        drive.defaultFloat = 0.0f; drive.value = 0.0f; drive.noAudio = true;
        m_inputs.push_back(std::move(drive));
        ISFInput fit;
        fit.name = "kitTexFit"; fit.label = "Texture Fit"; fit.type = "long"; fit.group = "Texture";
        fit.longValues = {0, 1, 2};
        fit.longLabels = {"Fill", "Fit", "Stretch"};
        fit.minVal = 0.0f; fit.maxVal = 2.0f; fit.defaultFloat = 0.0f; fit.value = 0.0f; fit.noAudio = true;
        m_inputs.push_back(std::move(fit));
    }
}

// The shader's own float knobs (kit knobs excluded), in declaration order —
// the Texture Drives list and the injected macros both index this.
std::vector<size_t> ShaderSource::kitDriveParams() const {
    std::vector<size_t> out;
    for (size_t i = 0; i < m_inputs.size(); i++) {
        const auto& in = m_inputs[i];
        if (in.type != "float" || in.kit) continue;
        const std::string& n = in.name;
        if (n.rfind("motion", 0) == 0 || n.rfind("kitTex", 0) == 0 ||
            n == "colorHue" || n == "colorSat" || n == "colorBright" || n == "colorContrast") continue;
        if (!(in.maxVal > in.minVal)) continue;
        out.push_back(i);
    }
    return out;
}

float ShaderSource::kitValue(const char* name, float fallback) const {
    for (const auto& in : m_inputs) {
        if (in.name != name) continue;
        if (std::holds_alternative<float>(in.value)) return std::get<float>(in.value);
        return fallback;
    }
    return fallback;
}

// Drift / Spin / Breath / Sway: a single resample of the finished frame,
// mirrored at the edges so nothing ever shows a border. Skipped entirely
// (zero cost, textureId() falls through to m_fbo) while all four sit at 0.
void ShaderSource::renderMotionPass() {
    float drift  = kitValue("motionDrift",  0.0f);
    float spin   = kitValue("motionSpin",   0.0f);
    float breath = kitValue("motionBreath", 0.0f);
    float sway   = kitValue("motionSway",   0.0f);
    float hue    = kitValue("colorHue",      0.0f);
    float sat    = kitValue("colorSat",      1.0f);
    float bright = kitValue("colorBright",   1.0f);
    float contr  = kitValue("colorContrast", 1.0f);
    bool active = std::fabs(drift) > 1e-4f || std::fabs(spin) > 1e-4f ||
                  std::fabs(breath) > 1e-4f || std::fabs(sway) > 1e-4f ||
                  (std::fabs(hue) > 1e-4f && std::fabs(hue - 1.0f) > 1e-4f) ||
                  std::fabs(sat - 1.0f) > 1e-4f || std::fabs(bright - 1.0f) > 1e-4f ||
                  std::fabs(contr - 1.0f) > 1e-4f;
    float texMix = kitValue("kitTexMix", 0.0f);
    GLuint texId = 0; int texW = 0, texH = 0; bool texFlip = false;
    if (texMix > 1e-4f && (int)std::lround(kitValue("kitTexMode", 10.0f)) != 10) {
        auto it = m_imageBindings.find("kitTexture");
        if (it != m_imageBindings.end() && it->second.textureId != 0) {
            texId = it->second.textureId; texW = it->second.width; texH = it->second.height;
            texFlip = it->second.flippedV;
        }
    }
    if (texId) active = true;
    if (!active) { m_motionActive = false; return; }

    static ShaderProgram* sProg = nullptr;
    static bool sTried = false;
    if (!sProg && !sTried) {
        sTried = true;
        static const char* kVS =
            "#version 330 core\n"
            "layout(location = 0) in vec2 aPos;\n"
            "layout(location = 1) in vec2 aTexCoord;\n"
            "out vec2 vUV;\n"
            "void main() { gl_Position = vec4(aPos, 0.0, 1.0); vUV = aTexCoord; }\n";
        static const char* kFS =
            "#version 330 core\n"
            "in vec2 vUV;\n"
            "out vec4 fragColor;\n"
            "uniform sampler2D uTex;\n"
            "uniform float uTime, uDrift, uSpin, uBreath, uSway, uAspect;\n"
            "uniform float uHue, uSat, uBright, uContrast;\n"
            "uniform sampler2D uImg;\n"
            "uniform float uImgMix, uImgMode, uImgFit, uImgFlip;\n"
            "uniform vec2 uImgSize;\n"
            "vec3 hueRotate(vec3 c, float h) {\n"
            "    const mat3 toYIQ = mat3(0.299, 0.596, 0.211, 0.587, -0.274, -0.523, 0.114, -0.322, 0.312);\n"
            "    const mat3 toRGB = mat3(1.0, 1.0, 1.0, 0.956, -0.272, -1.106, 0.621, -0.647, 1.703);\n"
            "    vec3 yiq = toYIQ * c; float a = h * 6.2831853; float cs = cos(a), sn = sin(a);\n"
            "    yiq.yz = mat2(cs, sn, -sn, cs) * yiq.yz;\n"
            "    return toRGB * yiq;\n"
            "}\n"
            "vec2 mirrorUV(vec2 p) { return 1.0 - abs(fract(p * 0.5) * 2.0 - 1.0); }\n"
            "const vec3 LW = vec3(0.2126, 0.7152, 0.0722);\n"
            "uniform vec2 uTexel;\n"
            "float L(vec2 p) { return dot(texture(uTex, mirrorUV(p)).rgb, LW); }\n"
            "float IL(vec2 q) { return dot(texture(uImg, clamp(q, 0.0, 1.0)).rgb, LW); }\n"
            "// texture coords for this pixel under Fill / Fit / Stretch\n"
            "vec2 imgUV(vec2 p, out float inside) {\n"
            "    float iAsp = uImgSize.x / max(uImgSize.y, 1.0);\n"
            "    vec2 k = vec2(1.0);\n"
            "    if (uImgFit < 0.5) k = (uAspect > iAsp) ? vec2(1.0, iAsp / uAspect) : vec2(uAspect / iAsp, 1.0);\n"
            "    else if (uImgFit < 1.5) k = (uAspect > iAsp) ? vec2(uAspect / iAsp, 1.0) : vec2(1.0, iAsp / uAspect);\n"
            "    vec2 q = 0.5 + (p - 0.5) * k;\n"
            "    inside = step(0.0, q.x) * step(q.x, 1.0) * step(0.0, q.y) * step(q.y, 1.0);\n"
            "    if (uImgFlip > 0.5) q.y = 1.0 - q.y;\n"
            "    return q;\n"
            "}\n"
            "void main() {\n"
            "    float t = uTime;\n"
            "    vec2 uv = vUV - 0.5; uv.x *= uAspect;\n"
            "    // breath: slow zoom pulse around centre\n"
            "    uv /= 1.0 + uBreath * 0.18 * sin(t * 0.9);\n"
            "    // spin: continuous rotation, signed\n"
            "    float ang = uSpin * t * 0.6; float ca = cos(ang), sa = sin(ang);\n"
            "    uv = mat2(ca, -sa, sa, ca) * uv;\n"
            "    // sway: organic low-frequency wobble of the whole frame\n"
            "    uv += uSway * 0.035 * vec2(sin(t * 1.3 + uv.y * 3.0), cos(t * 1.1 + uv.x * 3.0));\n"
            "    // drift: bounded lissajous pan, never runs away\n"
            "    uv += uDrift * 0.25 * vec2(sin(t * 0.23), cos(t * 0.19));\n"
            "    uv.x /= uAspect; uv += 0.5;\n"
            "    bool img = uImgMix > 0.0001 && uImgSize.x > 0.5;\n"
            "    int m = int(uImgMode + 0.5);\n"
            "    float inside = 0.0;\n"
            "    vec2 iuv = img ? imgUV(vUV, inside) : vec2(0.0);\n"
            "    float fy = uImgFlip > 0.5 ? -1.0 : 1.0;\n"
            "    // BEND: the texture's edges push the shader around (its luma\n"
            "    // gradient is a flow field), so the shader takes the texture's shape.\n"
            "    if (img && m == 9) {\n"
            "        vec2 e = 6.0 / uImgSize;\n"
            "        vec2 g = vec2(IL(iuv + vec2(e.x, 0.0)) - IL(iuv - vec2(e.x, 0.0)),\n"
            "                      IL(iuv + vec2(0.0, e.y)) - IL(iuv - vec2(0.0, e.y)));\n"
            "        g.y *= fy;\n"
            "        float base = IL(iuv) - 0.5;\n"
            "        uv += (g * 0.55 + vec2(base, -base) * 0.12) * uImgMix * inside;\n"
            "    }\n"
            "    vec4 c = texture(uTex, mirrorUV(uv));\n"
            "    vec3 rgb = c.rgb;\n"
            "    if (uHue > 0.0001) rgb = hueRotate(rgb, uHue);\n"
            "    float l = dot(rgb, LW);\n"
            "    rgb = mix(vec3(l), rgb, uSat);\n"
            "    rgb = (rgb - 0.5 * c.a) * uContrast + 0.5 * c.a;\n"
            "    rgb *= uBright;\n"
            "    float outA = c.a;\n"
            "    if (img && m != 9) {\n"
            "        vec3 s = max(rgb, 0.0);\n"
            "        float ls = dot(s, LW);\n"
            "        float w = uImgMix * inside;\n"
            "        vec3 b;\n"
            "        if (m <= 5) {\n"
            "            vec3 tx = texture(uImg, clamp(iuv, 0.0, 1.0)).rgb;\n"
            "            b = tx;\n"
            "            if (m == 1) b = s * tx;\n"
            "            else if (m == 2) b = 1.0 - (1.0 - s) * (1.0 - tx);\n"
            "            else if (m == 3) b = mix(2.0 * s * tx, 1.0 - 2.0 * (1.0 - s) * (1.0 - tx), step(0.5, s));\n"
            "            else if (m == 4) { w *= 1.0 - smoothstep(0.04, 0.35, ls); }\n"
            "            else if (m == 5) b = tx * clamp(ls * 1.4, 0.0, 1.0);\n"
            "            rgb = mix(s, b, w);\n"
            "            if (m == 0 || m == 4) outA = max(outA, w);\n"
            "        } else {\n"
            "            // the shader as a height field: its luma gradient is the\n"
            "            // surface normal the texture is laid on / seen through\n"
            "            // two scales averaged: smooth over grainy shaders, still crisp on edges\n"
            "            vec2 p1 = uTexel * 6.0, p2 = uTexel * 14.0;\n"
            "            vec2 g = 0.5 * vec2(L(uv + vec2(p1.x, 0.0)) - L(uv - vec2(p1.x, 0.0)) + L(uv + vec2(p2.x, 0.0)) - L(uv - vec2(p2.x, 0.0)),\n"
            "                                L(uv + vec2(0.0, p1.y)) - L(uv - vec2(0.0, p1.y)) + L(uv + vec2(0.0, p2.y)) - L(uv - vec2(0.0, p2.y)));\n"
            "            g.y *= fy;\n"
            "            if (m == 6) {\n"
            "                // WRAP: texture bends over the forms and takes their light\n"
            "                vec3 tx = texture(uImg, clamp(iuv - g * 0.45 * uImgMix, 0.0, 1.0)).rgb;\n"
            "                float shade = smoothstep(0.0, 0.5, ls);\n"
            "                vec3 hi = vec3(pow(clamp(ls, 0.0, 1.0), 6.0)) * 0.6;\n"
            "                b = tx * 1.3 * shade + hi;\n"
            "            } else if (m == 7) {\n"
            "                // REFRACT: the texture seen through the shader as glass\n"
            "                vec2 q = iuv - g * 1.6 * uImgMix;\n"
            "                vec3 tx = vec3(texture(uImg, clamp(q + g * 0.06, 0.0, 1.0)).r,\n"
            "                               texture(uImg, clamp(q, 0.0, 1.0)).g,\n"
            "                               texture(uImg, clamp(q - g * 0.06, 0.0, 1.0)).b);\n"
            "                b = tx + s * s * 0.35;\n"
            "                outA = max(outA, w);\n"
            "            } else {\n"
            "                // RECOLOR: shader keeps its shapes, the texture's colours\n"
            "                // paint them (brightness picks a spot across the texture)\n"
            "                float k = clamp(ls, 0.0, 1.0);\n"
            "                vec2 q = vec2(mix(0.03, 0.97, k), mix(0.97, 0.03, k));\n"
            "                q += (iuv - 0.5) * 0.12;\n"
            "                vec3 pal = texture(uImg, clamp(q, 0.0, 1.0)).rgb;\n"
            "                b = pal * 1.2 * smoothstep(0.0, 0.5, ls);\n"
            "            }\n"
            "            rgb = mix(s, b, w);\n"
            "        }\n"
            "    }\n"
            "    fragColor = vec4(max(rgb, 0.0), outA);\n"
            "}\n";
        auto* p = new ShaderProgram();
        if (p->loadFromSource(kVS, kFS)) sProg = p;
        else { delete p; std::cerr << "[Motion] kit pass failed to compile" << std::endl; }
    }
    if (!sProg) { m_motionActive = false; return; }

    if (m_motionFbo.width() != m_width || m_motionFbo.height() != m_height) {
        bool ok = (m_motionFbo.width() == 0) ? m_motionFbo.create(m_width, m_height)
                                              : (m_motionFbo.resize(m_width, m_height), true);
        if (!ok) { m_motionActive = false; return; }
    }
    glBindFramebuffer(GL_FRAMEBUFFER, m_motionFbo.fboId());
    glViewport(0, 0, m_width, m_height);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    sProg->use();
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, m_fbo.textureId());
    sProg->setInt("uTex", 0);
    sProg->setFloat("uTime", m_clock);
    sProg->setFloat("uDrift", drift);
    sProg->setFloat("uSpin", spin);
    sProg->setFloat("uBreath", breath);
    sProg->setFloat("uSway", sway);
    sProg->setFloat("uHue", hue);
    sProg->setFloat("uSat", sat);
    sProg->setFloat("uBright", bright);
    sProg->setFloat("uContrast", contr);
    sProg->setFloat("uAspect", m_height > 0 ? (float)m_width / (float)m_height : 1.0f);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, texId);
    sProg->setInt("uImg", 1);
    sProg->setFloat("uImgMix", texId ? texMix : 0.0f);
    sProg->setFloat("uImgMode", kitValue("kitTexMode", 0.0f));
    sProg->setFloat("uImgFit", kitValue("kitTexFit", 0.0f));
    sProg->setFloat("uImgFlip", texFlip ? 1.0f : 0.0f);
    sProg->setVec2("uImgSize", glm::vec2((float)texW, (float)texH));
    sProg->setVec2("uTexel", glm::vec2(1.0f / std::max(1, m_width), 1.0f / std::max(1, m_height)));
    m_quad.draw();
    glActiveTexture(GL_TEXTURE0);
    Framebuffer::unbind();
    glViewport(0, 0, m_width, m_height);
    m_motionActive = true;
}

GLuint ShaderSource::s_mpPoseTex = 0;
GLuint ShaderSource::s_mpSegTex = 0;
GLuint ShaderSource::s_mpZeroTex = 0;

void ShaderSource::uploadUniforms(int passIndex, int passWidth, int passHeight) {
    if (passWidth <= 0) passWidth = m_width;
    if (passHeight <= 0) passHeight = m_height;

    // ISF built-ins — the integrated clock (see update()).
    m_shader.setFloat("TIME", m_clock);
    m_shader.setFloat("TIMEDELTA", m_clockDelta);
    m_shader.setVec2("RENDERSIZE", glm::vec2((float)passWidth, (float)passHeight));
    m_shader.setInt("PASSINDEX", passIndex);
    m_shader.setInt("FRAMEINDEX", m_frameIndex);

    // Mouse state
    float dx = m_mouseX - m_prevMouseX;
    float dy = m_mouseY - m_prevMouseY;
    m_shader.setVec2("mousePos", glm::vec2(m_mouseX, m_mouseY));
    m_shader.setVec2("mouseDelta", glm::vec2(dx, dy));
    m_shader.setFloat("mouseDown", m_mouseDown);
    m_shader.setFloat("pinchHold", 0.0f);
    m_shader.setFloat("msgAge", m_msgAge);
    uploadSceneUniforms();

    // Audio state (Shader-Claw naming convention)
    m_shader.setFloat("audioLevel", m_audioRMS);
    m_shader.setFloat("audioBass", m_audioBass);
    m_shader.setFloat("audioMid", m_audioMid);
    m_shader.setFloat("audioHigh", m_audioHigh);
    m_shader.setFloat("_voiceLevel", m_audioRMS);
    m_shader.setInt("audioFFT", 2);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, m_audioFFTTex ? m_audioFFTTex : 0);

    // --- Audio Feature Bus uploads (legacy audioLevel/Bass/Mid/High above are
    //     the frozen pipeline; these are the new perceptual features) ---------
    {
        const AudioFeatures& f = m_af;
        // Tier 1
        m_shader.setFloat("audioSub", f.sub);
        m_shader.setFloat("audioLowMid", f.lowMid);
        m_shader.setFloat("audioHighMid", f.highMid);
        m_shader.setFloat("audioTreble", f.treble);
        m_shader.setFloat("audioPunch", f.punch);
        m_shader.setFloat("audioBeat", f.beat);
        m_shader.setFloat("audioBeatPhase", f.beatPhase);
        m_shader.setFloat("audioBeatPulse", f.beatPulse);
        m_shader.setFloat("audioBarPhase", f.barPhase);
        m_shader.setFloat("audioBPM", f.bpm);
        m_shader.setFloat("audioTempo01", f.tempo01);
        // Tier 2
        m_shader.setFloat("audioBrightness", f.brightness);
        m_shader.setFloat("audioSpread", f.spread);
        m_shader.setFloat("audioRolloff", f.rolloff);
        m_shader.setFloat("audioFlatness", f.flatness);
        m_shader.setFloat("audioTexture", f.texture);
        m_shader.setFloat("audioFlux", f.flux);
        m_shader.setFloat("audioOnset", f.onset);
        m_shader.setFloat("audioOnsetRate", f.onsetRate);
        m_shader.setFloat("audioTilt", f.tilt);
        m_shader.setFloat("audioZCR", f.zcr);
        // Tier 3
        m_shader.setFloat("audioValence", f.valence);
        m_shader.setFloat("audioArousal", f.arousal);
        m_shader.setFloat("audioTension", f.tension);
        m_shader.setFloat("audioWarmth", f.warmth);
        m_shader.setFloat("audioSoftness", f.softness);
        m_shader.setFloat("audioRoughness", f.roughness);
        m_shader.setFloat("audioCharm", f.charm);
        m_shader.setVec2("audioMood", glm::vec2(f.valence, f.arousal));
        // Tier 4
        m_shader.setFloat("audioEnergy", f.energy);
        m_shader.setFloat("audioEnergyVel", f.energyVel);
        m_shader.setFloat("audioEnergyAcc", f.energyAcc);
        m_shader.setFloat("audioBuildup", f.buildup);
        m_shader.setFloat("audioBuildupRate", f.buildupRate);
        m_shader.setFloat("audioDrop", f.drop);
        m_shader.setFloat("audioNovelty", f.novelty);
        m_shader.setFloat("audioSectionPhase", f.sectionPhase);
        m_shader.setFloat("audioSectionAge", f.sectionAge);
        m_shader.setFloat("audioLayers", f.layers);
        m_shader.setFloat("audioDensity", f.density);
        m_shader.setVec4("audioPresence", glm::vec4(f.presence[0], f.presence[1], f.presence[2], f.presence[3]));
        m_shader.setVec2("audioFlow", glm::vec2(f.flow[0], f.flow[1]));
        // Tier 5
        m_shader.setVec3("audioPalShadow", glm::vec3(f.palShadow[0], f.palShadow[1], f.palShadow[2]));
        m_shader.setVec3("audioPalMid",    glm::vec3(f.palMid[0], f.palMid[1], f.palMid[2]));
        m_shader.setVec3("audioPalHigh",   glm::vec3(f.palHigh[0], f.palHigh[1], f.palHigh[2]));
        m_shader.setVec3("audioPalAccent", glm::vec3(f.palAccent[0], f.palAccent[1], f.palAccent[2]));
        m_shader.setFloat("audioPalTemp", f.palTemp);
        m_shader.setFloat("audioPalSat", f.palSat);
        // Harmony scalars
        m_shader.setFloat("audioDominantPitch", f.dominantPitch);
        m_shader.setFloat("audioMajorMinor", f.majorMinor);
        m_shader.setFloat("audioHCDF", f.hcdf);
        // ── EaselAudio v1 — temperament matrix ─────────────────────────
        m_shader.setFloat("audioBassHit", f.bassHit);
        m_shader.setFloat("audioMidHit", f.midHit);
        m_shader.setFloat("audioHighHit", f.highHit);
        m_shader.setFloat("audioBassPresence", f.bassPresence);
        m_shader.setFloat("audioMidPresence", f.midPresence);
        m_shader.setFloat("audioHighPresence", f.highPresence);
        m_shader.setFloat("audioLevelPresence", f.levelPresence);
        m_shader.setFloat("audioBassTime", f.bassTime);
        m_shader.setFloat("audioMidTime", f.midTime);
        m_shader.setFloat("audioHighTime", f.highTime);
        m_shader.setFloat("audioTime", f.levelTime);
        // Rhythm bus
        m_shader.setFloat("audioBPMConfidence", f.bpmConfidence);
        m_shader.setFloat("audioPhase2", f.phase2);
        m_shader.setFloat("audioPhase4", f.phase4);
        m_shader.setFloat("audioPhase8", f.phase8);
        m_shader.setFloat("audioPhase16", f.phase16);
        m_shader.setFloat("audioOnBeat", f.onBeat);
        m_shader.setFloat("audioToggleOnBeat", f.toggleOnBeat);
        // Pseudo-stems + temperaments
        m_shader.setFloat("stemBass", f.stemBass);
        m_shader.setFloat("stemDrums", f.stemDrums);
        m_shader.setFloat("stemMelody", f.stemMelody);
        m_shader.setFloat("stemAir", f.stemAir);
        m_shader.setFloat("stemVocal", f.stemVocal);
        m_shader.setFloat("stemBassHit", f.stemBassHit);
        m_shader.setFloat("stemDrumsHit", f.stemDrumsHit);
        m_shader.setFloat("stemMelodyHit", f.stemMelodyHit);
        m_shader.setFloat("stemAirHit", f.stemAirHit);
        m_shader.setFloat("stemVocalHit", f.stemVocalHit);
        m_shader.setFloat("stemBassPresence", f.stemBassPresence);
        m_shader.setFloat("stemDrumsPresence", f.stemDrumsPresence);
        m_shader.setFloat("stemMelodyPresence", f.stemMelodyPresence);
        m_shader.setFloat("stemAirPresence", f.stemAirPresence);
        m_shader.setFloat("stemVocalPresence", f.stemVocalPresence);
    }

    // Font atlas for text shaders
    GLuint fontAtlas = FontAtlas::texture();
    m_shader.setInt("fontAtlasTex", 3);
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, fontAtlas);

    // User inputs
    for (const auto& input : m_inputs) {
        if (input.type == "float") {
            m_shader.setFloat(input.name, std::get<float>(input.value));
        } else if (input.type == "color") {
            m_shader.setVec4(input.name, std::get<glm::vec4>(input.value));
        } else if (input.type == "bool" || input.type == "event") {
            m_shader.setBool(input.name, std::get<bool>(input.value));
        } else if (input.type == "point2D") {
            m_shader.setVec2(input.name, std::get<glm::vec2>(input.value));
        } else if (input.type == "long") {
            m_shader.setInt(input.name, (int)std::get<float>(input.value));
        } else if (input.type == "text") {
            // Send text as character code uniforms
            // Shader-Claw 3 encoding: A=0..Z=25, space=26, 0-9=27-36
            std::string text = std::get<std::string>(input.value);
            int maxLen = (int)input.maxVal;
            if (maxLen <= 0) maxLen = 12;
            if ((int)text.size() > maxLen) {
                text = text.substr(text.size() - maxLen);
            }
            m_shader.setInt(input.name + "_len", (int)text.size());
            for (int i = 0; i < maxLen; i++) {
                int ch = 26; // space/empty
                if (i < (int)text.size()) {
                    char c = text[i];
                    if (c >= 'A' && c <= 'Z') ch = c - 'A';
                    else if (c >= 'a' && c <= 'z') ch = c - 'a';
                    else if (c >= '0' && c <= '9') ch = 27 + (c - '0');
                    else ch = 26; // space or unknown
                }
                m_shader.setInt(input.name + "_" + std::to_string(i), ch);
            }
        }
        // image inputs: bind external texture if available
        if (input.type == "image" && !input.kit) {
            auto it = m_imageBindings.find(input.name);
            if (it != m_imageBindings.end() && it->second.textureId != 0) {
                // Bind to texture unit 8+ (after audio=2, font=3, pass buffers=4+)
                int imgUnit = 8;
                for (const auto& inp : m_inputs) {
                    if (inp.type == "image" && inp.name == input.name) break;
                    if (inp.type == "image") imgUnit++;
                }
                glActiveTexture(GL_TEXTURE0 + imgUnit);
                glBindTexture(GL_TEXTURE_2D, it->second.textureId);
                m_shader.setInt(input.name, imgUnit);
                m_shader.setVec2("IMG_SIZE_" + input.name,
                    glm::vec2((float)it->second.width, (float)it->second.height));
                m_shader.setBool("_flip_" + input.name, it->second.flippedV);
                m_shader.setBool("_fliph_" + input.name, it->second.flippedH);
            } else {
                int imgUnit = 8;
                for (const auto& inp : m_inputs) {
                    if (inp.type == "image" && inp.name == input.name) break;
                    if (inp.type == "image") imgUnit++;
                }
                glActiveTexture(GL_TEXTURE0 + imgUnit);
                glBindTexture(GL_TEXTURE_2D, 0);
                m_shader.setInt(input.name, imgUnit);
                m_shader.setVec2("IMG_SIZE_" + input.name, glm::vec2(0.0f, 0.0f));
                m_shader.setBool("_flip_" + input.name, false);
                m_shader.setBool("_fliph_" + input.name, false);
            }
        }
    }

    // Body-tracking textures (units 12-14: zero / pose / silhouette), only
    // for shaders that read them, so nothing else loses a texture unit.
    if (m_usesMpTex) {
        if (!s_mpZeroTex) {
            glGenTextures(1, &s_mpZeroTex);
            glBindTexture(GL_TEXTURE_2D, s_mpZeroTex);
            const unsigned char z[4] = {0, 0, 0, 0};
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, z);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        }
        glActiveTexture(GL_TEXTURE12);
        glBindTexture(GL_TEXTURE_2D, s_mpZeroTex);
        glActiveTexture(GL_TEXTURE13);
        glBindTexture(GL_TEXTURE_2D, s_mpPoseTex ? s_mpPoseTex : s_mpZeroTex);
        glActiveTexture(GL_TEXTURE14);
        glBindTexture(GL_TEXTURE_2D, s_mpSegTex ? s_mpSegTex : s_mpZeroTex);
        m_shader.setInt("mpFaceLandmarks", 12);
        m_shader.setInt("mpHandLandmarks", 12);
        m_shader.setInt("mpDepth", 12);
        m_shader.setInt("mpPoseLandmarks", 13);
        m_shader.setInt("mpSegMask", 14);
        m_shader.setInt("mpSegmentation", 14);
        glActiveTexture(GL_TEXTURE0);
    }

    // TEXTURE Inside: kit texture on unit 15 (clear of audio 2, font 3,
    // pass buffers 4+, image inputs 8+).
    {
        GLuint kt = 0; int kw = 0, kh = 0; bool kflip = false;
        float amt = kitValue("kitTexMix", 0.0f);
        if (amt > 1e-4f && (int)std::lround(kitValue("kitTexMode", 10.0f)) == 10) {
            auto it = m_imageBindings.find("kitTexture");
            if (it != m_imageBindings.end() && it->second.textureId != 0) {
                kt = it->second.textureId; kw = it->second.width; kh = it->second.height;
                kflip = it->second.flippedV;
            }
        }
        glActiveTexture(GL_TEXTURE15);
        glBindTexture(GL_TEXTURE_2D, kt);
        m_shader.setInt("_kitImg", 15);
        m_shader.setVec2("_kitImgSize", glm::vec2((float)(kt ? kw : 0), (float)(kt ? kh : 0)));
        m_shader.setFloat("_kitAmt", kt ? amt : 0.0f);
        m_shader.setInt("_kitDrive", (int)std::lround(kitValue("kitTexDrive", 0.0f)));
        m_shader.setInt("_kitFit", (int)std::lround(kitValue("kitTexFit", 0.0f)));
        m_shader.setBool("_kitFlip", kflip);
        glActiveTexture(GL_TEXTURE0);
    }

    // Update previous mouse position (only on pass 0 to avoid multi-update)
    if (passIndex == 0) {
        m_prevMouseX = m_mouseX;
        m_prevMouseY = m_mouseY;
    }
}

// --- Parameter setters ---

void ShaderSource::setFloat(const std::string& name, float v) {
    for (auto& input : m_inputs) {
        if (input.name == name && (input.type == "float" || input.type == "long")) {
            input.value = v;
            return;
        }
    }
}

void ShaderSource::setColor(const std::string& name, const glm::vec4& v) {
    for (auto& input : m_inputs) {
        if (input.name == name && input.type == "color") {
            input.value = v;
            return;
        }
    }
}

void ShaderSource::setBool(const std::string& name, bool v) {
    for (auto& input : m_inputs) {
        if (input.name == name && (input.type == "bool" || input.type == "event")) {
            input.value = v;
            return;
        }
    }
}

void ShaderSource::setPoint2D(const std::string& name, const glm::vec2& v) {
    for (auto& input : m_inputs) {
        if (input.name == name && input.type == "point2D") {
            input.value = v;
            return;
        }
    }
}

void ShaderSource::setText(const std::string& name, const std::string& text) {
    for (auto& input : m_inputs) {
        if (input.name == name && input.type == "text") {
            input.value = text;
            return;
        }
    }
}

void ShaderSource::setMouseState(float x, float y, bool down) {
    m_mouseX = x;
    m_mouseY = y;
    m_mouseDown = down ? 1.0f : 0.0f;
}

void ShaderSource::bindImageInput(const std::string& name, GLuint texId, int w, int h, uint32_t sourceLayerId, bool flippedV) {
    m_imageBindings[name] = {texId, w, h, sourceLayerId, flippedV};
}

void ShaderSource::unbindImageInput(const std::string& name) {
    m_imageBindings.erase(name);
}

void ShaderSource::bindImportedImages() {
    std::string dir;
    auto slash = m_path.find_last_of("/\\");
    if (slash != std::string::npos) dir = m_path.substr(0, slash + 1);
    for (const auto& in : m_inputs) {
        if (in.importedPath.empty()) continue;
        const std::string& rel = in.importedPath;
        bool absolute = rel[0] == '/' || (rel.size() > 1 && rel[1] == ':');
        std::string full = absolute ? rel : dir + rel;
        auto it = m_imageBindings.find(in.name);
        if (it != m_imageBindings.end() && it->second.filePath == full && it->second.textureId) continue;
        if (!bindImageFileInput(in.name, full))
            std::cerr << "ISF IMPORTED image failed to load: " << full << std::endl;
    }
}

bool ShaderSource::bindImageFileInput(const std::string& name, const std::string& path) {
    auto tex = std::make_shared<Texture>();
    if (!tex->loadFromFile(path)) return false;
    ImageBinding b;
    b.textureId = tex->id();
    b.width = tex->width();
    b.height = tex->height();
    b.sourceLayerId = 0;        // file-backed: the refresh loop leaves it alone
    b.flippedV = false;         // Texture::loadFromFile lands GL bottom-up
    b.filePath = path;
    b.ownedTex = tex;
    m_imageBindings[name] = b;
    return true;
}

void ShaderSource::applyAudioBindings(float level, float bass, float mid, float high, float beat,
                                      float dt, MIDIManager* midi,
                                      float energy, float build, float drop,
                                      float silence, float momentum) {
    // Clamp dt so a stall / first frame can't blow the exponential up. The
    // smoother is time-constant based (frame-rate independent): alpha is
    // derived from a per-second rate and the real frame dt, identical in
    // spirit to AudioAnalyzer::expSmooth.
    if (!(dt > 0.0f)) dt = 1.0f / 60.0f;
    if (dt > 0.1f)    dt = 0.1f;

    for (auto& [paramName, binding] : m_audioBindings) {
        if (binding.signal == AudioSignal::None) continue;

        // Get raw signal value (0-1)
        float raw = 0.0f;
        bool haveRaw = true;
        switch (binding.signal) {
            case AudioSignal::Level: raw = level; break;
            case AudioSignal::Bass:  raw = bass; break;
            case AudioSignal::Mid:   raw = mid; break;
            case AudioSignal::High:  raw = high; break;
            case AudioSignal::Beat:  raw = beat; break;
            case AudioSignal::Energy:   raw = energy;   break;
            case AudioSignal::Build:    raw = build;    break;
            case AudioSignal::Drop:     raw = drop;     break;
            case AudioSignal::Silence:  raw = silence;  break;
            case AudioSignal::Momentum: raw = momentum; break;
            case AudioSignal::Body:
                if (g_bodyLive && binding.midiCC >= 0 && binding.midiCC < kBodySignalCount) raw = g_bodySignals[binding.midiCC];
                else haveRaw = false;
                break;
            case AudioSignal::MidiCC: {
                if (midi && binding.midiCC >= 0) {
                    float v = midi->getCCValue(binding.midiChannel, binding.midiCC);
                    if (v < 0.0f) { haveRaw = false; } // no value received yet
                    else raw = v;
                } else {
                    haveRaw = false;
                }
                break;
            }
            default: haveRaw = false; break;
        }
        if (!haveRaw) continue;

        // Frame-rate-independent asymmetric follower + range mapping, now
        // shared with FluidSource via AudioBinding::follow(). [rangeMin,
        // rangeMax] IS the effective depth/strength (default rangeMin=paramMin,
        // rangeMax=paramMax preserves the original 1:1 mapping).
        // MIDI as an endless knob: the CC's movement (not its position) drives
        // the parameter. First sample only records where the knob is; from
        // then on each turn adds the delta to a target that starts at the
        // parameter's current value. Full pot travel = full range.
        if (binding.signal == AudioSignal::MidiCC) {
            float cur01 = 0.5f, curVal = std::numeric_limits<float>::quiet_NaN();
            for (auto& input : m_inputs)
                if (input.name == paramName && (input.type == "float" || input.type == "long")) {
                    float cv = std::holds_alternative<float>(input.value) ? std::get<float>(input.value) : input.minVal;
                    float span = binding.rangeMax - binding.rangeMin;
                    cur01 = std::fabs(span) > 1e-6f ? (cv - binding.rangeMin) / span : 0.5f;
                    curVal = cv;
                    break;
                }
            // edited elsewhere (SHOW slider, inspector, OSC) → re-anchor the knob there
            if (binding.ccTarget01 >= 0.0f && !std::isnan(binding.ccLastWritten) && !std::isnan(curVal)
                && std::fabs(curVal - binding.ccLastWritten) > 1e-5f) {
                binding.ccTarget01 = std::max(0.0f, std::min(1.0f, cur01));
                binding.smoothedValue = binding.ccTarget01; binding.hasSmoothed = true;
            }
            if (binding.ccTarget01 < 0.0f) {
                binding.ccTarget01 = cur01;
                binding.ccLastRaw = raw;
                binding.smoothedValue = cur01; binding.hasSmoothed = true;
                continue;
            }
            float delta = raw - binding.ccLastRaw;
            binding.ccLastRaw = raw;
            if (std::fabs(delta) > 0.0f)
                binding.ccTarget01 = std::max(0.0f, std::min(1.0f, binding.ccTarget01 + delta));
            raw = binding.ccTarget01;   // the follower glides toward the target
        }
        float mapped = binding.follow(raw, dt);

        // Find the input and set its value
        for (auto& input : m_inputs) {
            if (input.name == paramName && (input.type == "float" || input.type == "long")) {
                mapped = std::max(input.minVal, std::min(input.maxVal, mapped));
                input.value = mapped;
                if (binding.signal == AudioSignal::MidiCC) binding.ccLastWritten = mapped;
                break;
            }
        }
    }
}

void ShaderSource::setAudioState(float rms, float bass, float mid, float high, GLuint fftTex) {
    m_audioRMS = rms;
    m_audioBass = bass;
    m_audioMid = mid;
    m_audioHigh = high;
    m_audioFFTTex = fftTex;
}

float ShaderSource::sMotionEase = 0.35f;

void ShaderSource::setAudioFeatures(const AudioFeatures& f) {
    m_af = f;
    // Global Motion Ease: attack/release smoothing on the core bands so a
    // sudden drop in the music swells the visuals instead of slamming them.
    float e = sMotionEase;
    if (e > 0.001f) {
        float atk = 1.0f - e * 0.80f;   // rises stay fairly quick
        float rel = 1.0f - e * 0.96f;   // falls glide out slowly
        auto sm = [&](float& st, float target) {
            st += (target - st) * ((target > st) ? atk : rel);
            return st;
        };
        m_af.level     = sm(m_easeL,  f.level);
        m_af.bass      = sm(m_easeB,  f.bass);
        m_af.lowMid    = sm(m_easeLM, f.lowMid);
        m_af.highMid   = sm(m_easeHM, f.highMid);
        m_af.treble    = sm(m_easeT,  f.treble);
        m_af.beatPulse = sm(m_easeBt, f.beatPulse);
    }
    // Mirror the legacy fields so old shaders' audioLevel/Bass/Mid/High/FFT
    // keep their exact prior meaning (audioMid = merged lowMid+highMid).
    m_audioRMS  = m_af.level;
    m_audioBass = m_af.bass;
    m_audioMid  = (m_af.lowMid + m_af.highMid) * 0.5f;
    m_audioHigh = m_af.treble;
    m_audioFFTTex = f.fftTex;
}

void ShaderSource::setResolution(int w, int h) {
    if (w == m_width && h == m_height) return;
    m_width = w;
    m_height = h;
    if (m_initialized) {
        m_fbo.resize(w, h);
        // Resize pass FBOs (simulation passes at half-res for large canvases)
        for (auto& pass : m_passes) {
            if (pass.ppFBO) {
                int pw, ph;
                passSize(pass, pw, ph);
                pass.simWidth = pw;
                pass.simHeight = ph;
                pass.ppFBO->a.resize(pw, ph);
                pass.ppFBO->b.resize(pw, ph);
            }
        }
        m_frameIndex = 0; // reset so shader re-seeds
    } else if (w > 0 && h > 0 && m_shader.id() != 0) {
        // Shader compiled but FBO creation failed at load time (0×0 dimensions).
        // Attempt late initialization now that we have valid dimensions.
        // Also revives a suspend()ed source directly at the new size.
        if (m_fbo.create(w, h)) {
            m_quad.createQuad();
            m_initialized = true;
            m_suspended = false;
            if (!m_passBuffers.empty()) {
                createPassFBOs();
            }
        }
    }
}
