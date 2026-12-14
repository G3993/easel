#pragma once
#include <atomic>
#include <mutex>
#include <string>
#include <vector>
#include <cstdint>

// Apple Vision-based body / hand / face tracking. Owns its own
// AVCaptureSession (independent of the OpenCV webcam + scene scanner) so
// it can run alongside whatever else has a camera open. Pushes normalized
// [0,1] signals that map 1:1 onto the DataBus `vision.*` keys, so shaders
// bound to "Pinch", "Head X", etc. react to the live camera.
//
// Modeled on ShaderClaw3's MediaPipe "Body Tracking" toggle: a master
// on/off plus per-mode toggles (Hand / Face / Pose). macOS-native via the
// Vision framework — no MediaPipe/Bazel dependency. The header is pure
// C++ so Application.cpp (compiled as C++) can include it; the impl lives
// in VisionTracker.mm (Objective-C++).
class VisionTracker {
public:
    // Normalized signal snapshot. All positions are [0,1] with origin at
    // the TOP-LEFT (Y flipped from Vision's bottom-left convention to
    // match shader UV expectations / ShaderClaw3 parity).
    struct Signals {
        // Hands
        float handCount  = 0.0f;
        float leftHandX  = 0.5f, leftHandY  = 0.5f;
        float rightHandX = 0.5f, rightHandY = 0.5f;
        float pinch      = 0.0f;  // 1 = thumb+index touching, 0 = far apart
        // Pose
        float poseConfidence = 0.0f;
        float headX = 0.5f, headY = 0.5f;
        // Face
        float faceDetected = 0.0f;
        float smile        = 0.0f;
        // Whole body (pose): see BodySig in AudioBinding.h
        float presence = 0.0f;              // a body is in frame
        float bodyX = 0.5f, bodyY = 0.5f;   // body centre
        float bodySize = 0.0f;              // body height / frame height
        float wristLX = 0.5f, wristLY = 0.5f, wristRX = 0.5f, wristRY = 0.5f;
        float handsUp = 0.0f, armSpread = 0.0f, motion = 0.0f;
        // 19 Vision body joints (x, y top-left origin, confidence)
        static constexpr int kJoints = 19;
        float joints[kJoints][3] = {};
    };

    // A camera picture / silhouette for the GPU side (copied off the
    // capture thread). bgra: 4 bytes/px, mask: 1 byte/px. Rows top-down.
    struct Frame { int w = 0, h = 0; uint64_t serial = 0; std::vector<uint8_t> px; };
    bool copyCamera(Frame& out) const;   // false = nothing newer than out.serial
    bool copyMask(Frame& out) const;

    // Which camera (localized name substring; empty = system default).
    // Takes effect on the next start().
    void setDeviceName(const std::string& n) { std::lock_guard<std::mutex> l(m_mutex); m_deviceName = n; }
    std::string deviceName() const { std::lock_guard<std::mutex> l(m_mutex); return m_deviceName; }
    // Mirror like a selfie (people see themselves the right way round).
    void setMirror(bool m) { m_mirror.store(m); }
    bool mirror() const { return m_mirror.load(); }
    void setSegmentEnabled(bool e) { m_segEnabled.store(e); }
    bool segmentEnabled() const { return m_segEnabled.load(); }
    void setCameraFrames(bool e) { m_wantCamera.store(e); }
    bool cameraFramesWanted() const { return m_wantCamera.load(); }
    // impl side
    void publishCamera(const uint8_t* bgra, int w, int h, size_t rowBytes, bool mirrorX);
    void publishMask(const uint8_t* m, int w, int h, size_t rowBytes);

    VisionTracker() = default;
    ~VisionTracker();

    // Start/stop the capture session. start() requests camera access if
    // not yet granted; returns false if the device/permission is missing.
    bool start();
    void stop();
    bool isRunning() const { return m_running.load(); }

    // Per-mode toggles — mirror ShaderClaw3's Hand / Face / Pose buttons.
    void setHandEnabled(bool e) { m_handEnabled.store(e); }
    void setFaceEnabled(bool e) { m_faceEnabled.store(e); }
    void setPoseEnabled(bool e) { m_poseEnabled.store(e); }
    bool handEnabled() const { return m_handEnabled.load(); }
    bool faceEnabled() const { return m_faceEnabled.load(); }
    bool poseEnabled() const { return m_poseEnabled.load(); }

    // Thread-safe snapshot of the latest analyzed frame's signals.
    Signals signals() const;

    // Called by the capture delegate (impl side) to publish results.
    void publish(const Signals& s);

private:
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_handEnabled{true};
    std::atomic<bool> m_faceEnabled{false};
    std::atomic<bool> m_poseEnabled{false};

    std::atomic<bool> m_mirror{true};
    std::atomic<bool> m_segEnabled{false};
    std::atomic<bool> m_wantCamera{false};
    mutable std::mutex m_mutex;
    Signals m_signals;
    std::string m_deviceName;
    Frame m_cam, m_mask;

    // Opaque pointer to the Objective-C capture session holder. Defined
    // in VisionTracker.mm; nullptr when stopped.
    void* m_impl = nullptr;
};
