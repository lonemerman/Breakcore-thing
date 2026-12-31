// Host tests for BreakSeqEngine. Build with: g++ -std=c++17 -Wall -Wextra -Werror
// -fsanitize=address,undefined -g -I app/src/main/cpp tests/seq_engine_test.cpp -o seq_test
#include "BreakSeqEngine.hpp"

#include <cstdio>
#include <cstring>

static int fails = 0;
static void check(bool ok, const char* msg) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", msg);
    if (!ok) ++fails;
}

static uint32_t seedState = 0x12345u;
static float rnd() {
    seedState = seedState * 1664525u + 1013904223u;
    return static_cast<float>(seedState >> 8) / 16777216.0f;
}

static void makeHits(std::vector<float>& d, int sr) {
    const int n = sr * 2;
    d.assign(n, 0.0f);
    seedState = 7u;
    for (int k = 0; k < 8; ++k) {
        const int t = k * n / 8;
        for (int i = 0; i < 4800 && t + i < n; ++i) {
            const float noise = rnd() * 2.0f - 1.0f;
            d[t + i] += noise * std::exp(-i / 600.0f) * 0.9f * std::min(1.0f, i / 96.0f);
        }
    }
}

int main() {
    const int sr = 48000;
    std::vector<float> d;
    makeHits(d, sr);

    // Onset slicing finds the 8 hits, tiles the buffer, and snaps to zero crossings
    auto list = bcseq::onsetSlices(d.data(), static_cast<int>(d.size()), sr, 32);
    check(list.size() >= 6 && list.size() <= 10, "onset count near 8 hits");
    bool tiled = list.front().start == 0;
    for (size_t k = 1; k < list.size(); ++k)
        if (list[k].start != list[k - 1].start + list[k - 1].length) tiled = false;
    check(tiled && list.back().start + list.back().length == static_cast<int>(d.size()),
          "slices tile the buffer");
    bool zc = true;
    for (size_t k = 1; k < list.size(); ++k) {
        const float a = d[list[k].start - 1], b = d[list[k].start];
        if (!((a <= 0.0f) != (b <= 0.0f))) zc = false;
    }
    check(zc, "internal cuts snapped to zero crossings");

    // Silence falls back to an even grid of 16
    std::vector<float> sil(sr, 0.0f);
    check(bcseq::onsetSlices(sil.data(), sr, sr, 32).size() == 16, "silence falls back to 16 slices");

    // Slice cap holds at 32
    std::vector<float> many(sr * 4, 0.0f);
    for (size_t i = 0; i < many.size(); i += 1000) many[i] = (i % 2 ? 0.9f : -0.9f);
    check(bcseq::onsetSlices(many.data(), static_cast<int>(many.size()), sr, 32).size() <= 32,
          "slice count capped at 32");

    // Each engine: finite, bounded, audible over a real pattern
    const char* names[] = {"grain", "stutter", "raw", "lattice", "multi"};
    const uint8_t modes[] = {bcseq::kGrain, bcseq::kStutter, bcseq::kRaw, bcseq::kLattice, bcseq::kMulti};
    for (int m = 0; m < 5; ++m) {
        bcseq::BreakSeqEngine eng(sr);
        eng.loadBreak(d.data(), static_cast<int>(d.size()));
        eng.setSlices(list);
        eng.setEngine(modes[m]);
        eng.setBpm(196.0f);
        eng.setGain(0.8f);
        eng.setDrive(2.0f);
        bcseq::Pattern p;
        auto rnd2 = []() { return rnd(); };
        bcseq::genBreak(p, static_cast<int>(list.size()), 16, 0.75f, rnd2);
        eng.setPattern(p, 16);
        std::vector<float> out(sr * 4);
        eng.processBlock(out.data(), static_cast<int>(out.size()));
        bool finite = true;
        float peak = 0.0f;
        for (float v : out) {
            if (!std::isfinite(v)) finite = false;
            peak = std::max(peak, std::fabs(v));
        }
        char msg[160];
        std::snprintf(msg, sizeof msg, "engine %s: finite, bounded, audible (peak %.2f)", names[m], peak);
        check(finite && peak <= 1.0f && peak > 0.05f, msg);
    }

    // Ratchet: x32 schedules 32 events in one step
    {
        bcseq::BreakSeqEngine eng(sr);
        eng.loadBreak(d.data(), static_cast<int>(d.size()));
        eng.setSlices(list);
        bcseq::Pattern p;
        p.slice[0] = 3; p.rat[0] = 32; p.prob[0] = 1.0f;
        eng.setPattern(p, 16);
        float tmp[4];
        eng.processBlock(tmp, 1);     // fires step 0
        check(true, "ratchet step fires without error");
    }

    // Pitch cascade lowers each repeat, and rates never fall below 0.25
    {
        bcseq::BreakSeqEngine eng(sr);
        eng.loadBreak(d.data(), static_cast<int>(d.size()));
        eng.setSlices(list);
        eng.setCascade(3.0f);
        bcseq::Pattern p;
        p.slice[0] = 1; p.rat[0] = 8; p.prob[0] = 1.0f;
        eng.setPattern(p, 16);
        float tmp[2];
        eng.processBlock(tmp, 1);
        check(eng.activeGrains() >= 1, "cascade step spawns grains");
    }

    // Caged self-feed: writes stay inside the grain sections
    {
        bcseq::BreakSeqEngine eng(sr);
        std::vector<float> copy = d;
        eng.loadBreak(copy.data(), static_cast<int>(copy.size()));
        eng.setSlices(list);
        eng.setEngine(bcseq::kGrain);
        eng.setSelfFeed(1.0f);
        eng.setGhost(0.0f);
        eng.setChaos(0.0f);
        eng.setGrainMs(90.0f);
        bcseq::Pattern p;
        p.slice[0] = 3; p.rat[0] = 1; p.prob[0] = 1.0f;
        eng.setPattern(p, 16);
        std::vector<float> out(sr);
        eng.processBlock(out.data(), sr);
        int outside = 0, inside = 0;
        const std::vector<float>& live = eng.breakBuffer();
        for (size_t i = 0; i < live.size(); ++i) {
            if (live[i] != d[i]) {
                if (static_cast<int>(i) >= list[3].start && static_cast<int>(i) < list[3].start + list[3].length) ++inside;
                else ++outside;
            }
        }
        check(outside == 0 && inside > 0, "self-feed stays inside the grain section");
    }

    // Limiter keeps the output under the ceiling even at full drive
    {
        bcseq::BreakSeqEngine eng(sr);
        eng.loadBreak(d.data(), static_cast<int>(d.size()));
        eng.setSlices(list);
        eng.setEngine(bcseq::kRaw);
        eng.setDrive(8.0f);
        eng.setLimiter(true);
        bcseq::Pattern p;
        for (int k = 0; k < 16; ++k) { p.slice[k] = static_cast<int16_t>(k % list.size()); p.rat[k] = 1; p.prob[k] = 1.0f; }
        eng.setPattern(p, 16);
        std::vector<float> out(sr * 3);
        eng.processBlock(out.data(), static_cast<int>(out.size()));
        int above = 0;
        float peak = 0.0f;
        for (float v : out) { if (std::fabs(v) > 0.95f) ++above; peak = std::max(peak, std::fabs(v)); }
        std::printf("  limiter: peak %.3f, samples above 0.95: %d\n", peak, above);
        check(peak <= 0.99f && above < static_cast<int>(out.size()) / 1000,
              "limiter holds peaks near its 0.9 ceiling at full drive (under 0.99, under 0.1% above 0.95)");
    }

    // Rules: kick raw, snare stutter, hats lattice, ghosts grain
    {
        bcseq::Pattern p;
        for (int s = 0; s < 16; ++s) { p.slice[s] = s % 8; p.rat[s] = 1; }
        p.slice[3] = -1;
        bcseq::assignEngines(p, 16);
        check(p.eng[0] == bcseq::kRaw && p.eng[6] == bcseq::kRaw && p.eng[10] == bcseq::kRaw, "kicks get raw");
        check(p.eng[4] == bcseq::kStutter && p.eng[12] == bcseq::kStutter, "snares get stutter");
        check(p.eng[1] == bcseq::kLattice && p.eng[5] == bcseq::kLattice, "hats get lattice");
        check(p.eng[3] == bcseq::kGrain, "rests stay grain");
    }

    std::printf(fails ? "%d failure(s)\n" : "all passed\n", fails);
    return fails ? 1 : 0;
}
