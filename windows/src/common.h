// Shared helpers: logging, settings, look parameters, tuning overrides.
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <map>
#include <string>
#include "sim.h"

// %APPDATA%\RainGlass\<name>
std::wstring AppDataPath(const wchar_t* name);
void Log(const char* fmt, ...);

struct LookParams {
    float blurPx = 20;        // gaussian sigma in output pixels
    float blurMix = 1;
    float fog = 0.26f;        // veiling haze amount
    float fogR = 0.86f, fogG = 0.88f, fogB = 0.92f;
    float threshold = 0.2399f; // (1 - 1/k^2)^2 for fieldK = 1.4
    float fieldK = 1.4f;
    float slope = 1.0f;
    float refrBase = 1.0f;    // points
    float refrK = 1.8f;
    float bodyGain = 0.55f;
    float rimWidth = 0.28f;
    float spec = 1.0f;
    float specPow = 140;
    float glow = 1.1f;
    float glowWhite = 0.7f;
    float contactDark = 0.5f;
    float trailLo = 0.30f, trailHi = 0.50f;
    float trailDark = 0.08f, trailEdge = 0.75f;
    float wetLife = 16;       // seconds

    static LookParams forFog(int level);
};

struct Settings {
    int intensity = 1;     // 0 drizzle, 1 rain, 2 downpour
    int fog = 2;           // 0 clear .. 3 heavy
    bool sound = false;
    bool thunder = true;
    int volume = 1;        // 0 quiet, 1 medium, 2 loud
    int hotkey = 0;        // index into kHotKeys
    bool allDisplays = true;
    bool smooth = false;   // 60 fps instead of 30

    void load();
    void save() const;
    float volumeGain() const { return volume == 0 ? 0.35f : volume == 2 ? 1.0f : 0.65f; }
};

struct HotKeyPreset { const wchar_t* title; UINT mods; UINT vk; };
extern const HotKeyPreset kHotKeys[4];

// Flat {"key": number} overrides from %APPDATA%\RainGlass\tuning.json, re-read on every activation.
std::map<std::string, float> LoadTuning();
std::map<std::string, float> ParseTuning(const std::string& text);
void ApplyTuning(const std::map<std::string, float>& t, LookParams& l, RainParams& p);
