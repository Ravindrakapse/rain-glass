// Rain-on-glass simulation (same model as macos/Sources/RainSimulation.swift).
// Units are logical pixels with y pointing down. Wet streaks are kept as segments
// so the shader can draw them without a persistent texture.

export const MAX_DROPS = 160;
export const MAX_STREAKS = 96;

export function preset(level) {
    const p = {
        spawnRate: 2.2, maxDrops: 150, minR: 3.0, maxR: 16, sizePow: 1.5,
        slideR: 8.0, stopR: 5.2, maxSpeed: 4.2, slideChance: 0.03,
        trailEvap: 0.0025, restEvap: 0.0018, trailWidth: 0.6, beadSpacing: 170,
        wetLife: 16,
    };
    if (level === 0) Object.assign(p, {spawnRate: 0.9, maxDrops: 80, maxSpeed: 3.6});
    if (level === 2) Object.assign(p, {spawnRate: 4.5, maxDrops: MAX_DROPS, maxSpeed: 4.8});
    return p;
}

const rand = (lo = 0, hi = 1) => lo + (hi - lo) * Math.random();

export class RainSimulation {
    constructor(width, height, params) {
        this.width = width;
        this.height = height;
        this.params = params;
        this.drops = [];
        this.streaks = [];
        this.time = 0;
        this._spawnAcc = 0;
    }

    resize(w, h) {
        this.width = w;
        this.height = h;
    }

    get megapixels() {
        return this.width * this.height / 1e6;
    }

    _raindrop() {
        const p = this.params;
        return {
            x: rand() * this.width, y: rand(-10, this.height),
            r: p.minR + (p.maxR - p.minR) * Math.pow(rand(), p.sizePow) * 0.85,
            vx: 0, vy: 0, sx: rand(0.9, 1.1), sy: rand(0.9, 1.1),
            trailDist: 0, nextTrail: 12, run: 0, alive: true, isTrail: false, isNew: true, streak: null,
        };
    }

    reset(prewarm) {
        this.drops = [];
        this.streaks = [];
        this._spawnAcc = 0;
        if (!prewarm) return;
        const p = this.params;
        for (let i = 0; i < Math.floor(p.maxDrops * 0.3); i++) {
            const d = this._raindrop();
            d.r = Math.min(d.r, p.slideR * rand(0.75, 1.05));  // don't let them all leave at once
            d.isNew = false;
            this.drops.push(d);
        }
        for (let i = 0; i < Math.floor(p.maxDrops * 0.12); i++) {
            const d = this._raindrop();
            d.r = rand(0.7, 2.0);
            d.isTrail = true;
            d.isNew = false;
            this.drops.push(d);
        }
    }

    // dt in 60 Hz frames (1 = 16.7 ms)
    step(dt) {
        const p = this.params;
        this.time += dt / 60;

        this._spawnAcc += p.spawnRate * this.megapixels * dt / 60;
        while (this._spawnAcc >= 1) {
            this._spawnAcc -= 1;
            if (this.drops.length < Math.min(p.maxDrops, MAX_DROPS))
                this.drops.push(this._raindrop());
        }

        const relax = Math.min(1, 0.12 * dt);
        const born = [];
        for (const d of this.drops)
            this._update(d, dt, relax, born);
        this.drops.push(...born);
        this._collide();

        const overfull = this.drops.length > p.maxDrops;
        this.drops = this.drops.filter(d => {
            if (overfull && d.isTrail)
                d.r -= p.trailEvap * 2 * dt;
            const keep = d.alive && d.r >= 0.55 && d.y - d.r * 2 <= this.height && d.x > -20 && d.x < this.width + 20;
            if (!keep && d.streak)
                d.streak.active = false;
            d.isNew = false;
            return keep;
        });
        if (this.drops.length > MAX_DROPS) {  // keep the biggest if the GPU array is full
            this.drops.sort((a, b) => b.r - a.r);
            this.drops.length = MAX_DROPS;
        }

        // streaks dry out; forget the driest ones when there are too many
        for (const s of this.streaks) {
            if (!s.active)
                s.wet *= Math.exp(-dt / 60 / p.wetLife);
        }
        this.streaks = this.streaks.filter(s => s.active || s.wet > 0.12);
        if (this.streaks.length > MAX_STREAKS) {
            this.streaks.sort((a, b) => (b.active - a.active) || (b.wet - a.wet));
            this.streaks.length = MAX_STREAKS;
        }
    }

    _update(d, dt, relax, born) {
        const p = this.params;
        const px = d.x, py = d.y;
        if (d.vy <= 0) {
            if (d.r > p.slideR) {  // surface tension holds it until it is heavy enough
                const t = Math.min(1, (d.r - p.slideR) / (p.maxR - p.slideR));
                if (rand() < (0.002 + p.slideChance * t * t) * dt) {
                    d.run = 0;
                    d.vy = 0.35 + t * 1.4 * rand(0.6, 1.3);
                }
            }
        } else {
            const t = (d.r - p.stopR) / (p.maxR - p.stopR);
            if (t <= 0) {
                d.vy -= 0.05 * dt;
                if (d.vy < 0.06) {
                    d.vy = 0;
                    d.vx = 0;
                }
            } else {
                d.vy += (0.45 + Math.min(t, 1.2) * p.maxSpeed - d.vy) * 0.03 * dt;
                if (rand() < 0.007 * dt)
                    d.vy *= rand(0.15, 0.55);  // stick-slip
            }
            if (d.vy > 0) {
                d.vx = (d.vx + (rand() - 0.5) * 0.1 * dt) * Math.pow(0.93, dt);
                const maxVx = 0.25 * d.vy;
                d.vx = Math.max(-maxVx, Math.min(maxVx, d.vx));
                d.x += d.vx * dt;
                d.y += d.vy * dt;
                const stepLen = Math.hypot(d.x - px, d.y - py);
                d.trailDist += stepLen;
                d.run += stepLen;
                if (d.trailDist >= d.nextTrail) {
                    d.trailDist = 0;
                    d.nextTrail = p.beadSpacing * rand(0.4, 1.6);
                    const tr = d.r * rand(0.22, 0.4);
                    if (tr > 0.6) {
                        born.push({
                            x: d.x + (rand() - 0.5) * d.r * 0.25, y: d.y - d.r * 1.3, r: tr, vx: 0, vy: 0,
                            sx: rand(0.85, 1.1), sy: rand(0.95, 1.25), trailDist: 0, nextTrail: 0, run: 0,
                            alive: true, isTrail: true, isNew: false, streak: null,
                        });
                        d.r = Math.sqrt(Math.max(d.r * d.r - tr * tr * 0.6, 0.25));
                    }
                }
                d.r -= 0.0025 * d.vy * dt;
                this._extendStreak(d, px, py);
            } else if (d.streak) {
                d.streak.active = false;
                d.streak = null;
            }
        }
        d.sx += (1 - d.sx) * relax;
        d.sy += (1 - d.sy) * relax;
        if (d.isTrail)
            d.r -= p.trailEvap * dt;
        else if (d.vy <= 0)
            d.r -= p.restEvap * dt;
    }

    // A streak is a straight segment; when the drop drifts sideways a new one starts.
    _extendStreak(d, px, py) {
        const hw = d.r * this.params.trailWidth;
        let s = d.streak;
        if (s) {
            const len = s.y1 - s.y0;
            const along = len > 1 ? (d.y - s.y0) / len : 1;
            const expectX = s.x0 + (s.x1 - s.x0) * along;
            if (Math.abs(d.x - expectX) > 2.5) {
                s.active = false;
                s = null;
            }
        }
        if (!s) {
            s = {x0: px, y0: py, x1: d.x, y1: d.y, hw, wet: 1, seed: rand(0, 100), taper: d.run < d.r * 5 ? d.r * 5 : 0, active: true};
            this.streaks.push(s);
            d.streak = s;
        }
        s.x1 = d.x;
        s.y1 = d.y;
        s.hw = Math.max(s.hw * 0.98, hw);
        s.wet = 1;
    }

    _collide() {
        const drops = this.drops;
        for (let i = 0; i < drops.length; i++) {
            const a = drops[i];
            if (!a.alive || !(a.vy > 0 || a.isNew))
                continue;
            for (let j = 0; j < drops.length; j++) {
                const b = drops[j];
                if (j === i || !b.alive)
                    continue;
                const rr = (a.r + b.r) * 0.74;
                const dx = b.x - a.x, dy = b.y - a.y;
                if (dx * dx + dy * dy >= rr * rr)
                    continue;
                if (a.vy > 0 || a.r >= b.r) {
                    this._merge(a, b);
                } else {
                    this._merge(b, a);
                    break;
                }
            }
        }
    }

    _merge(a, b) {
        const wsum = a.r * a.r + b.r * b.r;
        const w = b.r * b.r / wsum;
        a.r = Math.min(Math.sqrt(wsum), this.params.maxR * 1.2);
        if (a.vy <= 0 && b.vy <= 0) {
            a.x += (b.x - a.x) * w;
            a.y += (b.y - a.y) * w;
        } else {
            a.x += (b.x - a.x) * w * 0.35;
            a.vy = Math.max(a.vy, b.vy) + 0.12 + w * 0.6;
        }
        a.isTrail = a.isTrail && b.isTrail;
        a.sx = Math.min(a.sx + 0.25 * (0.4 + w), 1.5);
        a.sy = Math.max(a.sy - 0.12 * (0.4 + w), 0.8);
        if (b.streak) {
            b.streak.active = false;
            b.streak = null;
        }
        b.alive = false;
    }

    // Flat uniform arrays for the shader.
    dropUniforms() {
        const out = new Array(MAX_DROPS * 4).fill(0);
        this.drops.forEach((d, i) => {
            const speed = Math.min(d.vy, 6);
            const wx = d.sx * (1 - speed * 0.025), wy = d.sy * (1 + speed * 0.05);
            out[i * 4] = d.x;
            out[i * 4 + 1] = d.y;
            out[i * 4 + 2] = d.r;
            out[i * 4 + 3] = Math.round(wx * 500) * 1000 + Math.round(wy * 500);  // two shape factors in one float
        });
        return out;
    }

    streakUniforms() {
        const a = new Array(MAX_STREAKS * 4).fill(0), b = new Array(MAX_STREAKS * 4).fill(0);
        this.streaks.forEach((s, i) => {
            a.splice(i * 4, 4, s.x0, s.y0, s.x1, s.y1);
            b.splice(i * 4, 4, s.hw, s.wet, s.seed, s.taper);
        });
        return [a, b];
    }
}
