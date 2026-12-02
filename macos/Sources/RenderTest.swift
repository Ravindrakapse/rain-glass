import Foundation
import Metal
import MetalKit
import ImageIO
import UniformTypeIdentifiers

/// Offline renderer used to tune the look without Screen Recording permission:
///   RainGlass --render-test in.png out.png [--seconds 12] [--intensity 1] [--fog 2] [--scale 2]
///             [--frames DIR --frames-from 8 --fps 30] [--set slope=2.4,rimDark=0.8]
enum RenderTest {
    static func run(_ args: [String]) -> Int32 {
        guard args.count >= 2 else {
            print("usage: --render-test in.png out.png [--seconds N] [--intensity 0-2] [--fog 0-3] [--frames DIR]")
            return 2
        }
        let input = URL(fileURLWithPath: args[0]), output = URL(fileURLWithPath: args[1])
        var opts: [String: String] = [:]
        var i = 2
        while i < args.count {
            if args[i].hasPrefix("--"), i + 1 < args.count { opts[String(args[i].dropFirst(2))] = args[i + 1]; i += 2 } else { i += 1 }
        }
        let seconds = Float(opts["seconds"] ?? "12") ?? 12
        let intensity = Int(opts["intensity"] ?? "1") ?? 1
        let fog = Int(opts["fog"] ?? "2") ?? 2
        let pxPerPt = Float(opts["scale"] ?? "2") ?? 2
        let framesDir = opts["frames"].map { URL(fileURLWithPath: $0) }
        let framesFrom = Float(opts["frames-from"] ?? "0") ?? 0
        let fps = Float(opts["fps"] ?? "30") ?? 30

        do {
            let core = try RenderCore()
            let loader = MTKTextureLoader(device: core.device)
            let screen = try loader.newTexture(URL: input, options: [
                .SRGB: false, .textureUsage: MTLTextureUsage.shaderRead.rawValue,
                .textureStorageMode: MTLStorageMode.private.rawValue])
            let W = screen.width, H = screen.height
            var params = RainParams.preset(intensity)
            var look = LookParams.forFog(fog)
            if let set = opts["set"] { Tuning.apply(Tuning.parse(set), look: &look, params: &params) }
            let renderer = RainRenderer(core: core, pointSize: CGSize(width: CGFloat(Float(W) / pxPerPt), height: CGFloat(Float(H) / pxPerPt)),
                                        params: params)
            renderer.look = look
            renderer.resetWater(prewarm: true)

            let td = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: .bgra8Unorm, width: W, height: H, mipmapped: false)
            td.usage = [.renderTarget, .shaderRead]
            td.storageMode = .shared
            guard let target = core.device.makeTexture(descriptor: td) else { return 1 }

            if let framesDir { try? FileManager.default.createDirectory(at: framesDir, withIntermediateDirectories: true) }
            let dt: Float = 1 / 60
            let total = Int(seconds * 60)
            let every = max(Int((60 / fps).rounded()), 1)
            var saved = 0
            let t0 = Date()
            for f in 0..<total {
                guard let cmd = core.queue.makeCommandBuffer() else { return 1 }
                renderer.render(cmd: cmd, target: target, screen: screen, screenFrameID: 1, dt: dt, fade: 1)
                cmd.commit()
                let t = Float(f) * dt
                if let framesDir, t >= framesFrom, f % every == 0 {
                    cmd.waitUntilCompleted()
                    try writePNG(target, framesDir.appendingPathComponent(String(format: "frame_%04d.png", saved)))
                    saved += 1
                }
                if f == total - 1 { cmd.waitUntilCompleted() }
            }
            try writePNG(target, output)
            print(String(format: "rendered %d frames (%dx%d) in %.2fs, drops=%d, saved frames=%d",
                         total, W, H, Date().timeIntervalSince(t0), renderer.sim.drops.count, saved))
            return 0
        } catch {
            print("render-test failed: \(error)")
            return 1
        }
    }

    static func writePNG(_ tex: MTLTexture, _ url: URL) throws {
        let w = tex.width, h = tex.height
        var bytes = [UInt8](repeating: 0, count: w * h * 4)
        tex.getBytes(&bytes, bytesPerRow: w * 4, from: MTLRegionMake2D(0, 0, w, h), mipmapLevel: 0)
        let cs = CGColorSpace(name: CGColorSpace.sRGB)!
        let info = CGBitmapInfo(rawValue: CGImageAlphaInfo.premultipliedFirst.rawValue | CGBitmapInfo.byteOrder32Little.rawValue)
        let image: CGImage? = bytes.withUnsafeMutableBytes { raw in
            CGContext(data: raw.baseAddress, width: w, height: h, bitsPerComponent: 8, bytesPerRow: w * 4,
                      space: cs, bitmapInfo: info.rawValue)?.makeImage()
        }
        guard let img = image,
              let dest = CGImageDestinationCreateWithURL(url as CFURL, UTType.png.identifier as CFString, 1, nil) else {
            throw NSError(domain: "RainGlass", code: 1, userInfo: [NSLocalizedDescriptionKey: "PNG write failed"])
        }
        CGImageDestinationAddImage(dest, img, nil)
        CGImageDestinationFinalize(dest)
    }
}
