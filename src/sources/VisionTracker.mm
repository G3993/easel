#import "sources/VisionTracker.h"

#import <AVFoundation/AVFoundation.h>
#import <Vision/Vision.h>
#import <CoreVideo/CoreVideo.h>
#import <simd/simd.h>

#include <cmath>

// ---------------------------------------------------------------------
// Objective-C capture delegate. Owns the AVCaptureSession, runs the
// enabled Vision requests on each frame, normalizes the results, and
// hands them back to the C++ VisionTracker via publish().
// ---------------------------------------------------------------------
@interface EaselVisionDelegate : NSObject <AVCaptureVideoDataOutputSampleBufferDelegate>
@property (nonatomic, assign) VisionTracker* owner;
@property (nonatomic, strong) AVCaptureSession* session;
@property (nonatomic, strong) dispatch_queue_t queue;
@end

@implementation EaselVisionDelegate

- (void)captureOutput:(AVCaptureOutput*)output
didOutputSampleBuffer:(CMSampleBufferRef)sampleBuffer
       fromConnection:(AVCaptureConnection*)connection {
    if (!self.owner) return;
    CVPixelBufferRef pixelBuffer = CMSampleBufferGetImageBuffer(sampleBuffer);
    if (!pixelBuffer) return;

    const bool wantHand = self.owner->handEnabled();
    const bool wantFace = self.owner->faceEnabled();
    const bool wantPose = self.owner->poseEnabled();
    const bool wantSeg  = self.owner->segmentEnabled();
    const bool mirror   = self.owner->mirror();

    // the camera picture itself (same frame the tracking sees, so a shader
    // fed this camera lines up with the body signals and the silhouette)
    if (self.owner->cameraFramesWanted()) {
        CVPixelBufferLockBaseAddress(pixelBuffer, kCVPixelBufferLock_ReadOnly);
        const uint8_t* base = (const uint8_t*)CVPixelBufferGetBaseAddress(pixelBuffer);
        if (base) self.owner->publishCamera(base, (int)CVPixelBufferGetWidth(pixelBuffer), (int)CVPixelBufferGetHeight(pixelBuffer),
                                            CVPixelBufferGetBytesPerRow(pixelBuffer), mirror);
        CVPixelBufferUnlockBaseAddress(pixelBuffer, kCVPixelBufferLock_ReadOnly);
    }
    if (!wantHand && !wantFace && !wantPose && !wantSeg) return;

    NSMutableArray<VNRequest*>* requests = [NSMutableArray array];

    VNDetectHumanHandPoseRequest* handReq = nil;
    VNDetectHumanBodyPoseRequest* poseReq = nil;
    VNDetectFaceLandmarksRequest* faceReq = nil;

    if (wantHand) {
        handReq = [[VNDetectHumanHandPoseRequest alloc] init];
        handReq.maximumHandCount = 2;
        [requests addObject:handReq];
    }
    if (wantPose) {
        poseReq = [[VNDetectHumanBodyPoseRequest alloc] init];
        [requests addObject:poseReq];
    }
    if (wantFace) {
        faceReq = [[VNDetectFaceLandmarksRequest alloc] init];
        [requests addObject:faceReq];
    }
    VNGeneratePersonSegmentationRequest* segReq = nil;
    if (wantSeg) {
        if (@available(macOS 12.0, *)) {
            segReq = [[VNGeneratePersonSegmentationRequest alloc] init];
            segReq.qualityLevel = VNGeneratePersonSegmentationRequestQualityLevelBalanced;
            segReq.outputPixelFormat = kCVPixelFormatType_OneComponent8;
            [requests addObject:segReq];
        }
    }
    if (requests.count == 0) return;

    // The front camera is mirrored; Vision's coordinate origin is the
    // bottom-left. We flip Y on read so signals match shader-UV / SC3.
    VNImageRequestHandler* handler =
        [[VNImageRequestHandler alloc] initWithCVPixelBuffer:pixelBuffer
                                                 orientation:(mirror ? kCGImagePropertyOrientationUpMirrored : kCGImagePropertyOrientationUp)
                                                     options:@{}];
    NSError* err = nil;
    if (![handler performRequests:requests error:&err]) {
        return;  // transient frame failure — skip, next frame retries
    }

    VisionTracker::Signals sig;
    VisionTracker::Signals prev = self.owner->signals();

    // ── Silhouette ─────────────────────────────────────────────────
    if (segReq && segReq.results.count > 0) {
        CVPixelBufferRef mb = segReq.results.firstObject.pixelBuffer;
        if (mb) {
            CVPixelBufferLockBaseAddress(mb, kCVPixelBufferLock_ReadOnly);
            const uint8_t* mbase = (const uint8_t*)CVPixelBufferGetBaseAddress(mb);
            if (mbase) self.owner->publishMask(mbase, (int)CVPixelBufferGetWidth(mb), (int)CVPixelBufferGetHeight(mb),
                                               CVPixelBufferGetBytesPerRow(mb));
            CVPixelBufferUnlockBaseAddress(mb, kCVPixelBufferLock_ReadOnly);
        }
    }

    // ── Hands ──────────────────────────────────────────────────────
    if (handReq) {
        NSArray<VNHumanHandPoseObservation*>* obs = handReq.results;
        sig.handCount = (float)obs.count;
        // First two hands → left/right slots (Vision doesn't label
        // chirality reliably without a separate request, so we just take
        // observation order; good enough for "hand 1 / hand 2" controls).
        for (NSUInteger i = 0; i < obs.count && i < 2; i++) {
            VNHumanHandPoseObservation* h = obs[i];
            NSError* e2 = nil;
            VNRecognizedPoint* wrist =
                [h recognizedPointForJointName:VNHumanHandPoseObservationJointNameWrist error:&e2];
            VNRecognizedPoint* thumbTip =
                [h recognizedPointForJointName:VNHumanHandPoseObservationJointNameThumbTip error:&e2];
            VNRecognizedPoint* indexTip =
                [h recognizedPointForJointName:VNHumanHandPoseObservationJointNameIndexTip error:&e2];
            float hx = 0.5f, hy = 0.5f;
            if (wrist && wrist.confidence > 0.2f) {
                hx = (float)wrist.location.x;
                hy = 1.0f - (float)wrist.location.y;
            }
            if (i == 0) { sig.leftHandX = hx; sig.leftHandY = hy; }
            else        { sig.rightHandX = hx; sig.rightHandY = hy; }
            // Pinch from the first hand: thumb-tip ↔ index-tip distance,
            // mapped so touching ≈ 1, spread ≈ 0.
            if (i == 0 && thumbTip && indexTip &&
                thumbTip.confidence > 0.2f && indexTip.confidence > 0.2f) {
                float dx = (float)(thumbTip.location.x - indexTip.location.x);
                float dy = (float)(thumbTip.location.y - indexTip.location.y);
                float d = sqrtf(dx*dx + dy*dy);
                // ~0.30 normalized distance = fully open; 0.02 = touching.
                float pinch = 1.0f - (d - 0.02f) / (0.30f - 0.02f);
                sig.pinch = fmaxf(0.0f, fminf(1.0f, pinch));
            }
        }
    }

    // ── Pose ───────────────────────────────────────────────────────
    if (poseReq) {
        NSArray<VNHumanBodyPoseObservation*>* obs = poseReq.results;
        if (obs.count > 0) {
            VNHumanBodyPoseObservation* p = obs[0];
            NSError* e2 = nil;
            VNRecognizedPoint* nose =
                [p recognizedPointForJointName:VNHumanBodyPoseObservationJointNameNose error:&e2];
            if (nose && nose.confidence > 0.1f) {
                sig.headX = (float)nose.location.x;
                sig.headY = 1.0f - (float)nose.location.y;
                sig.poseConfidence = (float)nose.confidence;
            }
            // every joint, then the whole-body signals built from them
            static NSArray<VNHumanBodyPoseObservationJointName>* names = nil;
            static dispatch_once_t once;
            dispatch_once(&once, ^{
                // this file is MRC (no -fobjc-arc): retain, or the literal is
                // autoreleased after the first frame and the next one crashes
                names = [@[VNHumanBodyPoseObservationJointNameNose, VNHumanBodyPoseObservationJointNameLeftEye,
                          VNHumanBodyPoseObservationJointNameRightEye, VNHumanBodyPoseObservationJointNameLeftEar,
                          VNHumanBodyPoseObservationJointNameRightEar, VNHumanBodyPoseObservationJointNameNeck,
                          VNHumanBodyPoseObservationJointNameLeftShoulder, VNHumanBodyPoseObservationJointNameRightShoulder,
                          VNHumanBodyPoseObservationJointNameLeftElbow, VNHumanBodyPoseObservationJointNameRightElbow,
                          VNHumanBodyPoseObservationJointNameLeftWrist, VNHumanBodyPoseObservationJointNameRightWrist,
                          VNHumanBodyPoseObservationJointNameRoot, VNHumanBodyPoseObservationJointNameLeftHip,
                          VNHumanBodyPoseObservationJointNameRightHip, VNHumanBodyPoseObservationJointNameLeftKnee,
                          VNHumanBodyPoseObservationJointNameRightKnee, VNHumanBodyPoseObservationJointNameLeftAnkle,
                          VNHumanBodyPoseObservationJointNameRightAnkle] retain];
            });
            float minY = 1, maxY = 0, sx = 0, sy = 0, n = 0;
            for (int j = 0; j < VisionTracker::Signals::kJoints && j < (int)names.count; j++) {
                VNRecognizedPoint* rp = [p recognizedPointForJointName:names[j] error:&e2];
                if (!rp || rp.confidence < 0.15f) continue;
                float x = (float)rp.location.x, y = 1.0f - (float)rp.location.y;
                sig.joints[j][0] = x; sig.joints[j][1] = y; sig.joints[j][2] = (float)rp.confidence;
                minY = fminf(minY, y); maxY = fmaxf(maxY, y); sx += x; sy += y; n += 1;
            }
            auto J = [&](int j) { return sig.joints[j][2] > 0.0f; };
            if (n >= 3) {
                sig.presence = 1.0f;
                sig.bodyX = sx / n; sig.bodyY = sy / n;
                sig.bodySize = fminf(1.0f, (maxY - minY) * 1.1f);
                // keep "left / right" as the viewer sees them on the projection
                int L = 10, R = 11;
                if (J(L)) { sig.wristLX = sig.joints[L][0]; sig.wristLY = 1.0f - sig.joints[L][1]; }
                if (J(R)) { sig.wristRX = sig.joints[R][0]; sig.wristRY = 1.0f - sig.joints[R][1]; }
                float headY = J(0) ? sig.joints[0][1] : (J(5) ? sig.joints[5][1] - 0.08f : minY);
                float up = 0, cnt = 0;
                for (int w : {L, R}) if (J(w)) { up += fminf(1.0f, fmaxf(0.0f, (headY - sig.joints[w][1]) * 6.0f + 0.5f)); cnt += 1; }
                sig.handsUp = cnt > 0 ? up / cnt : 0.0f;
                float shoulderW = (J(6) && J(7)) ? fabsf(sig.joints[6][0] - sig.joints[7][0]) : 0.12f;
                if (J(L) && J(R)) sig.armSpread = fminf(1.0f, fmaxf(0.0f, (fabsf(sig.joints[L][0] - sig.joints[R][0]) / fmaxf(0.02f, shoulderW) - 1.0f) / 3.0f));
                // motion: mean joint travel since the last frame, eased
                float mv = 0, mc = 0;
                for (int j = 0; j < VisionTracker::Signals::kJoints; j++)
                    if (sig.joints[j][2] > 0 && prev.joints[j][2] > 0) {
                        float dx = sig.joints[j][0] - prev.joints[j][0], dy = sig.joints[j][1] - prev.joints[j][1];
                        mv += sqrtf(dx * dx + dy * dy); mc += 1;
                    }
                float inst = mc > 0 ? fminf(1.0f, (mv / mc) * 40.0f) : 0.0f;
                sig.motion = prev.motion + (inst - prev.motion) * (inst > prev.motion ? 0.5f : 0.12f);
            } else {
                sig.motion = prev.motion * 0.9f;
            }
        }
    }

    // ── Face ───────────────────────────────────────────────────────
    if (faceReq) {
        NSArray<VNFaceObservation*>* obs = faceReq.results;
        sig.faceDetected = obs.count > 0 ? 1.0f : 0.0f;
        if (obs.count > 0) {
            VNFaceObservation* f = obs[0];
            VNFaceLandmarks2D* lm = f.landmarks;
            // Crude smile proxy: outer-lip width ÷ height. A smile widens
            // and flattens the mouth, raising the ratio. Normalized into a
            // rough [0,1]; good enough to drive a reactive parameter.
            if (lm.outerLips && lm.outerLips.pointCount > 0) {
                const CGPoint* pts = lm.outerLips.normalizedPoints;
                NSUInteger n = lm.outerLips.pointCount;
                float minX = 1e9f, maxX = -1e9f, minY = 1e9f, maxY = -1e9f;
                for (NSUInteger i = 0; i < n; i++) {
                    minX = fminf(minX, (float)pts[i].x);
                    maxX = fmaxf(maxX, (float)pts[i].x);
                    minY = fminf(minY, (float)pts[i].y);
                    maxY = fmaxf(maxY, (float)pts[i].y);
                }
                float w = maxX - minX, h = maxY - minY;
                if (h > 1e-4f) {
                    float ratio = w / h;             // ~2 neutral, ~4+ smile
                    float smile = (ratio - 2.0f) / 2.5f;
                    sig.smile = fmaxf(0.0f, fminf(1.0f, smile));
                }
            }
        }
    }

    self.owner->publish(sig);
}

@end

// ---------------------------------------------------------------------
// C++ side
// ---------------------------------------------------------------------

VisionTracker::~VisionTracker() {
    stop();
}

bool VisionTracker::start() {
    if (m_running.load()) return true;

    AVAuthorizationStatus status =
        [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeVideo];
    if (status == AVAuthorizationStatusDenied ||
        status == AVAuthorizationStatusRestricted) {
        NSLog(@"[VisionTracker] camera permission denied/restricted");
        return false;
    }
    if (status == AVAuthorizationStatusNotDetermined) {
        // Fire the prompt; the user grants it asynchronously. We proceed
        // to build the session — frames simply won't flow until granted,
        // and the user can re-toggle once they allow.
        [AVCaptureDevice requestAccessForMediaType:AVMediaTypeVideo
                                 completionHandler:^(BOOL granted){
            (void)granted;
        }];
    }

    AVCaptureSession* session = [[AVCaptureSession alloc] init];
    session.sessionPreset = AVCaptureSessionPreset640x480;  // plenty for tracking

    AVCaptureDevice* device = nil;
    std::string want = deviceName();
    if (!want.empty()) {
        AVCaptureDeviceDiscoverySession* ds = [AVCaptureDeviceDiscoverySession
            discoverySessionWithDeviceTypes:@[AVCaptureDeviceTypeBuiltInWideAngleCamera, AVCaptureDeviceTypeExternalUnknown]
                                  mediaType:AVMediaTypeVideo position:AVCaptureDevicePositionUnspecified];
        NSString* w = [NSString stringWithUTF8String:want.c_str()];
        for (AVCaptureDevice* dv in ds.devices)
            if ([dv.localizedName isEqualToString:w] || [dv.localizedName containsString:w]) { device = dv; break; }
    }
    if (!device) device = [AVCaptureDevice defaultDeviceWithMediaType:AVMediaTypeVideo];
    if (device) NSLog(@"[VisionTracker] camera: %@", device.localizedName);
    if (!device) {
        NSLog(@"[VisionTracker] no video capture device");
        return false;
    }
    NSError* err = nil;
    AVCaptureDeviceInput* input =
        [AVCaptureDeviceInput deviceInputWithDevice:device error:&err];
    if (!input || err) {
        NSLog(@"[VisionTracker] device input failed: %@", err);
        return false;
    }
    if ([session canAddInput:input]) [session addInput:input];

    EaselVisionDelegate* delegate = [[EaselVisionDelegate alloc] init];
    delegate.owner = this;
    delegate.queue = dispatch_queue_create("com.easel.vision", DISPATCH_QUEUE_SERIAL);

    AVCaptureVideoDataOutput* output = [[AVCaptureVideoDataOutput alloc] init];
    output.videoSettings = @{
        (id)kCVPixelBufferPixelFormatTypeKey :
            @(kCVPixelFormatType_32BGRA)
    };
    // Drop late frames — tracking should run on the freshest frame, not
    // back up a queue.
    output.alwaysDiscardsLateVideoFrames = YES;
    [output setSampleBufferDelegate:delegate queue:delegate.queue];
    if ([session canAddOutput:output]) [session addOutput:output];

    delegate.session = session;
    [session startRunning];

    // Retain the delegate (which retains the session) past this scope.
    m_impl = (void*)CFBridgingRetain(delegate);
    m_running.store(true);
    NSLog(@"[VisionTracker] started");
    return true;
}

void VisionTracker::stop() {
    if (!m_running.load()) return;
    if (m_impl) {
        EaselVisionDelegate* delegate =
            (EaselVisionDelegate*)CFBridgingRelease(m_impl);
        m_impl = nullptr;
        [delegate.session stopRunning];
        delegate.owner = nullptr;
        delegate.session = nil;
    }
    m_running.store(false);
    NSLog(@"[VisionTracker] stopped");
}

void VisionTracker::publish(const Signals& s) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_signals = s;
}

VisionTracker::Signals VisionTracker::signals() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_signals;
}

void VisionTracker::publishCamera(const uint8_t* bgra, int w, int h, size_t rowBytes, bool mirrorX) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_cam.w = w; m_cam.h = h;
    m_cam.px.resize((size_t)w * h * 4);
    for (int y = 0; y < h; y++) {
        const uint8_t* src = bgra + (size_t)y * rowBytes;
        uint8_t* dst = m_cam.px.data() + (size_t)y * w * 4;
        if (!mirrorX) memcpy(dst, src, (size_t)w * 4);
        else for (int x = 0; x < w; x++) memcpy(dst + (size_t)x * 4, src + (size_t)(w - 1 - x) * 4, 4);
    }
    m_cam.serial++;
}

void VisionTracker::publishMask(const uint8_t* m, int w, int h, size_t rowBytes) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_mask.w = w; m_mask.h = h;
    m_mask.px.resize((size_t)w * h);
    for (int y = 0; y < h; y++) memcpy(m_mask.px.data() + (size_t)y * w, m + (size_t)y * rowBytes, (size_t)w);
    m_mask.serial++;
}

bool VisionTracker::copyCamera(Frame& out) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_cam.serial == out.serial || m_cam.w <= 0) return false;
    out = m_cam;
    return true;
}

bool VisionTracker::copyMask(Frame& out) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_mask.serial == out.serial || m_mask.w <= 0) return false;
    out = m_mask;
    return true;
}
