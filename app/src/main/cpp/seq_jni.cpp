// seq_jni.cpp
// JNI bridge and AAudio stream for com.example.breakcore6d.SeqNative (the sequencer).
// Separate from breakcore_jni.cpp, which still serves the 6D performance screen.
//
// Locking: the control thread takes gSeqMutex with a blocking lock. The AAudio callback
// only try_locks it and writes silence if the lock is busy, as in breakcore_jni.cpp.

#include <jni.h>
#include <aaudio/AAudio.h>
#include <android/log.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <random>
#include <vector>

#include "BreakSeqEngine.hpp"
#include "BreakResampler.hpp"   // BreakAudioIo::parseWavBytes
#include "synth74.hpp"

namespace {

constexpr const char* kTag = "SeqNative";
constexpr int kSampleRate = 48000;

std::mutex gSeqMutex;
std::unique_ptr<bcseq::BreakSeqEngine> gSeq = std::make_unique<bcseq::BreakSeqEngine>(kSampleRate);
bcseq::Pattern gPattern;                       // guarded by gSeqMutex
int gLen = 16;
int gNSlices = 16;
std::mt19937 gRng{20261231u};

AAudioStream* gStream = nullptr;               // guarded by gSeqMutex
std::atomic<bool> gPlaying{false};
std::atomic<float> gPeak{0.0f};                // peak of the last block, published by the audio thread
std::atomic<int> gStep{-1};
std::atomic<int> gGrains{0};

void applyPattern() {                          // caller holds gSeqMutex
    gSeq->setPattern(gPattern, gLen);
}

aaudio_data_callback_result_t onAudio(AAudioStream*, void*, void* audioData, int32_t numFrames) {
    auto* out = static_cast<float*>(audioData);
    const auto frames = static_cast<int>(numFrames);

    std::unique_lock<std::mutex> lock(gSeqMutex, std::try_to_lock);
    if (!lock.owns_lock() || !gPlaying.load(std::memory_order_acquire)) {
        std::memset(out, 0, sizeof(float) * frames);
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }
    gSeq->processBlock(out, frames);

    float peak = 0.0f;
    for (int i = 0; i < frames; ++i) peak = std::max(peak, std::fabs(out[i]));
    gPeak.store(peak, std::memory_order_relaxed);
    gStep.store(gSeq->currentStep(), std::memory_order_relaxed);
    gGrains.store(gSeq->activeGrains(), std::memory_order_relaxed);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

void onAudioError(AAudioStream*, void*, aaudio_result_t err) {
    __android_log_print(ANDROID_LOG_ERROR, kTag, "AAudio error %d", static_cast<int>(err));
    gPlaying.store(false, std::memory_order_release);
}

}  // namespace

extern "C" {

JNIEXPORT jboolean JNICALL
Java_com_example_breakcore6d_SeqNative_startSeq(JNIEnv*, jobject) {
    std::lock_guard<std::mutex> lock(gSeqMutex);
    if (gStream) {
        gPlaying.store(true, std::memory_order_release);
        return JNI_TRUE;
    }
    AAudioStreamBuilder* builder = nullptr;
    if (AAudio_createStreamBuilder(&builder) != AAUDIO_OK) return JNI_FALSE;
    AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setSharingMode(builder, AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setPerformanceMode(builder, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_FLOAT);
    AAudioStreamBuilder_setChannelCount(builder, 1);
    AAudioStreamBuilder_setSampleRate(builder, kSampleRate);
    AAudioStreamBuilder_setDataCallback(builder, onAudio, nullptr);
    AAudioStreamBuilder_setErrorCallback(builder, onAudioError, nullptr);
    const aaudio_result_t opened = AAudioStreamBuilder_openStream(builder, &gStream);
    AAudioStreamBuilder_delete(builder);
    if (opened != AAUDIO_OK || !gStream) return JNI_FALSE;
    if (AAudioStream_getSampleRate(gStream) != kSampleRate)
        __android_log_print(ANDROID_LOG_WARN, kTag, "device rate differs from %d", kSampleRate);
    gPlaying.store(true, std::memory_order_release);
    return AAudioStream_requestStart(gStream) == AAUDIO_OK ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_example_breakcore6d_SeqNative_stopSeq(JNIEnv*, jobject) {
    AAudioStream* toClose = nullptr;
    {
        std::lock_guard<std::mutex> lock(gSeqMutex);
        gPlaying.store(false, std::memory_order_release);
        toClose = gStream;
        gStream = nullptr;
    }
    if (toClose) {
        AAudioStream_requestStop(toClose);
        AAudioStream_close(toClose);
    }
}

JNIEXPORT void JNICALL
Java_com_example_breakcore6d_SeqNative_loadSynthBreak(JNIEnv*, jobject) {
    std::lock_guard<std::mutex> lock(gSeqMutex);
    gSeq->loadBreak(synth74.monoSamples.data(), static_cast<int>(synth74.monoSamples.size()));
    gSeq->setEqualGrid(gNSlices);
    applyPattern();
}

JNIEXPORT jboolean JNICALL
Java_com_example_breakcore6d_SeqNative_loadWavBytes(JNIEnv* env, jobject, jbyteArray bytes) {
    const jsize n = env->GetArrayLength(bytes);
    std::vector<std::uint8_t> raw(static_cast<std::size_t>(n));
    env->GetByteArrayRegion(bytes, 0, n, reinterpret_cast<jbyte*>(raw.data()));
    BreakAudioIo::LoadedBreak loaded;
    if (!BreakAudioIo::parseWavBytes(raw.data(), raw.size(), kSampleRate, loaded)) return JNI_FALSE;
    std::lock_guard<std::mutex> lock(gSeqMutex);
    gSeq->loadBreak(loaded.monoSamples.data(), static_cast<int>(loaded.monoSamples.size()));
    gSeq->setEqualGrid(gNSlices);
    applyPattern();
    return JNI_TRUE;
}

// count: 8, 16 or 32 equal slices
JNIEXPORT void JNICALL
Java_com_example_breakcore6d_SeqNative_setEqualSlices(JNIEnv*, jobject, jint count) {
    std::lock_guard<std::mutex> lock(gSeqMutex);
    gNSlices = count;
    gSeq->setEqualGrid(count);
    applyPattern();
}

// Onset cut: returns the number of slices found (at most maxSlices).
JNIEXPORT jint JNICALL
Java_com_example_breakcore6d_SeqNative_onsetCut(JNIEnv*, jobject, jint maxSlices) {
    std::lock_guard<std::mutex> lock(gSeqMutex);
    const auto list = bcseq::onsetSlices(gSeq->breakBuffer().data(),
                                         static_cast<int>(gSeq->breakBuffer().size()),
                                         kSampleRate, maxSlices);
    gSeq->setSlices(list);
    gNSlices = static_cast<int>(list.size());
    applyPattern();
    return static_cast<jint>(list.size());
}

// New break from the generator rules, with the engine rules applied.
JNIEXPORT void JNICALL
Java_com_example_breakcore6d_SeqNative_generate(JNIEnv*, jobject, jfloat density) {
    std::lock_guard<std::mutex> lock(gSeqMutex);
    std::uniform_real_distribution<float> uni(0.0f, 1.0f);
    auto rnd = [&]() { return uni(gRng); };
    bcseq::genBreak(gPattern, gSeq->numSlices(), gLen, density, rnd);
    applyPattern();
}

JNIEXPORT void JNICALL
Java_com_example_breakcore6d_SeqNative_applyRules(JNIEnv*, jobject) {
    std::lock_guard<std::mutex> lock(gSeqMutex);
    bcseq::assignEngines(gPattern, gLen);
    applyPattern();
}

JNIEXPORT void JNICALL
Java_com_example_breakcore6d_SeqNative_mutate(JNIEnv*, jobject, jfloat amount) {
    std::lock_guard<std::mutex> lock(gSeqMutex);
    std::uniform_real_distribution<float> uni(0.0f, 1.0f);
    const int nS = gSeq->numSlices();
    for (int s = 0; s < gLen; ++s) {
        if (uni(gRng) >= amount) continue;
        const float op = uni(gRng);
        if (op < 0.4f) gPattern.slice[s] = uni(gRng) < 0.2f ? -1 : static_cast<int16_t>(uni(gRng) * nS);
        else if (op < 0.8f) gPattern.rat[s] = static_cast<uint8_t>(1 << static_cast<int>(uni(gRng) * 6));
        else gPattern.rev[s] = gPattern.rev[s] ? 0 : 1;
    }
    applyPattern();
}

JNIEXPORT void JNICALL
Java_com_example_breakcore6d_SeqNative_fill(JNIEnv*, jobject) {
    std::lock_guard<std::mutex> lock(gSeqMutex);
    std::uniform_real_distribution<float> uni(0.0f, 1.0f);
    const int nS = gSeq->numSlices();
    for (int s = std::max(0, gLen - 4); s < gLen; ++s) {
        gPattern.slice[s] = static_cast<int16_t>(uni(gRng) * nS);
        gPattern.rat[s] = uni(gRng) < 0.5f ? 16 : 32;
        gPattern.prob[s] = 1.0f;
    }
    applyPattern();
}

JNIEXPORT void JNICALL
Java_com_example_breakcore6d_SeqNative_clearPattern(JNIEnv*, jobject) {
    std::lock_guard<std::mutex> lock(gSeqMutex);
    gPattern = bcseq::Pattern();
    applyPattern();
}

// Per-step edit. Fields: slice (-1 off), rat (1..32), rev (0/1), prob (0..1), eng (0..3).
JNIEXPORT void JNICALL
Java_com_example_breakcore6d_SeqNative_setStep(JNIEnv*, jobject, jint s, jint slice, jint rat,
                                               jint rev, jfloat prob, jint eng) {
    if (s < 0 || s >= 32) return;
    std::lock_guard<std::mutex> lock(gSeqMutex);
    gPattern.slice[s] = static_cast<int16_t>(slice);
    gPattern.rat[s] = static_cast<uint8_t>(rat);
    gPattern.rev[s] = rev ? 1 : 0;
    gPattern.prob[s] = prob;
    gPattern.eng[s] = static_cast<uint8_t>(eng & 3);
    applyPattern();
}

JNIEXPORT void JNICALL
Java_com_example_breakcore6d_SeqNative_setLength(JNIEnv*, jobject, jint len) {
    std::lock_guard<std::mutex> lock(gSeqMutex);
    gLen = len;
    applyPattern();
}

// Packs the pattern for the UI: slice[32], rat[32], rev[32], eng[32], then len, step.
JNIEXPORT void JNICALL
Java_com_example_breakcore6d_SeqNative_getPattern(JNIEnv* env, jobject, jintArray outArr) {
    std::lock_guard<std::mutex> lock(gSeqMutex);
    jint buf[130];
    for (int i = 0; i < 32; ++i) {
        buf[i] = gPattern.slice[i];
        buf[32 + i] = gPattern.rat[i];
        buf[64 + i] = gPattern.rev[i];
        buf[96 + i] = gPattern.eng[i];
    }
    buf[128] = gLen;
    buf[129] = gStep.load(std::memory_order_relaxed);
    env->SetIntArrayRegion(outArr, 0, 130, buf);
}

// Settings by key:
//  0 bpm   1 grainMs   2 chaos   3 ghost   4 revProb   5 pitchRange   6 cascade
//  7 escalate   8 selfFeed   9 stitchLen   10 latticeK   11 gain   12 crush   13 drive
//  14 roundPeaks (0/1)   15 limiter (0/1)   16 engine (0 grain, 1 stutter, 2 raw, 3 lattice, 4 multi)
JNIEXPORT void JNICALL
Java_com_example_breakcore6d_SeqNative_setParam(JNIEnv*, jobject, jint key, jfloat v) {
    std::lock_guard<std::mutex> lock(gSeqMutex);
    switch (key) {
        case 0: gSeq->setBpm(v); break;
        case 1: gSeq->setGrainMs(v); break;
        case 2: gSeq->setChaos(v); break;
        case 3: gSeq->setGhost(v); break;
        case 4: gSeq->setRevProb(v); break;
        case 5: gSeq->setPitchRange(v); break;
        case 6: gSeq->setCascade(v); break;
        case 7: gSeq->setEscalate(v); break;
        case 8: gSeq->setSelfFeed(v); break;
        case 9: gSeq->setStitchLen(static_cast<int>(v)); break;
        case 10: gSeq->setLatticeK(static_cast<int>(v)); break;
        case 11: gSeq->setGain(v); break;
        case 12: gSeq->setCrush(v); break;
        case 13: gSeq->setDrive(v); break;
        case 14: gSeq->setRoundPeaks(v > 0.5f); break;
        case 15: gSeq->setLimiter(v > 0.5f); break;
        case 16: gSeq->setEngine(static_cast<uint8_t>(static_cast<int>(v))); break;
        default: break;
    }
}

// Published by the audio thread: [0] peak, [1] step, [2] active grains.
JNIEXPORT void JNICALL
Java_com_example_breakcore6d_SeqNative_pollState(JNIEnv* env, jobject, jfloatArray outArr) {
    jfloat buf[3] = {gPeak.load(std::memory_order_relaxed),
                     static_cast<jfloat>(gStep.load(std::memory_order_relaxed)),
                     static_cast<jfloat>(gGrains.load(std::memory_order_relaxed))};
    env->SetFloatArrayRegion(outArr, 0, 3, buf);
}

}  // extern "C"
