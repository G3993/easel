#include "sources/ShaderImport.h"

#include <regex>
#include <string>
#include <vector>

namespace {

bool has(const std::string& s, const char* what) { return s.find(what) != std::string::npos; }

std::string jsonEscape(const std::string& s) {
    std::string o;
    for (char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += c; }
        else if (c == '\n') o += "\\n";
        else if ((unsigned char)c >= 0x20) o += c;
    }
    return o;
}

std::string header(const std::string& title, const std::string& kind, const std::vector<std::string>& images) {
    std::string h = "/*{\n";
    h += "  \"DESCRIPTION\": \"" + jsonEscape(title.empty() ? "Pasted shader" : title) + "\",\n";
    h += "  \"CREDIT\": \"Imported (" + kind + ")\",\n";
    h += "  \"ISFVSN\": \"2\",\n";
    h += "  \"CATEGORIES\": [\"Imported\", \"Generator\"],\n";
    h += "  \"INPUTS\": [";
    for (size_t i = 0; i < images.size(); i++) {
        h += (i ? ",\n" : "\n");
        h += "    { \"NAME\": \"" + images[i] + "\", \"TYPE\": \"image\" }";
    }
    h += images.empty() ? "]\n" : "\n  ]\n";
    h += "}*/\n\n";
    return h;
}

} // namespace

std::string normalizeShaderCode(const std::string& codeIn, const std::string& title, std::string& kind) {
    std::string code = codeIn;
    // Normalise line endings from browsers / Windows clipboards.
    code = std::regex_replace(code, std::regex("\r\n?"), "\n");

    // Already ISF: a JSON block comment before the code.
    static const std::regex isfHeader(R"(^\s*/\*\s*\{)");
    if (std::regex_search(code, isfHeader)) {
        kind = "ISF";
        return code;
    }

    // Shadertoy: mainImage(out vec4 ..., in vec2 ...).
    if (std::regex_search(code, std::regex(R"(void\s+mainImage\s*\()"))) {
        kind = "Shadertoy";
        std::vector<std::string> images;
        for (int i = 0; i < 4; i++) {
            std::string ch = "iChannel" + std::to_string(i);
            if (has(code, ch.c_str())) images.push_back(ch);
        }
        // Shadertoy declares nothing: these all come from the host.
        code = std::regex_replace(code, std::regex(R"(\buniform\s+\w+\s+iChannel\d\s*;)"), "");
        std::string pre;
        pre += "#define iTime TIME\n";
        pre += "#define iGlobalTime TIME\n";
        pre += "#define iTimeDelta TIMEDELTA\n";
        pre += "#define iFrame FRAMEINDEX\n";
        pre += "#define iFrameRate (1.0 / max(TIMEDELTA, 1e-4))\n";
        pre += "#define iResolution vec3(RENDERSIZE, 1.0)\n";
        pre += "#define iMouse vec4(0.0)\n";
        pre += "#define iDate vec4(2026.0, 0.0, 0.0, TIME)\n";
        pre += "#define iSampleRate 48000.0\n";
        pre += "\n";
        std::string post = "\nvoid main() {\n    vec4 easelColor = vec4(0.0, 0.0, 0.0, 1.0);\n"
                           "    mainImage(easelColor, gl_FragCoord.xy);\n"
                           "    gl_FragColor = vec4(easelColor.rgb, 1.0);\n}\n";
        return header(title, kind, images) + pre + code + post;
    }

    // GLSL Sandbox / twigl-style: its own time / resolution / mouse uniforms.
    bool sandbox = std::regex_search(code, std::regex(R"(uniform\s+\w+\s+(time|resolution|mouse)\s*;)"));
    if (sandbox) {
        kind = "GLSL Sandbox";
        code = std::regex_replace(code, std::regex(R"(uniform\s+float\s+time\s*;)"), "#define time TIME");
        code = std::regex_replace(code, std::regex(R"(uniform\s+vec2\s+resolution\s*;)"), "#define resolution RENDERSIZE");
        code = std::regex_replace(code, std::regex(R"(uniform\s+vec2\s+mouse\s*;)"), "#define mouse vec2(0.5)");
        code = std::regex_replace(code, std::regex(R"(uniform\s+sampler2D\s+backbuffer\s*;)"), "");
        return header(title, kind, {}) + code;
    }

    kind = "GLSL";
    return header(title, kind, {}) + code;
}
