#include "audio.h"
#include <mmsystem.h>
#include <algorithm>
#include <cmath>

static float frand(float lo, float hi) { return lo + (hi - lo) * (rand() / (float)RAND_MAX); }

RainSynth::RainSynth(float sampleRate) : sr(sampleRate) {
    thunderClock = 12 + frand(0, 20);
    rolls.reserve(8);
}

void RainSynth::trigger(float freq, float q, float decayMs, float amp) {
    Voice v;
    float w0 = 2 * 3.14159265f * std::min(freq, sr * 0.45f) / sr;
    float alpha = std::sin(w0) / (2 * q);
    float a0 = 1 + alpha;
    v.b0 = alpha / a0;
    v.a1 = -2 * std::cos(w0) / a0;
    v.a2 = (1 - alpha) / a0;
    v.env = 1;
    v.decay = std::exp(-1 / (decayMs * 0.001f * sr));
    float pan = rng.f();
    v.gl = amp * std::sqrt(1 - pan);
    v.gr = amp * std::sqrt(pan);
    voices[nextVoice] = v;
    nextVoice = (nextVoice + 1) % (int)voices.size();
}

void RainSynth::startThunder() {
    thunderT = 0;
    rolls.clear();
    float t = 0;
    int n = 2 + rand() % 4;
    for (int k = 0; k < n; k++) {
        rolls.push_back({t, k == 0 ? frand(0.6f, 1.0f) : frand(0.35f, 0.9f), frand(0.8f, 2.4f)});
        t += frand(0.25f, 1.6f);
    }
    thunderDur = t + 9;
    thunderGain = frand(0.45f, 1.0f);
    thunderCut = 2 * 3.14159265f * frand(70, 140) / sr;
}

void RainSynth::render(float* L, float* R, int n) {
    int lvl = std::clamp(intensity.load(), 0, 2);
    const float patterRate[] = {260, 650, 1500}, dropRate[] = {2.5f, 5, 9};
    float bedAmp = 0.045f + 0.03f * lvl;
    float dt = 1 / sr;
    float hpA = 1 / (1 + 2 * 3.14159265f * 300 / sr);
    float lpK = 1 - std::exp(-2 * 3.14159265f * 5200 / sr);
    float roarK = 1 - std::exp(-2 * 3.14159265f * 350 / sr);
    float tgt = targetGain.load();

    gustTimer -= n * dt;
    if (gustTimer <= 0) { gustTarget = frand(0.7f, 1.15f); gustTimer = frand(2, 6); }
    if (thunderT < 0 && thunderOn.load()) {
        thunderClock -= n * dt;
        if (thunderClock <= 0) { startThunder(); thunderClock = frand(30, 90); }
    }

    for (int i = 0; i < n; i++) {
        gain += (tgt - gain) * 0.00006f;
        gust += (gustTarget - gust) * 0.00002f;
        float l = 0, r = 0;

        // steady wash: pink noise band-limited 300 Hz - 5 kHz
        float wl = white(), wr = white();
        pl[0] = 0.99765f * pl[0] + wl * 0.0990460f; pl[1] = 0.96300f * pl[1] + wl * 0.2965164f; pl[2] = 0.57000f * pl[2] + wl * 1.0526913f;
        pr[0] = 0.99765f * pr[0] + wr * 0.0990460f; pr[1] = 0.96300f * pr[1] + wr * 0.2965164f; pr[2] = 0.57000f * pr[2] + wr * 1.0526913f;
        float pinkL = (pl[0] + pl[1] + pl[2] + wl * 0.1848f) * 0.2f;
        float pinkR = (pr[0] + pr[1] + pr[2] + wr * 0.1848f) * 0.2f;
        float hl = hpA * (hpYl + pinkL - hpXl); hpXl = pinkL; hpYl = hl;
        float hr = hpA * (hpYr + pinkR - hpXr); hpXr = pinkR; hpYr = hr;
        lpl += (hl - lpl) * lpK;
        lpr += (hr - lpr) * lpK;
        l += lpl * bedAmp * gust;
        r += lpr * bedAmp * gust;
        brown = (brown + 0.02f * white()) / 1.02f;  // distant roar
        roarL += (brown * 3 - roarL) * roarK;
        roarR += (brown * 3 - roarR) * roarK * 0.97f;
        l += roarL * 0.05f * gust;
        r += roarR * 0.05f * gust;

        // patter of tiny impacts, and the occasional fat drop on the glass
        if (rng.f() < patterRate[lvl] * gust * dt)
            trigger(rng.f(1800, 9000), rng.f(1.2f, 3.5f), rng.f(0.4f, 2.2f), 0.5f * std::pow(rng.f(), 2.5f) + 0.02f);
        if (rng.f() < dropRate[lvl] * dt)
            trigger(rng.f(700, 2600), rng.f(3, 7), rng.f(5, 22), rng.f(0.15f, 0.55f));
        for (auto& v : voices) {
            if (v.env <= 0.0002f) continue;
            float x = white() * v.env;
            float y = v.b0 * x - v.b0 * v.x2 - v.a1 * v.y1 - v.a2 * v.y2;
            v.x2 = v.x1; v.x1 = x; v.y2 = v.y1; v.y1 = y;
            v.env *= v.decay;
            l += y * v.gl;
            r += y * v.gr;
        }

        // thunder: low rumbling noise with a few rolls
        if (thunderT >= 0) {
            tb = (tb + 0.02f * white()) / 1.02f;
            tl1 += (tb * 4 - tl1) * thunderCut;
            tl2 += (tl1 - tl2) * thunderCut;
            tm1 += (tb * 4 - tm1) * 0.04f;
            tm2 += (tm1 - tm2) * 0.04f;
            float env = 0;
            for (auto& roll : rolls) {
                float x = thunderT - roll.t0;
                if (x > 0) env += roll.amp * (1 - std::exp(-x / 0.3f)) * std::exp(-x / roll.tau);
            }
            float flutter = 0.75f + 0.25f * std::sin(thunderT * 7.3f) * std::sin(thunderT * 2.1f);
            float th = (tl2 * 1.6f + tm2 * 0.35f) * env * flutter * thunderGain;
            l += th;
            r += th * 0.92f;
            thunderT += dt;
            if (thunderT > thunderDur) thunderT = -1;
        }
        L[i] = std::tanh(l * gain * 2.4f) * 0.8f;
        R[i] = std::tanh(r * gain * 2.4f) * 0.8f;
    }
}

void RainAudio::start(int intensity, bool thunder, float volume) {
    stopAt = 0;
    if (!synth) synth = std::make_unique<RainSynth>(48000.0f);
    synth->intensity = intensity;
    synth->thunderOn = thunder;
    synth->targetGain = volume;
    if (running) return;
    if (worker.joinable()) worker.join();
    running = true;
    worker = std::thread([this] {
        const int SR = 48000, FRAMES = 2048, NBUF = 4;
        WAVEFORMATEX wf = {};
        wf.wFormatTag = WAVE_FORMAT_PCM; wf.nChannels = 2; wf.nSamplesPerSec = SR;
        wf.wBitsPerSample = 16; wf.nBlockAlign = 4; wf.nAvgBytesPerSec = SR * 4;
        HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        HWAVEOUT wo = nullptr;
        if (waveOutOpen(&wo, WAVE_MAPPER, &wf, (DWORD_PTR)ev, 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) {
            Log("waveOutOpen failed");
            running = false;
            CloseHandle(ev);
            return;
        }
        std::vector<std::vector<short>> data(NBUF, std::vector<short>(FRAMES * 2));
        std::vector<WAVEHDR> hdr(NBUF);
        std::vector<float> l(FRAMES), r(FRAMES);
        auto fill = [&](int b) {
            synth->render(l.data(), r.data(), FRAMES);
            for (int i = 0; i < FRAMES; i++) {
                data[b][i * 2] = (short)std::clamp(l[i] * 32767.0f, -32768.0f, 32767.0f);
                data[b][i * 2 + 1] = (short)std::clamp(r[i] * 32767.0f, -32768.0f, 32767.0f);
            }
            hdr[b] = {};
            hdr[b].lpData = (LPSTR)data[b].data();
            hdr[b].dwBufferLength = FRAMES * 4;
            waveOutPrepareHeader(wo, &hdr[b], sizeof(WAVEHDR));
            waveOutWrite(wo, &hdr[b], sizeof(WAVEHDR));
        };
        for (int b = 0; b < NBUF; b++) fill(b);
        while (running) {
            WaitForSingleObject(ev, 100);
            DWORD sa = stopAt;
            if (sa && GetTickCount() >= sa) break;
            for (int b = 0; b < NBUF; b++) {
                if (hdr[b].dwFlags & WHDR_DONE) {
                    waveOutUnprepareHeader(wo, &hdr[b], sizeof(WAVEHDR));
                    fill(b);
                }
            }
        }
        waveOutReset(wo);
        for (int b = 0; b < NBUF; b++) waveOutUnprepareHeader(wo, &hdr[b], sizeof(WAVEHDR));
        waveOutClose(wo);
        CloseHandle(ev);
        running = false;
    });
}

void RainAudio::stop(bool immediate) {
    if (!running) { if (worker.joinable()) worker.join(); return; }
    if (synth) synth->targetGain = 0;
    if (immediate) {
        stopAt = GetTickCount();
        if (worker.joinable()) worker.join();
    } else {
        stopAt = GetTickCount() + 800;  // let the volume ramp down first
    }
}
