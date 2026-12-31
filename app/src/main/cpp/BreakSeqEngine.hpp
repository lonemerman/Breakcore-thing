// BreakSeqEngine: slice sequencer with Grain, Stutter, Raw and Lattice engines,
// per-step (Multi) engine selection, cross-stitched engine changes, ratchets,
// pitch cascade, escalating rolls, caged self-feed, crush, drive (hard or rounded),
// and a peak limiter. Port of the browser prototype (breakcore_seq.html).
//
// Single-threaded: call setters and processBlock from the same thread, or
// serialise them with a lock (the JNI layer does this).
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace bcseq {

enum EngineId : uint8_t { kGrain = 0, kStutter = 1, kRaw = 2, kLattice = 3 };
constexpr uint8_t kMulti = 4;           // engine-mode value: take each step's engine from the pattern

struct Slice { int start; int length; };

struct Pattern {
    std::array<int16_t, 32> slice{};
    std::array<uint8_t, 32> rat{};
    std::array<uint8_t, 32> rev{};
    std::array<float, 32> prob{};
    std::array<uint8_t, 32> eng{};
    Pattern() {
        slice.fill(-1);
        rat.fill(1);
        prob.fill(1.0f);
        rev.fill(0);
        eng.fill(0);
    }
};

inline float clampf(float x, float lo, float hi) { return x < lo ? lo : (x > hi ? hi : x); }

// Linear below 0.7, rounds smoothly to +/-1 above it.
inline float softKnee(float x) {
    const float a = std::fabs(x);
    if (a <= 0.7f) return x;
    const float y = 0.7f + 0.3f * std::tanh((a - 0.7f) / 0.3f);
    return x < 0.0f ? -y : y;
}

// Equal slices, used as a fallback and for the even grids.
inline std::vector<Slice> equalSlices(int n, int count) {
    std::vector<Slice> out;
    if (n <= 0 || count <= 0) return out;
    const int L = n / count;
    for (int i = 0; i < count; ++i) out.push_back({i * L, L});
    return out;
}

// Onset (transient) slicing: 5 ms envelope, positive flux above 3x the mean,
// 30 ms minimum gap, cuts snapped to zero crossings within 2 ms, capped at maxN.
inline std::vector<Slice> onsetSlices(const float* data, int n, int sr, int maxN) {
    const int hop = std::max(1, static_cast<int>(std::lround(sr * 0.005)));
    const int frames = n / hop;
    if (frames < 8) return equalSlices(n, 16);

    std::vector<float> env(frames), flux(frames, 0.0f);
    for (int f = 0; f < frames; ++f) {
        float a = 0.0f;
        const int s = f * hop;
        for (int i = 0; i < hop; ++i) a += std::fabs(data[s + i]);
        env[f] = a / static_cast<float>(hop);
    }
    double sum = 0.0;
    for (int f = 1; f < frames; ++f) {
        flux[f] = std::max(0.0f, env[f] - env[f - 1]);
        sum += flux[f];
    }
    const float thr = static_cast<float>(sum / frames) * 3.0f + 1e-4f;
    const int minGap = 6;

    struct Peak { int frame; float strength; };
    std::vector<Peak> peaks;
    for (int f = 1; f < frames - 1; ++f) {
        if (flux[f] > thr && flux[f] >= flux[f - 1] && flux[f] >= flux[f + 1]) {
            if (!peaks.empty() && f - peaks.back().frame < minGap) {
                if (flux[f] > peaks.back().strength) peaks.back() = {f, flux[f]};
            } else {
                peaks.push_back({f, flux[f]});
            }
        }
    }
    if (static_cast<int>(peaks.size()) > maxN - 1) {          // leave room for the slice at sample 0
        std::sort(peaks.begin(), peaks.end(),
                  [](const Peak& a, const Peak& b) { return a.strength > b.strength; });
        peaks.resize(maxN - 1);
        std::sort(peaks.begin(), peaks.end(),
                  [](const Peak& a, const Peak& b) { return a.frame < b.frame; });
    }

    const int win = std::max(1, static_cast<int>(std::lround(sr * 0.002)));
    std::vector<int> starts{0};
    for (const Peak& pk : peaks) {
        int at = pk.frame * hop, best = -1;
        for (int j = std::max(0, at - win); j < std::min(n - 1, at + win); ++j) {
            if ((data[j] <= 0.0f) != (data[j + 1] <= 0.0f)) {
                if (best < 0 || std::abs(j + 1 - at) < std::abs(best - at)) best = j + 1;
            }
        }
        if (best >= 0) at = best;
        if (at > starts.back() + 64) starts.push_back(at);
    }
    std::vector<Slice> list;
    for (size_t k = 0; k < starts.size(); ++k) {
        const int s = starts[k];
        const int e = k + 1 < starts.size() ? starts[k + 1] : n;
        if (e - s >= 2) list.push_back({s, e - s});
    }
    return list.size() >= 2 ? list : equalSlices(n, 16);
}

// Engine rules: kick = raw, snare and fills = stutter, off-beat hats = lattice, ghosts = grain.
inline void assignEngines(Pattern& p, int len) {
    for (int s = 0; s < len; ++s) {
        const int t = s % 16;
        uint8_t e = kGrain;
        if (p.slice[s] < 0) e = kGrain;
        else if (t == 0 || t == 6 || t == 10) e = kRaw;
        else if (t == 4 || t == 12) e = kStutter;
        else if (t % 2 == 1) e = kLattice;
        if (s >= len - 4 && p.slice[s] >= 0) e = kStutter;
        if (p.rat[s] >= 8 && p.slice[s] >= 0) e = kStutter;
        p.eng[s] = e;
    }
}

// Pattern generators. `rnd` returns a uniform value in [0, 1).
template <typename Rnd>
inline void genBreak(Pattern& p, int nS, int len, float density, Rnd&& rnd) {
    static const int kRats[] = {2, 2, 4, 4, 8, 8, 16, 32};
    p = Pattern();
    for (int s = 0; s < len; ++s) {
        const int t = s % 16;
        const bool lastBar = (s / 16) == ((len - 1) / 16);
        int sl = -1, rat = 1;
        float prob = 0.7f + 0.3f * static_cast<float>(rnd());
        if (t == 0 || t == 6 || t == 10 || t == 4 || t == 12) {
            sl = (t * nS) / 16;
            if (t == 0 || t == 6 || t == 10) prob = 1.0f;
        } else if (t % 2 == 1 && rnd() < 0.5f * density) {
            sl = static_cast<int>(rnd() * nS);
        }
        if (sl < 0 && rnd() < density * 0.22f) sl = static_cast<int>(rnd() * nS);
        if (sl >= 0 && rnd() < density * 0.3f) rat = kRats[static_cast<int>(rnd() * 8)];
        if (lastBar && s >= len - 4 && rnd() < 0.8f) {
            sl = static_cast<int>(rnd() * nS);
            rat = rnd() < 0.5f ? 16 : 32;
        }
        p.slice[s] = static_cast<int16_t>(sl);
        p.rat[s] = static_cast<uint8_t>(rat);
        p.rev[s] = rnd() < 0.08f ? 1 : 0;
        p.prob[s] = prob;
    }
    assignEngines(p, len);
}

class BreakSeqEngine {
public:
    static constexpr int kGrainPool = 128;

    explicit BreakSeqEngine(int sampleRate) : sr_(sampleRate) {
        for (int i = 0; i <= 1024; ++i)
            hann_[i] = 0.5f - 0.5f * std::cos(2.0f * 3.14159265358979f * i / 1024.0f);
        grains_.resize(kGrainPool);
        events_.reserve(512);
        setEqualGrid(16);
    }

    // ---- Break and slices ----
    void loadBreak(const float* data, int n) {
        buf_.assign(data, data + n);
        setEqualGrid(nSlices_);
    }
    void setEqualGrid(int count) {
        nSlices_ = std::max(1, count);
        slices_ = equalSlices(static_cast<int>(buf_.size()), nSlices_);
        resetClock();
    }
    void setSlices(const std::vector<Slice>& list) {
        slices_ = list;
        if (slices_.empty()) slices_ = equalSlices(static_cast<int>(buf_.size()), 16);
        resetClock();
    }
    int numSlices() const { return static_cast<int>(slices_.size()); }
    const std::vector<float>& breakBuffer() const { return buf_; }

    // ---- Pattern ----
    void setPattern(const Pattern& p, int len) {
        pat_ = p;
        len_ = std::max(4, std::min(32, len));
    }
    const Pattern& pattern() const { return pat_; }
    int length() const { return len_; }
    int currentStep() const { return shownStep_; }

    // ---- Settings ----
    void setBpm(float bpm) { bpm_ = std::max(60.0f, bpm); }
    void setEngine(uint8_t mode) { mode_ = mode; }          // 0..3 or kMulti
    void setGrainMs(float ms) { grainMs_ = std::max(1.0f, ms); }
    void setChaos(float c) { chaos_ = clampf(c, 0.0f, 1.0f); }
    void setGhost(float g) { ghost_ = clampf(g, 0.0f, 1.0f); }
    void setRevProb(float r) { revProb_ = clampf(r, 0.0f, 0.5f); }
    void setPitchRange(float semis) { pitchRange_ = clampf(semis, 0.0f, 12.0f); }
    void setCascade(float semis) { cascade_ = clampf(semis, 0.0f, 3.0f); }
    void setEscalate(float e) { escalate_ = clampf(e, 0.0f, 1.0f); }
    void setSelfFeed(float f) { selfFeed_ = clampf(f, 0.0f, 1.0f); }
    void setStitchLen(int n) { stitchLen_ = std::max(0, std::min(512, n)); }
    void setLatticeK(int k) { latticeK_ = std::max(2, std::min(8, k)); }

    // Destruction stage, applied after the sequencer.
    void setGain(float g) { gain_ = clampf(g, 0.0f, 1.2f); }
    void setCrush(float c) { crush_ = clampf(c, 0.0f, 1.0f); }
    void setDrive(float d) { drive_ = clampf(d, 1.0f, 8.0f); }
    void setRoundPeaks(bool on) { round_ = on; }
    void setLimiter(bool on) { limit_ = on; }

    int activeGrains() const {
        int n = 0;
        for (const Grain& g : grains_) n += g.on ? 1 : 0;
        return n;
    }

    // Renders `frames` mono samples into `out`.
    void processBlock(float* out, int frames) {
        for (int i = 0; i < frames; ++i) {
            stepChaos(1.0 / sr_);
            if (static_cast<double>(sc_) >= nextT_) fireStep();

            for (size_t e = events_.size(); e-- > 0;) {
                if (events_[e].t <= static_cast<double>(sc_)) {
                    spawn(events_[e]);
                    events_[e] = events_.back();
                    events_.pop_back();
                }
            }

            float acc = 0.0f;
            for (Grain& g : grains_) {
                if (!g.on) continue;
                if (g.delay > 0) { --g.delay; continue; }
                const float v = readGrain(g);
                acc += v;
                if (selfFeed_ > 0.0f && !buf_.empty()) {          // feedback caged to the grain's source position
                    const double raw = g.dir > 0 ? g.base + g.pos : g.base + g.len - 1 - g.pos;
                    const int idx = std::min(static_cast<int>(buf_.size()) - 1,
                                             std::max(0, static_cast<int>(std::floor(raw))));
                    const float a = selfFeed_ * 0.01f;
                    buf_[idx] = clampf(buf_[idx] * (1.0f - a) + v * a, -0.95f, 0.95f);
                }
                g.pos += g.rate;
                if (g.pos >= g.len) g.on = false;
            }
            // Bus leveller: when several engines sum past 0.9, duck the whole bus
            // (fast attack, slow release) instead of hard-clipping the sum.
            float s = acc * 0.8f;
            const float ba = std::fabs(s);
            busEnv_ = ba > busEnv_ ? ba : busEnv_ * 0.9995f;
            const float bt = busEnv_ > 0.9f ? 0.9f / busEnv_ : 1.0f;
            busGr_ += (bt - busGr_) * (bt < busGr_ ? 0.2f : 0.0002f);
            s = clampf(s * busGr_, -1.0f, 1.0f);
            s = destroy(s * gain_);
            out[i] = s;
            ++sc_;
        }
    }

private:
    struct Grain {
        bool on = false;
        int base = 0, len = 1, delay = 0, stitch = 0;
        double pos = 0.0;                    // fractional: pitch changes the read rate
        double rate = 1.0;
        int dir = 1;
        float amp = 1.0f;
        uint8_t eng = kGrain;
    };
    struct Event {
        double t;
        int slice;
        bool rev;
        uint8_t eng;
        bool stitch;
        float amp;
        double rate;
    };

    void resetClock() {
        sc_ = 0;
        nextT_ = 0.0;
        step_ = 0;
        events_.clear();
        for (Grain& g : grains_) g.on = false;
        hasLast_ = false;
    }

    double stepLen() const { return sr_ * 60.0 / bpm_ / 4.0; }

    uint32_t nextRand() {
        rng_ ^= rng_ << 13;
        rng_ ^= rng_ >> 17;
        rng_ ^= rng_ << 5;
        return rng_;
    }
    float rand01() { return static_cast<float>(nextRand()) / 4294967296.0f; }

    // Rossler chaos, Euler substeps of 5 ms. Drives ghost hits and chaos jumps.
    void stepChaos(double dt) {
        const double adv = dt * 2.0;
        const int n = std::max(1, static_cast<int>(std::ceil(adv / 0.005)));
        const double hh = adv / n;
        double x = rx_, y = ry_, z = rz_;
        for (int k = 0; k < n; ++k) {
            const double dx = -y - z, dy = x + 0.2 * y, dz = 0.2 + z * (x - 5.7);
            x += hh * dx; y += hh * dy; z += hh * dz;
        }
        if (!std::isfinite(x + y + z)) { x = 0.1; y = 0.0; z = 0.1; }
        rx_ = x; ry_ = y; rz_ = z;
        chaosVal_ = static_cast<float>(std::max(-1.0, std::min(1.0, x / 8.0)));
    }

    uint8_t engineForStep(uint8_t slot) const {
        if (mode_ == kMulti) return static_cast<uint8_t>(pat_.eng[slot] % 4);
        return mode_ % 4;
    }

    void fireStep() {
        const int s = step_;
        const double sl = stepLen();
        const int nS = numSlices();
        if (nS <= 0) {                       // no slices loaded yet: keep the clock running
            shownStep_ = s;
            step_ = (s + 1) % len_;
            nextT_ += sl;
            return;
        }
        int slice = pat_.slice[s];
        const float chaosMod = 0.5f + 0.5f * chaosVal_;
        if (slice < 0 && ghost_ > 0.0f && rand01() < ghost_ * 0.5f * chaosMod)
            slice = static_cast<int>(rand01() * nS);
        if (slice >= 0 && rand01() > pat_.prob[s]) slice = -1;
        if (slice >= 0 && chaos_ > 0.0f && rand01() < chaos_ * 0.15f * chaosMod)
            slice = static_cast<int>(rand01() * nS);

        if (slice >= 0) {
            int rat = std::max(1, static_cast<int>(pat_.rat[s]));
            const int idx = s - (len_ - 4) + 1;
            if (escalate_ > 0.0f && idx >= 1 && idx <= 4) {
                const int e = std::min(5, static_cast<int>(std::lround(idx * escalate_ * 1.2f)));
                rat = std::max(rat, 1 << e);
            }
            const bool rev = pat_.rev[s] != 0 || rand01() < revProb_;
            const int sIdx = slice % nS;
            const uint8_t eIdx = engineForStep(static_cast<uint8_t>(s));
            const bool stitch = hasLast_ && eIdx != lastEng_;
            lastEng_ = eIdx;
            hasLast_ = true;
            for (int k = 0; k < rat; ++k) {
                Event ev{};
                ev.t = nextT_ + k * sl / rat;
                ev.slice = sIdx;
                ev.rev = rev;
                ev.eng = eIdx;
                ev.stitch = stitch && k == 0;
                ev.amp = k == 0 ? 1.0f : 0.55f;
                ev.rate = cascade_ > 0.0f
                              ? std::max(0.25, std::pow(2.0, -k * cascade_ / 12.0))
                              : 1.0;
                events_.push_back(ev);
            }
        }
        shownStep_ = s;
        step_ = (s + 1) % len_;
        nextT_ += sl;
    }

    Grain& allocGrain() {
        Grain* best = nullptr;
        float bestP = -1.0f;
        for (Grain& g : grains_) {
            if (!g.on) return g;
            const float p = static_cast<float>(g.pos / g.len);
            if (p > bestP) { bestP = p; best = &g; }
        }
        return *best;                       // pool full: steal the grain nearest its end
    }

    int grainLength(uint8_t eng, const Slice& st) const {
        if (eng == kRaw) return st.length;
        const int want = static_cast<int>(std::lround(grainMs_ * sr_ / 1000.0f));
        return std::max(4, std::min(st.length, want));
    }

    void spawn(const Event& ev) {
        if (ev.slice < 0 || ev.slice >= numSlices()) return;
        const Slice st = slices_[ev.slice];
        if (st.length < 2) return;
        if (ev.eng == kLattice) { spawnLattice(ev, st); return; }
        Grain& g = allocGrain();
        const int glen = grainLength(ev.eng, st);
        g.on = true;
        g.len = glen;
        g.pos = 0.0;
        g.delay = 0;
        g.eng = ev.eng;
        g.stitch = ev.stitch ? stitchLen_ : 0;
        g.dir = ev.rev ? -1 : 1;
        g.base = ev.rev ? st.start + st.length - glen : st.start;
        g.rate = pitchRange_ > 0.0f
                     ? std::pow(2.0, pitchRange_ * (rand01() * 2.0f - 1.0f) / 12.0)
                     : 1.0;
        g.rate *= ev.rate;
        g.amp = ev.amp;
    }

    // Lattice: K overlapping Hann buffers, staggered by hop = glen / K.
    void spawnLattice(const Event& ev, const Slice& st) {
        const int K = latticeK_;
        const int glen = grainLength(kGrain, st);
        const int hop = std::max(1, glen / K);
        for (int i = 0; i < K; ++i) {
            Grain& g = allocGrain();
            g.on = true;
            g.len = glen;
            g.pos = 0.0;
            g.delay = i * hop;
            g.eng = kLattice;
            g.stitch = ev.stitch ? stitchLen_ : 0;
            g.dir = ev.rev ? -1 : 1;
            g.base = ev.rev ? st.start + st.length - glen : st.start;
            g.rate = 1.0;
            g.amp = ev.amp * 2.0f / K;
        }
    }

    float readGrain(const Grain& g) const {
        const double idxD = g.dir > 0 ? g.base + g.pos : g.base + g.len - 1 - g.pos;
        const int i = static_cast<int>(std::floor(idxD));
        const float f = static_cast<float>(idxD - i);
        const int last = static_cast<int>(buf_.size()) - 1;
        const float x0 = buf_[std::max(0, std::min(last, i))];
        const float x1 = buf_[std::max(0, std::min(last, i + 1))];
        const bool hard = g.eng == kStutter || g.eng == kRaw;
        const float edge = 32.0f;
        float w;
        if (hard) {
            w = std::min(1.0f, std::min(static_cast<float>(g.pos) / edge, static_cast<float>(g.len - g.pos) / edge));
        } else {
            const int hi = std::min(1024, static_cast<int>(g.pos / g.len * 1024.0));
            w = hann_[hi];
        }
        if (g.stitch > 0 && g.pos < g.stitch) w *= static_cast<float>(g.pos / g.stitch);
        return (x0 + (x1 - x0) * f) * w * g.amp;
    }

    // Crush, drive (hard or rounded), then the peak limiter.
    float destroy(float s) {
        if (crush_ > 0.0f) {
            const float bits = std::max(6.0f, 16.0f - crush_ * 10.0f);
            const float levels = std::pow(2.0f, bits - 1.0f);
            const int hold = 1 + static_cast<int>(crush_ * 3.0f);
            if (--holdCnt_ <= 0) {
                holdVal_ = std::round(s * levels) / levels;
                holdCnt_ = hold;
            }
            s = holdVal_;
        }
        s = round_ ? softKnee(s * drive_) : clampf(s * drive_, -1.0f, 1.0f);
        if (limit_) {
            const float a = std::fabs(s);
            env_ = a > env_ ? a : env_ * 0.9995f;
            const float target = env_ > 0.9f ? 0.9f / env_ : 1.0f;
            gr_ += (target - gr_) * (target < gr_ ? 0.2f : 0.0002f);   // fast attack, slow release
            s *= gr_;
        }
        return clampf(s, -1.0f, 1.0f);
    }

    int sr_;
    std::vector<float> buf_;
    std::vector<Slice> slices_;
    Pattern pat_;
    int len_ = 16;
    uint8_t mode_ = kGrain;
    float bpm_ = 180.0f;
    float grainMs_ = 90.0f;
    float chaos_ = 0.3f, ghost_ = 0.2f, revProb_ = 0.08f, pitchRange_ = 0.0f;
    float cascade_ = 0.0f, escalate_ = 0.0f, selfFeed_ = 0.0f;
    int stitchLen_ = 64, latticeK_ = 4, nSlices_ = 16;
    float gain_ = 0.8f, crush_ = 0.0f, drive_ = 1.0f;
    bool round_ = false, limit_ = true;

    std::array<float, 1025> hann_{};
    std::vector<Grain> grains_;
    std::vector<Event> events_;
    int64_t sc_ = 0;
    double nextT_ = 0.0;
    int step_ = 0, shownStep_ = -1;
    uint8_t lastEng_ = 0;
    bool hasLast_ = false;
    uint32_t rng_ = 0x2545F491u;
    double rx_ = 0.1, ry_ = 0.0, rz_ = 0.1;
    float chaosVal_ = 0.0f;
    int holdCnt_ = 0;
    float holdVal_ = 0.0f;
    float busEnv_ = 0.0f, busGr_ = 1.0f;
    float env_ = 0.0f, gr_ = 1.0f;
};

}  // namespace bcseq
