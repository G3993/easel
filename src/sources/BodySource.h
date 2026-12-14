#pragma once
#include "sources/ContentSource.h"
#include "sources/VisionTracker.h"

// The body-tracking camera as a picture source: either the camera frame the
// tracker sees (Kind::Camera) or the person silhouette it cuts out
// (Kind::Mask: white body on black). Same frames as the body signals, so a
// shader fed either one lines up with what BODY bindings react to. Top-down
// rows, hence isFlippedV.
class BodySource : public ContentSource {
public:
    enum class Kind { Camera, Mask };
    BodySource(VisionTracker* t, Kind k) : m_tracker(t), m_kind(k) {}
    ~BodySource() override { if (m_tex) glDeleteTextures(1, &m_tex); }

    void update() override {
        if (!m_tracker) return;
        bool fresh = (m_kind == Kind::Camera) ? m_tracker->copyCamera(m_frame) : m_tracker->copyMask(m_frame);
        if (!m_tex) {
            // a 2x2 black placeholder until the first frame
            glGenTextures(1, &m_tex);
            glBindTexture(GL_TEXTURE_2D, m_tex);
            const uint8_t blk[16] = {0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255};
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, blk);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            m_w = m_h = 2;
        }
        if (!fresh || m_frame.w <= 0) return;
        glBindTexture(GL_TEXTURE_2D, m_tex);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        if (m_kind == Kind::Camera) {
            if (m_frame.w != m_w || m_frame.h != m_h || m_fmtMask)
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, m_frame.w, m_frame.h, 0, GL_BGRA, GL_UNSIGNED_BYTE, m_frame.px.data());
            else
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, m_frame.w, m_frame.h, GL_BGRA, GL_UNSIGNED_BYTE, m_frame.px.data());
            m_fmtMask = false;
        } else {
            if (m_frame.w != m_w || m_frame.h != m_h || !m_fmtMask) {
                glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, m_frame.w, m_frame.h, 0, GL_RED, GL_UNSIGNED_BYTE, m_frame.px.data());
                GLint sw[4] = {GL_RED, GL_RED, GL_RED, GL_ONE};
                glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_RGBA, sw);
            } else {
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, m_frame.w, m_frame.h, GL_RED, GL_UNSIGNED_BYTE, m_frame.px.data());
            }
            m_fmtMask = true;
        }
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        m_w = m_frame.w; m_h = m_frame.h;
    }

    GLuint textureId() const override { return m_tex; }
    int width() const override { return m_w; }
    int height() const override { return m_h; }
    std::string typeName() const override { return m_kind == Kind::Camera ? "Body Camera" : "Body Silhouette"; }
    std::string sourcePath() const override { return m_kind == Kind::Camera ? "body:camera" : "body:mask"; }
    std::string statusText() const override {
        if (!m_tracker || !m_tracker->isRunning()) return "tracker off";
        return m_w > 2 ? "live " + std::to_string(m_w) + "x" + std::to_string(m_h) : "waiting for camera";
    }
    bool isFlippedV() const override { return true; }
    Kind kind() const { return m_kind; }

private:
    VisionTracker* m_tracker = nullptr;
    Kind m_kind;
    GLuint m_tex = 0;
    int m_w = 0, m_h = 0;
    bool m_fmtMask = false;
    VisionTracker::Frame m_frame;
};
