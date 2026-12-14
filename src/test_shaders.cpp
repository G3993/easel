#include <cmath>
#include <thread>
#include <chrono>
#include <vector>
#include <glad/glad.h>
#include <GLFW/glfw3.h>
#include "sources/ShaderSource.h"
#ifdef __APPLE__
#include "sources/BodyMpTextures.h"
#endif
#include <filesystem>
#include <fstream>
#include <sstream>
#include <iostream>
#include <vector>
#include <string>
#include <algorithm>

namespace fs = std::filesystem;

struct TestResult {
    std::string file;
    bool parsed = false;
    bool compiled = false;
    std::string error;
    int inputCount = 0;
};

int main(int argc, char* argv[]) {
    std::string shadersDir = "shaders";
    if (argc > 1) shadersDir = argv[1];

    if (!fs::exists(shadersDir)) {
        std::cerr << "Directory not found: " << shadersDir << std::endl;
        return 1;
    }

    // Hidden GL context for shader compilation
    glfwSetErrorCallback([](int, const char* msg) { std::cerr << "GLFW: " << msg << std::endl; });
    if (!glfwInit()) { std::cerr << "glfwInit failed" << std::endl; return 1; }

#ifdef __APPLE__
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GL_TRUE);
#else
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
#endif
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);

    GLFWwindow* win = glfwCreateWindow(64, 64, "test", nullptr, nullptr);
    if (!win) { std::cerr << "Window creation failed" << std::endl; return 1; }
    glfwMakeContextCurrent(win);
    gladLoadGLLoader((GLADloadproc)glfwGetProcAddress);

    std::cout << "OpenGL " << glGetString(GL_VERSION) << std::endl;
    // Visual check for TEXTURE Inside: EASEL_INSIDE_DUMP=<image> renders every
    // shader in the dir plain and with the image driving it (Everything / Time /
    // first knob), as PPMs next to the image.
    if (const char* dumpImg = std::getenv("EASEL_INSIDE_DUMP")) {
        fs::path outDir = fs::path(dumpImg).parent_path();
        for (const auto& entry : fs::directory_iterator(shadersDir)) {
            if (entry.path().extension() != ".fs") continue;
            auto src = std::make_shared<ShaderSource>();
            if (!src->loadFromFile(entry.path().string())) continue;
            const int W = std::getenv("EASEL_INSIDE_SMALL") ? 240 : 480, H = W * 9 / 16;
            src->setResolution(W, H);
            if (!src->bindImageFileInput("kitTexture", dumpImg)) { std::cerr << "no kit slot: " << entry.path() << "\n"; continue; }
            struct V { const char* tag; float mix, drive; };
            const V vs[] = {{"plain", 0.0f, 0.0f}, {"everything", 1.0f, 0.0f}, {"time", 1.0f, 1.0f}, {"colors", 1.0f, 2.0f}, {"knob1", 1.0f, 3.0f}};
            // warm up, then freeze the clock so every variant shows the same moment
            src->setFloat("kitTexMix", 0.0f);
            for (int f = 0; f < 30; f++) src->update();
            src->setPaused(true);
            for (const auto& v : vs) {
                src->setFloat("kitTexMix", v.mix); src->setFloat("kitTexMode", 10.0f); src->setFloat("kitTexDrive", v.drive);
                src->update();
                std::vector<unsigned char> px(W * H * 4);
                glBindTexture(GL_TEXTURE_2D, src->textureId());
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
                std::string out = (outDir / (entry.path().stem().string() + "_" + v.tag + ".ppm")).string();
                FILE* fp = std::fopen(out.c_str(), "wb");
                std::fprintf(fp, "P6 %d %d 255\n", W, H);
                for (int y = H - 1; y >= 0; y--) for (int x = 0; x < W; x++) std::fwrite(&px[(y * W + x) * 4], 1, 3, fp);
                std::fclose(fp);
            }
        }
        return 0;
    }
#ifdef __APPLE__
    // Visual check for body shaders (mpPoseLandmarks / mpSegMask / camTex):
    // EASEL_BODY_DUMP=<dir> feeds a made-up person through the real tracker ->
    // BodyMpTextures path (selfie-mirrored, like the live camera) and writes
    // <shader>_nobody.ppm and <shader>_body.ppm. The figure raises the arm on
    // the LEFT of the picture and the camera has a red block top-left, so a
    // flipped axis shows at a glance.
    if (const char* bodyDir = std::getenv("EASEL_BODY_DUMP")) {
        const int W = 640, H = 360;
        VisionTracker tracker;                 // never started: we publish by hand
        BodyMpTextures mp;
        VisionTracker::Signals sg;
        // Vision order; selfie space, top-left origin. "right" side = picture left.
        const float J[19][2] = {
            {0.50f, 0.20f}, {0.52f, 0.185f}, {0.48f, 0.185f}, {0.54f, 0.20f}, {0.46f, 0.20f}, {0.50f, 0.29f},
            {0.58f, 0.31f}, {0.42f, 0.31f}, {0.62f, 0.45f}, {0.33f, 0.24f}, {0.63f, 0.58f}, {0.27f, 0.10f},
            {0.50f, 0.58f}, {0.55f, 0.58f}, {0.45f, 0.58f}, {0.56f, 0.76f}, {0.44f, 0.76f}, {0.57f, 0.93f}, {0.43f, 0.93f}};
        for (int j = 0; j < 19; j++) { sg.joints[j][0] = J[j][0]; sg.joints[j][1] = J[j][1]; sg.joints[j][2] = 0.8f; }
        sg.poseConfidence = 0.8f; sg.presence = 1.0f;
        tracker.publish(sg);
        // silhouette + camera picture drawn from the same bones
        const int MW = 512, MH = 288;
        const int bones[][2] = {{0,5},{5,6},{5,7},{6,8},{8,10},{7,9},{9,11},{6,13},{7,14},{13,14},{13,15},{15,17},{14,16},{16,18},{5,12}};
        auto distTo = [&](float x, float y) {
            float best = 1e9f;
            for (auto& b : bones) {
                float ax = J[b[0]][0] * 16.0f / 9.0f, ay = J[b[0]][1], bx = J[b[1]][0] * 16.0f / 9.0f, by = J[b[1]][1];
                float px = x * 16.0f / 9.0f - ax, py = y - ay, dx = bx - ax, dy = by - ay;
                float t = std::min(1.0f, std::max(0.0f, (px * dx + py * dy) / (dx * dx + dy * dy + 1e-6f)));
                float ex = px - dx * t, ey = py - dy * t;
                best = std::min(best, std::sqrt(ex * ex + ey * ey));
            }
            float hx = (x - J[0][0]) * 16.0f / 9.0f, hy = y - J[0][1];
            best = std::min(best, std::sqrt(hx * hx + hy * hy) - 0.03f);
            return best;
        };
        std::vector<uint8_t> mask(MW * MH), cam(MW * MH * 4);
        for (int y = 0; y < MH; y++) for (int x = 0; x < MW; x++) {
            float u = (x + 0.5f) / MW, v = (y + 0.5f) / MH;
            bool in = distTo(u, v) < 0.045f;
            mask[y * MW + x] = in ? 255 : 0;
            uint8_t* c = &cam[(y * MW + x) * 4];
            c[0] = in ? 215 : (uint8_t)(40 + 90 * u); c[1] = in ? 160 : (uint8_t)(60 + 60 * v); c[2] = in ? 120 : 110; c[3] = 255;
            if (u < 0.12f && v < 0.16f) { c[0] = 255; c[1] = 20; c[2] = 20; }     // red block, top-left
        }
        tracker.publishMask(mask.data(), MW, MH, MW);
        GLuint camTex = 0;
        glGenTextures(1, &camTex); glBindTexture(GL_TEXTURE_2D, camTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, MW, MH, 0, GL_RGBA, GL_UNSIGNED_BYTE, cam.data());
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        for (int f = 0; f < 90; f++) mp.update(tracker, true, 1.0f / 60.0f);

        std::vector<std::string> list;
        for (const auto& entry : fs::directory_iterator(shadersDir))
            if (entry.path().extension() == ".fs") list.push_back(entry.path().string());
        std::sort(list.begin(), list.end());
        for (const auto& path : list) {
            for (int withBody = 0; withBody < 2; withBody++) {
                auto src = std::make_shared<ShaderSource>();
                if (!src->loadFromFile(path) || !src->usesBodyTextures()) break;
                src->setResolution(W, H);
                ShaderSource::setBodyTextures(withBody ? mp.poseTex() : 0, withBody ? mp.segTex() : 0);
                if (withBody)
                    for (const auto& in : src->inputs())
                        if (in.type == "image" && in.name == "camTex") {
                            src->bindImageInput("camTex", camTex, MW, MH, 0, true);   // top-down, like BodySource
                            src->imageBindings()["camTex"].flippedH = tracker.mirror();
                        }
                // Easel advances the clock by wall time: step it ourselves
                int frames = 240;
                if (const char* fr = std::getenv("EASEL_BODY_FRAMES")) frames = std::atoi(fr);
                for (int f = 0; f < frames; f++) { src->update(); glFinish(); std::this_thread::sleep_for(std::chrono::milliseconds(14)); }
                std::vector<unsigned char> px(W * H * 4);
                glBindTexture(GL_TEXTURE_2D, src->textureId());
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
                std::string out = (fs::path(bodyDir) / (fs::path(path).stem().string() + (withBody ? "_body.ppm" : "_nobody.ppm"))).string();
                FILE* fp = std::fopen(out.c_str(), "wb");
                std::fprintf(fp, "P6 %d %d 255\n", W, H);
                for (int y = H - 1; y >= 0; y--) for (int x = 0; x < W; x++) std::fwrite(&px[(y * W + x) * 4], 1, 3, fp);
                std::fclose(fp);
                std::cout << "wrote " << out << "\n";
            }
        }
        ShaderSource::setBodyTextures(0, 0);
        return 0;
    }
#endif
    std::cout << "Testing shaders in: " << shadersDir << "\n\n";

    // Collect all .fs files
    std::vector<std::string> files;
    for (const auto& entry : fs::directory_iterator(shadersDir)) {
        if (entry.path().extension() == ".fs") {
            files.push_back(entry.path().string());
        }
    }
    std::sort(files.begin(), files.end());

    std::vector<TestResult> results;
    int pass = 0, fail = 0;

    for (const auto& path : files) {
        TestResult r;
        r.file = fs::path(path).filename().string();

        // Redirect stderr to capture GL errors
        auto source = std::make_shared<ShaderSource>();
        if (source->loadFromFile(path)) {
            r.parsed = true;
            r.compiled = true;
            r.inputCount = (int)source->inputs().size();
            // Full exercise: render, then feed a texture into the shader's
            // texture slot (its own image input or the kit Texture) through
            // every blend mode with the Motion/Color kit on, plus a BODY
            // binding — the paths SHOW uses. Any GL error / NaN = FAIL.
            source->setResolution(96, 54);
            while (glGetError() != GL_NO_ERROR) {}
            source->update();
            std::string slot; bool kit = false;
            for (const auto& in : source->inputs())
                if (in.type == "image" && in.importedPath.empty()) { slot = in.name; kit = in.name == "kitTexture"; if (!kit) break; }
            static GLuint chk = 0;
            if (!chk) {
                uint8_t px[4 * 4 * 4];
                for (int i = 0; i < 16; i++) { uint8_t v = ((i + i / 4) & 1) ? 255 : 30; px[i*4] = v; px[i*4+1] = 128; px[i*4+2] = 255 - v; px[i*4+3] = 255; }
                glGenTextures(1, &chk); glBindTexture(GL_TEXTURE_2D, chk);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            }
            std::string why;
            if (slot.empty()) why = "no texture slot";
            else {
                source->bindImageInput(slot, chk, 4, 4, 0, false);
                source->setFloat("motionSpin", 0.3f);
                source->setFloat("colorHue", 0.2f);
                // BODY binding on the first plain float param
                for (const auto& in : source->inputs())
                    if (in.type == "float" && in.name.rfind("kit", 0) != 0 && in.name.rfind("motion", 0) != 0 && in.name.rfind("color", 0) != 0) {
                        AudioBinding ab; ab.signal = AudioSignal::Body; ab.midiCC = BodyRightHandY;
                        ab.rangeMin = in.minVal; ab.rangeMax = in.maxVal;
                        source->audioBindings()[in.name] = ab; break;
                    }
                g_bodyLive = true;
                for (int k = 0; k < kBodySignalCount; k++) g_bodySignals[k] = 0.7f;
                source->applyAudioBindings(0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 1.0f / 60.0f, nullptr, 0.5f, 0.5f, 0.0f, 0.0f, 0.5f);
                // Inside (10) under each Drives choice, then every post-pass mode
                std::vector<std::pair<int,int>> runs;
                if (kit) {
                    for (int d = 0; d < 6; d++) runs.push_back({10, d});
                    for (int m = 0; m <= 9; m++) runs.push_back({m, 0});
                } else runs.push_back({0, 0});
                if (kit && !source->kitInsideCompiled()) { std::printf("  [inside fallback] %s\n", r.file.c_str()); }
                for (auto [m, d] : runs) {
                    if (kit) { source->setFloat("kitTexMix", 1.0f); source->setFloat("kitTexMode", (float)m);
                               source->setFloat("kitTexDrive", (float)d); source->setFloat("kitTexFit", (float)(m % 3)); }
                    source->update();
                    GLenum e = glGetError();
                    if (e != GL_NO_ERROR) { why = "GL error " + std::to_string(e) + " in mode " + std::to_string(m); break; }
                    if (!source->motionPassActive()) { why = "motion/texture pass did not run"; break; }
                    std::vector<float> out(96 * 54 * 4);
                    glBindTexture(GL_TEXTURE_2D, source->textureId());
                    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, out.data());
                    bool bad = false;
                    for (float v : out) if (!std::isfinite(v)) { bad = true; break; }
                    if (bad) { why = "NaN in output, mode " + std::to_string(m); break; }
                }
                g_bodyLive = false;
            }
            if (!why.empty()) {
                r.compiled = false; r.error = why; fail++;
            } else {
                r.inputCount = (int)source->inputs().size();
                r.error = kit ? "kit texture" : ("own input '" + slot + "'");
                pass++;
            }
        } else {
            // Try to distinguish parse vs compile failure
            std::ifstream f(path);
            std::stringstream ss;
            ss << f.rdbuf();
            std::string code = ss.str();

            // Check if ISF header parses
            auto testParse = std::make_shared<ShaderSource>();
            // We can't easily separate parse from compile, so just report failure
            r.parsed = (code.find("/*") != std::string::npos && code.find("*/") != std::string::npos);
            r.compiled = false;
            r.error = "compilation failed";
            fail++;
        }

        const char* status = r.compiled ? "PASS" : "FAIL";
        const char* color = r.compiled ? "\033[32m" : "\033[31m";
        std::cout << color << "[" << status << "]\033[0m " << r.file;
        if (r.compiled) {
            std::cout << " (" << r.inputCount << " inputs, texture: " << r.error << ")";
        } else {
            std::cout << " - " << r.error;
        }
        std::cout << std::endl;

        results.push_back(r);
    }

    std::cout << "\n--- Results ---\n";
    std::cout << "Total: " << results.size() << "  Pass: " << pass << "  Fail: " << fail << std::endl;

    if (fail > 0) {
        std::cout << "\nFailing shaders:\n";
        for (const auto& r : results) {
            if (!r.compiled) {
                std::cout << "  " << r.file << std::endl;
            }
        }
    }

    glfwDestroyWindow(win);
    glfwTerminate();
    return fail > 0 ? 1 : 0;
}
