#include "sim.h"
#include <algorithm>
#include <chrono>
#include <cmath>

RainParams RainParams::preset(int level) {
    RainParams p{2.2f, 150, 3.0f, 16.0f, 1.5f, 8.0f, 5.2f, 4.2f, 0.03f,
                 200.0f, 70.0f, 1.2f, 0.0025f, 0.0018f, 0.6f, 170.0f};
    if (level == 0) {         // drizzle
        p.spawnRate = 0.9f; p.maxDrops = 80; p.mistRate = 140; p.maxSpeed = 3.6f;
    } else if (level == 2) {  // downpour
        p.spawnRate = 4.5f; p.maxDrops = 350; p.mistRate = 320; p.maxSpeed = 4.8f;
        p.slideChance = 0.03f; p.mistLife = 55;
    }
    return p;
}

RainSimulation::RainSimulation(float w, float h, const RainParams& p)
    : params(p), width(w), height(h),
      rng(uint64_t(std::chrono::steady_clock::now().time_since_epoch().count()) | 1) {}

void RainSimulation::resize(float w, float h) {
    if (w == width && h == height) return;
    float sx = w / width, sy = h / height;
    for (auto& d : drops) { d.x *= sx; d.y *= sy; }
    width = w; height = h;
}

Drop RainSimulation::makeRaindrop() {
    const RainParams& p = params;
    Drop d;
    d.r = p.minR + (p.maxR - p.minR) * std::pow(rng.f(), p.sizePow) * 0.85f;
    d.x = rng.f() * width;
    d.y = rng.f(-10, height);
    d.px = d.x; d.py = d.y;
    d.sx = rng.f(0.9f, 1.1f);
    d.sy = rng.f(0.9f, 1.1f);
    return d;
}

void RainSimulation::reset(bool prewarm) {
    drops.clear();
    pending.clear();
    spawnAcc = mistAcc = 0;
    if (!prewarm) { pendingMistBurst = 0; return; }
    const RainParams& p = params;
    int resting = int(p.maxDrops * 0.3f);
    for (int i = 0; i < resting; i++) {
        Drop d = makeRaindrop();
        d.r = std::min(d.r, p.slideR * rng.f(0.75f, 1.05f));  // don't let them all leave at once
        d.isNew = false;
        drops.push_back(d);
    }
    int beads = int(p.maxDrops * 0.12f);
    for (int i = 0; i < beads; i++) {
        Drop d;
        d.x = rng.f() * width; d.y = rng.f() * height; d.r = rng.f(0.7f, 2.0f);
        d.isTrail = true; d.isNew = false;
        drops.push_back(d);
    }
    pendingMistBurst = int(p.mistRate * megapoints() * p.mistLife * 0.55f);
}

float RainSimulation::mistRadius() { return 0.3f + (params.mistMaxR - 0.3f) * std::pow(rng.f(), 2.2f); }

void RainSimulation::addMist(float x, float y, float r, float s) {
    mistInst.push_back({{x * s, y * s, r * s, rng.f(0.85f, 1.15f)}, {rng.f(0.85f, 1.15f), 0, 0, 0}});
}

void RainSimulation::step(float dt, float s) {
    const RainParams& p = params;
    dropInst.clear(); mistInst.clear(); wetSegs.clear(); eraseSegs.clear();

    // New drops landing on the glass.
    spawnAcc += p.spawnRate * megapoints() * dt / 60;
    while (spawnAcc >= 1) {
        spawnAcc -= 1;
        if ((int)drops.size() < p.maxDrops) {
            Drop d = makeRaindrop();
            drops.push_back(d);
            if (d.r > 3.5f) {  // a landing drop throws a few specks around itself
                int n = int(rng.f(2, 6));
                for (int i = 0; i < n; i++) {
                    float a = rng.f() * 6.2832f, dist = d.r * rng.f(1.6f, 4.0f);
                    addMist(d.x + std::cos(a) * dist, d.y + std::sin(a) * dist, rng.f(0.35f, 1.0f), s);
                }
            }
        }
    }

    // Condensation specks.
    for (; pendingMistBurst > 0; pendingMistBurst--) addMist(rng.f() * width, rng.f() * height, mistRadius(), s);
    mistAcc += p.mistRate * megapoints() * dt / 60;
    while (mistAcc >= 1) { mistAcc -= 1; addMist(rng.f() * width, rng.f() * height, mistRadius(), s); }

    // Motion.
    float relax = std::min(1.0f, 0.12f * dt);
    for (auto& d : drops) update(d, dt, s, relax);
    if (!pending.empty()) { drops.insert(drops.end(), pending.begin(), pending.end()); pending.clear(); }

    resolveCollisions();

    bool overfull = (int)drops.size() > p.maxDrops;
    size_t w = 0;
    for (size_t i = 0; i < drops.size(); i++) {
        Drop d = drops[i];
        if (overfull && d.isTrail) d.r -= p.trailEvap * 2 * dt;
        if (!d.alive || d.r < 0.55f || d.y - d.r * 2 > height || d.x < -20 || d.x > width + 20) continue;
        d.isNew = false;
        drops[w++] = d;
        float speed = std::min(d.vy, 6.0f);
        float wx = d.sx * (1 - speed * 0.025f);
        float wy = d.sy * (1 + speed * 0.05f);
        dropInst.push_back({{d.x * s, d.y * s, d.r * s, wx}, {wy, 0, 0, 0}});
    }
    drops.resize(w);
}

void RainSimulation::update(Drop& d, float dt, float s, float relax) {
    const RainParams& p = params;
    d.px = d.x; d.py = d.y;

    if (d.vy <= 0) {
        // Resting: surface tension holds it until it is heavy enough to break loose.
        if (d.r > p.slideR) {
            float t = std::min(1.0f, (d.r - p.slideR) / (p.maxR - p.slideR));
            if (rng.f() < (0.002f + p.slideChance * t * t) * dt) {
                d.run = 0;
                d.vy = 0.35f + t * 1.4f * rng.f(0.6f, 1.3f);
            }
        }
    } else {
        float t = (d.r - p.stopR) / (p.maxR - p.stopR);
        if (t <= 0) {
            d.vy -= 0.05f * dt;
            if (d.vy < 0.06f) { d.vy = 0; d.vx = 0; }
        } else {
            float target = 0.45f + std::min(t, 1.2f) * p.maxSpeed;
            d.vy += (target - d.vy) * 0.03f * dt;
            if (rng.f() < 0.007f * dt) d.vy *= rng.f(0.15f, 0.55f);  // stick-slip
        }
        if (d.vy > 0) {
            d.vx += (rng.f() - 0.5f) * 0.1f * dt;
            d.vx *= std::pow(0.93f, dt);
            float maxVx = 0.25f * d.vy;
            d.vx = std::clamp(d.vx, -maxVx, maxVx);
            d.x += d.vx * dt;
            d.y += d.vy * dt;

            float dx = d.x - d.px, dy = d.y - d.py;
            float stepLen = std::sqrt(dx * dx + dy * dy);
            d.trailDist += stepLen;
            d.run += stepLen;
            if (d.trailDist >= d.nextTrail) {
                d.trailDist = 0;
                d.nextTrail = p.beadSpacing * rng.f(0.4f, 1.6f);
                float tr = d.r * rng.f(0.22f, 0.4f);
                if (tr > 0.6f) {
                    Drop b;
                    b.x = d.x + (rng.f() - 0.5f) * d.r * 0.25f;
                    b.y = d.y - d.r * 1.3f;
                    b.r = tr;
                    b.isTrail = true; b.isNew = false;
                    b.sx = rng.f(0.85f, 1.1f); b.sy = rng.f(0.95f, 1.25f);
                    pending.push_back(b);
                    d.r = std::sqrt(std::max(d.r * d.r - tr * tr * 0.6f, 0.25f));
                }
            }
            d.r -= 0.0025f * d.vy * dt;  // water left behind as a film

            float taper = 0.35f + 0.65f * std::min(1.0f, d.run / (d.r * 5));
            wetSegs.push_back({{d.px * s, d.py * s, d.x * s, d.y * s}, {d.r * p.trailWidth * taper * s, 1.0f, 0.45f, 0}});
            eraseSegs.push_back({{d.px * s, d.py * s, d.x * s, d.y * s}, {d.r * 1.05f * s, 1.0f, 0.55f, 0}});
        }
    }

    d.sx += (1 - d.sx) * relax;
    d.sy += (1 - d.sy) * relax;
    if (d.isTrail) d.r -= p.trailEvap * dt;
    else if (d.vy <= 0) d.r -= p.restEvap * dt;
}

void RainSimulation::resolveCollisions() {
    int n = (int)drops.size();
    if (n < 2) return;
    cell = std::max(params.maxR * 2.4f, 8.0f);
    gridCols = int(width / cell) + 3;
    gridRows = int(height / cell) + 3;
    gridHead.assign(size_t(gridCols) * gridRows, -1);
    if ((int)gridNext.size() < n) gridNext.assign(size_t(n) * 2, -1);

    auto cellOf = [&](float x, float y, int& cx, int& cy) {
        cx = std::clamp(int(x / cell) + 1, 0, gridCols - 1);
        cy = std::clamp(int(y / cell) + 1, 0, gridRows - 1);
    };
    for (int i = 0; i < n; i++) {
        if (!drops[i].alive) continue;
        int cx, cy; cellOf(drops[i].x, drops[i].y, cx, cy);
        int c = cy * gridCols + cx;
        gridNext[i] = gridHead[c];
        gridHead[c] = i;
    }
    for (int i = 0; i < n; i++) {
        if (!drops[i].alive || !(drops[i].vy > 0 || drops[i].isNew)) continue;
        int cx, cy; cellOf(drops[i].x, drops[i].y, cx, cy);
        bool died = false;
        for (int gy = std::max(cy - 1, 0); gy <= std::min(cy + 1, gridRows - 1) && !died; gy++) {
            for (int gx = std::max(cx - 1, 0); gx <= std::min(cx + 1, gridCols - 1) && !died; gx++) {
                for (int j = gridHead[gy * gridCols + gx]; j >= 0; j = gridNext[j]) {
                    if (j == i || !drops[j].alive) continue;
                    float dx = drops[j].x - drops[i].x, dy = drops[j].y - drops[i].y;
                    float rr = (drops[i].r + drops[j].r) * 0.74f;
                    if (dx * dx + dy * dy < rr * rr) {
                        bool keepI = drops[i].vy > 0 || drops[i].r >= drops[j].r;
                        if (keepI) merge(i, j);
                        else { merge(j, i); died = true; break; }
                    }
                }
            }
        }
    }
}

void RainSimulation::merge(int a, int b) {
    Drop& A = drops[a];
    const Drop& B = drops[b];
    float wsum = A.r * A.r + B.r * B.r;
    float w = B.r * B.r / wsum;
    A.r = std::min(std::sqrt(wsum), params.maxR * 1.2f);
    if (A.vy <= 0 && B.vy <= 0) {
        A.x += (B.x - A.x) * w;
        A.y += (B.y - A.y) * w;
    } else {
        A.x += (B.x - A.x) * w * 0.35f;
        A.vy = std::max(A.vy, B.vy) + 0.12f + w * 0.6f;
    }
    A.isTrail = A.isTrail && B.isTrail;
    A.sx = std::min(A.sx + 0.25f * (0.4f + w), 1.5f);  // surface wobble after two drops join
    A.sy = std::max(A.sy - 0.12f * (0.4f + w), 0.8f);
    drops[b].alive = false;
}
