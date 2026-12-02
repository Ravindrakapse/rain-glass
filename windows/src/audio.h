// Procedural rain-on-glass ambience + distant thunder (port of RainAudio.swift), played with waveOut.
#pragma once
#include "common.h"
#include <atomic>
#include <thread>
#include <vector>

class RainSynth {
public:
    explicit RainSynth(float sampleRate);
    void render(float* L, float* R, int n);
    std::atomic<int> intensity{1};
    std::atomic<bool> thunderOn{true};
    std::atomic<float> targetGain{0};

private:
    struct Voice { float env = 0, decay = 0, gl = 0, gr = 0, b0 = 0, a1 = 0, a2 = 0, x1 = 0, x2 = 0, y1 = 0, y2 = 0; };
    struct Roll { float t0, amp, tau; };
    float sr, gain = 0;
    XorShift rng{0xC0FFEE1234ull};
    float pl[3] = {}, pr[3] = {};
    float hpXl = 0, hpYl = 0, hpXr = 0, hpYr = 0, lpl = 0, lpr = 0;
    float brown = 0, roarL = 0, roarR = 0;
    float gust = 1, gustTarget = 1, gustTimer = 0;
    std::vector<Voice> voices = std::vector<Voice>(64);
    int nextVoice = 0;
    float thunderClock, thunderT = -1, thunderDur = 0, thunderGain = 0, thunderCut = 0.012f;
    std::vector<Roll> rolls;
    float tb = 0, tl1 = 0, tl2 = 0, tm1 = 0, tm2 = 0;
    float white() { return rng.f() * 2 - 1; }
    void trigger(float freq, float q, float decayMs, float amp);
    void startThunder();
};

class RainAudio {
public:
    ~RainAudio() { stop(true); }
    void start(int intensity, bool thunder, float volume);
    void stop(bool immediate = false);

private:
    std::unique_ptr<RainSynth> synth;
    std::thread worker;
    std::atomic<bool> running{false};
    std::atomic<DWORD> stopAt{0};
};
