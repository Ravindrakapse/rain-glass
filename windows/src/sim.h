// Rain-on-glass simulation (port of macos/Sources/RainSimulation.swift).
// Positions are in DIPs ("points") with y pointing down; each step emits GPU instances in pixels.
#pragma once
#include <cstdint>
#include <vector>

struct float4 { float x, y, z, w; };

struct DropInstance { float4 a; float4 b; };  // a = (x, y, r, widthScale)  b = (heightScale, 0, 0, 0)
struct SegInstance  { float4 ab; float4 wv; }; // ab = (ax, ay, bx, by)       wv = (width, strength, edge0, 0)

struct RainParams {
    float spawnRate;    // new drops per second per megapoint of screen
    int   maxDrops;
    float minR, maxR;   // points
    float sizePow;      // > 1 biases towards small drops
    float slideR;       // above this radius a drop can break loose and run
    float stopR;        // a running drop that shrinks below this stops
    float maxSpeed;     // points per 60 Hz frame, for the biggest drops
    float slideChance;  // per-frame chance of breaking loose for the heaviest drops
    float mistRate;     // condensation specks per second per megapoint
    float mistLife;     // seconds
    float mistMaxR;     // points
    float trailEvap;    // radius loss per frame of the beads left behind
    float restEvap;     // radius loss per frame of resting drops
    float trailWidth;   // half-width of the wet streak, in drop radii
    float beadSpacing;  // mean distance (points) between beads left in a streak

    // Counts are matched to the reference video: ~25-30 visible drops and ~25 streaks on a laptop screen.
    static RainParams preset(int level);
};

struct XorShift {
    uint64_t s;
    explicit XorShift(uint64_t seed) : s(seed ? seed : 0x9E3779B97F4A7C15ull) {}
    uint64_t next() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; }
    float f() { return float(next() >> 40) * (1.0f / 16777216.0f); }
    float f(float lo, float hi) { return lo + (hi - lo) * f(); }
};

struct Drop {
    float x = 0, y = 0, r = 0;
    float vx = 0, vy = 0;
    float sx = 1, sy = 1;
    float px = 0, py = 0;
    float trailDist = 0, nextTrail = 12;
    float run = 0;
    bool alive = true, isTrail = false, isNew = true;
};

class RainSimulation {
public:
    RainSimulation(float width, float height, const RainParams& p);
    void reset(bool prewarm);
    void resize(float width, float height);
    // dt in 60 Hz frames (1.0 == 16.7 ms); scale = output pixels per point
    void step(float dt, float scale);

    RainParams params;
    float width, height;
    std::vector<Drop> drops;
    std::vector<DropInstance> dropInst, mistInst;
    std::vector<SegInstance> wetSegs, eraseSegs;

private:
    XorShift rng;
    std::vector<Drop> pending;
    float spawnAcc = 0, mistAcc = 0;
    int pendingMistBurst = 0;
    std::vector<int32_t> gridHead, gridNext;
    int gridCols = 0, gridRows = 0;
    float cell = 24;

    float megapoints() const { return width * height / 1000000.0f; }
    Drop makeRaindrop();
    float mistRadius();
    void addMist(float x, float y, float r, float s);
    void update(Drop& d, float dt, float s, float relax);
    void resolveCollisions();
    void merge(int a, int b);
};
