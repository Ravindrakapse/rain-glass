import Foundation
import Carbon.HIToolbox

struct HotKeyPreset {
    let title: String
    let keyCode: UInt32
    let modifiers: UInt32
}

let hotKeyPresets: [HotKeyPreset] = [
    HotKeyPreset(title: "⌃⌥R  (Control-Option-R)", keyCode: UInt32(kVK_ANSI_R), modifiers: UInt32(controlKey | optionKey)),
    HotKeyPreset(title: "⌥⌘R  (Option-Command-R)", keyCode: UInt32(kVK_ANSI_R), modifiers: UInt32(optionKey | cmdKey)),
    HotKeyPreset(title: "⌃⌘R  (Control-Command-R)", keyCode: UInt32(kVK_ANSI_R), modifiers: UInt32(controlKey | cmdKey)),
    HotKeyPreset(title: "⌃⌥⌘W  (Control-Option-Command-W)", keyCode: UInt32(kVK_ANSI_W), modifiers: UInt32(controlKey | optionKey | cmdKey)),
    HotKeyPreset(title: "F5", keyCode: UInt32(kVK_F5), modifiers: 0),
]

/// Look parameters handed to the renderer.
struct LookParams {
    var blurPx: Float = 20          // gaussian sigma in output pixels
    var blurMix: Float = 1
    var fog: Float = 0.26           // haze amount (lifts blacks towards fogColor)
    var fogColor = SIMD3<Float>(0.86, 0.88, 0.92)
    var threshold: Float = 0.2399   // (1 - 1/k^2)^2 for fieldK = 1.4
    var fieldK: Float = 1.4
    var slope: Float = 1.0
    var refrBase: Float = 1.0       // points
    var refrK: Float = 1.8
    var bodyGain: Float = 0.55      // how much screen light passes through the middle of a drop
    var rimWidth: Float = 0.28      // rim (1 - n.z) at which a drop is fully dark
    var spec: Float = 1.0
    var specPow: Float = 140
    var glow: Float = 1.1          // bright caustic spot in the lower half
    var glowWhite: Float = 0.7
    var contactDark: Float = 0.5
    var trailLo: Float = 0.30
    var trailHi: Float = 0.50
    var trailDark: Float = 0.08     // overall darkening of the wiped streak
    var trailEdge: Float = 0.75     // extra darkening at the streak edges (meniscus)
    var wetLife: Float = 16         // seconds (time constant of a streak drying)

    static func forFog(_ level: Int) -> LookParams {
        var l = LookParams()
        switch level {
        case 0: l.blurPx = 0; l.blurMix = 0; l.fog = 0.06
        case 1: l.blurPx = 9; l.fog = 0.18
        case 3: l.blurPx = 32; l.fog = 0.38
        default: break
        }
        return l
    }
}

/// Optional overrides from ~/Library/Application Support/RainGlass/tuning.json, re-read every time
/// the rain is turned on, e.g. {"bodyGain": 0.5, "maxR": 15, "mistRate": 300}.
enum Tuning {
    static var url: URL {
        FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask).first!
            .appendingPathComponent("RainGlass/tuning.json")
    }

    static func load() -> [String: Float] {
        guard let data = try? Data(contentsOf: url),
              let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else { return [:] }
        var out: [String: Float] = [:]
        for (k, v) in obj { if let n = v as? NSNumber { out[k] = n.floatValue } }
        return out
    }

    static func parse(_ s: String) -> [String: Float] {
        var out: [String: Float] = [:]
        for kv in s.split(separator: ",") {
            let p = kv.split(separator: "=")
            if p.count == 2, let v = Float(p[1]) { out[String(p[0])] = v }
        }
        return out
    }

    static func apply(_ t: [String: Float], look l: inout LookParams, params p: inout RainParams) {
        for (k, v) in t {
            switch k {
            case "blurPx": l.blurPx = v
            case "fog": l.fog = v
            case "fogGrey": l.fogColor = SIMD3(v, v * 1.02, v * 1.06)
            case "slope": l.slope = v
            case "refrBase": l.refrBase = v
            case "refrK": l.refrK = v
            case "bodyGain": l.bodyGain = v
            case "rimWidth": l.rimWidth = v
            case "spec": l.spec = v
            case "specPow": l.specPow = v
            case "glow": l.glow = v
            case "glowWhite": l.glowWhite = v
            case "contactDark": l.contactDark = v
            case "trailLo": l.trailLo = v
            case "trailHi": l.trailHi = v
            case "trailDark": l.trailDark = v
            case "trailEdge": l.trailEdge = v
            case "wetLife": l.wetLife = v
            case "spawnRate": p.spawnRate = v
            case "maxDrops": p.maxDrops = Int(v)
            case "minR": p.minR = v
            case "maxR": p.maxR = v
            case "sizePow": p.sizePow = v
            case "slideR": p.slideR = v
            case "stopR": p.stopR = v
            case "maxSpeed": p.maxSpeed = v
            case "slideChance": p.slideChance = v
            case "mistRate": p.mistRate = v
            case "mistLife": p.mistLife = v
            case "mistMaxR": p.mistMaxR = v
            case "trailEvap": p.trailEvap = v
            case "restEvap": p.restEvap = v
            case "trailWidth": p.trailWidth = v
            case "beadSpacing": p.beadSpacing = v
            case "fps", "captureScale": break     // read by the overlay
            default: NSLog("RainGlass: unknown tuning key \(k)")
            }
        }
    }
}

final class Settings {
    static let shared = Settings()
    private let d = UserDefaults.standard

    private init() {
        d.register(defaults: [
            "intensity": 1,
            "fog": 2,
            "sound": false,
            "thunder": true,
            "volume": 1,
            "hotkey": 0,
            "allDisplays": true,
            "smooth": false,
        ])
    }

    var intensity: Int { get { d.integer(forKey: "intensity") } set { d.set(newValue, forKey: "intensity"); changed() } }
    var fog: Int { get { d.integer(forKey: "fog") } set { d.set(newValue, forKey: "fog"); changed() } }
    var sound: Bool { get { d.bool(forKey: "sound") } set { d.set(newValue, forKey: "sound"); changed() } }
    var thunder: Bool { get { d.bool(forKey: "thunder") } set { d.set(newValue, forKey: "thunder"); changed() } }
    var volume: Int { get { d.integer(forKey: "volume") } set { d.set(newValue, forKey: "volume"); changed() } }
    var hotkey: Int { get { min(max(d.integer(forKey: "hotkey"), 0), hotKeyPresets.count - 1) } set { d.set(newValue, forKey: "hotkey"); changed() } }
    var smooth: Bool { get { d.bool(forKey: "smooth") } set { d.set(newValue, forKey: "smooth"); changed() } }
    var allDisplays: Bool { get { d.bool(forKey: "allDisplays") } set { d.set(newValue, forKey: "allDisplays"); changed() } }

    var volumeGain: Float { [0.35, 0.65, 1.0][min(max(volume, 0), 2)] }

    static let didChange = Notification.Name("RainGlassSettingsChanged")
    private func changed() { NotificationCenter.default.post(name: Settings.didChange, object: nil) }
}
