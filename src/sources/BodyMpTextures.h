#pragma once
#include <glad/glad.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>
#include "sources/VisionTracker.h"

// Body tracking as the two textures ShaderClaw web shaders read (they are
// written against browser MediaPipe; see ShaderSource::setBodyTextures):
//
//   mpPoseLandmarks  33x1, one texel per MediaPipe pose joint:
//                    (x, y up, 0.5, visibility), x as the camera sees it
//   mpSegMask        person silhouette (r), row 0 = top of the picture,
//                    x as the camera sees it
//
// Apple Vision gives 19 joints in selfie view (when the tracker mirrors),
// so this maps them onto MediaPipe's 33, un-mirrors, and eases the joints at
// render rate so 30 fps camera data doesn't step on a 60 fps wall.
class BodyMpTextures {
public:
    ~BodyMpTextures() {
        if (m_pose) glDeleteTextures(1, &m_pose);
        if (m_seg) glDeleteTextures(1, &m_seg);
    }
    GLuint poseTex() const { return m_pose; }
    GLuint segTex() const { return m_seg; }

    // live = tracker running with pose on. dt in seconds.
    void update(VisionTracker& t, bool live, float dt) {
        ensure();
        const bool mirror = t.mirror();
        VisionTracker::Signals s;
        if (live) s = t.signals();

        // Vision joint order (VisionTracker.mm): 0 nose, 1/2 eyes L/R,
        // 3/4 ears L/R, 5 neck, 6/7 shoulders, 8/9 elbows, 10/11 wrists,
        // 12 root, 13/14 hips, 15/16 knees, 17/18 ankles.
        // A mirrored picture swaps which side Vision calls left.
        auto V = [&](int j, float out[3]) {
            static const int swapLR[19] = {0, 2, 1, 4, 3, 5, 7, 6, 9, 8, 11, 10, 12, 14, 13, 16, 15, 18, 17};
            const float* p = s.joints[mirror ? swapLR[j] : j];
            out[0] = mirror ? 1.0f - p[0] : p[0];
            out[1] = 1.0f - p[1];                       // top-left origin -> y up
            float c = (p[2] - 0.05f) / 0.30f;           // Vision confidence -> visibility
            c = std::min(1.0f, std::max(0.0f, c));
            out[2] = c * c * (3.0f - 2.0f * c);
        };
        float tgt[33][3];
        // MediaPipe index -> Vision joint
        static const int map[33] = {0, 1, 1, 1, 2, 2, 2, 3, 4, 0, 0, 6, 7, 8, 9, 10, 11,
                                    10, 11, 10, 11, 10, 11, 13, 14, 15, 16, 17, 18, 17, 18, 17, 18};
        for (int i = 0; i < 33; i++) V(map[i], tgt[i]);
        // mouth corners: a little below the nose, toward the neck
        float neck[3]; V(5, neck);
        for (int i = 9; i <= 10; i++) {
            tgt[i][0] += (neck[0] - tgt[i][0]) * 0.25f + (i == 9 ? 0.012f : -0.012f);
            tgt[i][1] += (neck[1] - tgt[i][1]) * 0.25f;
            tgt[i][2] = std::min(tgt[i][2], neck[2]);
        }
        // hands / feet: carry on past the wrist / ankle along the limb
        auto extend = [&](int from, int to, float k, std::initializer_list<int> ids) {
            for (int id : ids) {
                tgt[id][0] = tgt[to][0] + (tgt[to][0] - tgt[from][0]) * k;
                tgt[id][1] = tgt[to][1] + (tgt[to][1] - tgt[from][1]) * k;
                tgt[id][2] = std::min(tgt[to][2], tgt[from][2]);
            }
        };
        extend(13, 15, 0.28f, {17, 19, 21});
        extend(14, 16, 0.28f, {18, 20, 22});
        extend(25, 27, 0.12f, {29, 31});
        extend(26, 28, 0.12f, {30, 32});

        // ease position, latch visibility briefly so a dropped frame doesn't blink
        const float kPos = 1.0f - std::exp(-dt / 0.055f);
        const float kUp = 1.0f - std::exp(-dt / 0.08f), kDown = 1.0f - std::exp(-dt / 0.35f);
        for (int i = 0; i < 33; i++) {
            float* c = m_cur[i];
            if (tgt[i][2] > 0.02f) {
                if (c[2] < 0.02f) { c[0] = tgt[i][0]; c[1] = tgt[i][1]; }   // appear in place
                else { c[0] += (tgt[i][0] - c[0]) * kPos; c[1] += (tgt[i][1] - c[1]) * kPos; }
            }
            c[2] += (tgt[i][2] - c[2]) * (tgt[i][2] > c[2] ? kUp : kDown);
            m_px[i * 4 + 0] = c[0]; m_px[i * 4 + 1] = c[1]; m_px[i * 4 + 2] = 0.5f; m_px[i * 4 + 3] = c[2];
        }
        glBindTexture(GL_TEXTURE_2D, m_pose);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 33, 1, GL_RGBA, GL_FLOAT, m_px);

        // silhouette
        if (!live) {
            if (m_segW != 1) clearSeg();
            return;
        }
        if (!t.copyMask(m_frame) || m_frame.w <= 0) return;
        const int w = m_frame.w, h = m_frame.h;
        const uint8_t* src = m_frame.px.data();
        if (mirror) {
            m_flip.resize((size_t)w * h);
            for (int y = 0; y < h; y++) {
                const uint8_t* r = m_frame.px.data() + (size_t)y * w;
                uint8_t* d = m_flip.data() + (size_t)y * w;
                for (int x = 0; x < w; x++) d[x] = r[w - 1 - x];
            }
            src = m_flip.data();
        }
        glBindTexture(GL_TEXTURE_2D, m_seg);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        if (w != m_segW || h != m_segH)
            glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, w, h, 0, GL_RED, GL_UNSIGNED_BYTE, src);
        else
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RED, GL_UNSIGNED_BYTE, src);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        m_segW = w; m_segH = h;
    }

private:
    void ensure() {
        if (m_pose) return;
        glGenTextures(1, &m_pose);
        glBindTexture(GL_TEXTURE_2D, m_pose);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, 33, 1, 0, GL_RGBA, GL_FLOAT, m_px);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glGenTextures(1, &m_seg);
        glBindTexture(GL_TEXTURE_2D, m_seg);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        GLint sw[4] = {GL_RED, GL_RED, GL_RED, GL_ONE};
        glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_RGBA, sw);
        clearSeg();
    }
    void clearSeg() {
        const uint8_t z = 0;
        glBindTexture(GL_TEXTURE_2D, m_seg);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, 1, 1, 0, GL_RED, GL_UNSIGNED_BYTE, &z);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        m_segW = m_segH = 1;
        m_frame.serial = 0;
    }

    GLuint m_pose = 0, m_seg = 0;
    int m_segW = 0, m_segH = 0;
    float m_cur[33][3] = {};
    float m_px[33 * 4] = {};
    VisionTracker::Frame m_frame;
    std::vector<uint8_t> m_flip;
};
