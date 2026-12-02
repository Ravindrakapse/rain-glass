#include "common.h"
#include <shlobj.h>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>

std::wstring AppDataPath(const wchar_t* name) {
    wchar_t buf[MAX_PATH] = {};
    std::wstring dir;
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, buf))) dir = buf;
    else dir = L".";
    dir += L"\\RainGlass";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir + L"\\" + name;
}

void Log(const char* fmt, ...) {
    static std::wstring path = AppDataPath(L"RainGlass.log");
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    SYSTEMTIME st;
    GetLocalTime(&st);
    char line[1200];
    snprintf(line, sizeof line, "%04d-%02d-%02d %02d:%02d:%02d.%03d %s\n", st.wYear, st.wMonth, st.wDay,
             st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, msg);
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa) && fa.nFileSizeLow > 1000000)
        DeleteFileW(path.c_str());
    FILE* f = _wfopen(path.c_str(), L"ab");
    if (f) { fputs(line, f); fclose(f); }
    OutputDebugStringA(line);
}

LookParams LookParams::forFog(int level) {
    LookParams l;
    switch (level) {
    case 0: l.blurPx = 0; l.blurMix = 0; l.fog = 0.06f; break;
    case 1: l.blurPx = 9; l.fog = 0.18f; break;
    case 3: l.blurPx = 32; l.fog = 0.38f; break;
    default: break;
    }
    return l;
}

const HotKeyPreset kHotKeys[4] = {
    {L"Ctrl+Alt+R", MOD_CONTROL | MOD_ALT, 'R'},
    {L"Ctrl+Alt+W", MOD_CONTROL | MOD_ALT, 'W'},
    {L"Ctrl+Shift+R", MOD_CONTROL | MOD_SHIFT, 'R'},
    {L"F9", 0, VK_F9},
};

void Settings::load() {
    std::wstring p = AppDataPath(L"settings.ini");
    auto get = [&](const wchar_t* k, int def) { return (int)GetPrivateProfileIntW(L"RainGlass", k, def, p.c_str()); };
    intensity = get(L"intensity", intensity);
    fog = get(L"fog", fog);
    sound = get(L"sound", sound) != 0;
    thunder = get(L"thunder", thunder) != 0;
    volume = get(L"volume", volume);
    hotkey = get(L"hotkey", hotkey);
    allDisplays = get(L"allDisplays", allDisplays) != 0;
    smooth = get(L"smooth", smooth) != 0;
    if (hotkey < 0 || hotkey > 3) hotkey = 0;
}

void Settings::save() const {
    std::wstring p = AppDataPath(L"settings.ini");
    auto put = [&](const wchar_t* k, int v) { WritePrivateProfileStringW(L"RainGlass", k, std::to_wstring(v).c_str(), p.c_str()); };
    put(L"intensity", intensity); put(L"fog", fog); put(L"sound", sound); put(L"thunder", thunder);
    put(L"volume", volume); put(L"hotkey", hotkey); put(L"allDisplays", allDisplays); put(L"smooth", smooth);
}

std::map<std::string, float> ParseTuning(const std::string& s) {
    // Minimal flat-object reader: "key": number pairs, anything else is ignored.
    std::map<std::string, float> out;
    size_t i = 0;
    while ((i = s.find('"', i)) != std::string::npos) {
        size_t j = s.find('"', i + 1);
        if (j == std::string::npos) break;
        std::string key = s.substr(i + 1, j - i - 1);
        size_t k = s.find_first_not_of(" \t\r\n", j + 1);
        i = j + 1;
        if (k == std::string::npos || s[k] != ':') continue;
        const char* start = s.c_str() + k + 1;
        char* end = nullptr;
        float v = strtof(start, &end);
        if (end != start) { out[key] = v; i = size_t(end - s.c_str()); }
    }
    return out;
}

std::map<std::string, float> LoadTuning() {
    FILE* f = _wfopen(AppDataPath(L"tuning.json").c_str(), L"rb");
    if (!f) return {};
    std::string text;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
    fclose(f);
    return ParseTuning(text);
}

void ApplyTuning(const std::map<std::string, float>& t, LookParams& l, RainParams& p) {
    for (auto& [k, v] : t) {
        if (k == "blurPx") l.blurPx = v;
        else if (k == "fog") l.fog = v;
        else if (k == "slope") l.slope = v;
        else if (k == "refrBase") l.refrBase = v;
        else if (k == "refrK") l.refrK = v;
        else if (k == "bodyGain") l.bodyGain = v;
        else if (k == "rimWidth") l.rimWidth = v;
        else if (k == "spec") l.spec = v;
        else if (k == "specPow") l.specPow = v;
        else if (k == "glow") l.glow = v;
        else if (k == "glowWhite") l.glowWhite = v;
        else if (k == "contactDark") l.contactDark = v;
        else if (k == "trailLo") l.trailLo = v;
        else if (k == "trailHi") l.trailHi = v;
        else if (k == "trailDark") l.trailDark = v;
        else if (k == "trailEdge") l.trailEdge = v;
        else if (k == "wetLife") l.wetLife = v;
        else if (k == "spawnRate") p.spawnRate = v;
        else if (k == "maxDrops") p.maxDrops = int(v);
        else if (k == "minR") p.minR = v;
        else if (k == "maxR") p.maxR = v;
        else if (k == "sizePow") p.sizePow = v;
        else if (k == "slideR") p.slideR = v;
        else if (k == "stopR") p.stopR = v;
        else if (k == "maxSpeed") p.maxSpeed = v;
        else if (k == "slideChance") p.slideChance = v;
        else if (k == "mistRate") p.mistRate = v;
        else if (k == "mistLife") p.mistLife = v;
        else if (k == "mistMaxR") p.mistMaxR = v;
        else if (k == "trailEvap") p.trailEvap = v;
        else if (k == "restEvap") p.restEvap = v;
        else if (k == "trailWidth") p.trailWidth = v;
        else if (k == "beadSpacing") p.beadSpacing = v;
        // "fps" is read by the overlay
    }
}
