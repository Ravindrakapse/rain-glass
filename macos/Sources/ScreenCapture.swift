import Foundation
import ScreenCaptureKit
import CoreMedia
import CoreVideo
import Metal
import QuartzCore

enum CaptureError: LocalizedError {
    case displayNotFound
    var errorDescription: String? { "The display to cover was not found by ScreenCaptureKit." }
}

/// Streams one display (minus our own overlay windows) into Metal textures.
final class ScreenCapturer: NSObject, SCStreamOutput, SCStreamDelegate {
    private var stream: SCStream?
    private let queue = DispatchQueue(label: "rainglass.capture", qos: .userInteractive)
    private var cache: CVMetalTextureCache?
    private let lock = NSLock()
    private var latestTex: MTLTexture?
    private var latestCV: CVMetalTexture?
    private var frameCounter: UInt64 = 0
    var onStop: ((Error?) -> Void)?
    // capture latency stats (logged every 15 s)
    private var statN = 0, statSum = 0.0, statMax = 0.0, statSince = CACurrentMediaTime()

    init(device: MTLDevice) {
        super.init()
        CVMetalTextureCacheCreate(kCFAllocatorDefault, nil, device, nil, &cache)
    }

    /// - Parameter keepVisible: our own windows that should still be captured (the menu-bar icon).
    func start(displayID: CGDirectDisplayID, pixelSize: CGSize, keepVisible: [CGWindowID], fps: Int = 60) async throws {
        let content = try await SCShareableContent.excludingDesktopWindows(false, onScreenWindowsOnly: true)
        guard let display = content.displays.first(where: { $0.displayID == displayID }) else {
            throw CaptureError.displayNotFound
        }
        let pid = ProcessInfo.processInfo.processIdentifier
        RGLog.write("shareable content: displays=\(content.displays.map { $0.displayID }) apps(me)=\(content.applications.filter { $0.processID == pid }.count) windows=\(content.windows.count)")
        let me = content.applications.filter { $0.processID == pid }
        let filter: SCContentFilter
        if !me.isEmpty {
            let keep = content.windows.filter { keepVisible.contains($0.windowID) }
            filter = SCContentFilter(display: display, excludingApplications: me, exceptingWindows: keep)
        } else {
            let mine = content.windows.filter { $0.owningApplication?.processID == pid && !keepVisible.contains($0.windowID) }
            filter = SCContentFilter(display: display, excludingWindows: mine)
        }

        let cfg = SCStreamConfiguration()
        cfg.width = max(Int(pixelSize.width), 1)
        cfg.height = max(Int(pixelSize.height), 1)
        cfg.pixelFormat = kCVPixelFormatType_32BGRA
        cfg.minimumFrameInterval = CMTime(value: 1, timescale: CMTimeScale(max(fps, 15)))
        cfg.queueDepth = 6
        cfg.showsCursor = false            // the real cursor is drawn above us anyway
        cfg.scalesToFit = false
        cfg.colorSpaceName = CGColorSpace.displayP3
        cfg.capturesAudio = false

        let s = SCStream(filter: filter, configuration: cfg, delegate: self)
        try s.addStreamOutput(self, type: .screen, sampleHandlerQueue: queue)
        try await s.startCapture()
        stream = s
    }

    func stop() {
        guard let s = stream else { return }
        stream = nil
        Task { try? await s.stopCapture() }
        lock.lock()
        latestTex = nil
        latestCV = nil
        lock.unlock()
    }

    func latestFrameID() -> UInt64 {
        lock.lock(); defer { lock.unlock() }
        return frameCounter
    }

    /// Latest frame, the object to keep alive while the GPU reads it, and a counter that changes per new frame.
    func latest() -> (MTLTexture, AnyObject, UInt64)? {
        lock.lock(); defer { lock.unlock() }
        guard let t = latestTex, let cv = latestCV else { return nil }
        return (t, cv, frameCounter)
    }

    // MARK: SCStreamOutput

    func stream(_ stream: SCStream, didOutputSampleBuffer sb: CMSampleBuffer, of type: SCStreamOutputType) {
        guard type == .screen, sb.isValid,
              let atts = CMSampleBufferGetSampleAttachmentsArray(sb, createIfNecessary: false) as? [[SCStreamFrameInfo: Any]],
              let raw = atts.first?[.status] as? Int,
              let status = SCFrameStatus(rawValue: raw), status == .complete,
              let pb = CMSampleBufferGetImageBuffer(sb), let cache else { return }
        let w = CVPixelBufferGetWidth(pb), h = CVPixelBufferGetHeight(pb)
        var cvTex: CVMetalTexture?
        guard CVMetalTextureCacheCreateTextureFromImage(kCFAllocatorDefault, cache, pb, nil, .bgra8Unorm, w, h, 0, &cvTex) == kCVReturnSuccess,
              let cvTex, let tex = CVMetalTextureGetTexture(cvTex) else { return }
        lock.lock()
        latestTex = tex
        latestCV = cvTex
        frameCounter &+= 1
        lock.unlock()

        let pts = CMSampleBufferGetPresentationTimeStamp(sb)
        if pts.isValid {
            let lat = CMTimeGetSeconds(CMTimeSubtract(CMClockGetTime(CMClockGetHostTimeClock()), pts))
            if lat >= 0 && lat < 5 { statN += 1; statSum += lat; statMax = max(statMax, lat) }
        }
        let now = CACurrentMediaTime()
        if now - statSince > 15 {
            if statN > 0 {
                RGLog.write(String(format: "capture: %d frames in %.0fs (%.1f fps), latency avg %.1f ms, max %.1f ms",
                                   statN, now - statSince, Double(statN) / (now - statSince), statSum / Double(statN) * 1000, statMax * 1000))
            }
            statN = 0; statSum = 0; statMax = 0; statSince = now
        }
    }

    func stream(_ stream: SCStream, didStopWithError error: Error) {
        DispatchQueue.main.async { [weak self] in self?.onStop?(error) }
    }
}
