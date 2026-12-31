package com.example.breakcore6d

// JNI bridge. The native names are tied to this package and class name:
// Java_com_example_breakcore6d_NativeAudio_<method>. Keep it a class, not an object.
class NativeAudio {

    companion object {
        init {
            System.loadLibrary("breakcore6d")
        }
    }

    external fun startEngine()
    external fun stopEngine()
    external fun pushMagnetometer(mx: Float, my: Float, mz: Float, dt: Float)
    external fun setChaosMode(enabled: Boolean)
    external fun setSynthEnabled(enabled: Boolean)
    external fun setMeter(meterIndex: Int)
    external fun setBpm(bpm: Float)
    external fun loadWavBytes(wavBytes: ByteArray, sensitivity: Float): Boolean
    external fun getWaveformPeaks(bins: Int): FloatArray
    external fun getSliceStarts(): FloatArray
    external fun pollTelemetry(out: FloatArray)
}
