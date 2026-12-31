// breakcore_jni.cpp
// JNI bridge and AAudio stream for com.example.breakcore6d.NativeAudio.
//
// Locking rule: the control thread takes gEngineMutex with a blocking lock. The AAudio
// callback only ever try_locks it. If the lock is busy the callback writes silence
// instead of blocking. That keeps the audio thread from waiting on JNI, and it stops
// AAudioStream_close (which waits on the callback) from deadlocking against a JNI thread
// that holds the mutex.
//
// Telemetry layout (pollTelemetry, 16 floats, must match the Kotlin side):
//   [0..5]  6D state  mx my mz vx vy vz
//   [6..11] DSP targets (mod[0..5])
//   [12]    output peak of the last block
//   [13]    slice index, 0..1 across the grid
//   [14]    signed playback speed
//   [15]    ghost-jump flag (0 or 1)

#include <jni.h>
#include <aaudio/AAudio.h>
#include <android/log.h>

#include <atomic>
#include <cstring>
#include <mutex>
#include <vector>

#include "BreakResampler.hpp"
#include "synth74.hpp"   // your synth74 type: provides synth74.monoSamples (not in this bundle)

namespace {

constexpr const char* kTag = "BreakcoreNative";
constexpr float kDefaultSensitivity = 1.35f;
constexpr std::size_t kTelemetrySize = 16;

std::mutex gEngineMutex;                       // control thread blocks on it; audio thread try_locks
BreakResampler gResampler(48000.0f);
AAudioStream* gStream = nullptr;               // guarded by gEngineMutex
std::atomic<bool> gIsPlaying{false};
std::atomic<bool> gChaosMode{false};
std::atomic<float> gSensor[3] {};              // latest magnetometer x, y, z (written by JNI)
std::atomic<float> gUiVec[kTelemetrySize] {};  // published by the audio thread
std::atomic<std::uint32_t> gDroppedBlocks{0};  // blocks written as silence because of lock contention

aaudio_data_callback_result_t onAudio(AAudioStream*, void*, void* audioData, int32_t numFrames) {
    auto* out = static_cast<float*>(audioData);
    const auto frames = static_cast<std::size_t>(numFrames);

    std::unique_lock<std::mutex> lock(gEngineMutex, std::try_to_lock);
    if (!lock.owns_lock() || !gIsPlaying.load(std::memory_order_acquire)) {
        std::memset(out, 0, frames * sizeof(float));
        gDroppedBlocks.fetch_add(1, std::memory_order_relaxed);
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }

    const BreakResampler::SensorFrame s {
        gSensor[0].load(std::memory_order_relaxed),
        gSensor[1].load(std::memory_order_relaxed),
        gSensor[2].load(std::memory_order_relaxed)
    };
    gResampler.processBlock(out, frames, s, gChaosMode.load(std::memory_order_relaxed));

    float packed[kTelemetrySize];
    gResampler.packTelemetry(packed);
    for (std::size_t i = 0; i < kTelemetrySize; ++i)
        gUiVec[i].store(packed[i], std::memory_order_relaxed);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

void onAudioError(AAudioStream*, void*, aaudio_result_t err) {
    __android_log_print(ANDROID_LOG_ERROR, kTag, "AAudio error %d", static_cast<int>(err));
    gIsPlaying.store(false, std::memory_order_release);
}

}  // namespace

extern "C" {

JNIEXPORT void JNICALL
Java_com_example_breakcore6d_NativeAudio_startEngine(JNIEnv*, jobject) {
    std::lock_guard<std::mutex> lock(gEngineMutex);

    // Restart an existing stream (e.g. after an AAudio error stopped it).
    if (gStream != nullptr) {
        AAudioStream_requestStart(gStream);
        gIsPlaying.store(true, std::memory_order_release);
        return;
    }

    AAudioStreamBuilder* builder = nullptr;
    if (AAudio_createStreamBuilder(&builder) != AAUDIO_OK) {
        __android_log_print(ANDROID_LOG_ERROR, kTag, "createStreamBuilder failed");
        return;
    }
    AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_FLOAT);
    AAudioStreamBuilder_setChannelCount(builder, 1);
    AAudioStreamBuilder_setPerformanceMode(builder, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setSharingMode(builder, AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setDataCallback(builder, onAudio, nullptr);
    AAudioStreamBuilder_setErrorCallback(builder, onAudioError, nullptr);

    const aaudio_result_t r = AAudioStreamBuilder_openStream(builder, &gStream);
    if (r == AAUDIO_OK) {
        gResampler.setSampleRate(static_cast<float>(AAudioStream_getSampleRate(gStream)));
        gResampler.loadBreak(synth74.monoSamples.data(), synth74.monoSamples.size(), kDefaultSensitivity);
        AAudioStream_requestStart(gStream);
        gIsPlaying.store(true, std::memory_order_release);
    } else {
        __android_log_print(ANDROID_LOG_ERROR, kTag, "openStream failed: %d", static_cast<int>(r));
        gStream = nullptr;
    }
    AAudioStreamBuilder_delete(builder);
}

JNIEXPORT void JNICALL
Java_com_example_breakcore6d_NativeAudio_stopEngine(JNIEnv*, jobject) {
    gIsPlaying.store(false, std::memory_order_release);
    std::lock_guard<std::mutex> lock(gEngineMutex);
    if (gStream != nullptr) {
        AAudioStream_requestStop(gStream);
        AAudioStream_close(gStream);
        gStream = nullptr;
    }
}

// The magnetometer is only stored here. The audio thread reads it and does the
// pushSensorVector call itself, so the engine is never touched from two threads.
// dt is accepted for signature compatibility. The audio thread uses the block duration.
JNIEXPORT void JNICALL
Java_com_example_breakcore6d_NativeAudio_pushMagnetometer(
        JNIEnv*, jobject, jfloat mx, jfloat my, jfloat mz, jfloat /*dt*/) {
    gSensor[0].store(mx, std::memory_order_relaxed);
    gSensor[1].store(my, std::memory_order_relaxed);
    gSensor[2].store(mz, std::memory_order_relaxed);
}

JNIEXPORT void JNICALL
Java_com_example_breakcore6d_NativeAudio_setChaosMode(JNIEnv*, jobject, jboolean enabled) {
    gChaosMode.store(enabled == JNI_TRUE, std::memory_order_relaxed);
}

JNIEXPORT void JNICALL
Java_com_example_breakcore6d_NativeAudio_setSynthEnabled(JNIEnv*, jobject, jboolean enabled) {
    std::lock_guard<std::mutex> lock(gEngineMutex);
    gResampler.setSynthEnabled(enabled == JNI_TRUE);
}

JNIEXPORT void JNICALL
Java_com_example_breakcore6d_NativeAudio_setMeter(JNIEnv*, jobject, jint meterIndex) {
    std::lock_guard<std::mutex> lock(gEngineMutex);
    gResampler.setMeter(static_cast<int>(meterIndex));
}

JNIEXPORT void JNICALL
Java_com_example_breakcore6d_NativeAudio_setBpm(JNIEnv*, jobject, jfloat bpm) {
    std::lock_guard<std::mutex> lock(gEngineMutex);
    gResampler.setTempoBpm(bpm);
}

JNIEXPORT jboolean JNICALL
Java_com_example_breakcore6d_NativeAudio_loadWavBytes(
        JNIEnv* env, jobject, jbyteArray wavBytes, jfloat sensitivity) {
    const jsize len = env->GetArrayLength(wavBytes);
    if (len <= 0) return JNI_FALSE;

    std::vector<std::uint8_t> raw(static_cast<std::size_t>(len));
    env->GetByteArrayRegion(wavBytes, 0, len, reinterpret_cast<jbyte*>(raw.data()));

    // Parse outside the lock: this is the slow part.
    BreakAudioIo::LoadedBreak loaded;
    std::lock_guard<std::mutex> lock(gEngineMutex);
    if (!BreakAudioIo::parseWavBytes(raw.data(), raw.size(), gResampler.getSampleRate(), loaded))
        return JNI_FALSE;
    gResampler.loadBreak(loaded.monoSamples.data(), loaded.monoSamples.size(), sensitivity);
    return JNI_TRUE;
}

JNIEXPORT jfloatArray JNICALL
Java_com_example_breakcore6d_NativeAudio_getWaveformPeaks(JNIEnv* env, jobject, jint bins) {
    std::vector<float> peaks;
    {
        std::lock_guard<std::mutex> lock(gEngineMutex);
        peaks = gResampler.getWaveformPeaks(static_cast<std::size_t>(bins));
    }
    jfloatArray arr = env->NewFloatArray(static_cast<jsize>(peaks.size()));
    if (arr && !peaks.empty())
        env->SetFloatArrayRegion(arr, 0, static_cast<jsize>(peaks.size()), peaks.data());
    return arr;
}

JNIEXPORT jfloatArray JNICALL
Java_com_example_breakcore6d_NativeAudio_getSliceStarts(JNIEnv* env, jobject) {
    std::vector<float> starts;
    {
        std::lock_guard<std::mutex> lock(gEngineMutex);
        starts = gResampler.getNormalizedSliceStarts();
    }
    jfloatArray arr = env->NewFloatArray(static_cast<jsize>(starts.size()));
    if (arr && !starts.empty())
        env->SetFloatArrayRegion(arr, 0, static_cast<jsize>(starts.size()), starts.data());
    return arr;
}

// Copies the telemetry atomics into the caller's float array (length >= 16).
JNIEXPORT void JNICALL
Java_com_example_breakcore6d_NativeAudio_pollTelemetry(JNIEnv* env, jobject, jfloatArray outArray) {
    if (!outArray || env->GetArrayLength(outArray) < static_cast<jsize>(kTelemetrySize)) return;
    jfloat buf[kTelemetrySize];
    for (std::size_t i = 0; i < kTelemetrySize; ++i)
        buf[i] = gUiVec[i].load(std::memory_order_relaxed);
    env->SetFloatArrayRegion(outArray, 0, static_cast<jsize>(kTelemetrySize), buf);
}

}  // extern "C"
