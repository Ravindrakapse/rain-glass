import Foundation
import Metal
import MetalPerformanceShaders
import simd

struct WaterUniforms {
    var size: SIMD2<Float>
    var fieldK: Float
    var pad: Float = 0
}

struct CompositeUniforms {
    var sizes: SIMD4<Float>
    var fog: SIMD4<Float>
    var drop: SIMD4<Float>
    var shade: SIMD4<Float>
    var trail: SIMD4<Float>
    var misc: SIMD4<Float>
    var extra: SIMD4<Float>
}

enum RenderError: Error { case noDevice, pipeline(String) }

/// Device-wide objects shared by every overlay.
final class RenderCore {
    let device: MTLDevice
    let queue: MTLCommandQueue
    static let waterFormat: MTLPixelFormat = .rg16Float

    let dropAdd: MTLRenderPipelineState
    let dropMax: MTLRenderPipelineState
    let segMax: MTLRenderPipelineState
    let segErase: MTLRenderPipelineState
    let decay: MTLRenderPipelineState
    let composite: MTLRenderPipelineState

    init(outputFormat: MTLPixelFormat = .bgra8Unorm) throws {
        guard let dev = MTLCreateSystemDefaultDevice(), let q = dev.makeCommandQueue() else { throw RenderError.noDevice }
        device = dev
        queue = q
        let lib = try dev.makeLibrary(source: rainShaderSource, options: nil)

        func make(_ v: String, _ f: String, _ fmt: MTLPixelFormat, _ blend: (MTLRenderPipelineColorAttachmentDescriptor) -> Void) throws -> MTLRenderPipelineState {
            let d = MTLRenderPipelineDescriptor()
            d.vertexFunction = lib.makeFunction(name: v)
            d.fragmentFunction = lib.makeFunction(name: f)
            d.colorAttachments[0].pixelFormat = fmt
            blend(d.colorAttachments[0])
            do { return try dev.makeRenderPipelineState(descriptor: d) }
            catch { throw RenderError.pipeline("\(v)/\(f): \(error)") }
        }
        let wf = RenderCore.waterFormat

        dropAdd = try make("dropVertex", "dropFragment", wf) { c in
            c.isBlendingEnabled = true
            c.rgbBlendOperation = .add; c.alphaBlendOperation = .add
            c.sourceRGBBlendFactor = .one; c.destinationRGBBlendFactor = .one
            c.sourceAlphaBlendFactor = .one; c.destinationAlphaBlendFactor = .one
        }
        dropMax = try make("dropVertex", "dropFragment", wf) { c in
            c.isBlendingEnabled = true
            c.rgbBlendOperation = .max; c.alphaBlendOperation = .max
            c.sourceRGBBlendFactor = .one; c.destinationRGBBlendFactor = .one
            c.sourceAlphaBlendFactor = .one; c.destinationAlphaBlendFactor = .one
        }
        segMax = try make("segVertex", "segFragment", wf) { c in
            c.isBlendingEnabled = true
            c.rgbBlendOperation = .max; c.alphaBlendOperation = .max
            c.sourceRGBBlendFactor = .one; c.destinationRGBBlendFactor = .one
            c.sourceAlphaBlendFactor = .one; c.destinationAlphaBlendFactor = .one
        }
        // dst = dst * (1 - src.a)
        segErase = try make("segVertex", "segFragment", wf) { c in
            c.isBlendingEnabled = true
            c.rgbBlendOperation = .add; c.alphaBlendOperation = .add
            c.sourceRGBBlendFactor = .zero; c.destinationRGBBlendFactor = .oneMinusSourceAlpha
            c.sourceAlphaBlendFactor = .zero; c.destinationAlphaBlendFactor = .oneMinusSourceAlpha
        }
        // dst = dst * blendColor
        decay = try make("fsVertex", "decayFragment", wf) { c in
            c.isBlendingEnabled = true
            c.rgbBlendOperation = .add; c.alphaBlendOperation = .add
            c.sourceRGBBlendFactor = .zero; c.destinationRGBBlendFactor = .blendColor
            c.sourceAlphaBlendFactor = .zero; c.destinationAlphaBlendFactor = .blendAlpha
        }
        composite = try make("fsVertex", "compositeFragment", outputFormat) { c in
            c.isBlendingEnabled = false
        }
    }
}

/// Per-display renderer: owns the water textures and the simulation.
final class RainRenderer {
    let core: RenderCore
    let sim: RainSimulation
    var look = LookParams()

    private var dropTex: MTLTexture?
    private var mistTex: MTLTexture?
    private var wetTex: MTLTexture?
    private var halfTex: MTLTexture?
    private var blurTex: MTLTexture?
    private var waterNeedsClear = true

    private var lastBlurFrame: UInt64 = .max
    private var lastBlurSigma: Float = -1
    private var gaussian: MPSImageGaussianBlur?
    private let scaler: MPSImageBilinearScale
    private var time: Float = 0

    init(core: RenderCore, pointSize: CGSize, params: RainParams) {
        self.core = core
        sim = RainSimulation(width: Float(pointSize.width), height: Float(pointSize.height), params: params)
        scaler = MPSImageBilinearScale(device: core.device)
    }

    func resetWater(prewarm: Bool) {
        waterNeedsClear = true
        lastBlurFrame = .max
        sim.reset(prewarm: prewarm)
    }

    private func makeTex(_ w: Int, _ h: Int, _ fmt: MTLPixelFormat, rt: Bool, write: Bool = false) -> MTLTexture? {
        let d = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: fmt, width: w, height: h, mipmapped: false)
        var usage: MTLTextureUsage = [.shaderRead]
        if rt { usage.insert(.renderTarget) }
        if write { usage.insert(.shaderWrite) }
        d.usage = usage
        d.storageMode = .private
        return core.device.makeTexture(descriptor: d)
    }

    private func ensureWater(_ w: Int, _ h: Int) {
        if let t = dropTex, t.width == w, t.height == h { return }
        dropTex = makeTex(w, h, RenderCore.waterFormat, rt: true)
        mistTex = makeTex(w, h, RenderCore.waterFormat, rt: true)
        wetTex = makeTex(w, h, RenderCore.waterFormat, rt: true)
        waterNeedsClear = true
    }

    private func ensureBlur(for screen: MTLTexture) {
        let w = max(screen.width / 2, 1), h = max(screen.height / 2, 1)
        if let t = halfTex, t.width == w, t.height == h, t.pixelFormat == screen.pixelFormat { return }
        halfTex = makeTex(w, h, screen.pixelFormat, rt: false, write: true)
        blurTex = makeTex(w, h, screen.pixelFormat, rt: false, write: true)
        lastBlurFrame = .max
    }

    private func buffer<T>(_ arr: [T]) -> MTLBuffer? {
        guard !arr.isEmpty else { return nil }
        return arr.withUnsafeBytes { core.device.makeBuffer(bytes: $0.baseAddress!, length: $0.count, options: .storageModeShared) }
    }

    /// Advances the simulation by `dt` seconds and renders one frame into `target`.
    func render(cmd: MTLCommandBuffer, target: MTLTexture, screen: MTLTexture, screenFrameID: UInt64,
                dt: Float, fade: Float) {
        let W = target.width, H = target.height
        ensureWater(W, H)
        guard let dropTex, let mistTex, let wetTex else { return }

        time += dt
        let scale = Float(W) / sim.width
        sim.step(dt: dt * 60, scale: scale)

        var wu = WaterUniforms(size: SIMD2(Float(W), Float(H)), fieldK: look.fieldK)
        let clearNow = waterNeedsClear
        waterNeedsClear = false

        // ---- condensation layer: dry a little, wipe where drops ran, add new specks
        do {
            let rp = MTLRenderPassDescriptor()
            rp.colorAttachments[0].texture = mistTex
            rp.colorAttachments[0].loadAction = clearNow ? .clear : .load
            rp.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0)
            rp.colorAttachments[0].storeAction = .store
            if let enc = cmd.makeRenderCommandEncoder(descriptor: rp) {
                let k = Double(expf(-dt / max(sim.params.mistLife, 1)))
                enc.setRenderPipelineState(core.decay)
                enc.setBlendColor(red: Float(k), green: Float(k), blue: Float(k), alpha: Float(k))
                enc.drawPrimitives(type: .triangle, vertexStart: 0, vertexCount: 3)
                if let b = buffer(sim.eraseSegs) {
                    enc.setRenderPipelineState(core.segErase)
                    enc.setVertexBuffer(b, offset: 0, index: 0)
                    enc.setVertexBytes(&wu, length: MemoryLayout<WaterUniforms>.stride, index: 1)
                    enc.drawPrimitives(type: .triangleStrip, vertexStart: 0, vertexCount: 4, instanceCount: sim.eraseSegs.count)
                }
                if let b = buffer(sim.mistInst) {
                    enc.setRenderPipelineState(core.dropMax)
                    enc.setVertexBuffer(b, offset: 0, index: 0)
                    enc.setVertexBytes(&wu, length: MemoryLayout<WaterUniforms>.stride, index: 1)
                    enc.drawPrimitives(type: .triangleStrip, vertexStart: 0, vertexCount: 4, instanceCount: sim.mistInst.count)
                }
                enc.endEncoding()
            }
        }

        // ---- wet streaks: dry, then add this frame's paths
        do {
            let rp = MTLRenderPassDescriptor()
            rp.colorAttachments[0].texture = wetTex
            rp.colorAttachments[0].loadAction = clearNow ? .clear : .load
            rp.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0)
            rp.colorAttachments[0].storeAction = .store
            if let enc = cmd.makeRenderCommandEncoder(descriptor: rp) {
                let k = expf(-dt / max(look.wetLife, 0.5))
                enc.setRenderPipelineState(core.decay)
                enc.setBlendColor(red: k, green: k, blue: k, alpha: k)
                enc.drawPrimitives(type: .triangle, vertexStart: 0, vertexCount: 3)
                if let b = buffer(sim.wetSegs) {
                    enc.setRenderPipelineState(core.segMax)
                    enc.setVertexBuffer(b, offset: 0, index: 0)
                    enc.setVertexBytes(&wu, length: MemoryLayout<WaterUniforms>.stride, index: 1)
                    enc.drawPrimitives(type: .triangleStrip, vertexStart: 0, vertexCount: 4, instanceCount: sim.wetSegs.count)
                }
                enc.endEncoding()
            }
        }

        // ---- drops (metaballs), rebuilt every frame
        do {
            let rp = MTLRenderPassDescriptor()
            rp.colorAttachments[0].texture = dropTex
            rp.colorAttachments[0].loadAction = .clear
            rp.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0)
            rp.colorAttachments[0].storeAction = .store
            if let enc = cmd.makeRenderCommandEncoder(descriptor: rp) {
                if let b = buffer(sim.dropInst) {
                    enc.setRenderPipelineState(core.dropAdd)
                    enc.setVertexBuffer(b, offset: 0, index: 0)
                    enc.setVertexBytes(&wu, length: MemoryLayout<WaterUniforms>.stride, index: 1)
                    enc.drawPrimitives(type: .triangleStrip, vertexStart: 0, vertexCount: 4, instanceCount: sim.dropInst.count)
                }
                enc.endEncoding()
            }
        }

        // ---- out-of-focus copy of the screen (only when the screen changed)
        var soft: MTLTexture = screen
        if look.blurPx > 0.5 {
            ensureBlur(for: screen)
            let sigma = look.blurPx / 2
            if gaussian == nil || sigma != lastBlurSigma {
                let g = MPSImageGaussianBlur(device: core.device, sigma: sigma)
                g.edgeMode = .clamp
                gaussian = g
                lastBlurSigma = sigma
                lastBlurFrame = .max
            }
            if let halfTex, let blurTex, let gaussian {
                if screenFrameID != lastBlurFrame {
                    scaler.encode(commandBuffer: cmd, sourceTexture: screen, destinationTexture: halfTex)
                    gaussian.encode(commandBuffer: cmd, sourceTexture: halfTex, destinationTexture: blurTex)
                    lastBlurFrame = screenFrameID
                }
                soft = blurTex
            }
        }

        // ---- composite
        let rp = MTLRenderPassDescriptor()
        rp.colorAttachments[0].texture = target
        rp.colorAttachments[0].loadAction = .dontCare
        rp.colorAttachments[0].storeAction = .store
        guard let enc = cmd.makeRenderCommandEncoder(descriptor: rp) else { return }
        let l = look
        var u = CompositeUniforms(
            sizes: SIMD4(1 / Float(W), 1 / Float(H), Float(W), Float(H)),
            fog: SIMD4(l.fogColor.x, l.fogColor.y, l.fogColor.z, l.fog),
            drop: SIMD4(l.threshold, l.slope, l.refrBase * scale, l.refrK),
            shade: SIMD4(l.bodyGain, l.rimWidth, l.spec, l.specPow),
            trail: SIMD4(l.trailLo, l.trailHi, l.trailDark, l.trailEdge),
            misc: SIMD4(fade, time, soft === screen ? 0 : l.blurMix, l.glow),
            extra: SIMD4(l.glowWhite, l.contactDark, 0, 0))
        enc.setRenderPipelineState(core.composite)
        enc.setFragmentTexture(screen, index: 0)
        enc.setFragmentTexture(soft, index: 1)
        enc.setFragmentTexture(dropTex, index: 2)
        enc.setFragmentTexture(mistTex, index: 3)
        enc.setFragmentTexture(wetTex, index: 4)
        enc.setFragmentBytes(&u, length: MemoryLayout<CompositeUniforms>.stride, index: 0)
        enc.drawPrimitives(type: .triangle, vertexStart: 0, vertexCount: 3)
        enc.endEncoding()
    }
}
