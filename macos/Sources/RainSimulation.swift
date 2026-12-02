import Foundation
import simd

/// GPU instance for one droplet (matches `DropInst` in the shader). Units: output pixels.
struct DropInstance {
    var a: SIMD4<Float>   // x, y, r, widthScale
    var b: SIMD4<Float>   // heightScale, -, -, -
}

/// GPU instance for one capsule segment (matches `SegInst`). Units: output pixels.
struct SegInstance {
    var ab: SIMD4<Float>  // ax, ay, bx, by
    var wv: SIMD4<Float>  // width, strength, edge0, -
}

struct RainParams {
    var spawnRate: Float      // new drops per second per megapoint of screen
    var maxDrops: Int
    var minR: Float           // points
    var maxR: Float
    var sizePow: Float        // > 1 biases towards small drops
    var slideR: Float         // above this radius a drop can break loose and run
    var stopR: Float          // a running drop that shrinks below this stops
    var maxSpeed: Float       // points per 60 Hz frame, for the biggest drops
    var slideChance: Float    // per-frame chance of breaking loose for the heaviest drops
    var mistRate: Float       // condensation specks per second per megapoint
    var mistLife: Float       // seconds until a speck has mostly evaporated
    var mistMaxR: Float       // points
    var trailEvap: Float      // radius loss per frame of the small drops left behind
    var restEvap: Float       // radius loss per frame of resting drops (so the glass doesn't fill up)
    var trailWidth: Float     // half-width of the wet streak, in drop radii
    var beadSpacing: Float    // mean distance (points) between beads left in a streak

    // Counts are matched to the reference video: ~25-30 visible drops and ~25 streaks on a laptop screen.
    static func preset(_ level: Int) -> RainParams {
        var p = RainParams(spawnRate: 2.2, maxDrops: 150, minR: 3.0, maxR: 16, sizePow: 1.5,
                           slideR: 8.0, stopR: 5.2, maxSpeed: 4.2, slideChance: 0.03,
                           mistRate: 200, mistLife: 70, mistMaxR: 1.2, trailEvap: 0.0025, restEvap: 0.0018,
                           trailWidth: 0.6, beadSpacing: 170)
        switch level {
        case 0: // drizzle
            p.spawnRate = 0.9; p.maxDrops = 80; p.mistRate = 140; p.maxSpeed = 3.6
        case 2: // downpour
            p.spawnRate = 4.5; p.maxDrops = 350; p.mistRate = 320; p.maxSpeed = 4.8
            p.slideChance = 0.03; p.mistLife = 55
        default: break
        }
        return p
    }
}

struct XorShift {
    var s: UInt64
    init(seed: UInt64) { s = seed == 0 ? 0x9E3779B97F4A7C15 : seed }
    @inline(__always) mutating func next() -> UInt64 {
        s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s
    }
    /// Uniform in [0, 1)
    @inline(__always) mutating func f() -> Float { Float(next() >> 40) * (1.0 / 16_777_216.0) }
    @inline(__always) mutating func f(_ lo: Float, _ hi: Float) -> Float { lo + (hi - lo) * f() }
}

struct Drop {
    var x: Float, y: Float, r: Float
    var vx: Float = 0, vy: Float = 0
    var sx: Float = 1, sy: Float = 1
    var px: Float = 0, py: Float = 0
    var trailDist: Float = 0, nextTrail: Float = 12
    var alive = true
    var isTrail = false
    var isNew = true
    var run: Float = 0        // distance travelled since breaking loose
}

/// Rain-on-glass simulation. Positions are in points with y pointing down.
/// Each `step` also emits the GPU work for that frame (in output pixels).
final class RainSimulation {
    private(set) var width: Float
    private(set) var height: Float
    var params: RainParams
    private var rng = XorShift(seed: UInt64(UInt32(truncatingIfNeeded: Int(Date().timeIntervalSince1970 * 1000))) | 1)

    private(set) var drops: [Drop] = []
    private var pending: [Drop] = []

    // Per-frame GPU output.
    private(set) var dropInst: [DropInstance] = []
    private(set) var mistInst: [DropInstance] = []
    private(set) var wetSegs: [SegInstance] = []
    private(set) var eraseSegs: [SegInstance] = []

    private var spawnAcc: Float = 0
    private var mistAcc: Float = 0
    private var pendingMistBurst = 0

    // Collision grid.
    private var gridHead: [Int32] = []
    private var gridNext: [Int32] = []
    private var gridCols = 0, gridRows = 0
    private var cell: Float = 24

    init(width: Float, height: Float, params: RainParams) {
        self.width = width
        self.height = height
        self.params = params
    }

    var megapoints: Float { width * height / 1_000_000 }

    func resize(width: Float, height: Float) {
        guard width != self.width || height != self.height else { return }
        let sx = width / self.width, sy = height / self.height
        for i in drops.indices { drops[i].x *= sx; drops[i].y *= sy }
        self.width = width
        self.height = height
    }

    /// Start with a glass that has already been rained on for a while.
    func reset(prewarm: Bool) {
        drops.removeAll(keepingCapacity: true)
        pending.removeAll(keepingCapacity: true)
        spawnAcc = 0
        mistAcc = 0
        guard prewarm else { pendingMistBurst = 0; return }
        let p = params
        let resting = Int(Float(p.maxDrops) * 0.3)
        for _ in 0..<resting {
            var d = makeRaindrop()
            // Resting drops never exceed the sliding size, otherwise they'd all leave at once.
            d.r = min(d.r, p.slideR * rng.f(0.75, 1.05))
            d.isNew = false
            drops.append(d)
        }
        // Small beads scattered as if earlier drops had run through.
        let beads = Int(Float(p.maxDrops) * 0.12)
        for _ in 0..<beads {
            var d = Drop(x: rng.f() * width, y: rng.f() * height, r: rng.f(0.7, 2.0))
            d.isTrail = true
            d.isNew = false
            drops.append(d)
        }
        pendingMistBurst = Int(p.mistRate * megapoints * p.mistLife * 0.55)
    }

    private func makeRaindrop() -> Drop {
        let p = params
        let r = p.minR + (p.maxR - p.minR) * powf(rng.f(), p.sizePow) * 0.85
        var d = Drop(x: rng.f() * width, y: rng.f(-10, height), r: r)
        d.px = d.x; d.py = d.y
        d.sx = rng.f(0.9, 1.1)
        d.sy = rng.f(0.9, 1.1)
        return d
    }

    // MARK: - Step

    /// - Parameters:
    ///   - dt: elapsed time in 60 Hz frames (1.0 == 16.7 ms)
    ///   - scale: output pixels per point
    func step(dt: Float, scale s: Float) {
        let p = params
        dropInst.removeAll(keepingCapacity: true)
        mistInst.removeAll(keepingCapacity: true)
        wetSegs.removeAll(keepingCapacity: true)
        eraseSegs.removeAll(keepingCapacity: true)

        // New drops landing on the glass.
        spawnAcc += p.spawnRate * megapoints * dt / 60
        while spawnAcc >= 1 {
            spawnAcc -= 1
            if drops.count < p.maxDrops {
                let d = makeRaindrop()
                drops.append(d)
                // A landing drop throws a few specks around itself.
                if d.r > 3.5 {
                    let n = Int(rng.f(2, 6))
                    for _ in 0..<n {
                        let a = rng.f() * 6.2832
                        let dist = d.r * rng.f(1.6, 4.0)
                        addMist(x: d.x + cosf(a) * dist, y: d.y + sinf(a) * dist, r: rng.f(0.35, 1.0), scale: s)
                    }
                }
            }
        }

        // Condensation specks.
        if pendingMistBurst > 0 {
            for _ in 0..<pendingMistBurst { addMist(x: rng.f() * width, y: rng.f() * height, r: mistRadius(), scale: s) }
            pendingMistBurst = 0
        }
        mistAcc += p.mistRate * megapoints * dt / 60
        while mistAcc >= 1 {
            mistAcc -= 1
            addMist(x: rng.f() * width, y: rng.f() * height, r: mistRadius(), scale: s)
        }

        // Motion.
        let relax = min(1, 0.12 * dt)
        for i in drops.indices {
            update(&drops[i], dt: dt, scale: s, relax: relax)
        }
        if !pending.isEmpty {
            drops.append(contentsOf: pending)
            pending.removeAll(keepingCapacity: true)
        }

        resolveCollisions()

        // Too many beads lying around: let the oldest-looking (smallest) ones go faster.
        let overfull = drops.count > p.maxDrops

        var w = 0
        for i in drops.indices {
            var d = drops[i]
            if overfull && d.isTrail { d.r -= p.trailEvap * 2 * dt }
            if !d.alive || d.r < 0.55 || d.y - d.r * 2 > height || d.x < -20 || d.x > width + 20 { continue }
            d.isNew = false
            drops[w] = d
            w += 1

            let speed = min(d.vy, 6)
            let wx = d.sx * (1 - speed * 0.025)
            let wy = d.sy * (1 + speed * 0.05)
            dropInst.append(DropInstance(a: SIMD4(d.x * s, d.y * s, d.r * s, wx),
                                         b: SIMD4(wy, 0, 0, 0)))
        }
        drops.removeSubrange(w...)
    }

    private func mistRadius() -> Float { 0.3 + (params.mistMaxR - 0.3) * powf(rng.f(), 2.2) }

    private func addMist(x: Float, y: Float, r: Float, scale s: Float) {
        mistInst.append(DropInstance(a: SIMD4(x * s, y * s, r * s, rng.f(0.85, 1.15)),
                                     b: SIMD4(rng.f(0.85, 1.15), 0, 0, 0)))
    }

    private func update(_ d: inout Drop, dt: Float, scale s: Float, relax: Float) {
        let p = params
        d.px = d.x
        d.py = d.y

        if d.vy <= 0 {
            // Resting: surface tension holds it until it is heavy enough to break loose.
            if d.r > p.slideR {
                let t = min(1, (d.r - p.slideR) / (p.maxR - p.slideR))
                let chance = (0.002 + p.slideChance * t * t) * dt
                if rng.f() < chance {
                    d.run = 0
                    d.vy = 0.35 + t * 1.4 * rng.f(0.6, 1.3)
                }
            }
        } else {
            let t = (d.r - p.stopR) / (p.maxR - p.stopR)
            if t <= 0 {
                d.vy -= 0.05 * dt
                if d.vy < 0.06 { d.vy = 0; d.vx = 0 }
            } else {
                let target = 0.45 + min(t, 1.2) * p.maxSpeed
                d.vy += (target - d.vy) * 0.03 * dt
                // Stick-slip: the drop snags on a clean patch of glass now and then.
                if rng.f() < 0.007 * dt { d.vy *= rng.f(0.15, 0.55) }
            }
            if d.vy > 0 {
                d.vx += (rng.f() - 0.5) * 0.1 * dt
                d.vx *= powf(0.93, dt)
                let maxVx = 0.25 * d.vy
                d.vx = min(max(d.vx, -maxVx), maxVx)
                d.x += d.vx * dt
                d.y += d.vy * dt

                let dx = d.x - d.px, dy = d.y - d.py
                let step = sqrtf(dx * dx + dy * dy)
                d.trailDist += step
                d.run += step
                if d.trailDist >= d.nextTrail {
                    d.trailDist = 0
                    d.nextTrail = p.beadSpacing * rng.f(0.4, 1.6)
                    let tr = d.r * rng.f(0.22, 0.4)
                    if tr > 0.6 {
                        var t = Drop(x: d.x + (rng.f() - 0.5) * d.r * 0.25, y: d.y - d.r * 1.3, r: tr)
                        t.isTrail = true
                        t.isNew = false
                        t.sx = rng.f(0.85, 1.1)
                        t.sy = rng.f(0.95, 1.25)
                        pending.append(t)
                        d.r = sqrtf(max(d.r * d.r - tr * tr * 0.6, 0.25))
                    }
                }
                // Water left on the glass as a film.
                d.r -= 0.0025 * d.vy * dt

                // The streak is nearly as wide as the drop that wiped it, narrower where it started.
                let taper = 0.35 + 0.65 * min(1, d.run / (d.r * 5))
                wetSegs.append(SegInstance(ab: SIMD4(d.px * s, d.py * s, d.x * s, d.y * s),
                                           wv: SIMD4(d.r * p.trailWidth * taper * s, 1.0, 0.45, 0)))
                eraseSegs.append(SegInstance(ab: SIMD4(d.px * s, d.py * s, d.x * s, d.y * s),
                                             wv: SIMD4(d.r * 1.05 * s, 1.0, 0.55, 0)))
            }
        }

        d.sx += (1 - d.sx) * relax
        d.sy += (1 - d.sy) * relax
        if d.isTrail { d.r -= p.trailEvap * dt }
        else if d.vy <= 0 { d.r -= p.restEvap * dt }
    }

    // MARK: - Merging

    private func resolveCollisions() {
        let n = drops.count
        guard n > 1 else { return }
        cell = max(params.maxR * 2.4, 8)
        gridCols = Int(width / cell) + 3
        gridRows = Int(height / cell) + 3
        let cells = gridCols * gridRows
        if gridHead.count != cells { gridHead = [Int32](repeating: -1, count: cells) }
        else { for i in 0..<cells { gridHead[i] = -1 } }
        if gridNext.count < n { gridNext = [Int32](repeating: -1, count: n * 2) }

        @inline(__always) func cellIndex(_ x: Float, _ y: Float) -> (Int, Int) {
            let cx = min(max(Int(x / cell) + 1, 0), gridCols - 1)
            let cy = min(max(Int(y / cell) + 1, 0), gridRows - 1)
            return (cx, cy)
        }

        for i in 0..<n where drops[i].alive {
            let (cx, cy) = cellIndex(drops[i].x, drops[i].y)
            let c = cy * gridCols + cx
            gridNext[i] = gridHead[c]
            gridHead[c] = Int32(i)
        }

        for i in 0..<n {
            guard drops[i].alive, drops[i].vy > 0 || drops[i].isNew else { continue }
            let (cx, cy) = cellIndex(drops[i].x, drops[i].y)
            var iDied = false
            outer: for gy in max(cy - 1, 0)...min(cy + 1, gridRows - 1) {
                for gx in max(cx - 1, 0)...min(cx + 1, gridCols - 1) {
                    var j = Int(gridHead[gy * gridCols + gx])
                    while j >= 0 {
                        defer { j = Int(gridNext[j]) }
                        if j == i || !drops[j].alive { continue }
                        let dx = drops[j].x - drops[i].x
                        let dy = drops[j].y - drops[i].y
                        let rr = (drops[i].r + drops[j].r) * 0.74
                        if dx * dx + dy * dy < rr * rr {
                            let iMoving = drops[i].vy > 0
                            let keepI = iMoving || drops[i].r >= drops[j].r
                            if keepI {
                                merge(into: i, from: j)
                            } else {
                                merge(into: j, from: i)
                                iDied = true
                                break outer
                            }
                        }
                    }
                }
            }
            _ = iDied
        }
    }

    private func merge(into a: Int, from b: Int) {
        let ra = drops[a].r, rb = drops[b].r
        let wsum = ra * ra + rb * rb
        let w = rb * rb / wsum
        var A = drops[a]
        let B = drops[b]
        A.r = min(sqrtf(wsum), params.maxR * 1.2)
        if A.vy <= 0 && B.vy <= 0 {
            A.x += (B.x - A.x) * w
            A.y += (B.y - A.y) * w
        } else {
            A.x += (B.x - A.x) * w * 0.35
            A.vy = max(A.vy, B.vy) + 0.12 + w * 0.6
        }
        A.isTrail = A.isTrail && B.isTrail
        // Surface wobble after two drops join.
        A.sx = min(A.sx + 0.25 * (0.4 + w), 1.5)
        A.sy = max(A.sy - 0.12 * (0.4 + w), 0.8)
        drops[a] = A
        drops[b].alive = false
    }
}
