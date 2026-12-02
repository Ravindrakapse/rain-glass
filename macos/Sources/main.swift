import AppKit
import AVFoundation

let arguments = CommandLine.arguments
if let i = arguments.firstIndex(of: "--render-test") {
    exit(RenderTest.run(Array(arguments[(i + 1)...])))
}

if let i = arguments.firstIndex(of: "--audio-test"), i + 1 < arguments.count {
    // Renders 40 s of the synthesized ambience (with thunder) to a WAV file for checking.
    let sr: Float = 48_000
    let synth = RainSynth(sampleRate: sr, synthesizeRain: true)
    synth.targetGain = 1
    synth.forceThunderSoon()
    let n = Int(sr) * 40, block = 512
    var l = [Float](repeating: 0, count: n), r = [Float](repeating: 0, count: n)
    var off = 0
    while off < n {
        let c = min(block, n - off)
        l.withUnsafeMutableBufferPointer { lp in r.withUnsafeMutableBufferPointer { rp in
            synth.render(lp.baseAddress! + off, rp.baseAddress! + off, c) } }
        off += c
    }
    let fmt = AVAudioFormat(standardFormatWithSampleRate: Double(sr), channels: 2)!
    let buf = AVAudioPCMBuffer(pcmFormat: fmt, frameCapacity: AVAudioFrameCount(n))!
    buf.frameLength = AVAudioFrameCount(n)
    for i in 0..<n { buf.floatChannelData![0][i] = l[i]; buf.floatChannelData![1][i] = r[i] }
    let f = try! AVAudioFile(forWriting: URL(fileURLWithPath: arguments[i + 1]), settings: fmt.settings)
    try! f.write(from: buf)
    exit(0)
}

let app = NSApplication.shared
let delegate = AppDelegate()
app.delegate = delegate
app.setActivationPolicy(.accessory)
app.run()
