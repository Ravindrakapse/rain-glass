import Foundation
import AVFoundation

/// Procedural rain-on-glass ambience with occasional distant thunder.
/// If ~/Library/Application Support/RainGlass/rain.(m4a|mp3|wav|aiff|caf) exists it is looped
/// instead of the synthesized rain (thunder stays synthesized).
final class RainAudio {
    private var engine: AVAudioEngine?
    private var synth: RainSynth?
    private var player: AVAudioPlayerNode?
    private var stopWork: DispatchWorkItem?

    static var customRainFile: URL? {
        let dir = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask).first!
            .appendingPathComponent("RainGlass", isDirectory: true)
        for ext in ["m4a", "mp3", "wav", "aiff", "aif", "caf"] {
            let u = dir.appendingPathComponent("rain.\(ext)")
            if FileManager.default.fileExists(atPath: u.path) { return u }
        }
        return nil
    }

    func start(intensity: Int, thunder: Bool, volume: Float) {
        stopWork?.cancel()
        stopWork = nil
        if engine == nil { build() }
        guard let engine, let synth else { return }
        configure(intensity: intensity, thunder: thunder, volume: volume)
        if !engine.isRunning {
            do { try engine.start() } catch { NSLog("RainGlass audio failed to start: \(error)"); return }
            player?.play()
        }
        synth.targetGain = volume
    }

    func configure(intensity: Int, thunder: Bool, volume: Float) {
        guard let synth else { return }
        synth.intensity = intensity
        synth.thunderOn = thunder
        if engine?.isRunning == true { synth.targetGain = volume }
        player?.volume = volume
    }

    func stop() {
        guard let engine, engine.isRunning, let synth else { return }
        synth.targetGain = 0
        player?.volume = 0
        let work = DispatchWorkItem { [weak self] in
            self?.player?.stop()
            self?.engine?.stop()
            self?.engine = nil
            self?.synth = nil
            self?.player = nil
        }
        stopWork = work
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.8, execute: work)
    }

    private func build() {
        let e = AVAudioEngine()
        let outFmt = e.outputNode.outputFormat(forBus: 0)
        let sr = outFmt.sampleRate > 0 ? outFmt.sampleRate : 48_000
        guard let fmt = AVAudioFormat(standardFormatWithSampleRate: sr, channels: 2) else { return }

        var file: AVAudioFile?
        if let url = RainAudio.customRainFile { file = try? AVAudioFile(forReading: url) }
        let s = RainSynth(sampleRate: Float(sr), synthesizeRain: file == nil)

        let src = AVAudioSourceNode(format: fmt) { _, _, frameCount, abl -> OSStatus in
            let bufs = UnsafeMutableAudioBufferListPointer(abl)
            guard bufs.count >= 2, let l = bufs[0].mData?.assumingMemoryBound(to: Float.self),
                  let r = bufs[1].mData?.assumingMemoryBound(to: Float.self) else { return noErr }
            s.render(l, r, Int(frameCount))
            return noErr
        }
        e.attach(src)
        e.connect(src, to: e.mainMixerNode, format: fmt)

        if let file, let buf = AVAudioPCMBuffer(pcmFormat: file.processingFormat, frameCapacity: AVAudioFrameCount(file.length)) {
            do {
                try file.read(into: buf)
                let p = AVAudioPlayerNode()
                e.attach(p)
                e.connect(p, to: e.mainMixerNode, format: file.processingFormat)
                p.scheduleBuffer(buf, at: nil, options: .loops)
                player = p
            } catch { NSLog("RainGlass: could not read \(file.url.lastPathComponent): \(error)") }
        }
        e.prepare()
        engine = e
        synth = s
    }
}

// MARK: - Synthesis

private struct Voice {
    var env: Float = 0, decay: Float = 0
    var gl: Float = 0, gr: Float = 0
    var b0: Float = 0, a1: Float = 0, a2: Float = 0
    var x1: Float = 0, x2: Float = 0, y1: Float = 0, y2: Float = 0
}

private struct Roll { var t0: Float; var amp: Float; var tau: Float }

final class RainSynth {
    let sr: Float
    let synthesizeRain: Bool
    var intensity = 1
    var thunderOn = true
    var targetGain: Float = 0
    private var gain: Float = 0

    private var rng = XorShift(seed: 0xC0FFEE1234)
    // pink noise (Paul Kellet, economy) per channel
    private var pl = SIMD3<Float>(repeating: 0), pr = SIMD3<Float>(repeating: 0)
    private var hpXl: Float = 0, hpYl: Float = 0, hpXr: Float = 0, hpYr: Float = 0
    private var lpl: Float = 0, lpr: Float = 0
    private var brown: Float = 0, roarL: Float = 0, roarR: Float = 0
    // gusts
    private var gust: Float = 1, gustTarget: Float = 1, gustTimer: Float = 0

    private var voices = [Voice](repeating: Voice(), count: 64)
    private var nextVoice = 0

    // thunder
    private var thunderClock: Float
    private var thunderT: Float = -1
    private var thunderDur: Float = 0
    private var thunderGain: Float = 0
    private var rolls: [Roll] = []
    private var tb: Float = 0, tl1: Float = 0, tl2: Float = 0, tm1: Float = 0, tm2: Float = 0
    private var thunderCut: Float = 0.012

    init(sampleRate: Float, synthesizeRain: Bool) {
        sr = sampleRate
        self.synthesizeRain = synthesizeRain
        thunderClock = 12 + Float.random(in: 0...20)
        rolls.reserveCapacity(8)
    }

    /// Test hook: next thunder in ~3 s.
    func forceThunderSoon() { thunderClock = 3 }

    @inline(__always) private func white() -> Float { rng.f() * 2 - 1 }

    private func trigger(freq: Float, q: Float, decayMs: Float, amp: Float) {
        var v = Voice()
        let w0 = 2 * Float.pi * min(freq, sr * 0.45) / sr
        let alpha = sinf(w0) / (2 * q)
        let a0 = 1 + alpha
        v.b0 = alpha / a0
        v.a1 = -2 * cosf(w0) / a0
        v.a2 = (1 - alpha) / a0
        v.env = 1
        v.decay = expf(-1 / (decayMs * 0.001 * sr))
        let pan = rng.f()
        v.gl = amp * sqrtf(1 - pan)
        v.gr = amp * sqrtf(pan)
        voices[nextVoice] = v
        nextVoice = (nextVoice + 1) % voices.count
    }

    private func startThunder() {
        thunderT = 0
        rolls.removeAll(keepingCapacity: true)
        var t: Float = 0
        let n = Int.random(in: 2...5)
        for k in 0..<n {
            rolls.append(Roll(t0: t, amp: k == 0 ? Float.random(in: 0.6...1.0) : Float.random(in: 0.35...0.9),
                              tau: Float.random(in: 0.8...2.4)))
            t += Float.random(in: 0.25...1.6)
        }
        thunderDur = t + 9
        thunderGain = Float.random(in: 0.45...1.0)
        thunderCut = 2 * Float.pi * Float.random(in: 70...140) / sr
    }

    func render(_ L: UnsafeMutablePointer<Float>, _ R: UnsafeMutablePointer<Float>, _ n: Int) {
        let lvl = Float(intensity)
        let patterRate: Float = [260, 650, 1500][min(max(intensity, 0), 2)]
        let dropRate: Float = [2.5, 5, 9][min(max(intensity, 0), 2)]
        let bedAmp: Float = 0.045 + 0.03 * lvl
        let dt = 1 / sr
        let hpA = 1 / (1 + 2 * Float.pi * 300 / sr)
        let lpK = 1 - expf(-2 * Float.pi * 5200 / sr)
        let roarK = 1 - expf(-2 * Float.pi * 350 / sr)

        // block-rate updates
        gustTimer -= Float(n) * dt
        if gustTimer <= 0 { gustTarget = Float.random(in: 0.7...1.15); gustTimer = Float.random(in: 2...6) }
        if thunderT < 0 && thunderOn {
            thunderClock -= Float(n) * dt
            if thunderClock <= 0 { startThunder(); thunderClock = Float.random(in: 30...90) }
        }

        for i in 0..<n {
            gain += (targetGain - gain) * 0.00006
            gust += (gustTarget - gust) * 0.00002
            var l: Float = 0, r: Float = 0

            if synthesizeRain {
                // Steady wash: pink noise band-limited 300 Hz – 5 kHz.
                let wl = white(), wr = white()
                pl.x = 0.99765 * pl.x + wl * 0.0990460; pl.y = 0.96300 * pl.y + wl * 0.2965164; pl.z = 0.57000 * pl.z + wl * 1.0526913
                pr.x = 0.99765 * pr.x + wr * 0.0990460; pr.y = 0.96300 * pr.y + wr * 0.2965164; pr.z = 0.57000 * pr.z + wr * 1.0526913
                let pinkL = (pl.x + pl.y + pl.z + wl * 0.1848) * 0.2
                let pinkR = (pr.x + pr.y + pr.z + wr * 0.1848) * 0.2
                let hl = hpA * (hpYl + pinkL - hpXl); hpXl = pinkL; hpYl = hl
                let hr = hpA * (hpYr + pinkR - hpXr); hpXr = pinkR; hpYr = hr
                lpl += (hl - lpl) * lpK
                lpr += (hr - lpr) * lpK
                l += lpl * bedAmp * gust
                r += lpr * bedAmp * gust
                // Distant roar.
                brown = (brown + 0.02 * white()) / 1.02
                roarL += (brown * 3 - roarL) * roarK
                roarR += (brown * 3 - roarR) * roarK * 0.97
                l += roarL * 0.05 * gust
                r += roarR * 0.05 * gust

                // Patter of tiny impacts, and the occasional fat drop hitting the glass.
                if rng.f() < patterRate * gust * dt {
                    trigger(freq: rng.f(1800, 9000), q: rng.f(1.2, 3.5), decayMs: rng.f(0.4, 2.2), amp: 0.5 * powf(rng.f(), 2.5) + 0.02)
                }
                if rng.f() < dropRate * dt {
                    trigger(freq: rng.f(700, 2600), q: rng.f(3, 7), decayMs: rng.f(5, 22), amp: rng.f(0.15, 0.55))
                }
                for k in 0..<voices.count where voices[k].env > 0.0002 {
                    var v = voices[k]
                    let x = white() * v.env
                    let y = v.b0 * x - v.b0 * v.x2 - v.a1 * v.y1 - v.a2 * v.y2
                    v.x2 = v.x1; v.x1 = x; v.y2 = v.y1; v.y1 = y
                    v.env *= v.decay
                    l += y * v.gl
                    r += y * v.gr
                    voices[k] = v
                }
            }

            // Thunder: low rumbling noise with a few rolls.
            if thunderT >= 0 {
                tb = (tb + 0.02 * white()) / 1.02
                tl1 += (tb * 4 - tl1) * thunderCut
                tl2 += (tl1 - tl2) * thunderCut
                tm1 += (tb * 4 - tm1) * 0.04
                tm2 += (tm1 - tm2) * 0.04
                var env: Float = 0
                for roll in rolls {
                    let x = thunderT - roll.t0
                    if x > 0 { env += roll.amp * (1 - expf(-x / 0.3)) * expf(-x / roll.tau) }
                }
                // slow flutter
                let flutter = 0.75 + 0.25 * sinf(thunderT * 7.3) * sinf(thunderT * 2.1)
                let th = (tl2 * 1.6 + tm2 * 0.35) * env * flutter * thunderGain
                l += th
                r += th * 0.92
                thunderT += dt
                if thunderT > thunderDur { thunderT = -1 }
            }

            L[i] = tanhf(l * gain * 2.4) * 0.8
            R[i] = tanhf(r * gain * 2.4) * 0.8
        }
    }
}
