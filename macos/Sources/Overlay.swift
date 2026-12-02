import AppKit
import MetalKit
import QuartzCore

/// A borderless, click-through window covering one display, above everything (menu bar and Dock too).
final class OverlayWindow: NSWindow {
    init(screen: NSScreen) {
        super.init(contentRect: screen.frame, styleMask: .borderless, backing: .buffered, defer: false)
        setFrame(screen.frame, display: false)
        level = .screenSaver
        isOpaque = false
        backgroundColor = .clear
        hasShadow = false
        ignoresMouseEvents = true
        isReleasedWhenClosed = false
        animationBehavior = .none
        collectionBehavior = [.canJoinAllSpaces, .fullScreenAuxiliary, .stationary, .ignoresCycle]
    }
    override var canBecomeKey: Bool { false }
    override var canBecomeMain: Bool { false }
}

/// One display's overlay: window + Metal view + screen capture + rain renderer.
final class OverlayController: NSObject, MTKViewDelegate {
    let screen: NSScreen
    let displayID: CGDirectDisplayID
    private let core: RenderCore
    private let window: OverlayWindow
    private let view: MTKView
    private let renderer: RainRenderer
    private let capturer: ScreenCapturer

    private enum Phase { case hidden, starting, visible, hiding }
    private var phase: Phase = .hidden
    private var fade: Float = 0
    private var lastTime: CFTimeInterval = 0
    private var hideCompletion: (() -> Void)?
    var onFailure: ((Error) -> Void)?

    // Frame pacing: the rain animates at `animInterval`, but a new screen frame is drawn right away.
    private var link: CADisplayLink?
    private var lastDraw: CFTimeInterval = 0
    private var lastDrawnFrame: UInt64 = .max
    private var animInterval: CFTimeInterval = 1.0 / 30
    private var opaque = false

    init(screen: NSScreen, core: RenderCore) {
        self.screen = screen
        self.core = core
        displayID = (screen.deviceDescription[NSDeviceDescriptionKey("NSScreenNumber")] as? NSNumber)?.uint32Value ?? CGMainDisplayID()
        window = OverlayWindow(screen: screen)
        view = MTKView(frame: NSRect(origin: .zero, size: screen.frame.size), device: core.device)
        renderer = RainRenderer(core: core, pointSize: screen.frame.size, params: RainParams.preset(Settings.shared.intensity))
        capturer = ScreenCapturer(device: core.device)
        super.init()

        view.colorPixelFormat = .bgra8Unorm
        view.framebufferOnly = true
        view.clearColor = MTLClearColorMake(0, 0, 0, 0)
        view.isPaused = true                 // driven by our own display link (see tick)
        view.enableSetNeedsDisplay = false
        view.autoResizeDrawable = true
        view.wantsLayer = true
        view.layer?.isOpaque = false
        if let ml = view.layer as? CAMetalLayer {
            ml.isOpaque = false
            ml.colorspace = CGColorSpace(name: CGColorSpace.displayP3)
            ml.maximumDrawableCount = 2      // lower latency between capture and display
        }
        view.delegate = self
        window.contentView = view

        capturer.onStop = { [weak self] err in
            guard let self, self.phase == .starting || self.phase == .visible else { return }
            if let err { self.onFailure?(err) }
        }
        applySettings()
    }

    func applySettings() {
        let s = Settings.shared
        var params = RainParams.preset(s.intensity)
        var look = LookParams.forFog(s.fog)
        let t = Tuning.load()
        if !t.isEmpty { Tuning.apply(t, look: &look, params: &params); RGLog.write("tuning overrides: \(t)") }
        renderer.sim.params = params
        renderer.look = look
        let fps = t["fps"].map(Double.init) ?? (s.smooth ? 60 : 30)
        animInterval = 1.0 / min(max(fps, 15), 120)
    }

    var isActive: Bool { phase == .starting || phase == .visible }
    private(set) var hasFrames = false

    func show(keepVisible: [CGWindowID]) {
        guard phase == .hidden || phase == .hiding else { return }
        hideCompletion = nil
        let wasHiding = phase == .hiding
        phase = .starting
        if wasHiding { phase = .visible; return }   // capture is still running

        applySettings()
        renderer.resetWater(prewarm: true)
        fade = 0
        lastTime = CACurrentMediaTime()
        setOpaque(false)
        window.setFrame(screen.frame, display: false)
        window.orderFrontRegardless()
        lastDraw = 0
        lastDrawnFrame = .max
        let l = view.displayLink(target: self, selector: #selector(tick))
        l.add(to: .main, forMode: .common)
        link = l

        // captureScale < 1 captures fewer pixels (less window-server work, softer text in the streaks).
        let cs = CGFloat(min(max(Tuning.load()["captureScale"] ?? 1.0, 0.25), 1.0))
        let px = CGSize(width: (screen.frame.width * screen.backingScaleFactor * cs).rounded(),
                        height: (screen.frame.height * screen.backingScaleFactor * cs).rounded())
        let id = displayID
        let captureFPS = Int((1.0 / animInterval).rounded())
        Task { @MainActor in
            do {
                RGLog.write("capture start display=\(id) px=\(Int(px.width))x\(Int(px.height))")
                try await self.capturer.start(displayID: id, pixelSize: px, keepVisible: keepVisible, fps: captureFPS)
                RGLog.write("capture started display=\(id)")
            } catch {
                RGLog.write("capture start error display=\(id): \(error)")
                self.forceHide()
                self.onFailure?(error)
            }
        }
    }

    func hide(completion: (() -> Void)? = nil) {
        switch phase {
        case .hidden: completion?()
        case .starting:
            forceHide(); completion?()
        case .visible, .hiding:
            phase = .hiding
            hideCompletion = completion
            setOpaque(false)
        }
    }

    /// Once fully faded in, an opaque window lets the window server skip blending everything beneath it.
    private func setOpaque(_ on: Bool) {
        guard on != opaque else { return }
        opaque = on
        window.isOpaque = on
        view.layer?.isOpaque = on
    }

    @objc private func tick(_ l: CADisplayLink) {
        let now = CACurrentMediaTime()
        let frame = capturer.latestFrameID()
        let animating = phase == .hiding || fade < 1
        if animating || frame != lastDrawnFrame || now - lastDraw >= animInterval - 0.004 {
            lastDraw = now
            lastDrawnFrame = frame
            view.draw()
        }
    }

    private func forceHide() {
        phase = .hidden
        link?.invalidate()
        link = nil
        setOpaque(false)
        window.orderOut(nil)
        capturer.stop()
        fade = 0
        let c = hideCompletion
        hideCompletion = nil
        c?()
    }

    // MARK: MTKViewDelegate

    func mtkView(_ view: MTKView, drawableSizeWillChange size: CGSize) {}

    func draw(in view: MTKView) {
        let now = CACurrentMediaTime()
        let dt = Float(min(max(now - lastTime, 0), 0.05))
        lastTime = now

        guard let drawable = view.currentDrawable, let cmd = core.queue.makeCommandBuffer() else { return }

        guard let (screenTex, keepAlive, frameID) = capturer.latest() else {
            // Nothing captured yet: stay fully transparent.
            let rp = MTLRenderPassDescriptor()
            rp.colorAttachments[0].texture = drawable.texture
            rp.colorAttachments[0].loadAction = .clear
            rp.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0)
            rp.colorAttachments[0].storeAction = .store
            cmd.makeRenderCommandEncoder(descriptor: rp)?.endEncoding()
            cmd.present(drawable)
            cmd.commit()
            return
        }

        if !hasFrames {
            hasFrames = true
            RGLog.write("first frame display=\(displayID) \(screenTex.width)x\(screenTex.height) -> drawable \(drawable.texture.width)x\(drawable.texture.height)")
        }
        switch phase {
        case .starting:
            phase = .visible
        case .visible:
            fade = min(1, fade + dt / 0.9)
            if fade >= 1 { setOpaque(true) }
        case .hiding:
            fade = max(0, fade - dt / 0.45)
        case .hidden:
            break
        }

        renderer.render(cmd: cmd, target: drawable.texture, screen: screenTex, screenFrameID: frameID, dt: dt, fade: smooth(fade))
        cmd.addCompletedHandler { _ in _ = keepAlive }
        cmd.present(drawable)
        cmd.commit()

        if phase == .hiding && fade <= 0 {
            DispatchQueue.main.async { [weak self] in self?.forceHide() }
        }
    }

    private func smooth(_ x: Float) -> Float { x * x * (3 - 2 * x) }
}
